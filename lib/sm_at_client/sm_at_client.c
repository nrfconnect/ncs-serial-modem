/*
 * Copyright (c) 2023 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <assert.h>
#include <stdlib.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/shell/shell.h>
#include <hal/nrf_gpio.h>
#include <sm_at_client.h>
#include <zephyr/shell/shell_uart.h>
#include <zephyr/shell/shell_rtt.h>
#include <zephyr/pm/device.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(sm_at_client, CONFIG_SM_AT_CLIENT_LOG_LEVEL);

#define UART_RX_MARGIN_MS	10
#define UART_RX_TIMEOUT_US      2000
#define UART_ERROR_DELAY_MS     500
#define UART_TX_TIMEOUT_US      100000

/* Serial Modem has formatted AT response based on TS 27.007 */
#define AT_CMD_OK_STR    "\r\nOK\r\n"
#define AT_CMD_ERROR_STR "\r\nERROR\r\n"
#define AT_CMD_CMS_STR   "\r\n+CMS ERROR:"
#define AT_CMD_CME_STR   "\r\n+CME ERROR:"

static const struct device *uart_dev = DEVICE_DT_GET(DT_CHOSEN(ncs_sm_uart));

static void rx_process(struct k_work *work);
static void dtr_uart_enable_work_fn(struct k_work *work);
static void dtr_uart_disable_work_fn(struct k_work *work);

K_WORK_DELAYABLE_DEFINE(rx_process_work, rx_process);
K_WORK_DEFINE(dtr_uart_enable_work, dtr_uart_enable_work_fn);
K_WORK_DELAYABLE_DEFINE(dtr_uart_disable_work, dtr_uart_disable_work_fn);

struct rx_buf_t {
	atomic_t ref_counter;
	uint8_t buf[CONFIG_SM_AT_CLIENT_UART_RX_BUF_SIZE];
};
BUILD_ASSERT(CONFIG_SM_AT_CLIENT_AT_CMD_RESP_MAX_SIZE > CONFIG_SM_AT_CLIENT_UART_RX_BUF_SIZE);

/* Slabs for RX buffer. */
#define UART_SLAB_BLOCK_SIZE sizeof(struct rx_buf_t)
#define UART_SLAB_BLOCK_COUNT CONFIG_SM_UART_RX_BUF_COUNT
#define UART_SLAB_ALIGNMENT sizeof(uint32_t)
BUILD_ASSERT(UART_SLAB_BLOCK_SIZE % UART_SLAB_ALIGNMENT == 0);
K_MEM_SLAB_DEFINE_STATIC(rx_slab, UART_SLAB_BLOCK_SIZE, CONFIG_SM_AT_CLIENT_UART_RX_BUF_COUNT,
			 UART_SLAB_ALIGNMENT);

/* Event queue for RX buffer usage. */
struct rx_event_t {
	uint8_t *buf;
	size_t len;
};
#define UART_RX_EVENT_COUNT CONFIG_SM_AT_CLIENT_UART_RX_BUF_COUNT
K_MSGQ_DEFINE(rx_event_queue, sizeof(struct rx_event_t), UART_RX_EVENT_COUNT, 1);

/* Ring buffer for TX data. */
RING_BUF_DECLARE(tx_buf, CONFIG_SM_AT_CLIENT_UART_TX_BUF_SIZE);
static K_SEM_DEFINE(tx_done_sem, 0, 1);
static K_SEM_DEFINE(uart_disabled_sem, 0, 1);

enum sm_at_client_uart_state {
	SM_AT_CLIENT_TX_ENABLED_BIT,
	SM_AT_CLIENT_RX_ENABLED_BIT,
	SM_AT_CLIENT_RX_RECOVERY_BIT,
	SM_AT_CLIENT_RX_RECOVERY_DISABLED_BIT
};
static atomic_t uart_state;

static sm_ri_handler_t ri_handler;

static K_SEM_DEFINE(at_rsp, 0, 1);

static sm_data_handler_t data_handler;
static enum at_cmd_state sm_at_state;
static bool initialized;

#if defined(CONFIG_SM_AT_CLIENT_SHELL)
static const struct shell *global_shell;
static const char at_usage_str[] = "Usage: sm <at_command>";
#endif

