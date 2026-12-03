/*
 * Copyright (c) 2025 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/**
 * @file test_at_commands.c
 * Unit tests for sm_at_commands.c
 */

#include <unity.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/modem/pipe.h>

#include "sm_at_host.h"
#include "uart_stub.h"

/* CMock-generated mocks */
#include "cmock_nrf_modem_at.h"
#include "cmock_modem_jwt.h"

/* Custom AT command list symbols - needed by AT+CLAC handler */
extern int _nrf_modem_at_cmd_custom_list_start;
extern int _nrf_modem_at_cmd_custom_list_end;

int _nrf_modem_at_cmd_custom_list_start;
int _nrf_modem_at_cmd_custom_list_end;

/* Response capture - provided by sm_at_host_stubs.c */
extern void capture_response_data(const uint8_t *data, size_t len);
extern void clear_captured_response(void);
extern const char *get_captured_response(void);

/*
 * Test: AT#XSMVER command - basic functionality
 * Tests that the command returns version information
 */
void test_xsmver_basic(void)
{
	const char *response;

	/* Send AT#XSMVER command */
	send_at_command("AT#XSMVER\r\n");

	/* Verify response contains version info */
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "#XSMVER:") != NULL);
	TEST_ASSERT_TRUE(strstr(response, "customer_v1.0") != NULL);
	TEST_ASSERT_TRUE(strstr(response, "OK") != NULL);
}

/*
 * Test: AT#XSMVER with query (?) - should return error
 * The command only supports SET operation, not READ
 */
void test_xsmver_query_not_supported(void)
{
	const char *response;

	/* Send AT#XSMVER? command (query mode) */
	send_at_command("AT#XSMVER?\r\n");

	/* Verify error response */
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "ERROR") != NULL);
}

/*
 * Test: AT#XSMVER with test (=?) - should return error
 * The command only supports SET operation, not TEST
 */
void test_xsmver_test_not_supported(void)
{
	const char *response;

	/* Send AT#XSMVER=? command (test mode) */
	send_at_command("AT#XSMVER=?\r\n");

	/* Verify error response */
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "ERROR") != NULL);
}

/*
 * Test: AT#XUUID command - basic functionality
 * Tests that the command returns device UUID
 */
void test_xuuid_basic(void)
{
	const char *response;
	struct nrf_device_uuid dev_uuid;

	/* Setup mock - device UUID */
	strcpy(dev_uuid.str, "50503041-3633-4261-803d-1e2b8f70111a");
	__cmock_modem_jwt_get_uuids_ExpectAndReturn(NULL, NULL, 0);
	__cmock_modem_jwt_get_uuids_IgnoreArg_dev();
	__cmock_modem_jwt_get_uuids_IgnoreArg_mfw();
	__cmock_modem_jwt_get_uuids_ReturnThruPtr_dev(&dev_uuid);

	/* Send AT#XUUID command */
	send_at_command("AT#XUUID\r\n");

	/* Verify response contains UUID */
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "#XUUID:") != NULL);
	TEST_ASSERT_TRUE(strstr(response, "50503041-3633-4261-803d-1e2b8f70111a") != NULL);
	TEST_ASSERT_TRUE(strstr(response, "OK") != NULL);
}

/*
 * Test: AT#XUUID when modem_jwt_get_uuids fails
 * Tests error handling when UUID retrieval fails
 */
void test_xuuid_get_uuid_fails(void)
{
	const char *response;

	/* Setup mock - return error */
	__cmock_modem_jwt_get_uuids_ExpectAndReturn(NULL, NULL, -EINVAL);
	__cmock_modem_jwt_get_uuids_IgnoreArg_dev();
	__cmock_modem_jwt_get_uuids_IgnoreArg_mfw();

	/* Send AT#XUUID command */
	send_at_command("AT#XUUID\r\n");

	/* Verify error response */
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "ERROR") != NULL);
}

/*
 * Test: AT#XUUID with query (?) - should return error
 * The command only supports SET operation, not READ
 */
void test_xuuid_query_not_supported(void)
{
	const char *response;

	/* Send AT#XUUID? command (query mode) */
	send_at_command("AT#XUUID?\r\n");

	/* Verify error response */
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "ERROR") != NULL);
}

/*
 * Test: AT#XUUID with test (=?) - should return error
 * The command only supports SET operation, not TEST
 */
