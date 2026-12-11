/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <nrf_errno.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "sm_at_host.h"
#include "sm_wifi_scan.h"

extern void test_modem_init(int ret);
extern void test_modem_shutdown(void);
extern int test_wifi_at_command(char *buf, size_t len, char *cmd);

struct k_work_q sm_work_q;
K_THREAD_STACK_DEFINE(scan_stack, 2048);
K_SEM_DEFINE(completed, 0, 1);
K_SEM_DEFINE(barrier_done, 0, 1);
K_SEM_DEFINE(start_entered, 0, 1);
K_SEM_DEFINE(start_release, 0, 1);
K_SEM_DEFINE(shutdown_done, 0, 1);
K_SEM_DEFINE(cancel_entered, 0, 1);
K_SEM_DEFINE(cancel_release, 0, 1);
K_THREAD_STACK_DEFINE(start_stack, 2048);
K_THREAD_STACK_DEFINE(shutdown_stack, 2048);
K_THREAD_STACK_DEFINE(cancel_stack, 2048);
static struct k_thread start_thread;
static struct k_thread shutdown_thread;
static struct k_thread cancel_thread;

static nrf_modem_wifi_scan_event_handler_t modem_handler;
static int registration_result;
static int start_result;
static int cancel_result;
static int thread_cancel_result;
static unsigned int cancel_count;
static bool finish_during_start;
static bool finish_during_cancel;
static bool block_start;
static bool block_cancel;
static int thread_start_result;
static struct nrf_modem_wifi_scan_start_params captured_params;
static unsigned int callback_count;
static int callback_status;
static size_t callback_ap_count;
static bool callback_truncated;
static void *callback_context;
static k_tid_t callback_thread;
static struct sm_wifi_scan_ap aps[2];
static struct modem_pipe command_pipe;
static struct modem_pipe other_pipe;
static struct modem_pipe *current_pipe;
static struct modem_pipe *urc_pipe;
static char output[4096];
static size_t output_len;
static const struct nrf_modem_wifi_scan_start_params params = {
	.channels_bitmap = NRF_MODEM_WIFI_SCAN_WIFI_ALL_CHANNELS,
};

static void barrier_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	k_sem_give(&barrier_done);
}
K_WORK_DEFINE(barrier, barrier_fn);

static void wait_for_completion(void)
{
	zassert_ok(k_sem_take(&completed, K_SECONDS(2)));
	zassert_true(k_work_submit_to_queue(&sm_work_q, &barrier) >= 0);
	zassert_ok(k_sem_take(&barrier_done, K_SECONDS(2)));
}

int nrf_modem_wifi_scan_event_handler_set(nrf_modem_wifi_scan_event_handler_t handler)
{
	if (registration_result == 0) {
		modem_handler = handler;
	}
	return registration_result;
}

int nrf_modem_wifi_scan_start(const struct nrf_modem_wifi_scan_start_params *scan_params)
{
	zassert_not_null(scan_params);
	captured_params = *scan_params;
	if (block_start) {
		k_sem_give(&start_entered);
		k_sem_take(&start_release, K_FOREVER);
	}
	if (finish_during_start) {
		struct nrf_modem_wifi_scan_event event = {
			.id = NRF_MODEM_WIFI_SCAN_EVT_RESULT,
			.status = NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS,
			.result.finished = true,
		};

		modem_handler(&event);
	}
	return start_result;
}

int nrf_modem_wifi_scan_cancel(void)
{
	cancel_count++;
	if (block_cancel) {
		k_sem_give(&cancel_entered);
		k_sem_take(&cancel_release, K_FOREVER);
	}
	if (finish_during_cancel) {
		struct nrf_modem_wifi_scan_event event = {
			.id = NRF_MODEM_WIFI_SCAN_EVT_RESULT,
			.status = NRF_MODEM_WIFI_SCAN_STATUS_ABORTED,
			.result.finished = true,
		};

		modem_handler(&event);
	}
	return cancel_result;
}

struct sm_at_host_ctx *sm_at_host_get_current(void)
{
	return NULL;
}

