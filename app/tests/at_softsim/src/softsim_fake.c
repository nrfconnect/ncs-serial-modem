/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/**
 * @file softsim_fake.c
 * Fake of the Onomondo SoftSIM module, with the filesystem cache lifecycle of the current
 * module:
 *
 * - ss_init_fs() loads the cache from NVS. It does nothing if the cache is loaded, and it leaves
 *   the cache unloaded if NVS has no filesystem (no template).
 * - ss_deinit_fs() frees the cache. The SoftSIM worker calls it when the modem deactivates the
 *   SIM without suspending it.
 * - nrf_softsim_check_provisioned() finds the IMSI through the cache, so it returns 0 when the
 *   cache is not loaded, even if the profile is provisioned.
 * - nrf_softsim_provision() loads the cache and writes the profile.
 *
 * softsim_fake_set_fixed() selects the behavior of a fixed module instead, in which
 * nrf_softsim_check_provisioned() reports the persisted profile in all cases.
 *
 * The fake records the nrf_softsim_provision() calls, and softsim_fake_set_provision_error()
 * makes them fail.
 */

#include <string.h>
#include <nrf_softsim.h>
#include "softsim_fake.h"

static struct softsim_fake_flash flash;
static bool cache_loaded;
static bool fixed;
static int provision_error;
static int provision_calls;
static size_t provision_len;

int ss_init_fs(void)
{
	if (cache_loaded) {
		return 0;
	}
	if (flash.mount_fails) {
		return -1;
	}
	if (!flash.template) {
		return 1;
	}
	cache_loaded = true;
	return 0;
}

int ss_deinit_fs(void)
{
	cache_loaded = false;
	return 0;
}

int nrf_softsim_check_provisioned(void)
{
	int ret;

	if (!fixed || cache_loaded) {
		return cache_loaded && flash.provisioned;
	}

	(void)ss_init_fs();
	ret = cache_loaded && flash.provisioned;
	(void)ss_deinit_fs();

	return ret;
}

int nrf_softsim_provision(uint8_t *profile, size_t len)
{
	provision_calls++;
	provision_len = len;

	if (provision_error) {
		return provision_error;
	}
	if (len == 0 || ss_init_fs() != 0) {
		return -1;
	}
	flash.provisioned = true;
	return 0;
}

void softsim_fake_boot(const struct softsim_fake_flash *contents)
{
	flash = *contents;
	cache_loaded = false;
	provision_error = 0;
	provision_calls = 0;
	provision_len = 0;
	(void)ss_init_fs();
}

void softsim_fake_sim_activate(void)
{
	(void)ss_init_fs();
}

void softsim_fake_sim_deactivate(bool suspended)
{
	if (!suspended) {
		(void)ss_deinit_fs();
	}
}

void softsim_fake_set_fixed(bool value)
{
	fixed = value;
}

bool softsim_fake_cache_loaded(void)
{
	return cache_loaded;
}

void softsim_fake_set_provision_error(int err)
{
	provision_error = err;
}

int softsim_fake_provision_calls(void)
{
	return provision_calls;
}

size_t softsim_fake_provision_len(void)
{
	return provision_len;
}
