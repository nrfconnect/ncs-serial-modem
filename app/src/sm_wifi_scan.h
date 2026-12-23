/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef SM_WIFI_SCAN_H__
#define SM_WIFI_SCAN_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <nrf_modem_wifi_scan.h>

/** Maximum number of access points that one scan reports. */
#define SM_WIFI_SCAN_MAX_APS 20

/** A Wi-Fi access point found during a scan. */
struct sm_wifi_scan_ap {
	uint8_t mac_address[NRF_MODEM_WIFI_SCAN_MAC_ADDRESS_LEN];
	char ssid[NRF_MODEM_WIFI_SCAN_SSID_BUF_LEN];
	int16_t rssi;
	uint8_t channel;
};

/**
 * @brief Callback for an accepted scan.
 *
 * Called once on sm_work_q, possibly before sm_wifi_scan_start() returns.
 *
 * @param status Zero on success, a positive nrf_modem_wifi_scan_status on modem
 *               scan failure, or -ESHUTDOWN if the modem library shuts down.
 * @param count Number of APs stored in the caller's buffer.
 * @param truncated True if an AP result did not fit in the buffer.
 * @param context Caller context passed to sm_wifi_scan_start().
 */
typedef void (*sm_wifi_scan_done_cb_t)(int status, size_t count, bool truncated, void *context);

/**
 * @brief Start a modem Wi-Fi scan.
 *
 * @p params is copied. @p aps and @p context must stay valid until the callback returns.
 * Call from a thread after sm_work_q is started.
 *
 * @param params Modem scan parameters.
 * @param aps Caller-owned result buffer.
 * @param capacity Number of entries in @p aps, must be nonzero.
 * @param callback Completion callback.
 * @param context Caller context, may be NULL.
 *
 * @retval 0 Scan accepted, callback will be called.
 * @retval -EINVAL Invalid argument.
 * @retval -EBUSY A scan, its callback, or cancellation completion is in progress.
 * @retval -ENODEV Modem scan handler is not available.
 * @return Otherwise, a negative errno from nrf_modem_wifi_scan_start().
 */
int sm_wifi_scan_start(const struct nrf_modem_wifi_scan_start_params *params,
		       struct sm_wifi_scan_ap *aps, size_t capacity,
		       sm_wifi_scan_done_cb_t callback, void *context);

/**
 * @brief Cancel the ongoing modem Wi-Fi scan.
 *
 * A scan started with sm_wifi_scan_start() completes through its callback. Canceling
 * any other modem scan makes sm_wifi_scan_start() return -EBUSY until the modem
 * confirms the cancellation. Calling this function again ends that wait if the
 * modem has no scan in progress. Call from a thread.
 *
 * @retval 0 Cancellation accepted, or an earlier cancellation has ended.
 * @retval -ENODEV Modem scan handler is not available.
 * @return Otherwise, a negative errno from nrf_modem_wifi_scan_cancel().
 */
int sm_wifi_scan_cancel(void);

#endif /* SM_WIFI_SCAN_H__ */
