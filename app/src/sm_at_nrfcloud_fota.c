/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <modem/at_parser.h>
#include <net/fota_download.h>
#include <nrf_cloud_download.h>
#include <nrf_modem_delta_dfu.h>
#include <memfault/ports/zephyr/fota.h>
#include <memfault/http/http_client.h>
#include <memfault/nrfconnect_port/coap.h>
#include <memfault/nrfconnect_port/fota_component.h>
#include "sm_util.h"
#include "sm_at_host.h"
#include "sm_at_fota.h"
#include "sm_at_nrfcloud.h"
#include "sm_fota_session.h"
#include "sm_fw_update.h"
#include "sm_settings.h"

LOG_MODULE_REGISTER(sm_nrfcloud_fota, CONFIG_SM_LOG_LEVEL);

/* AT#XNRFCLOUDFOTA uses the FOTA session state (sm_fota_type, sm_fota_stage, ...), which it
 * shares with AT#XFOTA when AT#XFOTA is enabled. It works without AT#XFOTA. An application
 * update is staged the same way as AT#XFOTA=1 and activated by the host with AT#XRESET, and
 * a modem update is staged the same way as AT#XFOTA=2 and activated with AT#XMODEMRESET. Only
 * the source of the download URL differs: Memfault release management instead of a
 * host-supplied URL. Progress and completion are reported over the #XNRFCLOUDFOTA URC (same
 * <stage>,<status>[,<info>] format as #XFOTA's).
 */

#define FOTA_KEY_MAX_LEN	32
#define FOTA_PARAM_OP		1
#define FOTA_PARAM_KEY		2

/* Poll interval, in seconds, when waiting for the modem to finish erasing an image. */
#define FOTA_ERASE_POLL_TIME	1

/* <op> values for AT#XNRFCLOUDFOTA. */
enum {
	FOTA_STOP	   = 0,
	FOTA_APP	   = 1,
	FOTA_MODEM	   = 2,
	FOTA_MCUBOOT	   = 3,
	FOTA_APP_CHECK	   = 4,
	FOTA_MODEM_CHECK   = 6,
	FOTA_MCUBOOT_CHECK = 7,
};

/* Pipe that a #XFOTA or #XNRFCLOUDFOTA URC is sent to: the pipe of the command that started
 * the ongoing check/download.
 */
static struct modem_pipe *fota_pipe;

/* Optional <project_key> override for the ongoing AT#XNRFCLOUDFOTA check. Empty means that the
 * device's own project is used, that is, the project where it was claimed, unless the build
 * sets a project key.
 */
static char fota_project_key[FOTA_KEY_MAX_LEN + 1];

/* Selects the image type for the ongoing check-only (FOTA_*_CHECK) request. */
static enum sm_fota_image_type fota_check_only_type;

#if defined(SM_FOTA_BL_SUPPORTED)
BUILD_ASSERT(IS_ENABLED(CONFIG_MEMFAULT_FOTA_COMPONENTS),
	     "The MCUboot update through Memfault needs CONFIG_MEMFAULT_FOTA_COMPONENTS");

/* The MCUboot update goes to the inactive one of the two MCUboot slots, and each slot needs its
 * own image variant. Each variant is a separate Memfault software type, and only the one that
 * targets the inactive slot applies. Upload the images of both variants with the same component
 * version, which is the MCUboot version (the fw_info version) that the image has, for example
 * "2".
 */
#define FOTA_MCUBOOT_S0_TYPE "mcuboot-s0"
#define FOTA_MCUBOOT_S1_TYPE "mcuboot-s1"

static int fota_mcuboot_version_get(bool target_s0, char *buf, size_t buf_len)
{
	uint32_t version;
	int slot = sm_util_mcuboot_active_slot();
	int err;

	if (slot < 0) {
		return slot;
	}
	/* Slot s0 is the target when s1 is active, and vice versa. */
	if ((slot == 0) == target_s0) {
		return -ENOTSUP;
	}

	err = sm_util_mcuboot_active_version(&version);
	if (err) {
		return err;
	}
	if (snprintf(buf, buf_len, "%u", version) >= (int)buf_len) {
		return -ENOMEM;
	}

	return 0;
}

static int fota_mcuboot_s0_version_get(char *buf, size_t buf_len)
{
	return fota_mcuboot_version_get(true, buf, buf_len);
}