extern void sm_monitor_dispatch(const char *notif, size_t len);
extern char *strnstr(const char *haystack, const char *needle, size_t haystack_sz);
static int dtr_uart_enable(void);

struct dtr_config {

	/* DTR */
	const struct gpio_dt_spec dtr_gpio;

	/* RI */
	const struct gpio_dt_spec ri_gpio;

	/* Automatically activate DTR UART from RI and disable it after inactivity. */
	bool automatic;
	k_timeout_t inactivity;

	/* Current DTR state. */
	bool active;
};

static struct dtr_config dtr_config = {
	.dtr_gpio = GPIO_DT_SPEC_GET_OR(DT_NODELABEL(dte_dtr), dtr_gpios, {0}),
	.ri_gpio = GPIO_DT_SPEC_GET_OR(DT_NODELABEL(dte_dtr), ri_gpios, {0}),
};

static void gpio_cb_func(const struct device *dev, struct gpio_callback *gpio_cb, uint32_t pins);
static struct gpio_callback gpio_cb;

static inline struct rx_buf_t *block_start_get(uint8_t *buf)
{
	size_t block_num;

	/* Find the correct block. */
	block_num = (((size_t)buf - offsetof(struct rx_buf_t, buf) - (size_t)rx_slab.buffer) /
		     UART_SLAB_BLOCK_SIZE);

	return (struct rx_buf_t *) &rx_slab.buffer[block_num * UART_SLAB_BLOCK_SIZE];
}

static struct rx_buf_t *buf_alloc(void)
{
	struct rx_buf_t *buf;
	int err;

	err = k_mem_slab_alloc(&rx_slab, (void **) &buf, K_NO_WAIT);
	if (err) {
		return NULL;
	}

	atomic_set(&buf->ref_counter, 1);

	return buf;
}

static void buf_ref(void *buf)
{
	atomic_inc(&(block_start_get(buf)->ref_counter));
}

static void buf_unref(void *buf)
{
	struct rx_buf_t *uart_buf = block_start_get(buf);
	atomic_t ref_counter = atomic_dec(&uart_buf->ref_counter);

	/* atomic_dec returns the previous value of the atomic. */
	if (ref_counter == 1) {
		k_mem_slab_free(&rx_slab, (void *)uart_buf);
	}
}

static int rx_enable(void)
{
	struct rx_buf_t *buf;
	int ret;

	if (atomic_test_bit(&uart_state, SM_AT_CLIENT_RX_ENABLED_BIT)) {
		return 0;
	}

	buf = buf_alloc();
	if (!buf) {
		LOG_ERR("Failed to allocate RX buffer");
		return -ENOMEM;
	}

	ret = uart_rx_enable(uart_dev, buf->buf, sizeof(buf->buf), UART_RX_TIMEOUT_US);
	if (ret == -EBUSY) {
		LOG_WRN("UART RX already enabled");
		buf_unref(buf->buf);
	} else if (ret) {
		LOG_ERR("uart_rx_enable failed: %d", ret);
		buf_unref(buf->buf);
		return ret;
	}

	atomic_set_bit(&uart_state, SM_AT_CLIENT_RX_ENABLED_BIT);

	return 0;
}

static int rx_disable(void)
{
	int err;

	atomic_set_bit(&uart_state, SM_AT_CLIENT_RX_RECOVERY_DISABLED_BIT);

	while (atomic_test_bit(&uart_state, SM_AT_CLIENT_RX_RECOVERY_BIT)) {
		/* Wait until possible recovery is complete. */
		k_sleep(K_MSEC(10));
	}

	if (!atomic_test_bit(&uart_state, SM_AT_CLIENT_RX_ENABLED_BIT)) {
		return 0;
	}

	k_sem_reset(&uart_disabled_sem);

	err = uart_rx_disable(uart_dev);
	if (err && err != -EFAULT) {
		LOG_ERR("UART RX disable failed: %d", err);
		return err;
	}

	/* Wait until RX is actually disabled. */
	err = k_sem_take(&uart_disabled_sem, K_MSEC(100));
	if (err) {
		LOG_ERR("UART RX disable timeout: %d", err);
	}
	atomic_clear_bit(&uart_state, SM_AT_CLIENT_RX_ENABLED_BIT);

	return 0;
}