struct modem_pipe *sm_at_host_get_pipe(struct sm_at_host_ctx *ctx)
{
	ARG_UNUSED(ctx);
	return current_pipe;
}

static void capture_output(const char *fmt, va_list args)
{
	int len = vsnprintf(output + output_len, sizeof(output) - output_len, fmt, args);

	zassert_true(len >= 0 && len < sizeof(output) - output_len);
	output_len += len;
}

void rsp_send(const char *fmt, ...)
{
	va_list args;

	va_start(args, fmt);
	capture_output(fmt, args);
	va_end(args);
}

void urc_send_to(struct modem_pipe *pipe, const char *fmt, ...)
{
	va_list args;

	urc_pipe = pipe;
	va_start(args, fmt);
	capture_output(fmt, args);
	va_end(args);
	if (strstr(fmt, "#XWIFISCAN:") != NULL) {
		k_sem_give(&completed);
	}
}

int sm_at_cb_wrapper(char *buf, size_t len, char *at_cmd, size_t filter_len, sm_at_callback cb)
{
	struct at_parser parser;
	enum at_parser_cmd_type type;
	size_t count;
	int err;

	ARG_UNUSED(buf);
	ARG_UNUSED(len);
	ARG_UNUSED(filter_len);
	err = at_parser_init(&parser, at_cmd);
	if (err) {
		return err;
	}
	err = at_parser_cmd_type_get(&parser, &type);
	if (err) {
		return err;
	}
	err = at_parser_cmd_count_get(&parser, &count);
	if (err) {
		return err;
	}
	return cb(type, &parser, count);
}

static int send_wifi_command(char *command)
{
	char response[128];

	return test_wifi_at_command(response, sizeof(response), command);
}

static void run_at_command_work(struct k_work *work)
{
	ARG_UNUSED(work);
	zassert_ok(send_wifi_command("AT#XWIFISCAN=1"));
	rsp_send("\r\nOK\r\n");
}
K_WORK_DEFINE(at_command_work, run_at_command_work);

static void run_at_cancel_work(struct k_work *work)
{
	ARG_UNUSED(work);
	zassert_ok(send_wifi_command("AT#XWIFISCAN=0"));
	rsp_send("\r\nOK\r\n");
}
K_WORK_DEFINE(at_cancel_work, run_at_cancel_work);

static void scan_done(int status, size_t count, bool truncated, void *context)
{
	callback_count++;
	callback_status = status;
	callback_ap_count = count;
	callback_truncated = truncated;
	callback_context = context;
	callback_thread = k_current_get();
	k_sem_give(&completed);
}

static void send_result(uint8_t mac, int16_t rssi, uint8_t channel, const char *ssid)
{
	struct nrf_modem_wifi_scan_event event = {
		.id = NRF_MODEM_WIFI_SCAN_EVT_RESULT,
		.result.rssi = rssi,
		.result.channel = channel,
	};

	event.result.mac_address[0] = mac;
	strncpy(event.result.ssid, ssid, sizeof(event.result.ssid) - 1);
	modem_handler(&event);
}

static void finish_scan(enum nrf_modem_wifi_scan_status status)
{
	struct nrf_modem_wifi_scan_event event = {
		.id = NRF_MODEM_WIFI_SCAN_EVT_RESULT,
		.status = status,
		.result.finished = true,
	};

	modem_handler(&event);
}

static void *suite_setup(void)
{
	k_work_queue_init(&sm_work_q);
	k_work_queue_start(&sm_work_q, scan_stack, K_THREAD_STACK_SIZEOF(scan_stack),
			   K_LOWEST_APPLICATION_THREAD_PRIO, NULL);
	return NULL;
}

