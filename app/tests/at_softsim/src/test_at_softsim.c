/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/**
 * @file test_at_softsim.c
 * Unit tests for sm_at_softsim.c (AT#XSOFTSIMPROVISION)
 *
 * The SoftSIM module is replaced by softsim_fake.c, which has the filesystem cache lifecycle of
 * the module. The tests cover the regression where the read command reported 0 for a provisioned
 * profile after the modem deactivated the SIM without suspending it, because the SoftSIM worker
 * had freed the filesystem cache that nrf_softsim_check_provisioned() uses. The read command
 * works around this, and the test_fixed_module_* tests check that the workaround also works with
 * a SoftSIM module that is fixed.
 *
 * The test_provision_* tests cover the input and SIM state checks of the set command, and check
 * that a rejected command does not call nrf_softsim_provision().
 */

#include <unity.h>
#include <string.h>
#include <stdbool.h>
#include <zephyr/kernel.h>
#include <nrf_softsim.h>

#include "sm_at_host.h"
#include "uart_stub.h"
#include "softsim_fake.h"

/* CMock-generated mocks */
#include "cmock_nrf_modem_at.h"
#include "cmock_modem_jwt.h"

/* Custom AT command list symbols - needed by AT command dispatch */
extern int _nrf_modem_at_cmd_custom_list_start;
extern int _nrf_modem_at_cmd_custom_list_end;

int _nrf_modem_at_cmd_custom_list_start;
int _nrf_modem_at_cmd_custom_list_end;

/* Response capture - provided by sm_at_host_stubs.c */
extern void clear_captured_response(void);
extern const char *get_captured_response(void);

/* Functional mode reported by AT+CFUN? - provided by nrf_modem_at_wrapper.c */
extern int test_cfun;

#define READ_CMD      "AT#XSOFTSIMPROVISION?\r\n"
#define PROVISION_CMD "AT#XSOFTSIMPROVISION=\"0123456789ABCDEF\"\r\n"
#define RSP_0         "\r\n#XSOFTSIMPROVISION: 0\r\n\r\nOK\r\n"
#define RSP_1         "\r\n#XSOFTSIMPROVISION: 1\r\n\r\nOK\r\n"
#define RSP_OK        "\r\nOK\r\n"
#define RSP_ERROR     "\r\nERROR\r\n"

/* Must match SOFTSIM_PROFILE_MAX_LEN in sm_at_softsim.c. */
#define PROFILE_MAX_LEN 512

static const struct softsim_fake_flash provisioned = {.template = true, .provisioned = true};
static const struct softsim_fake_flash unprovisioned = {.template = true};

void setUp(void)
{
	softsim_fake_set_fixed(false);
	test_cfun = 0;
	clear_captured_response();
}

void tearDown(void)
{
}

static void assert_response(const char *cmd, const char *expected)
{
	clear_captured_response();
	send_at_command(cmd);
	TEST_ASSERT_EQUAL_STRING(expected, get_captured_response());
}

/* The modem activates the SIM with AT+CFUN=1 and deactivates it with AT+CFUN=0. */
static void sim_cycle(bool suspended)
{
	test_cfun = 1;
	softsim_fake_sim_activate();
	softsim_fake_sim_deactivate(suspended);
	test_cfun = 0;
}

/*
 * Regression test: activate, deactivate without suspending, and read. The read must report the
 * persisted profile, although the deactivation freed the filesystem cache.
 */
void test_read_after_sim_deactivation_reports_provisioned(void)
{
	softsim_fake_boot(&provisioned);
	assert_response(READ_CMD, RSP_1);

	sim_cycle(false);
	/* Precondition of the regression: the deactivation freed the cache, so the SoftSIM
	 * module alone reports the provisioned profile as not provisioned.
	 */
	TEST_ASSERT_FALSE(softsim_fake_cache_loaded());
	TEST_ASSERT_EQUAL(0, nrf_softsim_check_provisioned());

	assert_response(READ_CMD, RSP_1);
}