static int fota_mcuboot_s1_version_get(char *buf, size_t buf_len)
{
	return fota_mcuboot_version_get(false, buf, buf_len);
}

MEMFAULT_FOTA_COMPONENT_DEFINE(sm_mcuboot_s0, FOTA_MCUBOOT_S0_TYPE, fota_mcuboot_s0_version_get,
			       kMemfaultFotaComponentInstall_Bootloader);
MEMFAULT_FOTA_COMPONENT_DEFINE(sm_mcuboot_s1, FOTA_MCUBOOT_S1_TYPE, fota_mcuboot_s1_version_get,
			       kMemfaultFotaComponentInstall_Bootloader);

/* Returns the software type of the MCUboot variant for the inactive slot. */
static int fota_mcuboot_type_get(const char **type)
{
	int slot = sm_util_mcuboot_active_slot();

	if (slot < 0) {
		return slot;
	}
	*type = (slot == 0) ? FOTA_MCUBOOT_S1_TYPE : FOTA_MCUBOOT_S0_TYPE;

	return 0;
}
#endif /* SM_FOTA_BL_SUPPORTED */

/* Swaps in the <project_key> override (if any) as the application's Memfault project key.
 * Returns the previous key, to be restored by the caller after its Memfault call.
 */
static const char *nrfcloud_fota_app_key_swap(void)
{
	const char *saved_key = g_mflt_http_client_config.api_key;

	if (fota_project_key[0] != '\0') {
		g_mflt_http_client_config.api_key = fota_project_key;
	}
	return saved_key;
}

/* The Memfault calls open the nRF Cloud connection if it is not open, and leave it open.
 * Report that over the #XNRFCLOUD URC, as AT#XNRFCLOUD=1 would.
 */
static void nrfcloud_fota_notify_if_connected(bool was_ready)
{
	if (!was_ready && sm_nrf_cloud_is_ready()) {
		sm_nrf_cloud_notify_connected(fota_pipe);
	}
}

/* Reports a failed check or pre-download setup, logs it and sends #XNRFCLOUDFOTA: 0,1,<error>. */
static void nrfcloud_fota_check_failed(int rv)
{
	LOG_ERR("FOTA check failed: %d", rv);
	urc_send_to(fota_pipe, "\r\n#XNRFCLOUDFOTA: 0,1,%d\r\n", rv);
}

/* An erase left in progress by an interrupted operation must complete before the download
 * starts: while pending, the modem is not usable for the download and the modem DFU write
 * session cannot be closed.
 */
static int nrfcloud_fota_modem_wait_for_erase(void)
{
	size_t offset;
	int err;
	int time_elapsed = 0;

	err = nrf_modem_delta_dfu_offset(&offset);
	if (err == 0) {
		return 0;
	}
	if (err != NRF_MODEM_DELTA_DFU_ERASE_PENDING) {
		LOG_ERR("Modem DFU offset read failed: %d", err);
		return err < 0 ? err : -EIO;
	}

	LOG_INF("Modem image erase %s", "already in progress");
	sm_fota_stage = FOTA_STAGE_DOWNLOAD_ERASE_PENDING;
	urc_send_to(fota_pipe, "\r\n#XNRFCLOUDFOTA: %d,%d\r\n", sm_fota_stage, FOTA_STATUS_OK);

	while (true) {
		k_sleep(K_SECONDS(FOTA_ERASE_POLL_TIME));
		time_elapsed += FOTA_ERASE_POLL_TIME;

		err = nrf_modem_delta_dfu_offset(&offset);
		if (err == 0) {
			break;
		}
		if (err != NRF_MODEM_DELTA_DFU_ERASE_PENDING &&
		    err != NRF_MODEM_DELTA_DFU_INVALID_DATA) {
			LOG_ERR("Modem image erase failed: %d", err);
			return err < 0 ? err : -EIO;
		}
		if (time_elapsed >= CONFIG_DFU_TARGET_MODEM_TIMEOUT) {
			LOG_ERR("Modem image erase %s", "timeout");
			return -ETIME;
		}
	}

	LOG_INF("Modem image erase %s", "complete");
	urc_send_to(fota_pipe, "\r\n#XNRFCLOUDFOTA: %d,%d\r\n", FOTA_STAGE_DOWNLOAD_ERASED,
		    FOTA_STATUS_OK);
	/* Back to the download stage; the busy gate must stay held for the check. */
	sm_fota_stage = FOTA_STAGE_DOWNLOAD;

	return 0;
}