static void before_test(void *fixture)
{
	ARG_UNUSED(fixture);

	registration_result = 0;
	start_result = 0;
	cancel_result = 0;
	cancel_count = 0;
	finish_during_start = false;
	finish_during_cancel = false;
	block_start = false;
	block_cancel = false;
	callback_count = 0;
	callback_context = NULL;
	current_pipe = &command_pipe;
	urc_pipe = NULL;
	output_len = 0;
	output[0] = '\0';
	memset(aps, 0, sizeof(aps));
	k_sem_reset(&completed);
	k_sem_reset(&barrier_done);
	k_sem_reset(&start_entered);
	k_sem_reset(&start_release);
	k_sem_reset(&shutdown_done);
	k_sem_reset(&cancel_entered);
	k_sem_reset(&cancel_release);
	test_modem_init(0);
}

static void after_test(void *fixture)
{
	ARG_UNUSED(fixture);
	test_modem_shutdown();
}

ZTEST(wifi_scan, test_results_overflow_and_busy)
{
	int context;

	zassert_ok(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, &context));
	zassert_equal(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL), -EBUSY);
	send_result(1, -42, 6, "first");
	send_result(2, -80, 11, "second");
	send_result(3, -90, 1, "overflow");
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
	zassert_equal(callback_count, 1);
	zassert_equal(callback_status, 0);
	zassert_equal(callback_ap_count, 2);
	zassert_true(callback_truncated);
	zassert_equal_ptr(callback_context, &context);
	zassert_equal_ptr(callback_thread, k_work_queue_thread_get(&sm_work_q));
	zassert_equal(aps[0].mac_address[0], 1);
	zassert_equal(aps[0].rssi, -42);
	zassert_equal(aps[0].channel, 6);
	zassert_str_equal(aps[0].ssid, "first");
	zassert_equal(aps[1].mac_address[0], 2);
	zassert_str_equal(aps[1].ssid, "second");
}

ZTEST(wifi_scan, test_failure_with_partial_results)
{
	zassert_ok(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL));
	send_result(1, -55, 1, "partial");
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_TIMEOUT);
	wait_for_completion();
	zassert_equal(callback_status, NRF_MODEM_WIFI_SCAN_STATUS_TIMEOUT);
	zassert_equal(callback_ap_count, 1);
	zassert_false(callback_truncated);
}

ZTEST(wifi_scan, test_completion_during_start)
{
	finish_during_start = true;
	zassert_ok(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL));
	wait_for_completion();
	zassert_equal(callback_count, 1);
	zassert_equal(callback_status, 0);
	zassert_equal(callback_ap_count, 0);
}

ZTEST(wifi_scan, test_start_errors_and_registration_failure)
{
	zassert_equal(sm_wifi_scan_start(NULL, aps, ARRAY_SIZE(aps), scan_done, NULL), -EINVAL);
	zassert_equal(sm_wifi_scan_start(&params, aps, 0, scan_done, NULL), -EINVAL);
	start_result = -EACCES;
	zassert_equal(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL), -EACCES);
	zassert_equal(callback_count, 0);
	start_result = 0;
	test_modem_shutdown();
	registration_result = -EFAULT;
	test_modem_init(0);
	zassert_equal(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL), -ENODEV);
	registration_result = 0;
	test_modem_init(0);
	zassert_ok(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL));
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
}

ZTEST(wifi_scan, test_shutdown_and_reinitialization)
{
	zassert_ok(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL));
	send_result(1, -60, 6, "before shutdown");
	test_modem_shutdown();
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
	zassert_equal(callback_count, 1);
	zassert_equal(callback_status, -ESHUTDOWN);
	zassert_equal(callback_ap_count, 1);
	zassert_equal(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL), -ENODEV);
	test_modem_init(0);
	zassert_ok(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL));
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
	zassert_equal(callback_count, 2);
	zassert_equal(callback_status, 0);
}

static void start_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	thread_start_result = sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL);
}

static void shutdown_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	test_modem_shutdown();
	k_sem_give(&shutdown_done);
}

static void cancel_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	thread_cancel_result = sm_wifi_scan_cancel();
}