static void rx_recovery(void)
{
	int err;

	if (atomic_test_bit(&uart_state, SM_AT_CLIENT_RX_RECOVERY_DISABLED_BIT)) {
		return;
	}

	atomic_set_bit(&uart_state, SM_AT_CLIENT_RX_RECOVERY_BIT);

	err = rx_enable();
	if (err) {
		k_work_schedule(&rx_process_work, K_MSEC(UART_RX_MARGIN_MS));
	}

	atomic_clear_bit(&uart_state, SM_AT_CLIENT_RX_RECOVERY_BIT);
}

/* Attempts to find AT responses in the UART buffer. */
static size_t parse_at_response(const char *data, size_t datalen)
{
	/* Serial Modem AT responses are formatted based on TS 27.007. */
	static const char * const at_responses[] = {
		[AT_CMD_OK] = "\r\nOK\r\n",
		[AT_CMD_ERROR] = "\r\nERROR\r\n",
		[AT_CMD_ERROR_CMS] = "\r\n+CMS ERROR:",
		[AT_CMD_ERROR_CME] = "\r\n+CME ERROR:"
	};
	const char *match = NULL;

	/* Look for all the AT state responses. */
	for (size_t at_state = 0; at_state != ARRAY_SIZE(at_responses); ++at_state) {
		match = strnstr(data, at_responses[at_state], datalen);
		if (match) {
			if (at_state == AT_CMD_OK || at_state == AT_CMD_ERROR) {
				/* Found a match. */
				sm_at_state = at_state;
				return match - data + strlen(at_responses[at_state]);
			}
			/* Search for the "\r\n" at the end of the response. */
			match += strlen(at_responses[at_state]);
			match = strnstr(match, "\r\n", datalen - (match - data));
			if (match) {
				/* Found a match. */
				sm_at_state = at_state;
				return match - data + 2;
			}
		}
	}

	return 0;
}

static void response_handler(const uint8_t *data, const size_t len)
{
	static uint8_t at_cmd_resp[CONFIG_SM_AT_CLIENT_AT_CMD_RESP_MAX_SIZE];
	static size_t resp_len;
	size_t copy_len;

	LOG_HEXDUMP_DBG(data, len, "RX");

	copy_len = MIN(len, sizeof(at_cmd_resp) - resp_len);
	memcpy(at_cmd_resp + resp_len, data, copy_len);
	resp_len += copy_len;

	if (sm_at_state == AT_CMD_PENDING) {
		size_t processed = parse_at_response(at_cmd_resp, resp_len);

		if (processed == 0 && resp_len == sizeof(at_cmd_resp)) {
			LOG_ERR("AT-response overflow. Increase "
				"CONFIG_SM_AT_CLIENT_AT_CMD_RESP_MAX_SIZE");
			processed = resp_len;
		}
		if (processed > 0) {
#if defined(CONFIG_SM_AT_CLIENT_SHELL)
			shell_print(global_shell, "%.*s", processed, (char *)at_cmd_resp);
#endif
			if (processed < resp_len) {
				/* In case there is data or unsolicited notification
				 * after the AT-command response, shift the remaining data
				 * to the beginning of the buffer.
				 */
				memmove(at_cmd_resp, at_cmd_resp + processed, resp_len - processed);
			}
			resp_len -= processed;

			/* Copy the possibly remaining data to the buffer. */
			if (copy_len < len) {
				size_t remaining = sizeof(at_cmd_resp) - resp_len;
				size_t copy2_len = MIN(len - copy_len, remaining);

				memcpy(at_cmd_resp + resp_len, data + copy_len, copy2_len);
				resp_len += copy2_len;
			}

			k_sem_give(&at_rsp);
		}
	}

	if (sm_at_state != AT_CMD_PENDING && resp_len >= 2 && at_cmd_resp[resp_len - 2] == '\r' &&
	    at_cmd_resp[resp_len - 1] == '\n') {
		sm_monitor_dispatch((const char *)at_cmd_resp, resp_len);

#if defined(CONFIG_SM_AT_CLIENT_SHELL)
		shell_print(global_shell, "%.*s", resp_len, (char *)at_cmd_resp);
#endif
		resp_len = 0;
	}

	if (data_handler) {
		data_handler(data, len);
	}
}

static void rx_process(struct k_work *work)
{
	struct rx_event_t rx_event;

	while (k_msgq_get(&rx_event_queue, &rx_event, K_NO_WAIT) == 0) {
		response_handler(rx_event.buf, rx_event.len);
		buf_unref(rx_event.buf);
	}

	rx_recovery();
}