void test_xuuid_test_not_supported(void)
{
	const char *response;

	/* Send AT#XUUID=? command (test mode) */
	send_at_command("AT#XUUID=?\r\n");

	/* Verify error response */
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "ERROR") != NULL);
}

/*
 * Test: AT#XDATACTRL command - set time limit
 * Tests setting a valid time limit for data mode control
 */
void test_xdatactrl_set_valid(void)
{
	const char *response;

	/* Send AT#XDATACTRL command with valid time limit (100 ms) */
	send_at_command("AT#XDATACTRL=100\r\n");

	/* Verify successful response */
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "OK") != NULL);
}

/*
 * Test: AT#XDATACTRL command - set invalid time limit (too small)
 * Tests that setting a time limit below minimum is rejected
 */
void test_xdatactrl_set_invalid(void)
{
	const char *response;

	/* Send AT#XDATACTRL command with invalid time limit (1 ms, too small) */
	send_at_command("AT#XDATACTRL=1\r\n");

	/* Verify error response */
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "ERROR") != NULL);
}

/*
 * Test: AT#XDATACTRL command - set zero time limit
 * Tests that setting zero time limit is rejected
 */
void test_xdatactrl_set_zero(void)
{
	const char *response;

	/* Send AT#XDATACTRL command with zero time limit */
	send_at_command("AT#XDATACTRL=0\r\n");

	/* Verify error response */
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "ERROR") != NULL);
}

/*
 * Test: AT#XDATACTRL? command - read current configuration
 * Tests reading the current time limit and minimum time limit
 */
void test_xdatactrl_read(void)
{
	const char *response;

	/* First set a known value */
	send_at_command("AT#XDATACTRL=200\r\n");
	clear_captured_response();

	/* Now read it back */
	send_at_command("AT#XDATACTRL?\r\n");

	/* Verify response contains current and minimum time limits */
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "#XDATACTRL:") != NULL);
	TEST_ASSERT_TRUE(strstr(response, "200") != NULL); /* Current value */
	TEST_ASSERT_TRUE(strstr(response, "OK") != NULL);
}

/*
 * Test: AT#XDATACTRL=? command - test command syntax
 * Tests that the test command returns the command syntax
 */
void test_xdatactrl_test(void)
{
	const char *response;

	/* Send AT#XDATACTRL=? command (test mode) */
	send_at_command("AT#XDATACTRL=?\r\n");

	/* Verify response contains syntax */
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "#XDATACTRL=<time_limit>") != NULL);
	TEST_ASSERT_TRUE(strstr(response, "OK") != NULL);
}

/*
 * Test: ATE0/ATE1 commands - echo control
 * - Commands: ATE1\r\n (enable), ATE0\r\n (disable)
 * - Tests: Echo functionality - commands should be echoed when enabled, not echoed when disabled
 * - Expected: With ATE1, subsequent commands are echoed; with ATE0, they are not
 */
void test_ate_echo_control(void)
{
	const char *response;

	/* Enable echo with ATE1 */
	send_at_command("ATE1\r\n");
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "OK") != NULL);
	clear_captured_response();

	/* Send a test command - it should be echoed back */
	send_at_command("AT#XSMVER\r\n");
	response = get_captured_response();
	printk("Response:\n%s\n", response);
	TEST_ASSERT_TRUE(strstr(response, "AT#XSMVER") != NULL); /* Command echoed */
	TEST_ASSERT_TRUE(strstr(response, "#XSMVER:") != NULL);  /* Response present */
	TEST_ASSERT_TRUE(strstr(response, "OK") != NULL);
	clear_captured_response();

	/* Disable echo with ATE0 */
	send_at_command("ATE0\r\n");
	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "OK") != NULL);
	clear_captured_response();

	/* Send a test command - it should NOT be echoed back */
	send_at_command("AT#XSMVER\r\n");
	response = get_captured_response();
	printk("Response:\n%s\n", response);
	TEST_ASSERT_TRUE(strstr(response, "AT#XSMVER") == NULL); /* Command NOT echoed */
	TEST_ASSERT_TRUE(strstr(response, "#XSMVER:") != NULL);  /* Response still present */
	TEST_ASSERT_TRUE(strstr(response, "OK") != NULL);
}

/*
 * Test: AT#XBOOTINFO=0 - query MCUboot version
 * Stub reports firmware version 0, so response should indicate version 0.
 */