/* Query Memfault release management and, if an update is available, start the download.
 * sm_fota_type selects app, MCUboot or modem; sm_fota_stage is already FOTA_STAGE_DOWNLOAD and
 * fota_pipe already set by the caller.
 */
static void nrfcloud_fota_check(void)
{
	bool was_ready = sm_nrf_cloud_is_ready();
	int rv;

	if (sm_fota_type == SM_FOTA_TYPE_APP) {
		const char *saved_key = nrfcloud_fota_app_key_swap();

		rv = memfault_zephyr_fota_app_start();
		g_mflt_http_client_config.api_key = saved_key;
#if defined(SM_FOTA_BL_SUPPORTED)
	} else if (sm_fota_type == SM_FOTA_TYPE_MCUBOOT_BL) {
		const char *type;

		rv = fota_mcuboot_type_get(&type);
		if (rv == 0) {
			const char *saved_key = nrfcloud_fota_app_key_swap();

			/* Save the MCUboot version, which is used to validate the update. */
			rv = sm_fota_mcuboot_bl_state_record();
			if (rv == 0) {
				rv = memfault_zephyr_fota_component_start(type);
			}
			g_mflt_http_client_config.api_key = saved_key;
		}
#endif
	} else {
		rv = nrfcloud_fota_modem_wait_for_erase();
		if (rv == 0) {
			memfault_zephyr_fota_modem_project_key_set(
				fota_project_key[0] != '\0' ? fota_project_key : NULL);
			rv = memfault_zephyr_fota_modem_start();
			memfault_zephyr_fota_modem_project_key_set(NULL);
		}
	}

	nrfcloud_fota_notify_if_connected(was_ready);

	if (rv < 0) {
		nrfcloud_fota_check_failed(rv);
		sm_fota_init_state();
	} else if (rv == 0) {
		sm_fota_init_state();
		urc_send_to(fota_pipe, "\r\n#XNRFCLOUDFOTA: 0,0,0\r\n");
	}
	/* rv == 1: a download started. memfault_fota_download_callback() reports the rest
	 * through the #XNRFCLOUDFOTA URC.
	 */
}

static void nrfcloud_fota_check_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	nrfcloud_fota_check();
}
K_WORK_DEFINE(nrfcloud_fota_check_work, nrfcloud_fota_check_work_fn);

/* Query Memfault release management for an app, MCUboot or modem update, without starting the
 * download. fota_check_only_type selects the image; fota_pipe already set by the caller.
 */
static void nrfcloud_fota_check_only(void)
{
	bool was_ready = sm_nrf_cloud_is_ready();
	char *url = NULL;
	int rv;

	if (fota_check_only_type == SM_FOTA_TYPE_MFW) {
		memfault_zephyr_fota_modem_project_key_set(
			fota_project_key[0] != '\0' ? fota_project_key : NULL);
		rv = memfault_zephyr_fota_modem_get_download_url(&url);
		memfault_zephyr_fota_modem_project_key_set(NULL);
#if defined(SM_FOTA_BL_SUPPORTED)
	} else if (fota_check_only_type == SM_FOTA_TYPE_MCUBOOT_BL) {
		const char *type;

		rv = fota_mcuboot_type_get(&type);
		if (rv == 0) {
			const char *saved_key = nrfcloud_fota_app_key_swap();

			rv = memfault_zephyr_fota_component_get_download_url(type, &url);
			g_mflt_http_client_config.api_key = saved_key;
		}
#endif
	} else {
		const char *saved_key = nrfcloud_fota_app_key_swap();

		rv = memfault_zephyr_port_coap_get_download_url(&url);
		g_mflt_http_client_config.api_key = saved_key;
	}
	memfault_zephyr_port_coap_release_download_url(&url);

	nrfcloud_fota_notify_if_connected(was_ready);

	if (rv < 0) {
		nrfcloud_fota_check_failed(rv);
	} else {
		urc_send_to(fota_pipe, "\r\n#XNRFCLOUDFOTA: 0,0,%d\r\n", rv);
	}

	/* Release the busy gate held by the handler for the duration of the check. */
	sm_fota_init_state();
}

static void nrfcloud_fota_check_only_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	nrfcloud_fota_check_only();
}
K_WORK_DEFINE(nrfcloud_fota_check_only_work, nrfcloud_fota_check_only_work_fn);