ZTEST(wifi_scan, test_shutdown_does_not_wait_for_blocked_start)
{
	int shutdown_wait;

	block_start = true;
	k_thread_create(&start_thread, start_stack, K_THREAD_STACK_SIZEOF(start_stack),
			start_thread_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&start_entered, K_SECONDS(2)));
	k_thread_create(&shutdown_thread, shutdown_stack, K_THREAD_STACK_SIZEOF(shutdown_stack),
			shutdown_thread_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	shutdown_wait = k_sem_take(&shutdown_done, K_MSEC(100));
	k_sem_give(&start_release);
	zassert_ok(k_thread_join(&start_thread, K_SECONDS(2)));
	zassert_ok(k_thread_join(&shutdown_thread, K_SECONDS(2)));
	zassert_ok(shutdown_wait);
	zassert_ok(thread_start_result);
	wait_for_completion();
	zassert_equal(callback_count, 1);
	zassert_equal(callback_status, -ESHUTDOWN);
}

ZTEST(wifi_scan, test_at_scan_results_and_origin)
{
	zassert_ok(send_wifi_command("AT#XWIFISCAN=1"));
	zassert_equal(captured_params.channels_bitmap, NRF_MODEM_WIFI_SCAN_WIFI_ALL_CHANNELS);
	zassert_equal(captured_params.scan_time_desired_ms, 0);
	zassert_equal(captured_params.ap_max_count, 20);
	zassert_equal(captured_params.actions, 0);
	current_pipe = &other_pipe;
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1"), -EBUSY);
	send_result(0xaa, -62, 6, "Cafe\"\r\n");
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_TIMEOUT);
	wait_for_completion();
	zassert_equal_ptr(urc_pipe, &command_pipe);
	zassert_str_equal(output, "\r\n#XWIFIAP: \"aa:00:00:00:00:00\",-62,6,"
				  "\"43616665220d0a\"\r\n"
				  "\r\n#XWIFISCAN: 3,1,0\r\n");
}

ZTEST(wifi_scan, test_at_scan_shutdown_reports_generic_error)
{
	zassert_ok(send_wifi_command("AT#XWIFISCAN=1"));
	send_result(1, -30, 1, "partial");
	test_modem_shutdown();
	wait_for_completion();
	zassert_str_equal(output, "\r\n#XWIFIAP: \"01:00:00:00:00:00\",-30,1,"
				  "\"7061727469616c\"\r\n"
				  "\r\n#XWIFISCAN: -1,1,0\r\n");
	test_modem_init(0);
	zassert_ok(send_wifi_command("AT#XWIFISCAN=1"));
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
}

ZTEST(wifi_scan, test_at_scan_parameters_and_limit)
{
	zassert_ok(send_wifi_command("AT#XWIFISCAN=1,65,260,3,1"));
	zassert_equal(captured_params.channels_bitmap, 65);
	zassert_equal(captured_params.scan_time_desired_ms, 260);
	zassert_equal(captured_params.actions, 3);
	zassert_equal(captured_params.ap_max_count, 1);
	send_result(1, -30, 1, "");
	send_result(2, -40, 2, "overflow");
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
	zassert_str_equal(output, "\r\n#XWIFIAP: \"01:00:00:00:00:00\",-30,1,\"\"\r\n"
				  "\r\n#XWIFISCAN: 0,1,1\r\n");
}

ZTEST(wifi_scan, test_at_scan_invalid_and_test_command)
{
	zassert_equal(send_wifi_command("AT#XWIFISCAN=0,1"), -EINVAL);
	zassert_equal(send_wifi_command("AT#XWIFISCAN=2"), -EINVAL);
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1,0"), -EINVAL);
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1,16384"), -EINVAL);
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1,1,99"), -EINVAL);
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1,1,100,16"), -EINVAL);
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1,1,100,0,0"), -EINVAL);
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1,1,100,0,21"), -EINVAL);
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1,1,100,0,1,0"), -EINVAL);
	zassert_not_equal(send_wifi_command("AT#XWIFISCAN=1,65536"), 0);
	zassert_not_equal(send_wifi_command("AT#XWIFISCAN=1,1,65536"), 0);
	zassert_not_equal(send_wifi_command("AT#XWIFISCAN=1,,100"), 0);
	zassert_not_equal(send_wifi_command("AT#XWIFISCAN=1,\"1\""), 0);
	zassert_equal(send_wifi_command("AT#XWIFISCAN?"), -EINVAL);
	zassert_ok(send_wifi_command("AT#XWIFISCAN=?"));
	zassert_str_equal(output,
			  "\r\n#XWIFISCAN: (0,1),<channels>,<dwell_ms>,<actions>,(1-20)\r\n");
}

