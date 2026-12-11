/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <modem/nrf_modem_lib.h>
#include <nrf_errno.h>

#include "sm_util.h"
#include "sm_wifi_scan.h"

LOG_MODULE_REGISTER(sm_wifi_scan, CONFIG_SM_LOG_LEVEL);

enum scan_state {
	SCAN_IDLE,
	SCAN_STARTING,
	SCAN_ACTIVE,
	SCAN_PENDING,
	SCAN_NOTIFYING,
};

static struct k_spinlock scan_lock;
static K_MUTEX_DEFINE(scan_operation_mutex);

static struct {
	enum scan_state state;
	bool ready;
	bool finished;
	bool truncated;
	bool cancel_drain;
	int status;
	struct sm_wifi_scan_ap *aps;
	size_t capacity;
	size_t count;
	sm_wifi_scan_done_cb_t callback;
	void *context;
} scan;

static void scan_complete_work_fn(struct k_work *work);
static K_WORK_DEFINE(scan_complete_work, scan_complete_work_fn);

static void scan_complete_submit(void)
{
	int err = k_work_submit_to_queue(&sm_work_q, &scan_complete_work);

	/* Cannot fail: sm_work_q is never stopped or drained, and the work is never canceled. */
	__ASSERT(err >= 0, "Wi-Fi scan completion submission failed: %d", err);
	ARG_UNUSED(err);
}

static void scan_complete_work_fn(struct k_work *work)
{
	sm_wifi_scan_done_cb_t callback;
	void *context;
	size_t count;
	bool truncated;
	int status;
	k_spinlock_key_t key;

	ARG_UNUSED(work);

	key = k_spin_lock(&scan_lock);
	if (scan.state != SCAN_PENDING) {
		k_spin_unlock(&scan_lock, key);
		return;
	}
	scan.state = SCAN_NOTIFYING;
	callback = scan.callback;
	context = scan.context;
	count = scan.count;
	truncated = scan.truncated;
	status = scan.status;
	k_spin_unlock(&scan_lock, key);

	callback(status, count, truncated, context);

	key = k_spin_lock(&scan_lock);
	scan.state = SCAN_IDLE;
	k_spin_unlock(&scan_lock, key);
}

static void scan_event_handler(const struct nrf_modem_wifi_scan_event *event)
{
	bool submit = false;
	k_spinlock_key_t key;

	if (event->id != NRF_MODEM_WIFI_SCAN_EVT_RESULT) {
		LOG_WRN("Unexpected Wi-Fi scan event: %d", event->id);
		return;
	}

	key = k_spin_lock(&scan_lock);
	if (scan.cancel_drain) {
		if (event->result.finished) {
			scan.cancel_drain = false;
		}
		k_spin_unlock(&scan_lock, key);
		return;
	}
	if ((scan.state != SCAN_STARTING && scan.state != SCAN_ACTIVE) || scan.finished) {
		k_spin_unlock(&scan_lock, key);
		return;
	}

	if (event->result.finished) {
		scan.status = event->status;
		scan.finished = true;
		if (scan.state == SCAN_ACTIVE) {
			scan.state = SCAN_PENDING;
			submit = true;
		}
	} else if (scan.count < scan.capacity) {
		struct sm_wifi_scan_ap *ap = &scan.aps[scan.count++];

		memcpy(ap->mac_address, event->result.mac_address, sizeof(ap->mac_address));
		memcpy(ap->ssid, event->result.ssid, sizeof(ap->ssid));
		ap->ssid[sizeof(ap->ssid) - 1] = '\0';
		ap->rssi = event->result.rssi;
		ap->channel = event->result.channel;
	} else {
		scan.truncated = true;
	}
	k_spin_unlock(&scan_lock, key);

	if (submit) {
		scan_complete_submit();
	}
}