/* Releases the nRF Cloud download layer at the end of an AT#XNRFCLOUDFOTA session and restores
 * AT#XFOTA's fota_download callback, which nrf_cloud_download_start() overwrote for the
 * session. Without this, a subsequent AT#XNRFCLOUDFOTA would get -EBUSY, and a subsequent
 * AT#XFOTA download would misroute its events to this file's callback instead of
 * sm_at_fota.c's fota_dl_handler(). There is nothing to restore if AT#XFOTA is not enabled.
 */
static void nrfcloud_fota_session_end(void)
{
	int err;

	nrf_cloud_download_end();

	if (IS_ENABLED(CONFIG_SM_FOTA)) {
		err = sm_at_fota_register_callback();
		if (err) {
			LOG_ERR("FOTA callback restore failed: %d", err);
		}
	}
}

/* Custom implementation of the Memfault NCS FOTA backend's download callback (selected via
 * CONFIG_MEMFAULT_FOTA_DOWNLOAD_CALLBACK_CUSTOM), so that progress and completion are reported
 * over the #XNRFCLOUDFOTA URC instead of the SDK's default of rebooting immediately. This
 * mirrors sm_at_fota.c's fota_dl_handler(); the two are never active at the same time because
 * they share the sm_fota_stage busy gate.
 *
 * memfault_fota.c forward-declares this itself; there is no public header to include it from.
 */
void memfault_fota_download_callback(const struct fota_download_evt *evt)
{
	switch (evt->id) {
	case FOTA_DOWNLOAD_EVT_PROGRESS:
		/* Progress is always reported in the download stage. */
		sm_fota_stage = FOTA_STAGE_DOWNLOAD;
		sm_fota_status = FOTA_STATUS_OK;
		sm_fota_info = evt->progress;
		urc_send_to(fota_pipe, "\r\n#XNRFCLOUDFOTA: %d,%d,%d\r\n", sm_fota_stage,
			   sm_fota_status, sm_fota_info);
		break;
	case FOTA_DOWNLOAD_EVT_FINISHED:
		sm_fota_stage = FOTA_STAGE_ACTIVATE;
		sm_fota_info = 0;
		/* Save, in case activation happens by reset. */
		sm_settings_fota_save();
		urc_send_to(fota_pipe, "\r\n#XNRFCLOUDFOTA: %d,%d\r\n", sm_fota_stage,
			   sm_fota_status);
		/* The app is staged but not yet rebooted; end the session now instead of
		 * waiting for AT#XRESET.
		 */
		nrfcloud_fota_session_end();
		break;
	case FOTA_DOWNLOAD_EVT_ERASE_TIMEOUT:
		LOG_INF("Erase timeout, continuing");
		break;
	case FOTA_DOWNLOAD_EVT_ERASE_PENDING:
		sm_fota_stage = FOTA_STAGE_DOWNLOAD_ERASE_PENDING;
		urc_send_to(fota_pipe, "\r\n#XNRFCLOUDFOTA: %d,%d\r\n", sm_fota_stage,
			   sm_fota_status);
		break;
	case FOTA_DOWNLOAD_EVT_ERASE_DONE:
		urc_send_to(fota_pipe, "\r\n#XNRFCLOUDFOTA: %d,%d\r\n", FOTA_STAGE_DOWNLOAD_ERASED,
			   sm_fota_status);
		/* Back to the download stage: the session continues, so the shared busy gate
		 * must stay held. Pre-start errors are then reported with the same stage as
		 * without an erase.
		 */
		sm_fota_stage = FOTA_STAGE_DOWNLOAD;
		break;
	case FOTA_DOWNLOAD_EVT_ERROR:
		sm_fota_status = FOTA_STATUS_ERROR;
		sm_fota_info = evt->cause;
		urc_send_to(fota_pipe, "\r\n#XNRFCLOUDFOTA: %d,%d,%d\r\n", sm_fota_stage,
			   sm_fota_status, sm_fota_info);
		nrfcloud_fota_session_end();
		sm_fota_init_state();
		break;
	case FOTA_DOWNLOAD_EVT_CANCELLED:
		sm_fota_status = FOTA_STATUS_CANCELLED;
		sm_fota_info = 0;
		urc_send_to(fota_pipe, "\r\n#XNRFCLOUDFOTA: %d,%d\r\n", sm_fota_stage,
			   sm_fota_status);
		nrfcloud_fota_session_end();
		sm_fota_init_state();
		break;
	default:
		break;
	}
}