ZTEST(wifi_scan, test_at_scan_start_failure_and_shared_busy)
{
	start_result = -EACCES;
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1"), -EACCES);
	zassert_equal(output_len, 0);
	start_result = 0;
	zassert_ok(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL));
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1"), -EBUSY);
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
	zassert_ok(send_wifi_command("AT#XWIFISCAN=1"));
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
	zassert_str_equal(output, "\r\n#XWIFISCAN: 0,0,0\r\n");
}

ZTEST(wifi_scan, test_at_immediate_completion_follows_ok)
{
	finish_during_start = true;
	zassert_true(k_work_submit_to_queue(&sm_work_q, &at_command_work) >= 0);
	wait_for_completion();
	zassert_str_equal(output, "\r\nOK\r\n\r\n#XWIFISCAN: 0,0,0\r\n");
}

ZTEST(wifi_scan, test_at_cancel_preserves_partial_results_and_origin)
{
	zassert_ok(send_wifi_command("AT#XWIFISCAN=1"));
	send_result(1, -30, 1, "partial");
	current_pipe = &other_pipe;
	zassert_ok(send_wifi_command("AT#XWIFISCAN=0"));
	zassert_equal(cancel_count, 1);
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1"), -EBUSY);
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_ABORTED);
	wait_for_completion();
	zassert_equal_ptr(urc_pipe, &command_pipe);
	zassert_str_equal(output, "\r\n#XWIFIAP: \"01:00:00:00:00:00\",-30,1,"
				  "\"7061727469616c\"\r\n"
				  "\r\n#XWIFISCAN: 2,1,0\r\n");
	zassert_ok(send_wifi_command("AT#XWIFISCAN=1"));
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
}

ZTEST(wifi_scan, test_cancel_shared_scan_and_modem_only_scan)
{
	zassert_ok(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL));
	zassert_ok(send_wifi_command("AT#XWIFISCAN=0"));
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_ABORTED);
	wait_for_completion();
	zassert_equal(callback_status, NRF_MODEM_WIFI_SCAN_STATUS_ABORTED);

	zassert_ok(send_wifi_command("AT#XWIFISCAN=1"));
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_TIMEOUT);
	wait_for_completion();
	start_result = -NRF_EALREADY;
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1"), -NRF_EALREADY);
	zassert_ok(send_wifi_command("AT#XWIFISCAN=0"));
	zassert_equal(cancel_count, 2);
	start_result = 0;
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1"), -EBUSY);
	zassert_ok(send_wifi_command("AT#XWIFISCAN=0"));
	zassert_equal(cancel_count, 3);
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1"), -EBUSY);
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_ABORTED);
	zassert_str_equal(output, "\r\n#XWIFISCAN: 3,0,0\r\n");
	zassert_ok(send_wifi_command("AT#XWIFISCAN=1"));
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
	cancel_result = -NRF_EALREADY;
	zassert_equal(send_wifi_command("AT#XWIFISCAN=0"), -NRF_EALREADY);
}

ZTEST(wifi_scan, test_cancel_error_does_not_finish_scan)
{
	zassert_ok(send_wifi_command("AT#XWIFISCAN=1"));
	cancel_result = -EACCES;
	zassert_equal(send_wifi_command("AT#XWIFISCAN=0"), -EACCES);
	zassert_equal(send_wifi_command("AT#XWIFISCAN=1"), -EBUSY);
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
	zassert_str_equal(output, "\r\n#XWIFISCAN: 0,0,0\r\n");
	test_modem_shutdown();
	zassert_equal(sm_wifi_scan_cancel(), -ENODEV);
	zassert_equal(cancel_count, 1);
}

