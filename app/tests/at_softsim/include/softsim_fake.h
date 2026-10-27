/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef SOFTSIM_FAKE_H_
#define SOFTSIM_FAKE_H_

#include <stdbool.h>
#include <stddef.h>

/* Persisted state, which survives SIM deactivation. */
struct softsim_fake_flash {
	bool template;    /* The filesystem template is programmed in nvs_storage. */
	bool provisioned; /* The profile is in NVS and the keys are in TF-M ITS. */
	bool mount_fails; /* The NVS mount fails. */
};

/* Reboot with the given flash contents. nrf_softsim_init() loads the filesystem cache. */
void softsim_fake_boot(const struct softsim_fake_flash *flash);

/* The modem activates the SIM (NRF_MODEM_SOFTSIM_INIT on the SoftSIM worker). */
void softsim_fake_sim_activate(void);

/* The modem deactivates the SIM (NRF_MODEM_SOFTSIM_DEINIT on the SoftSIM worker). */
void softsim_fake_sim_deactivate(bool suspended);

bool softsim_fake_cache_loaded(void);

/*
 * Behave like a fixed SoftSIM module, in which nrf_softsim_check_provisioned() loads the
 * filesystem cache for the check if it is not loaded, and frees it again.
 */
void softsim_fake_set_fixed(bool fixed);

/*
 * Make nrf_softsim_provision() return err without writing the profile. 0 restores the normal
 * behavior. softsim_fake_boot() resets this and the provisioning call record.
 */
void softsim_fake_set_provision_error(int err);

/* Number of nrf_softsim_provision() calls, and the profile length of the last call. */
int softsim_fake_provision_calls(void);
size_t softsim_fake_provision_len(void);

#endif /* SOFTSIM_FAKE_H_ */