static int tx_start(void)
{
	uint8_t *buf;
	size_t len;
	int err;

	if (!atomic_test_bit(&uart_state, SM_AT_CLIENT_TX_ENABLED_BIT)) {
		return -EAGAIN;
	}

	len = ring_buf_get_ptr(&tx_buf, &buf, 0);
	err = uart_tx(uart_dev, buf, len, UART_TX_TIMEOUT_US);
	if (err) {
		LOG_ERR("UART TX error: %d", err);
		return err;
	}

	return 0;
}

/* Write the data to tx_buffer and trigger sending. */
static int tx_write(const uint8_t *data, size_t len, bool flush)
{
	size_t ret;
	size_t sent = 0;
	int err;

	LOG_HEXDUMP_DBG(data, len, "TX");

	if (dtr_config.automatic && !dtr_config.active) {
		err = dtr_uart_enable();
		if (err) {
			LOG_ERR("Failed to enable DTR (%d).", err);
		}
	}

	while (sent < len) {
		ret = ring_buf_put(&tx_buf, data + sent, len - sent);
		if (ret) {
			sent += ret;
		} else {
			/* Buffer full, block and start TX. */
			if (atomic_test_bit(&uart_state, SM_AT_CLIENT_TX_ENABLED_BIT) == 0) {
				LOG_ERR("TX disabled, %zu bytes dropped", len - sent);
				return -EIO;
			}
			k_sem_take(&tx_done_sem, K_FOREVER);
			err = tx_start();
			if (err) {
				LOG_ERR("TX buf overflow, %d dropped. Unable to send: %d",
					len - sent,
					err);
				k_sem_give(&tx_done_sem);
				return err;
			}
		}
	}

	if (flush) {
		if (atomic_test_bit(&uart_state, SM_AT_CLIENT_TX_ENABLED_BIT) == 0) {
			LOG_INF("TX disabled, data will be sent when enabled");
			return -EAGAIN;
		}
		if (k_sem_take(&tx_done_sem, K_NO_WAIT) == 0) {
			err = tx_start();
			if (err) {
				LOG_ERR("tx_start failed: %d", err);
				k_sem_give(&tx_done_sem);
				return err;
			}
		}
	}

	return 0;
}

static int tx_enable(void)
{
	if (!atomic_test_and_set_bit(&uart_state, SM_AT_CLIENT_TX_ENABLED_BIT)) {
		k_sem_give(&tx_done_sem);
	}
	return 0;
}

static int tx_disable(k_timeout_t timeout)
{
	int err;

	if (!atomic_test_and_clear_bit(&uart_state, SM_AT_CLIENT_TX_ENABLED_BIT)) {
		return 0;
	}

	if (k_sem_take(&tx_done_sem, timeout) == 0) {
		return 0;
	}

	err = uart_tx_abort(uart_dev);
	if (!err) {
		LOG_INF("TX aborted");
	} else if (err != -EFAULT) {
		LOG_ERR("uart_tx_abort failed (%d).", err);
		return err;
	}

	return 0;
}

static void reschedule_disable(void)
{
	if (dtr_config.active && dtr_config.automatic) {
		/* Restart the inactivity timer. */
		k_work_reschedule(&dtr_uart_disable_work, dtr_config.inactivity);
	}
}

