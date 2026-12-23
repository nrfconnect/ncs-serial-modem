/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/*
 * Test replacement for the nrf_softsim.h header of the Onomondo SoftSIM module. It declares the
 * functions that sm_at_softsim.c uses, with the same signatures. softsim_fake.c implements them.
 */

#ifndef NRF_SOFTSIM_H_
#define NRF_SOFTSIM_H_

#include <stddef.h>
#include <stdint.h>

int nrf_softsim_provision(uint8_t *profile, size_t len);
int nrf_softsim_check_provisioned(void);
int ss_init_fs(void);
int ss_deinit_fs(void);

#endif /* NRF_SOFTSIM_H_ */