ZTEST(wifi_scan, test_cancel_event_during_request)
{
	zassert_ok(send_wifi_command("AT#XWIFISCAN=1"));
	finish_during_cancel = true;
	zassert_true(k_work_submit_to_queue(&sm_work_q, &at_cancel_work) >= 0);
	wait_for_completion();
	zassert_str_equal(output, "\r\nOK\r\n\r\n#XWIFISCAN: 2,0,0\r\n");
}

ZTEST(wifi_scan, test_cancel_untracked_scan_completion_and_error)
{
	cancel_result = -NRF_EALREADY;
	zassert_equal(sm_wifi_scan_cancel(), -NRF_EALREADY);
	cancel_result = 0;
	finish_during_cancel = true;
	zassert_ok(sm_wifi_scan_cancel());
	zassert_equal(callback_count, 0);
	zassert_ok(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL));
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
	zassert_equal(callback_count, 1);
	zassert_equal(callback_status, 0);
}

ZTEST(wifi_scan, test_repeated_cancel_ends_drain_when_modem_idle)
{
	zassert_ok(sm_wifi_scan_cancel());
	cancel_result = -EACCES;
	zassert_equal(sm_wifi_scan_cancel(), -EACCES);
	zassert_equal(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL), -EBUSY);
	cancel_result = -NRF_EALREADY;
	zassert_ok(sm_wifi_scan_cancel());
	zassert_equal(cancel_count, 3);
	zassert_ok(sm_wifi_scan_start(&params, aps, ARRAY_SIZE(aps), scan_done, NULL));
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_SUCCESS);
	wait_for_completion();
	zassert_equal(callback_count, 1);
	zassert_equal(callback_status, 0);
}

ZTEST(wifi_scan, test_cancel_waits_for_scan_start)
{
	int early_cancel;

	block_start = true;
	block_cancel = true;
	k_thread_create(&start_thread, start_stack, K_THREAD_STACK_SIZEOF(start_stack),
			start_thread_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&start_entered, K_SECONDS(2)));
	k_thread_create(&cancel_thread, cancel_stack, K_THREAD_STACK_SIZEOF(cancel_stack),
			cancel_thread_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	early_cancel = k_sem_take(&cancel_entered, K_MSEC(100));
	k_sem_give(&start_release);
	zassert_ok(k_thread_join(&start_thread, K_SECONDS(2)));
	if (early_cancel != 0) {
		zassert_ok(k_sem_take(&cancel_entered, K_SECONDS(2)));
	}
	k_sem_give(&cancel_release);
	zassert_ok(k_thread_join(&cancel_thread, K_SECONDS(2)));
	zassert_equal(early_cancel, -EAGAIN);
	zassert_ok(thread_start_result);
	zassert_ok(thread_cancel_result);
	finish_scan(NRF_MODEM_WIFI_SCAN_STATUS_ABORTED);
	wait_for_completion();
}

ZTEST(wifi_scan, test_shutdown_does_not_wait_for_blocked_cancel)
{
	int shutdown_wait;

	block_cancel = true;
	k_thread_create(&cancel_thread, cancel_stack, K_THREAD_STACK_SIZEOF(cancel_stack),
			cancel_thread_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&cancel_entered, K_SECONDS(2)));
	k_thread_create(&shutdown_thread, shutdown_stack, K_THREAD_STACK_SIZEOF(shutdown_stack),
			shutdown_thread_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	shutdown_wait = k_sem_take(&shutdown_done, K_MSEC(100));
	k_sem_give(&cancel_release);
	zassert_ok(k_thread_join(&cancel_thread, K_SECONDS(2)));
	zassert_ok(k_thread_join(&shutdown_thread, K_SECONDS(2)));
	zassert_ok(shutdown_wait);
	zassert_ok(thread_cancel_result);
}

ZTEST_SUITE(wifi_scan, NULL, suite_setup, before_test, after_test, NULL);