/* A profile that is provisioned at run time is reported after the SIM is deactivated. */
void test_provision_then_sim_cycle_then_read(void)
{
	softsim_fake_boot(&unprovisioned);
	assert_response(READ_CMD, RSP_0);

	assert_response(PROVISION_CMD, "\r\nOK\r\n");
	assert_response(READ_CMD, RSP_1);

	sim_cycle(false);
	assert_response(READ_CMD, RSP_1);
}

/* The read reports the same result over repeated activations and deactivations. */
void test_read_after_repeated_sim_cycles(void)
{
	softsim_fake_boot(&provisioned);

	for (int i = 0; i < 3; i++) {
		sim_cycle(false);
		assert_response(READ_CMD, RSP_1);
	}
}

/* The read while the SIM is active uses the loaded cache. */
void test_read_while_sim_active(void)
{
	softsim_fake_boot(&provisioned);
	sim_cycle(false);

	test_cfun = 1;
	softsim_fake_sim_activate();
	assert_response(READ_CMD, RSP_1);
	TEST_ASSERT_TRUE(softsim_fake_cache_loaded());
}

/* A suspended deactivation keeps the cache. */
void test_read_after_suspended_sim_deactivation(void)
{
	softsim_fake_boot(&provisioned);

	sim_cycle(true);
	TEST_ASSERT_TRUE(softsim_fake_cache_loaded());
	assert_response(READ_CMD, RSP_1);
}

/* The read does not report a profile that is not provisioned. */
void test_read_unprovisioned_after_sim_deactivation(void)
{
	softsim_fake_boot(&unprovisioned);

	sim_cycle(false);
	assert_response(READ_CMD, RSP_0);
}

/* Without the filesystem template, the profile is not provisioned. */
void test_read_without_template(void)
{
	const struct softsim_fake_flash no_template = {0};

	softsim_fake_boot(&no_template);
	sim_cycle(false);
	assert_response(READ_CMD, RSP_0);
}

/* A failure to load the filesystem is reported as an error, not as an unprovisioned profile. */
void test_read_filesystem_failure(void)
{
	struct softsim_fake_flash broken = provisioned;

	softsim_fake_boot(&provisioned);
	sim_cycle(false);

	broken.mount_fails = true;
	softsim_fake_boot(&broken);
	assert_response(READ_CMD, RSP_ERROR);
}

/* With a fixed module, the read reports the profile without loading the cache. */
void test_fixed_module_read_after_sim_deactivation(void)
{
	softsim_fake_set_fixed(true);
	softsim_fake_boot(&provisioned);

	sim_cycle(false);
	TEST_ASSERT_EQUAL(1, nrf_softsim_check_provisioned());
	assert_response(READ_CMD, RSP_1);
	TEST_ASSERT_FALSE(softsim_fake_cache_loaded());
}

/* With a fixed module, the read does not report a profile that is not provisioned. */
void test_fixed_module_read_unprovisioned(void)
{
	softsim_fake_set_fixed(true);
	softsim_fake_boot(&unprovisioned);

	sim_cycle(false);
	assert_response(READ_CMD, RSP_0);
}

/* With a fixed module, a failure to load the filesystem is reported as an error. */
void test_fixed_module_check_error(void)
{
	struct softsim_fake_flash broken = provisioned;

	softsim_fake_set_fixed(true);
	broken.mount_fails = true;
	softsim_fake_boot(&broken);

	assert_response(READ_CMD, RSP_ERROR);
}

/* Send a provisioning command with a profile of len characters. */
static void send_provision_cmd_with_len(size_t len, const char *expected)
{
	static const char prefix[] = "AT#XSOFTSIMPROVISION=\"";
	static const char suffix[] = "\"\r\n";
	char cmd[sizeof(prefix) - 1 + PROFILE_MAX_LEN + 1 + sizeof(suffix)];

	TEST_ASSERT_LESS_OR_EQUAL(PROFILE_MAX_LEN + 1, len);
	memcpy(cmd, prefix, sizeof(prefix) - 1);
	memset(cmd + sizeof(prefix) - 1, 'A', len);
	memcpy(cmd + sizeof(prefix) - 1 + len, suffix, sizeof(suffix));

	assert_response(cmd, expected);
}