void test_xbootinfo_version(void)
{
	const char *response;

	send_at_command("AT#XBOOTINFO=0\r\n");

	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "#XBOOTINFO: 0") != NULL);
	TEST_ASSERT_TRUE(strstr(response, "OK") != NULL);
}

/*
 * Test: AT#XBOOTINFO=1 - query active MCUboot slot
 * Stub reports S0 active, so response should indicate slot 0.
 */
void test_xbootinfo_slot(void)
{
	const char *response;

	send_at_command("AT#XBOOTINFO=1\r\n");

	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "#XBOOTINFO: 0") != NULL);
	TEST_ASSERT_TRUE(strstr(response, "OK") != NULL);
}

/*
 * Test: AT#XBOOTINFO=2 - invalid op, should return error
 */
void test_xbootinfo_invalid_op(void)
{
	const char *response;

	send_at_command("AT#XBOOTINFO=2\r\n");

	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "ERROR") != NULL);
}

/*
 * Test: AT#XBOOTINFO=? - test command syntax
 */
void test_xbootinfo_test(void)
{
	const char *response;

	send_at_command("AT#XBOOTINFO=?\r\n");

	response = get_captured_response();
	TEST_ASSERT_TRUE(strstr(response, "#XBOOTINFO: (0,1)") != NULL);
	TEST_ASSERT_TRUE(strstr(response, "OK") != NULL);
}

/*
 * Test: a long modem notification, such as %NCELLMEAS with a GCI search, is sent as URC
 * in full, preceded by CRLF, and not truncated.
 */
void test_urc_long_modem_notification(void)
{
	static char notification[2000];
	static char expected[sizeof(notification) + sizeof("\r\n")];
	const char *response;
	const size_t body_len = sizeof(notification) - sizeof("%NCELLMEAS: \r\n");

	memset(notification, 'A', body_len);
	memcpy(notification, "%NCELLMEAS: ", strlen("%NCELLMEAS: "));
	strcpy(notification + body_len, "\r\n");
	strcpy(expected, "\r\n");
	strcat(expected, notification);

	clear_captured_response();
	/* This is how sm_at_urc_filter.c forwards the modem notifications. */
	urc_send("\r\n%s", notification);
	/* The URC is sent from the work queue. */
	k_sleep(K_MSEC(10));

	response = get_captured_response();
	TEST_ASSERT_EQUAL_STRING(expected, response);
}

/* A pipe that does nothing, but opens and closes */
static int test_pipe_open(void *data)
{
	modem_pipe_notify_opened(data);
	return 0;
}

static int test_pipe_transmit(void *data, const uint8_t *buf, size_t size)
{
	return size;
}

static int test_pipe_receive(void *data, uint8_t *buf, size_t size)
{
	return 0;
}

static int test_pipe_close(void *data)
{
	modem_pipe_notify_closed(data);
	return 0;
}

static const struct modem_pipe_api test_pipe_api = {
	.open = test_pipe_open,
	.transmit = test_pipe_transmit,
	.receive = test_pipe_receive,
	.close = test_pipe_close,
};

static struct modem_pipe test_pipe;
static K_SEM_DEFINE(workq_release, 0, 1);
extern struct k_work_q sm_work_q;

static void workq_block_fn(struct k_work *work)
{
	k_sem_take(&workq_release, K_SECONDS(10));
}

static K_WORK_DEFINE(workq_block, workq_block_fn);

/*
 * Test: a pipe that is opened while sm_work_q is busy gets its AT host, even if URCs are sent
 * meanwhile. Each URC notifies the AT host. The notifications used to share a queue of ten
 * messages with the pipe events, and when it was full, the queue was purged, with the pipe
 * event in it.
 */
void test_pipe_event_survives_a_flood_of_notifications(void)
{
	struct modem_pipe *urc_pipe = sm_at_host_get_urc_pipe();

	/* Let the AT host be idle, so that the URCs notify it */
	k_sleep(K_MSEC(500));
	modem_pipe_init(&test_pipe, &test_pipe, &test_pipe_api);
	sm_at_host_attach(&test_pipe);

	TEST_ASSERT_TRUE(k_work_submit_to_queue(&sm_work_q, &workq_block) >= 0);
	k_sleep(K_MSEC(10));

	/* The event of the pipe is queued first, and cannot be handled yet */
	TEST_ASSERT_EQUAL_INT(0, modem_pipe_open(&test_pipe, K_SECONDS(1)));
	TEST_ASSERT_NULL(sm_at_host_get_ctx_from(&test_pipe));
	for (int i = 0; i < 50; i++) {
		urc_send_to(urc_pipe, "\r\n#XTEST: %d\r\n", i);
	}
	k_sem_give(&workq_release);

	for (int i = 0; i < 30 && !sm_at_host_get_ctx_from(&test_pipe); i++) {
		k_sleep(K_MSEC(100));
	}
	TEST_ASSERT_NOT_NULL_MESSAGE(sm_at_host_get_ctx_from(&test_pipe),
				     "the pipe was not given an AT host");

	/* Remove the AT host again */
	TEST_ASSERT_EQUAL_INT(0, modem_pipe_close(&test_pipe, K_SECONDS(1)));
	k_sleep(K_MSEC(500));
	TEST_ASSERT_NULL(sm_at_host_get_ctx_from(&test_pipe));
}