static void uart_callback(const struct device*, struct uart_event *evt, void*)
{
	struct rx_buf_t *buf;
	struct rx_event_t rx_event;
	int err;

	switch (evt->type) {
	case UART_TX_DONE:
		if (evt->data.tx.len > ring_buf_size_get(&tx_buf)) {
			LOG_ERR("UART_TX_%s: invalid length %zu", "DONE", evt->data.tx.len);
		} else {
			ring_buf_consume(&tx_buf, evt->data.tx.len);
		}
		if (ring_buf_is_empty(&tx_buf)) {
			k_sem_give(&tx_done_sem);
			reschedule_disable();
			break;
		}
		err = tx_start();
		if (err) {
			LOG_ERR("tx_start failed: %d", err);
			k_sem_give(&tx_done_sem);
		}
		break;
	case UART_TX_ABORTED:
		if (evt->data.tx.len > ring_buf_size_get(&tx_buf)) {
			LOG_ERR("UART_TX_%s: invalid length %zu", "ABORTED", evt->data.tx.len);
		} else {
			ring_buf_consume(&tx_buf, evt->data.tx.len);
		}
		LOG_WRN("UART_TX_ABORTED, dropped: %d bytes", ring_buf_size_get(&tx_buf));
		ring_buf_reset(&tx_buf);
		k_sem_give(&tx_done_sem);
		k_sem_reset(&at_rsp);
		reschedule_disable();
		break;
	case UART_RX_RDY:
		buf_ref(evt->data.rx.buf);
		rx_event.buf = &evt->data.rx.buf[evt->data.rx.offset];
		rx_event.len = evt->data.rx.len;
		err = k_msgq_put(&rx_event_queue, &rx_event, K_NO_WAIT);
		if (err) {
			LOG_ERR("RX_RDY failure: %d, dropped: %d", err, evt->data.rx.len);
			buf_unref(evt->data.rx.buf);
			break;
		}
		k_work_submit((struct k_work *)&rx_process_work);
		if (ring_buf_is_empty(&tx_buf)) {
			reschedule_disable();
		}
		break;
	case UART_RX_BUF_REQUEST:
		buf = buf_alloc();
		if (!buf) {
			break;
		}
		err = uart_rx_buf_rsp(uart_dev, buf->buf, sizeof(buf->buf));
		if (err) {
			LOG_WRN("Disabling UART RX: %d", err);
			buf_unref(buf);
		}
		break;
	case UART_RX_BUF_RELEASED:
		if (evt->data.rx_buf.buf) {
			buf_unref(evt->data.rx_buf.buf);
		}
		break;
	case UART_RX_DISABLED:
		atomic_clear_bit(&uart_state, SM_AT_CLIENT_RX_ENABLED_BIT);
		k_sem_give(&uart_disabled_sem);
		k_work_submit((struct k_work *)&rx_process_work);
		break;
	default:
		break;
	}
}

static int uart_init(const struct device *uart_dev)
{
	int err;
	struct uart_config uart_conf;

	if (!device_is_ready(uart_dev)) {
		LOG_ERR("UART device not ready");
		return -ENODEV;
	}

	err = uart_config_get(uart_dev, &uart_conf);
	if (err) {
		LOG_ERR("uart_config_get: %d", err);
		return err;
	}

	LOG_INF("UART baud: %d d/p/s-bits: %d/%d/%d HWFC: %d",
		uart_conf.baudrate, uart_conf.data_bits, uart_conf.parity,
		uart_conf.stop_bits, uart_conf.flow_ctrl);

	/* Wait for the UART line to become valid */
	uint32_t start_time = k_uptime_get_32();

	do {
		err = uart_err_check(uart_dev);
		if (err) {
			uint32_t now = k_uptime_get_32();

			if (now - start_time > UART_ERROR_DELAY_MS) {
				LOG_ERR("UART check failed: %d", err);
				return -EIO;
			}
			k_sleep(K_MSEC(10));
		}
	} while (err);

	/* Register async handling callback */
	err = uart_callback_set(uart_dev, uart_callback, NULL);
	if (err) {
		LOG_ERR("Cannot set callback: %d", err);
		return -EFAULT;
	}

	/* Enable RX */
	atomic_clear(&uart_state);
	err = rx_enable();

	/* Enable TX */
	tx_enable();

	return err;
}

static int dtr_pin_set(bool level)
{
	int err;

	if (gpio_is_ready_dt(&dtr_config.dtr_gpio)) {
		err = gpio_pin_set_dt(&dtr_config.dtr_gpio, level);
		if (err) {
			LOG_ERR("Failed to set DTR pin: %d", err);
			return -EFAULT;
		}
	} else {
		LOG_WRN("DTR pin not configured");
		return -EFAULT;
	}
	return 0;
}