int sm_wifi_scan_start(const struct nrf_modem_wifi_scan_start_params *params,
		       struct sm_wifi_scan_ap *aps, size_t capacity,
		       sm_wifi_scan_done_cb_t callback, void *context)
{
	bool submit = false;
	k_spinlock_key_t key;
	int err;

	if (params == NULL || aps == NULL || capacity == 0 || callback == NULL) {
		return -EINVAL;
	}

	k_mutex_lock(&scan_operation_mutex, K_FOREVER);
	key = k_spin_lock(&scan_lock);
	if (!scan.ready) {
		err = -ENODEV;
	} else if (scan.state != SCAN_IDLE || scan.cancel_drain) {
		err = -EBUSY;
	} else {
		scan.state = SCAN_STARTING;
		scan.finished = false;
		scan.truncated = false;
		scan.status = 0;
		scan.aps = aps;
		scan.capacity = capacity;
		scan.count = 0;
		scan.callback = callback;
		scan.context = context;
		err = 0;
	}
	k_spin_unlock(&scan_lock, key);

	if (err) {
		k_mutex_unlock(&scan_operation_mutex);
		return err;
	}

	err = nrf_modem_wifi_scan_start(params);
	key = k_spin_lock(&scan_lock);
	if (err) {
		scan.state = SCAN_IDLE;
	} else if (scan.finished) {
		scan.state = SCAN_PENDING;
		submit = true;
	} else {
		scan.state = SCAN_ACTIVE;
	}
	k_spin_unlock(&scan_lock, key);
	k_mutex_unlock(&scan_operation_mutex);

	if (!err && submit) {
		scan_complete_submit();
	}

	return err;
}

int sm_wifi_scan_cancel(void)
{
	k_spinlock_key_t key;
	bool drain = false;
	bool retry = false;
	int err;

	k_mutex_lock(&scan_operation_mutex, K_FOREVER);
	key = k_spin_lock(&scan_lock);
	if (!scan.ready) {
		err = -ENODEV;
	} else if (scan.cancel_drain) {
		/* Recover from a missing completion event if the modem reports that it is idle. */
		err = 0;
		retry = true;
	} else {
		err = 0;
		/* Do not let a late completion be attributed to a new scan. */
		drain = scan.state != SCAN_ACTIVE;
	}
	if (drain) {
		scan.cancel_drain = true;
	}
	k_spin_unlock(&scan_lock, key);

	if (!err) {
		bool end_drain;

		err = nrf_modem_wifi_scan_cancel();
		/* A failed first cancel starts no drain; an idle modem sends no completion. */
		end_drain = (drain && err) || (retry && err == -NRF_EALREADY);
		if (retry && err == -NRF_EALREADY) {
			err = 0;
		}
		if (end_drain) {
			key = k_spin_lock(&scan_lock);
			scan.cancel_drain = false;
			k_spin_unlock(&scan_lock, key);
		}
	}
	k_mutex_unlock(&scan_operation_mutex);

	return err;
}

static void scan_modem_init(int ret, void *context)
{
	k_spinlock_key_t key;
	int err;

	ARG_UNUSED(context);

	if (ret != 0) {
		return;
	}

	err = nrf_modem_wifi_scan_event_handler_set(scan_event_handler);
	key = k_spin_lock(&scan_lock);
	scan.ready = (err == 0);
	k_spin_unlock(&scan_lock, key);

	if (err) {
		LOG_ERR("Wi-Fi scan handler registration failed: %d", err);
	}
}
NRF_MODEM_LIB_ON_INIT(sm_wifi_scan_init, scan_modem_init, NULL);

static void scan_modem_shutdown(void *context)
{
	bool submit = false;
	k_spinlock_key_t key;

	ARG_UNUSED(context);

	key = k_spin_lock(&scan_lock);
	scan.ready = false;
	scan.cancel_drain = false;
	if (scan.state == SCAN_STARTING && !scan.finished) {
		scan.status = -ESHUTDOWN;
		scan.finished = true;
	} else if (scan.state == SCAN_ACTIVE) {
		scan.status = -ESHUTDOWN;
		scan.state = SCAN_PENDING;
		submit = true;
	}
	k_spin_unlock(&scan_lock, key);

	if (submit) {
		scan_complete_submit();
	}
}
NRF_MODEM_LIB_ON_SHUTDOWN(sm_wifi_scan_shutdown, scan_modem_shutdown, NULL);