/*
 * Test: the pipe events that are queued among a flood of notifications are not lost, and the
 * URCs that were notified are sent once sm_work_q runs again. A pipe is opened and another one
 * is closed while sm_work_q is busy, in the middle of the URCs. Only the opened event can be
 * observed from outside: the AT host of a closed pipe is gone as soon as the pipe is closed.
 */
void test_lifecycle_events_and_urcs_survive_a_flood(void)
{
	enum { URC_COUNT = 40, OPEN_AT = 10, CLOSE_AT = 25 };
	static struct modem_pipe pipes[2];
	struct modem_pipe *urc_pipe = sm_at_host_get_urc_pipe();
	char urc[sizeof("#XTEST: 99\r\n")];
	const char *response;
	const char *pos;

	/* Let the AT host be idle, so that the URCs notify it. Pipe 0 is open to start with. */
	k_sleep(K_MSEC(500));
	for (int i = 0; i < ARRAY_SIZE(pipes); i++) {
		modem_pipe_init(&pipes[i], &pipes[i], &test_pipe_api);
		sm_at_host_attach(&pipes[i]);
	}
	TEST_ASSERT_EQUAL_INT(0, modem_pipe_open(&pipes[0], K_SECONDS(1)));
	for (int i = 0; i < 30 && !sm_at_host_get_ctx_from(&pipes[0]); i++) {
		k_sleep(K_MSEC(100));
	}
	TEST_ASSERT_NOT_NULL(sm_at_host_get_ctx_from(&pipes[0]));

	clear_captured_response();
	TEST_ASSERT_TRUE(k_work_submit_to_queue(&sm_work_q, &workq_block) >= 0);
	k_sleep(K_MSEC(10));

	for (int i = 0; i < URC_COUNT; i++) {
		if (i == OPEN_AT) {
			TEST_ASSERT_EQUAL_INT(0, modem_pipe_open(&pipes[1], K_SECONDS(1)));
		} else if (i == CLOSE_AT) {
			TEST_ASSERT_EQUAL_INT(0, modem_pipe_close(&pipes[0], K_SECONDS(1)));
		}
		urc_send_to(urc_pipe, "\r\n#XTEST: %d\r\n", i);
	}
	/* The opened event cannot be handled yet */
	TEST_ASSERT_NULL(sm_at_host_get_ctx_from(&pipes[1]));
	k_sem_give(&workq_release);

	for (int i = 0; i < 30 && !sm_at_host_get_ctx_from(&pipes[1]); i++) {
		k_sleep(K_MSEC(100));
	}
	TEST_ASSERT_NOT_NULL_MESSAGE(sm_at_host_get_ctx_from(&pipes[1]),
				     "the opened pipe was not given an AT host");

	/* Every URC is sent, in order, and only once */
	k_sleep(K_MSEC(500));
	response = get_captured_response();
	pos = response;
	for (int i = 0; i < URC_COUNT; i++) {
		snprintf(urc, sizeof(urc), "#XTEST: %d\r\n", i);
		pos = strstr(pos, urc);
		TEST_ASSERT_NOT_NULL_MESSAGE(pos, urc);
		pos += strlen(urc);
		TEST_ASSERT_NULL_MESSAGE(strstr(pos, urc), urc);
	}

	/* Remove the AT host again */
	TEST_ASSERT_EQUAL_INT(0, modem_pipe_close(&pipes[1], K_SECONDS(1)));
	k_sleep(K_MSEC(500));
	TEST_ASSERT_NULL(sm_at_host_get_ctx_from(&pipes[1]));
}

extern int unity_main(void);

int main(void)
{
	(void)unity_main();

	return 0;
}