static int dtr_uart_disable(void)
{
	int err;

	LOG_DBG("DTR UART disable: %s.", "Start");

	/* Set DTR state at beginning so that we have correct state when RI comes. */
	dtr_config.active = false;

	/* Wait until TX is done and disable TX. */
	err = tx_disable(K_NO_WAIT);
	if (err) {
		LOG_ERR("TX disable failed (%d).", err);
		return err;
	}

	/* Ask Serial Modem to disable UART. */
	err = dtr_pin_set(0);
	if (err) {
		LOG_ERR("Failed to set DTR pin (%d).", err);
		return err;
	}

	/* Wait for possible Serial Modem TX to complete if hw-flow-control is not set. */
	{
		struct uart_config uart_conf;

		if (uart_config_get(uart_dev, &uart_conf) != 0 ||
		    uart_conf.flow_ctrl != UART_CFG_FLOW_CTRL_RTS_CTS) {
			k_sleep(K_MSEC(10));
		}
	}

	/* Disable RX: UART is automatically suspended. */
	err = rx_disable();
	if (err) {
		LOG_ERR("RX disable failed (%d).", err);
		return err;
	}

	LOG_DBG("DTR UART disable: %s.", "Done");
	return 0;
}

static void dtr_uart_disable_work_fn(struct k_work *work)
{
	int err;

	ARG_UNUSED(work);

	err = dtr_uart_disable();
	if (err) {
		LOG_ERR("Failed to disable DTR UART (%d).", err);
	}
}

static int dtr_uart_enable(void)
{
	int err;

	LOG_DBG("DTR UART enable: %s.", "Start");

	/* Set DTR state at beginning so that we have correct state when RI comes. */
	dtr_config.active = true;

	/* Enable RX: UART is automatically resumed. */
	atomic_clear_bit(&uart_state, SM_AT_CLIENT_RX_RECOVERY_DISABLED_BIT);
	err = rx_enable();
	if (err) {
		LOG_ERR("Failed to enable RX (%d).", err);
		return err;
	}

	/* Ask Serial Modem to enable UART. */
	err = dtr_pin_set(1);
	if (err) {
		LOG_ERR("Failed to set DTR pin (%d).", err);
		return err;
	}

	/* Wait for Serial Modem to be ready if hw-flow-control is not set. */
	{
		struct uart_config uart_conf;

		if (uart_config_get(uart_dev, &uart_conf) != 0 ||
		    uart_conf.flow_ctrl != UART_CFG_FLOW_CTRL_RTS_CTS) {
			k_sleep(K_MSEC(30));
		}
	}

	/* Enable TX. */
	err = tx_enable();
	if (err) {
		LOG_ERR("Failed to enable TX (%d).", err);
		return err;
	}

	/* Start TX in case there is pending data. */
	if (!ring_buf_is_empty(&tx_buf)) {
		err = tx_start();
		if (err) {
			LOG_ERR("Failed to start TX (%d).", err);
			return err;
		}
	}

	LOG_DBG("DTR UART enable: %s.", "Done");
	return 0;
}

static void dtr_uart_enable_work_fn(struct k_work *work)
{
	int err;

	ARG_UNUSED(work);

	err = dtr_uart_enable();
	if (err) {
		LOG_ERR("Failed to enable DTR UART (%d).", err);
	}
}

static void gpio_cb_func(const struct device *dev, struct gpio_callback *gpio_cb, uint32_t pins)
{
	if ((BIT(dtr_config.ri_gpio.pin) & pins) == 0) {
		return;
	}

	if (dtr_config.automatic && !dtr_config.active) {
		/* Wake up the application */
		k_work_submit(&dtr_uart_enable_work);
	}

	if (ri_handler) {
		ri_handler();
	} else {
		LOG_INF("Ring Indicate received, but no handler registered");
	}
}