static void assert_provision_rejected(const char *cmd)
{
	assert_response(cmd, RSP_ERROR);
	TEST_ASSERT_EQUAL(0, softsim_fake_provision_calls());
}

/* Provisioning is rejected in every functional mode other than AT+CFUN=0. */
void test_provision_rejected_when_not_cfun0(void)
{
	static const int modes[] = {1, 4, 21, 31, 41};

	softsim_fake_boot(&unprovisioned);

	for (size_t i = 0; i < ARRAY_SIZE(modes); i++) {
		test_cfun = modes[i];
		assert_provision_rejected(PROVISION_CMD);
	}

	test_cfun = 0;
	assert_response(READ_CMD, RSP_0);
}

/* Provisioning is rejected without the profile parameter. */
void test_provision_rejected_missing_profile(void)
{
	softsim_fake_boot(&unprovisioned);

	assert_provision_rejected("AT#XSOFTSIMPROVISION\r\n");
	assert_provision_rejected("AT#XSOFTSIMPROVISION=\r\n");
	assert_response(READ_CMD, RSP_0);
}

/* Provisioning is rejected with more parameters than the profile. */
void test_provision_rejected_extra_parameters(void)
{
	softsim_fake_boot(&unprovisioned);

	assert_provision_rejected("AT#XSOFTSIMPROVISION=\"0123456789ABCDEF\",1\r\n");
	assert_provision_rejected("AT#XSOFTSIMPROVISION=\"0123456789ABCDEF\",\"0123\"\r\n");
	assert_response(READ_CMD, RSP_0);
}

/* Provisioning is rejected when the profile is not a string. */
void test_provision_rejected_non_string_profile(void)
{
	softsim_fake_boot(&unprovisioned);

	assert_provision_rejected("AT#XSOFTSIMPROVISION=1234\r\n");
	assert_response(READ_CMD, RSP_0);
}

/* Provisioning is rejected when the profile is longer than the maximum length. */
void test_provision_rejected_oversized_profile(void)
{
	softsim_fake_boot(&unprovisioned);

	send_provision_cmd_with_len(PROFILE_MAX_LEN + 1, RSP_ERROR);
	TEST_ASSERT_EQUAL(0, softsim_fake_provision_calls());
	assert_response(READ_CMD, RSP_0);
}

/* A profile of the maximum length is passed to the SoftSIM module in full. */
void test_provision_max_length_profile(void)
{
	softsim_fake_boot(&unprovisioned);

	send_provision_cmd_with_len(PROFILE_MAX_LEN, RSP_OK);
	TEST_ASSERT_EQUAL(1, softsim_fake_provision_calls());
	TEST_ASSERT_EQUAL(PROFILE_MAX_LEN, softsim_fake_provision_len());
	assert_response(READ_CMD, RSP_1);
}

/* A failure of the SoftSIM module is reported as an error. */
void test_provision_library_failure(void)
{
	softsim_fake_boot(&unprovisioned);
	softsim_fake_set_provision_error(-1);

	assert_response(PROVISION_CMD, RSP_ERROR);
	TEST_ASSERT_EQUAL(1, softsim_fake_provision_calls());
	TEST_ASSERT_EQUAL(strlen("0123456789ABCDEF"), softsim_fake_provision_len());
	assert_response(READ_CMD, RSP_0);
}

/* This is required to be added to each test. That is because unity's
 * main may return nonzero, while zephyr's main currently must
 * return 0 in all cases (other values are reserved).
 */
extern int unity_main(void);

int main(void)
{
	(void)unity_main();

	return 0;
}