/* Whether the <op> value is supported by this build. */
static bool fota_op_supported(uint16_t op)
{
	switch (op) {
	case FOTA_APP:
	case FOTA_MODEM:
	case FOTA_APP_CHECK:
	case FOTA_MODEM_CHECK:
		return true;
#if defined(SM_FOTA_BL_SUPPORTED)
	case FOTA_MCUBOOT:
	case FOTA_MCUBOOT_CHECK:
		return true;
#endif
	default:
		return false;
	}
}

/* The image type that a supported <op> handles. */
static enum sm_fota_image_type fota_op_image_type(uint16_t op)
{
	switch (op) {
	case FOTA_MODEM:
	case FOTA_MODEM_CHECK:
		return SM_FOTA_TYPE_MFW;
	case FOTA_MCUBOOT:
	case FOTA_MCUBOOT_CHECK:
		return SM_FOTA_TYPE_MCUBOOT_BL;
	default:
		return SM_FOTA_TYPE_APP;
	}
}

SM_AT_CMD_CUSTOM(xnrfcloudfota, "AT#XNRFCLOUDFOTA", handle_at_nrf_cloud_fota);
STATIC int handle_at_nrf_cloud_fota(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				    uint32_t param_count)
{
	uint16_t op;
	char key[FOTA_KEY_MAX_LEN + 1];
	size_t key_len;
	int err;

	switch (cmd_type) {
	case AT_PARSER_CMD_TYPE_SET:
		err = at_parser_num_get(parser, FOTA_PARAM_OP, &op);
		if (err) {
			return err;
		}

		if (op == FOTA_STOP) {
			return fota_download_cancel();
		}

		if (!fota_op_supported(op)) {
			return -EINVAL;
		}

		/* One FOTA session at a time, shared with AT#XFOTA. */
		if (sm_fota_stage != FOTA_STAGE_INIT) {
			return -EBUSY;
		}
		/* Direct DFU owns the update targets. */
		if (op != FOTA_APP_CHECK && op != FOTA_MODEM_CHECK && op != FOTA_MCUBOOT_CHECK &&
		    sm_fw_update_dfu_busy()) {
			return -EBUSY;
		}

		/* Optional <project_key> override, applied to the app or modem check. */
		key[0] = '\0';
		if (param_count > FOTA_PARAM_KEY) {
			key_len = sizeof(key);
			err = util_string_get(parser, FOTA_PARAM_KEY, key, &key_len);
			/* The parameter was left out, as in "1," or "2,". */
			if (err && err != -ENODATA) {
				return err;
			}
		}
		strcpy(fota_project_key, key);

		if (op == FOTA_APP_CHECK || op == FOTA_MODEM_CHECK || op == FOTA_MCUBOOT_CHECK) {
			fota_check_only_type = fota_op_image_type(op);
			fota_pipe = sm_at_host_get_current_pipe();
			/* Hold the shared busy gate until the check work completes. */
			sm_fota_stage = FOTA_STAGE_DOWNLOAD;
			sm_k_work_submit_blocking(&nrfcloud_fota_check_only_work);
			return 0;
		}

		sm_fota_type = fota_op_image_type(op);

		sm_fota_stage = FOTA_STAGE_DOWNLOAD;
		sm_fota_nrfcloud = true;
		fota_pipe = sm_at_host_get_current_pipe();

		/* Run on the blocking work queue */
		sm_k_work_submit_blocking(&nrfcloud_fota_check_work);

		return 0;

	case AT_PARSER_CMD_TYPE_TEST:
#if defined(SM_FOTA_BL_SUPPORTED)
		rsp_send("\r\n#XNRFCLOUDFOTA: (%d,%d,%d,%d,%d,%d,%d)[,<project_key>]\r\n",
			FOTA_STOP, FOTA_APP, FOTA_MODEM, FOTA_MCUBOOT, FOTA_APP_CHECK,
			FOTA_MODEM_CHECK, FOTA_MCUBOOT_CHECK);
#else
		rsp_send("\r\n#XNRFCLOUDFOTA: (%d,%d,%d,%d,%d)[,<project_key>]\r\n",
			FOTA_STOP, FOTA_APP, FOTA_MODEM, FOTA_APP_CHECK, FOTA_MODEM_CHECK);
#endif
		return 0;

	default:
		return -ENOTSUP;
	}
}