static int gpio_init(void)
{
	int err;

	if (gpio_is_ready_dt(&dtr_config.dtr_gpio)) {
		err = gpio_pin_configure_dt(&dtr_config.dtr_gpio, GPIO_OUTPUT_ACTIVE);
		if (err) {
			LOG_ERR("Failed to configure DTR pin: %d", err);
			return -EFAULT;
		}
	} else {
		LOG_WRN("DTR GPIO is not ready");
	}

	if (gpio_is_ready_dt(&dtr_config.ri_gpio)) {
		gpio_flags_t flags;
		nrf_gpio_pin_sense_t sense;

		err = gpio_pin_configure_dt(&dtr_config.ri_gpio, GPIO_INPUT);
		if (err) {
			LOG_ERR("GPIO config error: %d", err);
			return err;
		}

		err = gpio_pin_get_config_dt(&dtr_config.ri_gpio, &flags);
		if (err) {
			LOG_ERR("Failed to get RI pin config: %d", err);
			return err;
		}

		if (flags & GPIO_PULL_DOWN) {
			LOG_DBG("Wakeup sense %s", "high");
			sense = NRF_GPIO_PIN_SENSE_HIGH;
		} else {
			LOG_DBG("Wakeup sense %s", "low");
			sense = NRF_GPIO_PIN_SENSE_LOW;
		}

		int port = DT_PROP(DT_PHANDLE(DT_NODELABEL(dte_dtr), ri_gpios), port);
		uint32_t abs_pin = NRF_PIN_PORT_TO_PIN_NUMBER(dtr_config.ri_gpio.pin, port);

		nrf_gpio_cfg_sense_set(abs_pin, sense);

		gpio_init_callback(&gpio_cb, gpio_cb_func, BIT(dtr_config.ri_gpio.pin));
		err = gpio_add_callback_dt(&dtr_config.ri_gpio, &gpio_cb);
		if (err) {
			LOG_WRN("GPIO add callback error: %d", err);
			return err;
		}
		err = gpio_pin_interrupt_configure_dt(&dtr_config.ri_gpio, GPIO_INT_EDGE_TO_ACTIVE);
		if (err) {
			LOG_WRN("GPIO interrupt configure error: %d", err);
			return err;
		}
	} else {
		LOG_WRN("RI GPIO is not ready");
	}

	return 0;
}

int sm_at_client_init(sm_data_handler_t handler, bool automatic, k_timeout_t inactivity)
{
	int err;

	if (initialized) {
		return -EALREADY;
	}
	initialized = true;

	data_handler = handler;
	ri_handler = NULL;
	sm_at_state = AT_CMD_OK;

	err = gpio_init();
	if (err) {
		LOG_ERR("GPIO init (%d)", err);
		return -EFAULT;
	}

	err = uart_init(uart_dev);
	if (err) {
		LOG_ERR("UART init (%d)", err);
		return -EFAULT;
	}

	/* Initialize shell pointer so it's available for printing in callbacks */
#if defined(CONFIG_SHELL_BACKEND_SERIAL)
	global_shell = shell_backend_uart_get_ptr();
#elif defined(CONFIG_SHELL_BACKEND_RTT)
	global_shell = shell_backend_rtt_get_ptr();
#endif

	dtr_config.automatic = automatic;
	dtr_config.inactivity = inactivity;
	dtr_config.active = true;

	reschedule_disable();

	return 0;
}

int sm_at_client_uninit(void)
{
	int err;

	err = dtr_uart_disable();
	if (err) {
		LOG_ERR("Failed to disable DTR UART (%d).", err);
	}

	err = gpio_pin_configure_dt(&dtr_config.dtr_gpio, GPIO_DISCONNECTED);
	if (err) {
		LOG_ERR("Failed to disconnect DTR pin: %d", err);
	}

	data_handler = NULL;
	ri_handler = NULL;
	sm_at_state = AT_CMD_OK;
	initialized = false;

	return 0;
}

int sm_at_client_register_ri_handler(sm_ri_handler_t handler)
{
	if (!gpio_is_ready_dt(&dtr_config.ri_gpio)) {
		LOG_WRN("RI GPIO is not ready");
		return -EFAULT;
	}

	ri_handler = handler;

	return 0;
}

int sm_at_client_send_cmd(const char *const command, uint32_t timeout)
{
	int ret;

	if (!initialized) {
		LOG_ERR("AT client not initialized");
		return -EPERM;
	}

	sm_at_state = AT_CMD_PENDING;
	ret = tx_write(command, strlen(command), false);
	if (ret < 0) {
		return ret;
	}
	/* send AT command terminator */
#if defined(CONFIG_SM_AT_CLIENT_CR_LF_TERMINATION)
	ret = tx_write("\r\n", 2, true);
#elif defined(CONFIG_SM_AT_CLIENT_CR_TERMINATION)
	ret = tx_write("\r", 1, true);
#elif defined(CONFIG_SM_AT_CLIENT_LF_TERMINATION)
	ret = tx_write("\n", 1, true);
#endif
	if (ret < 0) {
		return ret;
	}
	if (timeout != 0) {
		ret = k_sem_take(&at_rsp, K_SECONDS(timeout));
	} else {
		ret = k_sem_take(&at_rsp, K_FOREVER);
	}
	if (ret) {
		LOG_ERR("timeout");
		sm_at_state = AT_CMD_ERROR;
		return ret;
	}

	return sm_at_state;
}

int sm_at_client_send_data(const uint8_t *const data, size_t datalen)
{
	if (!initialized) {
		LOG_ERR("AT client not initialized");
		return -EPERM;
	}

	return tx_write(data, datalen, true);
}

void sm_at_client_automatic_dtr_uart(k_timeout_t inactivity)
{
	if (!initialized) {
		LOG_ERR("AT client not initialized");
		return;
	}

	dtr_config.automatic = true;
	dtr_config.inactivity = inactivity;

	if (!dtr_config.active && !ring_buf_is_empty(&tx_buf)) {
		/* Automatic mode enabled with pending TX data: trigger enable. */
		k_work_submit(&dtr_uart_enable_work);
	}

	if (dtr_config.active) {
		/* Restart the inactivity timer. */
		k_work_reschedule(&dtr_uart_disable_work, dtr_config.inactivity);
	}
}

void sm_at_client_disable_dtr_uart(void)
{
	if (!initialized) {
		LOG_ERR("AT client not initialized");
		return;
	}

	dtr_config.automatic = false;
	k_work_cancel(&dtr_uart_enable_work);
	k_work_reschedule(&dtr_uart_disable_work, K_NO_WAIT);
}

void sm_at_client_enable_dtr_uart(void)
{
	if (!initialized) {
		LOG_ERR("AT client not initialized");
		return;
	}

	dtr_config.automatic = false;
	k_work_cancel_delayable(&dtr_uart_disable_work);
	k_work_submit(&dtr_uart_enable_work);
}

#if defined(CONFIG_SM_AT_CLIENT_SHELL)

int sm_at_client_shell(const struct shell *shell, size_t argc, char **argv)
{
	if (argc < 2) {
		shell_print(shell, "%s", at_usage_str);
		return 0;
	}

	return sm_at_client_send_cmd(argv[1], 10);
}

int sm_at_client_shell_smsh_dtr_uart_disable(const struct shell *shell, size_t argc, char **argv)
{
	shell_print(shell, "Disable DTR UART.");
	sm_at_client_disable_dtr_uart();

	return 0;
}

int sm_at_client_shell_smsh_dtr_uart_enable(const struct shell *shell, size_t argc, char **argv)
{
	shell_print(shell, "Enable DTR UART.");
	sm_at_client_enable_dtr_uart();

	return 0;
}

int sm_at_client_shell_smsh_dtr_uart_auto(const struct shell *shell, size_t argc, char **argv)
{
	uint32_t timeout = 0;

	if (argc >= 2) {
		timeout = strtoul(argv[1], NULL, 10);
	}
	if (timeout == 0) {
		shell_print(shell, "Usage: smsh uart auto <timeout in ms>");
		return -EINVAL;
	}

	sm_at_client_automatic_dtr_uart(K_MSEC(timeout));

	shell_print(shell, "Automatic DTR UART. Inactivity timeout %u ms", timeout);

	return 0;
}

SHELL_CMD_REGISTER(sm, NULL, "Send AT commands to Serial Modem device", sm_at_client_shell);

SHELL_STATIC_SUBCMD_SET_CREATE(
	sub_uart,
	SHELL_CMD(auto, NULL,
		  "[<inactivity_period>]\n"
		  "(Default) Automatically enable DTR UART from RI. Disable DTR UART after "
		  "inactivity period (default value is 100ms).",
		  sm_at_client_shell_smsh_dtr_uart_auto),
	SHELL_CMD(enable, NULL, "Enable DTR UART. Disable automatic handling.",
		  sm_at_client_shell_smsh_dtr_uart_enable),
	SHELL_CMD(disable, NULL, "Disable DTR UART. Disable automatic handling.",
		  sm_at_client_shell_smsh_dtr_uart_disable),
	SHELL_SUBCMD_SET_END);

SHELL_STATIC_SUBCMD_SET_CREATE(
	sub_smsh,
	SHELL_CMD(uart, &sub_uart, "Enable/Disable DTR UART.", NULL),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(smsh, &sub_smsh,
		   "Commands handled in Serial Modem AT Client shell device", NULL);

#endif /* CONFIG_SM_AT_CLIENT_SHELL */
