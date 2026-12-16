/*
 * Copyright (c) 2019 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "sm_at_host.h"
#include "sm_at_fota.h"
#include "sm_uart_handler.h"
#include "sm_util.h"
#include "sm_ctrl_pin.h"
#include "sm_at_dfu.h"
#include "sm_ppp.h"
#include "sm_at_socket.h"
#include "sm_cmux.h"
#include "sm_log.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/modem/pipe.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/reboot.h>

/* Added for XRESET command */
extern void final_call(void (*func)(void));
extern FUNC_NORETURN void sm_reset(void);

LOG_MODULE_REGISTER(sm_at_host, CONFIG_SM_LOG_LEVEL);

#define HEXDUMP_LIMIT     16
#define URC_RETRY_DELAY   K_MSEC(100)
#define AT_BUF_MIN_SIZE   128  /** min size of the dynamic incoming AT command buffer */
#define AT_BUF_MAX_SIZE   8192 /** max size of the dynamic incoming AT command buffer */
#define AT_XDFU_INIT_CMD  "AT#XDFUINIT"
#define AT_XDFU_WRITE_CMD "AT#XDFUWRITE"
#define AT_XDFU_APPLY_CMD "AT#XDFUAPPLY"
#define AT_XRESET_CMD     "AT#XRESET"
#define URC_ALL_CHANNELS  99

/* Sized with the maximum response the nrf modem can generate. Modem URC's use a separate buffer. */
#define MODEM_RSP_BUF_SIZE  2048

/* Sized for the longest modem URC, which is forwarded with urc_send() and limited by
 * CONFIG_SM_URC_BUFFER_SIZE. Large payloads must use data_send().
 */
#define SM_AT_MAX_RSP_LEN   4096

/* Operation mode variables */
enum sm_operation_mode {
	SM_AT_COMMAND_MODE, /* AT command host or bridge */
	SM_DATA_MODE,       /* Raw data sending */
	SM_NULL_MODE,       /* Discard incoming until next command */
	SM_INVALID_MODE     /* Invalid mode, used for error handling */
};

/** @brief Events which can be notified by the AT host. */
enum sm_event {
	SM_EVENT_NONE,           /**< No event. */
	SM_EVENT_URC = 0x01,     /**< URC can be sent. */
	SM_EVENT_AT_MODE = 0x02, /**< Entered AT command mode. */
};


struct data_mode {
	sm_datamode_handler_t handler;
	int handler_result;
	uint16_t time_limit;  /* Time limit for idle period before sending in ms. */
	size_t data_len;      /* Remaining bytes in counted mode (0 in terminator mode). */
	bool terminator_mode; /* True if data mode was entered without data_len. */
};

/** Buffered URC message targeting a specific pipe */
struct urc_msg {
	sys_snode_t node;
	char urc[];
};

/* Forward declarations */
static void idle_timer_handler(struct k_timer *timer);
static void idle_work(struct sm_at_host_ctx *ctx);
static void raw_send_scheduled(struct k_work *work);
static void at_pipe_rx_work_fn(struct k_work *work);
static void at_pipe_event_handler(struct modem_pipe *pipe, enum modem_pipe_event event,
				  void *user_data);
static size_t sm_at_receive(struct sm_at_host_ctx *ctx, uint8_t c);
static void sm_at_host_work_fn(struct k_work *work);
static enum sm_operation_mode get_sm_mode(struct sm_at_host_ctx *ctx);
static bool sm_at_ctx_check(struct sm_at_host_ctx *ctx);
static void sm_at_host_event_notify(struct sm_at_host_ctx *ctx, enum sm_event event);
static void check_idle_timer(struct sm_at_host_ctx *ctx, bool reschedule);
static void send_urcs(struct sm_at_host_ctx *ctx);
static void flush_pipe_urcs(struct sm_at_host_ctx *ctx);

/**
 * @brief AT host context structure.
 *
 * Contains all state variables, buffers, and synchronization primitives
 * for a single AT command pipe instance.
 *
 * Lifecycle:
 *
 * @startuml
 * [*] --> Attached: sm_at_host_attach(pipe)
 * Attached: modem_pipe_attach(pipe, null_pipe_handler, NULL)
 * Attached --> Create: MODEM_PIPE_EVENT_OPENED
 * state allocated as "Memory is allocated for context" {
 * Create: sm_at_host_create()
 * Create: modem_pipe_attach(pipe, at_pipe_event_handler, ctx)
 * Create --> Open
 * Open --> Open: MODEM_PIPE_EVENT_RECEIVE_READY\nk_work_submit(...,at_pipe_rx_work_fn)
 * Open --> Closing: MODEM_PIPE_EVENT_CLOSED
 * Open --> Closing: sm_at_host_release(ctx)
 * Closing: sm_at_host_destroy(ctx)
 * state c <<choice>>
 * Closing --> c
 * c --> Destroy: [not last one]
 * c -> Idle: [last one]
 * Idle: modem_pipe_attach(pipe, null_pipe_handler, NULL)
 * Idle -up-> Create: MODEM_PIPE_EVENT_OPENED
 * }
 * Destroy: free(ctx->data_rb_buf)\nfree(ctx->at_buf)\nfree(ctx)
 * Destroy --> [*]
 * @enduml
 *
 */
struct sm_at_host_ctx {
	/* List node for instance management */
	sys_snode_t node;

	/* Pipe instance reference */
	atomic_ptr_t pipe;
	struct k_event pipe_event;

	/* Operation mode variables */
	enum sm_operation_mode at_mode;
	struct data_mode data_mode;

	/* Data buffers */
	uint8_t *at_buf;
	size_t at_buf_size;
	struct ring_buf data_rb;
	uint8_t *data_rb_buf;
	uint8_t quit_str_match;
	struct k_mutex mutex_data;

	/* Work items and timers */
	struct k_work rx_work;
	struct k_work raw_send_scheduled_work;
	struct k_timer data_inactivity_timer;
	struct k_timer idle_timer;

	/* AT command reception state (for cmd_rx_handler) */
	bool inside_quotes;
	atomic_t executing_lock;
	/* sm_event bits waiting in sm_at_host_msgq. Non-zero while an event message is queued. */
	atomic_t event_pending;
	size_t at_cmd_len;
	size_t echo_len;
	uint8_t prev_character;

	/* null_handler state */
	size_t null_dropped_count;
	uint8_t null_match_count;

	/* Echo context */
	bool echo_enabled;

	sys_slist_t idle_work_list;
	sys_slist_t buffered_urcs;

	/* Asynchronous poll context for sockets */
	struct async_poll_ctx poll_ctx;
};

enum sm_pipe_event {
	SM_PIPE_EVENT_NONE,
	SM_PIPE_EVENT_OPENED,
	SM_PIPE_EVENT_CLOSED,
};

struct sm_at_host_msg {
	struct sm_at_host_ctx *ctx;
	struct modem_pipe *pipe;
	enum sm_pipe_event pipe_event;
	enum sm_event sm_event;
};
K_MSGQ_DEFINE(sm_at_host_msgq, sizeof(struct sm_at_host_msg), 10, 1);

static sys_slist_t instance_list = SYS_SLIST_STATIC_INIT(instance_list);
static K_WORK_DEFINE(sm_at_host_work, sm_at_host_work_fn);
RING_BUF_DECLARE(urc_buf, CONFIG_SM_URC_BUFFER_SIZE);
/* Current executing context (set by entry points) */
static struct sm_at_host_ctx *current_ctx;
static struct k_spinlock sm_at_host_lock;
static uint8_t urc_channel;

/**
 * @brief Create a new AT host instance.
 *
 * Allocates and initializes a new AT host context for the given modem pipe.
 * Used by CMUX to create instances for additional DLC channels.
 *
 * @param pipe Modem pipe to attach to the new AT host instance.
 * @return Pointer to the created context, or NULL on failure.
 */
static struct sm_at_host_ctx *sm_at_host_create(struct modem_pipe *pipe);

/**
 * @brief Destroy an AT host instance.
 *
 * Cleans up and frees an AT host instance.
 * Cannot be used while executing an AT command on the context.
 * Use sm_at_host_release() instead.
 *
 * @param ctx AT host context to destroy.
 * @return 0 on success, negative error code on failure.
 */
static int sm_at_host_destroy(struct sm_at_host_ctx *ctx);

static bool urc_mode_all_channels(void)
{
	return sm_cmux_is_started() && urc_channel == URC_ALL_CHANNELS;
}

static int queue_msg(const struct sm_at_host_msg *msg)
{
	int ret = k_msgq_put(&sm_at_host_msgq, msg, K_NO_WAIT);

	if (ret) {
		LOG_ERR("AT host msgq full, dropped event: %d", ret);
	}
	return ret;
}

static void submit_work(struct sm_at_host_ctx *ctx)
{
	int ret = k_work_submit_to_queue(&sm_work_q, &sm_at_host_work);

	if (ret < 0) {
		if (ret == -ENODEV) {
			/* sm_work_q is not yet running */
			if (ctx) {
				check_idle_timer(ctx, true);
				return;
			}
		}
		LOG_ERR("Failed to schedule AT host work: %d", ret);
	}
}

static void send_msg(struct sm_at_host_msg msg)
{
	if (queue_msg(&msg) == 0) {
		submit_work(msg.ctx);
	}
}

static void sm_at_pipe_opened(struct sm_at_host_ctx *ctx, struct modem_pipe *pipe)
{
	struct sm_at_host_msg msg = {
		.ctx = ctx,
		.pipe = pipe,
		.pipe_event = SM_PIPE_EVENT_OPENED,
	};

	/* Don't trigger event if pipe is re-attached to existing context
	 * it was previously attached to
	 * or if the already attached pipe is re-opened.
	 */
	if (ctx) {
		if (atomic_ptr_cas(&ctx->pipe, NULL, pipe)) {
			return;
		}

		if (atomic_ptr_get(&ctx->pipe) == pipe) {
			return;
		}
	}

	/* Other cases need handling from worker queue, we might be inside
	 * spinlock from pipe callback, so cannot modify the pipe itself.
	 */
	send_msg(msg);
}

static void sm_at_pipe_closed(struct sm_at_host_ctx *ctx, struct modem_pipe *pipe)
{
	struct sm_at_host_msg msg = {
		.ctx = ctx,
		.pipe = pipe,
		.pipe_event = SM_PIPE_EVENT_CLOSED,
	};

	if (ctx) {
		if (atomic_ptr_cas(&ctx->pipe, pipe, NULL)) {
			send_msg(msg);
		}
	}
}

/**
 * @brief Set the current AT host context.
 *
 * Called by entry points to set the active context for the current execution.
 *
 * @param ctx Context to set as current (can be NULL to clear)
 */
static inline void sm_at_host_set_current_ctx(struct sm_at_host_ctx *ctx)
{
	current_ctx = ctx;
}

/**
 * @brief Get the current AT host context.
 *
 * Returns the context of the currently executing AT command/work.
 * Falls back to first/URC instance if no context is currently active.
 *
 * @return Pointer to current AT host context
 */
struct sm_at_host_ctx *sm_at_host_get_current(void)
{
	struct sm_at_host_ctx *ctx;

	ctx = current_ctx ? current_ctx : sm_at_host_get_urc_ctx();

	return ctx;
}

struct sm_at_host_ctx *sm_at_host_get_ctx_from(struct modem_pipe *pipe)
{
	struct sm_at_host_ctx *ctx;

	if (!pipe) {
		return NULL;
	}

	K_SPINLOCK(&sm_at_host_lock) {
		SYS_SLIST_FOR_EACH_CONTAINER(&instance_list, ctx, node) {
			if (atomic_ptr_get(&ctx->pipe) == pipe) {
				break;
			}
		}
	}
	return ctx;
}

struct sm_at_host_ctx *sm_at_host_get_urc_ctx(void)
{
	struct sm_at_host_ctx *ctx;

	if (IS_ENABLED(CONFIG_SM_CMUX) && sm_cmux_is_started()) {
		/* This also returns the first channel even if
		 * urc_channel is set to URC_ALL_CHANNELS so we always
		 * return a valid context.
		 */
		if (urc_channel == 0 || urc_channel > CONFIG_SM_CMUX_CHANNEL_COUNT) {
			for (uint8_t ch = 1; ch <= CONFIG_SM_CMUX_CHANNEL_COUNT; ++ch) {
				ctx = sm_at_host_get_ctx_from(sm_cmux_get_dlci(ch));
				if (in_at_mode(ctx)) {
					return ctx;
				}
			}
		} else {
			return sm_at_host_get_ctx_from(sm_cmux_get_dlci(urc_channel));
		}
	}

	/* Fallback to first instance if no context is found */
	return SYS_SLIST_PEEK_HEAD_CONTAINER(&instance_list, ctx, node);
}

struct modem_pipe *sm_at_host_get_pipe(struct sm_at_host_ctx *ctx)
{
	if (!sm_at_ctx_check(ctx)) {
		return NULL;
	}
	return ctx ? atomic_ptr_get(&ctx->pipe) : NULL;
}

struct async_poll_ctx *sm_at_host_get_async_poll_ctx(struct modem_pipe *pipe)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_ctx_from(pipe);

	return sm_at_ctx_check(ctx) ? &ctx->poll_ctx : NULL;
}

struct modem_pipe *sm_at_host_get_pipe_from_poll_ctx(struct async_poll_ctx *poll_ctx)
{
	if (!poll_ctx) {
		return NULL;
	}

	struct sm_at_host_ctx *ctx = CONTAINER_OF(poll_ctx, struct sm_at_host_ctx, poll_ctx);

	return sm_at_ctx_check(ctx) ? atomic_ptr_get(&ctx->pipe) : NULL;
}

/**
 * @brief Check if ctx pointer is still valid.
 *
 * @param ctx
 * @return true ctx is valid
 * @return false ctx is already destroyed
 */
static bool sm_at_ctx_check(struct sm_at_host_ctx *ctx)
{
	struct sm_at_host_ctx *p;
	bool found = false;

	if (!ctx) {
		return false;
	}

	K_SPINLOCK(&sm_at_host_lock) {
		SYS_SLIST_FOR_EACH_CONTAINER(&instance_list, p, node) {
			if (p == ctx) {
				found = true;
				break;
			}
		}
	}
	return found;
}

static void check_idle_timer(struct sm_at_host_ctx *ctx, bool reschedule)
{
	if (!ctx) {
		return;
	}
	if (reschedule || k_timer_remaining_ticks(&ctx->idle_timer) == 0) {
		k_timeout_t delay = ctx->echo_enabled && (reschedule || ctx->at_cmd_len != 0)
					    ? K_MSEC(CONFIG_SM_URC_DELAY_WITH_INCOMPLETE_ECHO_MS)
					    : URC_RETRY_DELAY;

		k_timer_start(&ctx->idle_timer, delay, K_NO_WAIT);
	}
}

/* Process received data from pipe */
static void at_pipe_rx_work_fn(struct k_work *work)
{
	struct sm_at_host_ctx *ctx = CONTAINER_OF(work, struct sm_at_host_ctx, rx_work);
	int ret;
	uint8_t rx_buf;

	if (!sm_at_ctx_check(ctx)) {
		LOG_ERR("AT pipe RX work: context destroyed");
		return;
	}

	struct modem_pipe *pipe = atomic_ptr_get(&ctx->pipe);

	if (!pipe) {
		LOG_WRN("AT pipe RX work: no pipe ctx=%p", (void *)ctx);
		return;
	}

	/* Do not parse more commands, if we are still executing */
	if (atomic_get(&ctx->executing_lock) > 0) {
		return;
	}

	/* Set as current context */
	sm_at_host_set_current_ctx(ctx);

	/* Read data from ctx->pipe */
	do {
		ret = modem_pipe_receive(pipe, &rx_buf, sizeof(rx_buf));
		if (ret < 0) {
			LOG_ERR("Pipe receive failed: %d ctx=%p pipe=%p", ret, (void *)ctx,
				(void *)pipe);
			break;
		}

		if (ret > 0) {
			/* Process received AT data */
			sm_at_receive(ctx, rx_buf);
		}
	} while (ret > 0 && atomic_ptr_get(&ctx->pipe) == pipe);

	/* Clear current context */
	sm_at_host_set_current_ctx(NULL);
}

/* Pipe event handler for AT communication */
static void at_pipe_event_handler(struct modem_pipe *pipe, enum modem_pipe_event event,
				  void *user_data)
{
	int ret;
	struct sm_at_host_ctx *ctx = (struct sm_at_host_ctx *)user_data;

	if (!ctx || !sm_at_ctx_check(ctx)) {
		LOG_ERR("Pipe event: invalid context");
		return;
	}

	k_event_post(&ctx->pipe_event, BIT(event));

	switch (event) {
	case MODEM_PIPE_EVENT_RECEIVE_READY:
		/* Ensure pipe have not changed */
		if (atomic_ptr_get(&ctx->pipe) != pipe) {
			LOG_ERR("Data on unassigned pipe=%p ctx=%p", (void *)pipe,
				(void *)ctx);
			break;
		}
		ret = k_work_submit_to_queue(&sm_work_q, &ctx->rx_work);
		if (ret < 0) {
			LOG_ERR("Failed to submit RX work: %d", ret);
		}
		break;

	case MODEM_PIPE_EVENT_CLOSED:
		sm_at_pipe_closed(ctx, pipe);
		break;

	case MODEM_PIPE_EVENT_OPENED:
		sm_at_pipe_opened(ctx, pipe);
		break;
	default:
		break;
	}
}

static int sm_at_host_pipe_tx_blocking(struct sm_at_host_ctx *ctx, const uint8_t *buf, size_t size)
{
	struct modem_pipe *pipe = ctx ? atomic_ptr_get(&ctx->pipe) : NULL;
	int ret;
	int retries = 5;

	if (!pipe) {
		LOG_WRN("No TX pipe, ctx=%p", (void *)ctx);
		return -EINVAL;
	}

	for (size_t len = size; len > 0;) {
		ret = modem_pipe_transmit(pipe, buf, len);
		if (ret < 0) {
			LOG_ERR("Pipe TX failed: %d ctx=%p pipe=%p", ret, (void *)ctx,
				(void *)pipe);
			return ret;
		} else if (ret == 0) {
			/* No data transmitted, wait for transmit idle event */
			if (k_event_wait(&ctx->pipe_event, BIT(MODEM_PIPE_EVENT_TRANSMIT_IDLE),
					 true, K_MSEC(100)) == 0) {
				if (--retries == 0) {
					LOG_ERR("Pipe blocked, dropping %d bytes", len);
					return -EIO;
				}
			}
		} else {
			buf += ret;
			len -= ret;
		}
	}
	return size;
}

static void null_pipe_handler(struct modem_pipe *pipe, enum modem_pipe_event event, void *user_data)
{
	switch (event) {
	case MODEM_PIPE_EVENT_OPENED:
		LOG_DBG("Null pipe opened pipe=%p", (void *)pipe);
		sm_at_pipe_opened(NULL, pipe);
		break;
	default:
		break;
	}
}

int sm_at_host_set_pipe(struct sm_at_host_ctx *ctx, struct modem_pipe *pipe)
{
	if (!ctx || !pipe) {
		LOG_ERR("Invalid pipe ctx=%p pipe=%p", (void *)ctx, (void *)pipe);
		return -EINVAL;
	}

	if (!sm_at_ctx_check(ctx)) {
		LOG_ERR("Pipe: context destroyed");
		return -EINVAL;
	}

	struct modem_pipe *old_pipe = atomic_ptr_set(&ctx->pipe, pipe);

	LOG_DBG("Setting pipe=%p old=%p ctx=%p", (void *)pipe, (void *)old_pipe,
		(void *)ctx);

	/* Release old pipe if attached */
	if (old_pipe) {
		modem_pipe_attach(old_pipe, null_pipe_handler, NULL);
	}

	/* Release old CTX if the pipe had one */
	struct sm_at_host_ctx *old_ctx = sm_at_host_get_ctx_from(pipe);

	if (old_ctx && old_ctx != ctx && atomic_ptr_cas(&old_ctx->pipe, pipe, (void *)0xdeadbeef)) {
		LOG_DBG("Pipe %p already in ctx %p, destroying old ctx",
			(void *)pipe, (void *)old_ctx);
		sm_at_host_destroy(old_ctx);
	}

	/* Attach to new pipe */
	modem_pipe_attach(pipe, at_pipe_event_handler, ctx);
	return 0;
}

void sm_at_host_release(struct sm_at_host_ctx *ctx)
{
	struct modem_pipe *pipe;

	if (!sm_at_ctx_check(ctx)) {
		return;
	}

	pipe = atomic_ptr_get(&ctx->pipe);
	modem_pipe_release(pipe);
	sm_at_pipe_closed(ctx, pipe);

	LOG_DBG("Releasing pipe=%p ctx=%p", (void *)pipe, (void *)ctx);
}

void sm_at_host_attach(struct modem_pipe *pipe)
{
	if (!pipe) {
		return;
	}
	modem_pipe_attach(pipe, null_pipe_handler, NULL);
	if (sm_pipe_is_open(pipe)) {
		sm_at_pipe_opened(NULL, pipe);
	}
}

static enum sm_operation_mode get_sm_mode(struct sm_at_host_ctx *ctx)
{
	if (!ctx || !sm_at_ctx_check(ctx)) {
		return SM_INVALID_MODE;
	}
	return ctx->at_mode;
}

/* Lock mutex_mode, before calling. */
static bool set_sm_mode(struct sm_at_host_ctx *ctx, enum sm_operation_mode mode)
{
	bool ret = false;

	if (!ctx || !sm_at_ctx_check(ctx)) {
		LOG_ERR("SM mode: invalid context");
		return false;
	}

	if (ctx->at_mode == SM_AT_COMMAND_MODE) {
		if (mode == SM_DATA_MODE) {
			if (ctx->data_rb_buf == NULL) {
				LOG_DBG("Allocating data mode buffer %d B",
					CONFIG_SM_DATAMODE_BUF_SIZE);
				ctx->data_rb_buf = malloc(CONFIG_SM_DATAMODE_BUF_SIZE);
				if (ctx->data_rb_buf == NULL) {
					LOG_ERR("Failed to allocate %s", "data mode buffer");
					return false;
				}
				ring_buf_init(&ctx->data_rb, CONFIG_SM_DATAMODE_BUF_SIZE,
					      ctx->data_rb_buf);
			}
			ret = true;
		}
	} else if (ctx->at_mode == SM_DATA_MODE) {
		if (mode == SM_NULL_MODE || mode == SM_AT_COMMAND_MODE) {
			ret = true;
		}
	} else if (ctx->at_mode == SM_NULL_MODE) {
		if (mode == SM_AT_COMMAND_MODE || mode == SM_NULL_MODE) {
			ret = true;
		}
	}

	if (ret) {
		LOG_DBG("SM mode %d -> %d", ctx->at_mode, mode);
		ctx->at_mode = mode;
	} else {
		LOG_ERR("SM mode change failed: %d -> %d", ctx->at_mode, mode);
	}

	return ret;
}

static void sm_at_host_event_notify(struct sm_at_host_ctx *ctx, enum sm_event event)
{
	struct sm_at_host_msg msg = {
		.ctx = ctx,
		.sm_event = event,
	};

	if (!ctx) {
		return;
	}

	/* Queue at most one event message per context. While one is queued, only
	 * record the event; the worker merges it into the queued message.
	 */
	if (atomic_or(&ctx->event_pending, event) == 0) {
		if (queue_msg(&msg)) {
			atomic_clear(&ctx->event_pending);
			return;
		}
	}

	/* Also when coalesced, in case the earlier submission failed */
	submit_work(ctx);
}

static bool exit_datamode(struct sm_at_host_ctx *ctx)
{
	bool ret = false;

	if (set_sm_mode(ctx, SM_AT_COMMAND_MODE)) {
		if (ctx->data_mode.handler) {
			(void)ctx->data_mode.handler(DATAMODE_EXIT, NULL, 0,
						     SM_DATAMODE_FLAGS_NONE);
		}
		ctx->data_mode.handler = NULL;
		ctx->data_mode.data_len = 0;
		ctx->data_mode.terminator_mode = false;
		ctx->quit_str_match = 0;

		k_mutex_lock(&ctx->mutex_data, K_FOREVER);
		ring_buf_reset(&ctx->data_rb);
		k_mutex_unlock(&ctx->mutex_data);

		if (ctx->data_mode.handler_result) {
			LOG_ERR("Data mode handler error: %d", ctx->data_mode.handler_result);
			ctx->data_mode.handler_result = -1;
		}
		rsp_send("\r\n#XDATAMODE: %d\r\n", ctx->data_mode.handler_result);
		ctx->data_mode.handler_result = 0;

		sm_at_host_event_notify(ctx, SM_EVENT_AT_MODE);

		LOG_INF("Exit data mode");
		ret = true;
	}

	return ret;
}

/* Lock mutex_data, before calling. */
static void raw_send(uint8_t flags)
{
	int claim;
	int ret;
	bool retry = true;
	uint8_t *data = NULL;
	struct sm_at_host_ctx *ctx = sm_at_host_get_current();

	do {
		/* ring_buf_get_ptr() might not return full size.
		 * If we have more data in the buffer, set the MORE_DATA flag.
		 */
		uint8_t send_flags = flags;

		ret = ring_buf_size_get(&ctx->data_rb);
		claim = MIN(ring_buf_get_ptr(&ctx->data_rb, &data, 0), CONFIG_SM_DATAMODE_BUF_SIZE);
		if (claim <= 0) {
			break;
		}
		if (claim != ret) {
			send_flags |= SM_DATAMODE_FLAGS_MORE_DATA;
		}

		/* Send received data onward. */
		if (sm_log_mode() >= SM_LOG_MODE_FULL) {
			LOG_HEXDUMP_DBG(data, MIN(claim, HEXDUMP_LIMIT), "RX");
		} else {
			LOG_INF("RX: [%zu B redacted]", claim);
		}

		if (ctx->data_mode.handler) {
			ret = ctx->data_mode.handler(DATAMODE_SEND, data, claim, send_flags);
			if (ret < 0 || (ret == 0 && !retry)) {
				/* Exit data mode on send failure. Further data is dropped. */
				LOG_ERR("Send failed: %d, dropped %d bytes", ret, claim);
				exit_datamode_handler(ctx, ret ? ret : -EAGAIN);
				ret = claim;
			} else if (ret == 0 && retry) {
				retry = false;
				LOG_WRN("Send returned 0, retrying once");
			} else {
				retry = true;
			}
			ring_buf_consume(&ctx->data_rb, ret);
		} else {
			LOG_ERR("No handler, dropped %d bytes", claim);
			ring_buf_consume(&ctx->data_rb, claim);
		}

	} while (true);
}

/* Lock mutex_data, before calling. */
static void write_data_buf(const uint8_t *buf, size_t len)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_current();
	size_t ret;
	size_t index = 0;

	/* Reset the ring buffer so that UDP packets have enough continuous space. */
	if (ring_buf_is_empty(&ctx->data_rb)) {
		ring_buf_reset(&ctx->data_rb);
	}

	while (index < len) {
		ret = ring_buf_put(&ctx->data_rb, buf + index, len - index);
		if (ret) {
			index += ret;
		} else {
			/* Buffer is full. Send data.*/
			raw_send(SM_DATAMODE_FLAGS_MORE_DATA);
		}
	}
}

static void raw_send_scheduled(struct k_work *work)
{
	struct sm_at_host_ctx *ctx =
		CONTAINER_OF(work, struct sm_at_host_ctx, raw_send_scheduled_work);

	/* Set as current context */
	sm_at_host_set_current_ctx(ctx);

	k_mutex_lock(&ctx->mutex_data, K_FOREVER);

	/* Interpret partial quit_str as data, if we send due to timeout. */
	if (ctx->quit_str_match > 0) {
		write_data_buf(CONFIG_SM_DATAMODE_TERMINATOR, ctx->quit_str_match);
		ctx->quit_str_match = 0;
	}

	raw_send(SM_DATAMODE_FLAGS_NONE);

	k_mutex_unlock(&ctx->mutex_data);

	/* Clear current context */
	sm_at_host_set_current_ctx(NULL);
}

static void inactivity_timer_handler(struct k_timer *timer)
{
	struct sm_at_host_ctx *ctx =
		CONTAINER_OF(timer, struct sm_at_host_ctx, data_inactivity_timer);

	LOG_DBG("Time limit reached");
	if (!ring_buf_is_empty(&ctx->data_rb)) {
		k_work_submit_to_queue(&sm_work_q, &ctx->raw_send_scheduled_work);
	}
}

/* Search for quit_str and send data prior to that. Tracks quit_str over several calls. */
static size_t raw_rx_handler(struct sm_at_host_ctx *ctx, uint8_t c)
{
	k_mutex_lock(&ctx->mutex_data, K_FOREVER);

	const char *const quit_str = CONFIG_SM_DATAMODE_TERMINATOR;

	/* If <data_len> is set in datamode, skip searching for quit_str. Just send data until
	 * length is reached.
	 */
	if (ctx->data_mode.data_len > 0) {
		write_data_buf(&c, 1);
		ctx->data_mode.data_len--;
		if (ctx->data_mode.data_len == 0) {
			raw_send(SM_DATAMODE_FLAGS_NONE);
			(void)exit_datamode(ctx);
		}
	} else {
retry_match:	/* Find quit_str or partial match at the end of the buffer. */
		if (c == quit_str[ctx->quit_str_match]) {
			ctx->quit_str_match++;
			if (ctx->quit_str_match == strlen(quit_str)) {
				raw_send(SM_DATAMODE_FLAGS_NONE);
				(void)exit_datamode(ctx);
				ctx->quit_str_match = 0;
			}
		} else if (ctx->quit_str_match > 0) {
			/* Write data which was previously interpreted as a possible quit_str. */
			write_data_buf(quit_str, ctx->quit_str_match);
			ctx->quit_str_match = 0;
			goto retry_match;
		} else {
			write_data_buf(&c, 1);
		}
	}
	k_mutex_unlock(&ctx->mutex_data);

	return 1;
}

/*
 * Check AT command grammar based on below.
 *  AT<NULL>
 *  ATE0<NULL>
 *  ATE1<NULL>
 *  AT<separator><body><NULL>
 *  AT<separator><body>=<NULL>
 *  AT<separator><body>?<NULL>
 *  AT<separator><body>=?<NULL>
 *  AT<separator><body>=<parameters><NULL>
 * In which
 * <separator>: +, %, #
 * <body>: alphanumeric char or '_' only, size > 0
 * <parameters>: arbitrary, size > 0
 */
static int cmd_grammar_check(const char *cmd, size_t length)
{
	const char *body;

	/* check AT (if not, no check) */
	if (length < 2 || toupper((int)cmd[0]) != 'A' || toupper((int)cmd[1]) != 'T') {
		return -EINVAL;
	}

	/* check AT<NULL> */
	cmd += 2;
	if (*cmd == '\0') {
		return 0;
	}

	/* Check ATE0 and ATE1 */
	if (toupper(*cmd) == 'E' && (*(cmd + 1) == '0' || *(cmd + 1) == '1') &&
	    *(cmd + 2) == '\0') {
		return 0;
	}

	/* check AT<separator> */
	if ((*cmd != '+') && (*cmd != '%') && (*cmd != '#')) {
		return -EINVAL;
	}

	/* check AT<separator><body> */
	cmd += 1;
	body = cmd;
	while (true) {
		/* check body is alphanumeric or '_' */
		if (!isalpha((int)*cmd) && !isdigit((int)*cmd) && *cmd != '_') {
			break;
		}
		cmd++;
	}

	/* check body size > 0 */
	if (cmd == body) {
		return -EINVAL;
	}

	/* check AT<separator><body><NULL> */
	if (*cmd == '\0') {
		return 0;
	}

	/* check AT<separator><body>= or check AT<separator><body>? */
	if (*cmd != '=' && *cmd != '?') {
		return -EINVAL;
	}

	/* check AT<separator><body>?<NULL> */
	if (*cmd == '?') {
		cmd += 1;
		if (*cmd == '\0') {
			return 0;
		} else {
			return -EINVAL;
		}
	}

	/* check AT<separator><body>=<NULL> */
	cmd += 1;
	if (*cmd == '\0') {
		return 0;
	}

	/* check AT<separator><body>=?<NULL> */
	if (*cmd == '?') {
		cmd += 1;
		if (*cmd == '\0') {
			return 0;
		} else {
			return -EINVAL;
		}
	}

	/* no need to check AT<separator><body>=<parameters><NULL> */
	return 0;
}

static char *strrstr(const char *str1, const char *str2)
{
	size_t len1;
	size_t len2;

	if (str1 == NULL || str2 == NULL) {
		return NULL;
	}

	len1 = strlen(str1);
	len2 = strlen(str2);

	if (len2 > len1 || len1 == 0 || len2 == 0) {
		return NULL;
	}

	for (int i = len1 - len2; i >= 0; i--) {
		if (strncmp(str1 + i, str2, len2) == 0) {
			return (char *)str1 + i;
		}
	}

	return NULL;
}

static void format_final_result(char *buf, size_t buf_len, size_t buf_max_len)
{
	static const char ok_str[] = "OK\r\n";
	static const char error_str[] = "ERROR\r\n";
	static const char cme_error_str[] = "+CME ERROR:";
	static const char cms_error_str[] = "+CMS ERROR:";
	char *result = NULL;

	result = strrstr(buf, ok_str);
	if (result == NULL) {
		result = strrstr(buf, error_str);
	}

	if (result == NULL) {
		result = strrstr(buf, cme_error_str);
	}

	if (result == NULL) {
		result = strrstr(buf, cms_error_str);
	}

	if (result == NULL) {
		LOG_WRN("Final result not found");
		return;
	}

	/* insert CRLF before final result if there is information response before it */
	if (result != buf + strlen(CRLF_STR)) {
		if (buf_len + strlen(CRLF_STR) < buf_max_len) {
			memmove((void *)(result + strlen(CRLF_STR)), (void *)result,
				strlen(result));
			result[0] = CR;
			result[1] = LF;
			buf_len += strlen(CRLF_STR);
			buf[buf_len] = '\0';
		} else {
			LOG_WRN("No room to insert CRLF");
		}
	}
}

static int sm_at_send_internal(struct sm_at_host_ctx *ctx, const uint8_t *data, size_t len,
			       bool urc)
{
	int ret;

	if (k_is_in_isr()) {
		LOG_ERR("FIXME: AT response in ISR, size=%u", len);
		return -EINTR;
	}

	if (urc) {
		if (ctx == NULL) {
			ctx = sm_at_host_get_urc_ctx();
			if (!ctx) {
				/* Safe to assume that already buffered URCs are outdated as well */
				K_SPINLOCK(&sm_at_host_lock) {
					ring_buf_reset(&urc_buf);
				}
				LOG_DBG("No context available for URC: %s", (const char *)data);
				return -EIO;
			}
			LOG_DBG("URC default pipe=%p", ctx->pipe);
			K_SPINLOCK(&sm_at_host_lock) {
				ret = ring_buf_put(&urc_buf, data, len);
				if (ret < len) {
					/* Safe to assume that already buffered URCs are outdated
					 * as well.
					 */
					ring_buf_reset(&urc_buf);
				}
			}
			if (ret < len) {
				LOG_ERR("URC buffer full, dropped %d bytes", len - ret);
				return -EIO;
			}
		} else {
			LOG_DBG("URC pipe=%p", ctx->pipe);
			/* Pipe specific URC */
			struct urc_msg *msg = calloc(1, sizeof(struct urc_msg) + len + 1);

			if (!msg) {
				LOG_ERR("Failed to allocate %s", "URC message");
				return -ENOMEM;
			}
			memcpy(msg->urc, data, len);
			msg->urc[len] = '\0';
			K_SPINLOCK(&sm_at_host_lock) {
				sys_slist_append(&ctx->buffered_urcs, &msg->node);
			}
		}
		if (ctx) {
			if (!is_idle(ctx)) {
				LOG_DBG("AT command active, delaying URC");
				check_idle_timer(ctx, false);
			} else {
				sm_at_host_event_notify(ctx, SM_EVENT_URC);
			}
		}
		return 0;
	}

	ret = sm_at_host_pipe_tx_blocking(ctx, data, len);
	if (ret < 0) {
		return ret;
	}

	return (ret == len) ? 0 : -EIO;
}

static void handle_bootloader_at_cmd(uint8_t *buf, size_t buf_size, char *at_cmd)
{
	int err;

	if (strncasecmp(at_cmd, AT_XDFU_INIT_CMD, sizeof(AT_XDFU_INIT_CMD) - 1) == 0) {
		err = sm_at_handle_xdfu_init(buf + strlen(CRLF_STR), buf_size - strlen(CRLF_STR),
					     at_cmd);
		if (err) {
			LOG_ERR("AT command failed: %d", err);
			rsp_send_error();
		} else {
			rsp_send_ok();
		}
	} else if (strncasecmp(at_cmd, AT_XDFU_WRITE_CMD, sizeof(AT_XDFU_WRITE_CMD) - 1) == 0) {
		err = sm_at_handle_xdfu_write(buf + strlen(CRLF_STR), buf_size - strlen(CRLF_STR),
					      at_cmd);
		if (err) {
			LOG_ERR("AT command failed: %d", err);
			rsp_send_error();
		} else {
			rsp_send_ok();
		}
	} else if (strncasecmp(at_cmd, AT_XDFU_APPLY_CMD, sizeof(AT_XDFU_APPLY_CMD) - 1) == 0) {
		err = sm_at_handle_xdfu_apply(buf + strlen(CRLF_STR), buf_size - strlen(CRLF_STR),
					      at_cmd);
		if (err) {
			LOG_ERR("AT command failed: %d", err);
			rsp_send_error();
		} else {
			rsp_send_ok();
		}
	} else if (strncasecmp(at_cmd, AT_XRESET_CMD, sizeof(AT_XRESET_CMD) - 1) == 0) {
		LOG_INF("Rebooting via %s", AT_XRESET_CMD);
		rsp_send_ok();
		final_call(sm_reset);
	} else {
		LOG_ERR("Not supported in bootloader mode: %.*s",
			(int)strcspn(at_cmd, "=?,\r\n"), at_cmd);
		rsp_send_error();
	}
}

static void cmd_send(struct sm_at_host_ctx *ctx, uint8_t *buf, size_t cmd_length)
{
	int err;
	size_t offset = 0;
	char *at_cmd = buf;
	/* This is safe as long as we process AT-commands sequentially in one work queue. */
	static uint8_t response_buf[MODEM_RSP_BUF_SIZE + 1];

	sm_log_rx_command(buf, cmd_length);

	/* UART can send additional characters when the device is powered on.
	 * We ignore everything before the start of the AT-command.
	 */
	while (offset + 1 < cmd_length) {
		if (toupper(buf[offset]) == 'A' && toupper(buf[offset + 1]) == 'T') {
			at_cmd += offset;
			cmd_length -= offset;
			break;
		}
		offset++;
	}

	err = cmd_grammar_check(at_cmd, cmd_length);
	if (err < 0) {
		LOG_ERR("AT command syntax invalid: %.*s", (int)strcspn(at_cmd, "=?,\r\n"), at_cmd);
		if (err == -ENOENT) {
			/* Not an AT command, ignore silently. */
			return;
		}
		rsp_send_error();
		return;
	}

	/* If bootloader mode is enabled, handle custom AT commands. */
	if (IS_ENABLED(CONFIG_SM_DFU) && sm_bootloader_mode_enabled) {
		handle_bootloader_at_cmd(response_buf, sizeof(response_buf), at_cmd);
		return;
	}

	/* Block CMDs & URCs while command is executing, even if idle timer triggers */
	atomic_inc(&ctx->executing_lock);

	/* Send to modem.
	 * Reserve space for CRLF in the response buffer.
	 */
	err = nrf_modem_at_cmd(response_buf + strlen(CRLF_STR),
			       sizeof(response_buf) - strlen(CRLF_STR), "%s", at_cmd);

	if (err == -AT_COMMAND_CONTINUE_RET) {
		return;
	} else if (err == -SILENT_AT_COMMAND_RET) {
		atomic_dec(&ctx->executing_lock);
		return;
	} else if (err < 0) {
		LOG_ERR("AT command failed: %d", err);
		rsp_send_error();
		atomic_dec(&ctx->executing_lock);
		return;
	} else if (err > 0) {
		LOG_ERR("AT command error=%d type=%d value=%d", err,
			nrf_modem_at_err_type(err), nrf_modem_at_err(err));
	}

	/** Format as TS 27.007 command V1 with verbose response format,
	 *  based on current return of API nrf_modem_at_cmd() and MFWv1.3.x
	 */
	response_buf[0] = CR;
	response_buf[1] = LF;
	if (strlen(response_buf) > strlen(CRLF_STR)) {
		format_final_result(response_buf, strlen(response_buf),
				    sizeof(response_buf));
		sm_log_tx((uint8_t *)response_buf, strlen(response_buf));
		err = sm_at_send_internal(ctx, response_buf, strlen(response_buf), false);
		if (err) {
			LOG_ERR("AT command response failed: %d", err);
		}
	}
	atomic_dec(&ctx->executing_lock);
}

void sm_at_host_cmd_done(struct sm_at_host_ctx *ctx)
{
	if (!sm_at_ctx_check(ctx)) {
		return;
	}

	/* Continue processing received data, if there is any */
	if (atomic_dec(&ctx->executing_lock) == 1 && is_open(ctx)) {
		sm_at_host_event_notify(ctx, SM_EVENT_URC);
		k_work_submit_to_queue(&sm_work_q, &ctx->rx_work);
	}
}

void sm_at_host_lock_ctx(struct sm_at_host_ctx *ctx)
{
	if (!sm_at_ctx_check(ctx)) {
		LOG_ERR("Invalid context");
		return;
	}

	if (is_idle(ctx)) {
		flush_pipe_urcs(ctx);
	}

	atomic_inc(&ctx->executing_lock);
}

static size_t cmd_rx_handler(struct sm_at_host_ctx *ctx, uint8_t c)
{
	bool send = false;

	check_idle_timer(ctx, true);

	/* Don't buffer anything until "AT" is received */
	if ((ctx->at_cmd_len == 0 && toupper(c) != 'A') ||
	    (ctx->at_cmd_len == 1 && toupper(c) != 'T')) {
		ctx->inside_quotes = false;
		ctx->at_cmd_len = 0;
		goto handle_echo;
	}
	/* Ensure enough space in the AT command buffer */
	if (ctx->at_cmd_len >= ctx->at_buf_size - 2) {
		size_t new_size = ctx->at_buf_size * 2;

		if (new_size > AT_BUF_MAX_SIZE) {
			LOG_ERR("AT command buffer overflow");
			rsp_send_error();
			goto cmd_finnish_or_fail;
		}
		uint8_t *new_buf = realloc(ctx->at_buf, new_size);

		if (!new_buf) {
			LOG_ERR("Failed to expand AT command buffer");
			rsp_send_error();
			goto cmd_finnish_or_fail;
		}
		ctx->at_buf = new_buf;
		ctx->at_buf_size = new_size;
		LOG_DBG("AT cmd buf expanded: %zu B", new_size);
	}

	/* Handle control characters */
	switch (c) {
	case 0x08: /* Backspace. */
		   /* Fall through. */
	case 0x7F: /* DEL character */
		if (ctx->at_cmd_len == 0) {
			break;
		}

		ctx->at_cmd_len--;
		/* If the removed character was a quote, need to toggle the flag. */
		if (ctx->prev_character == '"') {
			ctx->inside_quotes = !ctx->inside_quotes;
		}
		if (ctx->at_cmd_len > 0) {
			ctx->prev_character = ctx->at_buf[ctx->at_cmd_len - 1];
		} else {
			ctx->prev_character = '\0';
		}
		goto handle_echo;
	default:
		break;
	}

	/* Handle termination characters, if outside quotes. */
	if (!ctx->inside_quotes) {
		switch (c) {
		case '\r':
			if (IS_ENABLED(CONFIG_SM_CR_TERMINATION)) {
				send = true;
			}
			break;
		case '\n':
			if (IS_ENABLED(CONFIG_SM_LF_TERMINATION)) {
				send = true;
			} else if (IS_ENABLED(CONFIG_SM_CR_LF_TERMINATION)) {
				if (ctx->at_cmd_len > 0 && ctx->prev_character == '\r') {
					ctx->at_cmd_len--; /* trim the CR char */
					send = true;
				}
			}
			break;
		}
	}

	if (send == false) {
		/* Write character to AT buffer, leave space for null */
		if (ctx->at_cmd_len < ctx->at_buf_size - 1) {
			ctx->at_buf[ctx->at_cmd_len] = c;
		}
		ctx->at_cmd_len++;

		/* Handle special written character */
		if (c == '"') {
			ctx->inside_quotes = !ctx->inside_quotes;
		}

		ctx->prev_character = c;
	}
handle_echo:
	if (ctx->echo_enabled) {
		ctx->echo_len++;
		bool truncate = (ctx->echo_len >= CONFIG_SM_AT_ECHO_MAX_LEN);

		/* Check if echo should be truncated. */
		if (!truncate) {
			(void)sm_at_send_internal(ctx, (uint8_t *)&c, 1, false);
		}

		/* Send truncated termination characters.*/
		if (send && truncate) {
			if (IS_ENABLED(CONFIG_SM_CR_TERMINATION)) {
				(void)sm_at_send_internal(ctx, (uint8_t *)"\r", 1, false);
			} else if (IS_ENABLED(CONFIG_SM_LF_TERMINATION)) {
				(void)sm_at_send_internal(ctx, (uint8_t *)"\n", 1, false);
			} else {
				(void)sm_at_send_internal(ctx, (uint8_t *)"\r\n", 2, false);
			}
		}
	}

	if (send) {
		if (ctx->at_cmd_len > ctx->at_buf_size - 1) {
			LOG_ERR("AT command buffer overflow, %d dropped", ctx->at_cmd_len);
			rsp_send_error();
		} else if (ctx->at_cmd_len > 0) {
			ctx->at_buf[ctx->at_cmd_len] = '\0';
			cmd_send(ctx, ctx->at_buf, ctx->at_cmd_len);
		} else {
			/* Ignore 0 size command. */
		}
cmd_finnish_or_fail:
		ctx->inside_quotes = false;
		ctx->at_cmd_len = 0;
		ctx->echo_len = 0;
		/* Shrink AT buffer back to minimum */
		if (ctx->at_buf_size > AT_BUF_MIN_SIZE) {
			uint8_t *new_buf = realloc(ctx->at_buf, AT_BUF_MIN_SIZE);

			if (new_buf) {
				ctx->at_buf = new_buf;
				ctx->at_buf_size = AT_BUF_MIN_SIZE;
				LOG_DBG("AT cmd buf shrunk: %zu B", AT_BUF_MIN_SIZE);
			}
		}
		k_timer_stop(&ctx->idle_timer);
		sm_at_host_event_notify(ctx, SM_EVENT_URC);
	}

	return 1;
}

/* Drop data until data mode is terminated: by quit_str, or when <data_len> was given,
 * once the remaining bytes have been received.
 */
static size_t null_handler(struct sm_at_host_ctx *ctx, uint8_t c)
{
	const char *const quit_str = CONFIG_SM_DATAMODE_TERMINATOR;
	const bool counted = !ctx->data_mode.terminator_mode;
	bool match = false;

	if (ctx->null_dropped_count == 0) {
		LOG_WRN("Data pipe broken, dropping until data mode exit");
	}

	if (counted) {
		/* As in raw_rx_handler(), quit_str is not searched for when <data_len> is set. */
		if (ctx->data_mode.data_len > 0) {
			ctx->data_mode.data_len--;
		}
		if (ctx->data_mode.data_len == 0) {
			match = true;
		}
	} else if (c == quit_str[ctx->null_match_count]) {
		ctx->null_match_count++;
		if (ctx->null_match_count == strlen(quit_str)) {
			match = true;
		}
	} else {
		ctx->null_match_count = 0;
	}
	ctx->null_dropped_count++;

	if (match) {
		if (!counted) {
			ctx->null_dropped_count -= strlen(quit_str);
		}
		ctx->null_dropped_count += ring_buf_size_get(&ctx->data_rb);
		LOG_WRN("Data mode terminated, dropped %zu bytes", ctx->null_dropped_count);
		(void)exit_datamode(ctx);

		ctx->null_match_count = 0;
		ctx->null_dropped_count = 0;
	}

	return 1;
}

static size_t sm_at_receive(struct sm_at_host_ctx *ctx, uint8_t c)
{
	size_t ret = 0;

	k_timer_stop(&ctx->data_inactivity_timer);

	switch (get_sm_mode(ctx)) {
	case SM_AT_COMMAND_MODE:
		ret = cmd_rx_handler(ctx, c);
		break;
	case SM_DATA_MODE:
		ret = raw_rx_handler(ctx, c);
		break;
	case SM_NULL_MODE:
		ret = null_handler(ctx, c);
		break;
	default:
		break;
	}

	/* start inactivity timer in datamode */
	if (get_sm_mode(ctx) == SM_DATA_MODE) {
		k_timer_start(&ctx->data_inactivity_timer, K_MSEC(ctx->data_mode.time_limit),
			      K_NO_WAIT);
	}

	return ret;
}

void rsp_send_ok(void)
{
	rsp_send(OK_STR);
}

void rsp_send_error(void)
{
	rsp_send(ERROR_STR);
}

static void rsp_send_internal(struct sm_at_host_ctx *ctx, bool urc, const char *fmt,
			      va_list arg_ptr)
{
	static K_MUTEX_DEFINE(mutex_rsp_buf);
	static char rsp_buf[SM_AT_MAX_RSP_LEN];
	int rsp_len;

	k_mutex_lock(&mutex_rsp_buf, K_FOREVER);

	rsp_len = vsnprintf(rsp_buf, sizeof(rsp_buf), fmt, arg_ptr);
	if (rsp_len < 0) {
		LOG_ERR("Response format error: %d", rsp_len);
		k_mutex_unlock(&mutex_rsp_buf);
		return;
	} else if (rsp_len >= (int)sizeof(rsp_buf)) {
		LOG_ERR("FIXME: response truncated %d B, max %zu", rsp_len, sizeof(rsp_buf) - 1);
		rsp_len = sizeof(rsp_buf) - 1;
	}

	sm_log_tx((uint8_t *)rsp_buf, rsp_len);

	if (IS_ENABLED(CONFIG_SM_CMUX) && !ctx && urc && urc_mode_all_channels()) {
		for (uint8_t ch = 1; ch <= CONFIG_SM_CMUX_CHANNEL_COUNT; ++ch) {
			ctx = sm_at_host_get_ctx_from(sm_cmux_get_dlci(ch));
			if (in_at_mode(ctx)) {
				sm_at_send_internal(ctx, rsp_buf, rsp_len, urc);
			}
		}
	} else {
		sm_at_send_internal(ctx, rsp_buf, rsp_len, urc);
	}

	k_mutex_unlock(&mutex_rsp_buf);
}

void urc_send_to(struct modem_pipe *pipe, const char *fmt, ...)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_ctx_from(pipe);
	va_list arg_ptr;

	va_start(arg_ptr, fmt);
	rsp_send_internal(ctx, true, fmt, arg_ptr);
	va_end(arg_ptr);
}


void rsp_send(const char *fmt, ...)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_current();
	va_list arg_ptr;

	if (!sm_at_ctx_check(ctx)) {
		LOG_ERR("Invalid context");
		return;
	}

	if (is_idle(ctx)) {
		flush_pipe_urcs(ctx);
	}

	va_start(arg_ptr, fmt);
	rsp_send_internal(ctx, false, fmt, arg_ptr);
	va_end(arg_ptr);
}

void rsp_send_to(struct modem_pipe *pipe, const char *fmt, ...)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_ctx_from(pipe);
	va_list arg_ptr;

	if (!sm_at_ctx_check(ctx)) {
		LOG_ERR("Invalid context");
		return;
	}

	if (is_idle(ctx)) {
		flush_pipe_urcs(ctx);
	}

	va_start(arg_ptr, fmt);
	rsp_send_internal(ctx, false, fmt, arg_ptr);
	va_end(arg_ptr);
}

void urc_send(const char *fmt, ...)
{
	va_list arg_ptr;

	va_start(arg_ptr, fmt);
	rsp_send_internal(NULL, true, fmt, arg_ptr);
	va_end(arg_ptr);
}

void data_send(struct modem_pipe *pipe, const uint8_t *data, size_t len)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_ctx_from(pipe);

	if (!sm_at_ctx_check(ctx)) {
		return;
	}
	if (is_idle(ctx)) {
		flush_pipe_urcs(ctx);
	}

	/* Inbound app data. */
	if (sm_log_mode() >= SM_LOG_MODE_FULL) {
		LOG_HEXDUMP_DBG(data, MIN(HEXDUMP_LIMIT, len), "TX");
	} else {
		LOG_INF("TX: [%zu B redacted]", len);
	}

	sm_at_send_internal(ctx, data, len, false);
}

static uint16_t get_min_data_mode_idle_timeout_ms(void)
{
	uint16_t min_time_limit;

	if (sm_uart_baudrate == 0) {
		LOG_ERR("Baudrate not set");
		return 1000;
	}

	/* Calculate minimum time limit based on UART RX buffer size and baudrate.
	 * Each byte consists of 8 data bits, 1 start bit and 1 stop bit.
	 * We will wait this amount of time before emptying data mode buffer.
	 * This ensures that a possible datagram is not split into multiple sends due to
	 * inactivity timeout.
	 */
	min_time_limit =
		(uint32_t)CONFIG_SM_UART_RX_BUF_SIZE * (8 + 1 + 1) * 1000 / sm_uart_baudrate;
	min_time_limit += UART_RX_MARGIN_MS;

	return min_time_limit;
}

int enter_datamode(sm_datamode_handler_t handler, size_t data_len)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_current();

	if (handler == NULL || ctx->data_mode.handler != NULL ||
	    set_sm_mode(ctx, SM_DATA_MODE) == false) {
		LOG_ERR("Failed to enter data mode");
		return -EINVAL;
	}

	k_mutex_lock(&ctx->mutex_data, K_FOREVER);
	ring_buf_reset(&ctx->data_rb);
	k_mutex_unlock(&ctx->mutex_data);

	ctx->data_mode.handler = handler;
	ctx->data_mode.data_len = data_len;
	ctx->data_mode.terminator_mode = (data_len == 0);
	if (ctx->data_mode.time_limit == 0) {
		ctx->data_mode.time_limit = get_min_data_mode_idle_timeout_ms();
	}
	LOG_INF("Enter data mode");

	return 0;
}

bool in_datamode_ctx(struct sm_at_host_ctx *ctx)
{
	return (get_sm_mode(ctx) == SM_DATA_MODE);
}

bool in_datamode_pipe(struct modem_pipe *pipe)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_ctx_from(pipe);

	return in_datamode_ctx(ctx);
}

bool in_at_mode_ctx(struct sm_at_host_ctx *ctx)
{
	return (get_sm_mode(ctx) == SM_AT_COMMAND_MODE);
}

bool in_at_mode_pipe(struct modem_pipe *pipe)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_ctx_from(pipe);

	return ctx ? in_at_mode_ctx(ctx) : false;
}

bool is_idle_ctx(struct sm_at_host_ctx *ctx)
{
	return (sm_at_ctx_check(ctx) && in_at_mode_ctx(ctx) &&
		atomic_get(&ctx->executing_lock) == 0 &&
		k_timer_remaining_ticks(&ctx->idle_timer) == 0);
}

bool is_idle_pipe(struct modem_pipe *pipe)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_ctx_from(pipe);

	return ctx ? is_idle_ctx(ctx) : false;
}

bool is_open_pipe(struct modem_pipe *pipe)
{
	return pipe ? sm_pipe_is_open(pipe) : false;
}

bool is_open_ctx(struct sm_at_host_ctx *ctx)
{
	return ctx ? is_open_pipe(sm_at_host_get_pipe(ctx)) : false;
}

void exit_datamode_handler(struct sm_at_host_ctx *ctx, int result)
{
	if (set_sm_mode(ctx, SM_NULL_MODE)) {
		sm_at_host_set_current_ctx(ctx);

		/* Guard against re-entry: a handler callback may call
		 * exit_datamode_handler() itself before returning an error code.
		 */
		if (ctx->data_mode.handler) {
			const bool terminator_mode = ctx->data_mode.terminator_mode;
			sm_datamode_handler_t handler = ctx->data_mode.handler;

			ctx->data_mode.handler = NULL;
			ctx->data_mode.handler_result = result;
			handler(DATAMODE_EXIT, NULL, 0, SM_DATAMODE_FLAGS_EXIT_HANDLER);
			/* Keep data_len and terminator_mode: null_handler() uses them. */

			/* In terminator mode send the terminator string as an
			 * out-of-band error signal.  In counted mode the MCU already
			 * knows how many bytes to send and will receive #XDATAMODE at
			 * the expected byte boundary.
			 */
			if (terminator_mode) {
				rsp_send_to(sm_at_host_get_pipe(ctx),
					    "%s", CONFIG_SM_DATAMODE_TERMINATOR);
			}
		}

		sm_at_host_set_current_ctx(NULL);
	}
}

int sm_at_cb_wrapper(char *buf, size_t len, char *at_cmd, size_t filter_len, sm_at_callback *cb)
{
	int err;
	struct at_parser parser;
	size_t valid_count = 0;
	enum at_parser_cmd_type type;

	assert(cb);

	/* Reject partial-prefix false positives: the character immediately after the
	 * filter must be a valid continuation: '=' or '?' (separator for plain-name filters),
	 * ',' (additional arguments after a quoted sub-command, e.g. AT#XCARRIER="time",<val>),
	 * or '\0' (exact match — strchr searches up to and including the terminator).
	 * Any other character means the command name extends beyond the filter.
	 */
	if (!strchr("=?,", at_cmd[filter_len])) {
		return -EINVAL;
	}

	err = at_parser_init(&parser, at_cmd);
	if (err) {
		return err;
	}

	err = at_parser_cmd_count_get(&parser, &valid_count);
	if (err) {
		return err;
	}

	err = at_parser_cmd_type_get(&parser, &type);
	if (err) {
		return err;
	}

	err = cb(type, &parser, valid_count);
	if (!err) {
		err = at_cmd_custom_respond(buf, len, "OK\r\n");
		if (err) {
			LOG_ERR("Failed to set OK response: %d", err);
		}
	} else if (err > 0) {
		int at_cmd_err = err;

		/* Reconstruct 'ERROR', 'CME ERROR' and 'CMS ERROR' response from
		 * nrf_modem_at_cmd() return value, which is returned by some Serial Modem specific
		 * AT commands, such as AT#XSMS
		 */
		switch (nrf_modem_at_err_type(err)) {
		case NRF_MODEM_AT_CME_ERROR:
			err = at_cmd_custom_respond(buf, len, "+CME ERROR: %d\r\n",
						    nrf_modem_at_err(err));
			break;
		case NRF_MODEM_AT_CMS_ERROR:
			err = at_cmd_custom_respond(buf, len, "+CMS ERROR: %d\r\n",
						    nrf_modem_at_err(err));
			break;
		case NRF_MODEM_AT_ERROR:
		default:
			err = at_cmd_custom_respond(buf, len, "ERROR\r\n");
			break;
		}
		if (err) {
			LOG_ERR("Failed to set error response: %d", err);
		} else {
			/* Return the original error code from 'cb()' */
			err = at_cmd_err;
		}
	}

	return err;
}

static int at_host_power_off(bool shutting_down)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_current();
	int err = 0;
	struct modem_pipe *pipe = ctx ? atomic_ptr_get(&ctx->pipe) : NULL;

	if (shutting_down) {
		if (!pipe) {
			LOG_WRN("UART disable failed, no pipe");
		} else {
			err = modem_pipe_close(pipe, K_FOREVER);
		}
		if (err) {
			LOG_WRN("UART disable failed: %d", err);
		}
	}

	err = pm_device_action_run(sm_uart_dev, PM_DEVICE_ACTION_SUSPEND);
	if (err) {
		LOG_WRN("UART suspend failed: %d", err);
	}

	return err;
}

int sm_at_host_power_off(void)
{
	const int err = at_host_power_off(false);

	/* Write sync str to buffer so it is sent first when resuming, do not flush. */
	urc_send(SM_SYNC_STR);

	return err;
}

int sm_at_host_power_on(void)
{
	const int err = pm_device_action_run(sm_uart_dev, PM_DEVICE_ACTION_RESUME);

	if (err && err != -EALREADY) {
		LOG_ERR("UART resume failed: %d", err);
		return err;
	}

	return 0;
}

void sm_at_host_echo(bool enable)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_current();

	ctx->echo_enabled = enable;
	k_timer_stop(&ctx->idle_timer);
}

static void idle_timer_handler(struct k_timer *timer)
{
	struct sm_at_host_ctx *ctx = CONTAINER_OF(timer, struct sm_at_host_ctx, idle_timer);

	sm_at_host_event_notify(ctx, SM_EVENT_URC);
}

static void flush_pipe_urcs(struct sm_at_host_ctx *ctx)
{
	sys_snode_t *node;

	/* Flush global URCs, in case this is the target pipe */
	send_urcs(ctx);

	/* Flush channel specific URCs send by urc_send_to() */
	do {
		K_SPINLOCK(&sm_at_host_lock) {
			node = sys_slist_get(&ctx->buffered_urcs);
		}
		if (!node) {
			break;
		}
		struct urc_msg *msg = CONTAINER_OF(node, struct urc_msg, node);

		sm_at_host_pipe_tx_blocking(ctx, (uint8_t *)msg->urc, strlen(msg->urc));
		free(msg);
	} while (true);
}

static void idle_work(struct sm_at_host_ctx *ctx)
{
	/* Set as current context */
	sm_at_host_set_current_ctx(ctx);

	sys_snode_t *node;

	flush_pipe_urcs(ctx);

	do {
		K_SPINLOCK(&sm_at_host_lock) {
			node = sys_slist_get(&ctx->idle_work_list);
		}
		if (!node) {
			break;
		}
		struct k_work *work = CONTAINER_OF(node, struct k_work, node);

		/* Don't submit, just run directly, because we are already in right context */
		work->handler(work);
	} while (true);

	/* Clear current context */
	sm_at_host_set_current_ctx(NULL);
}

/**
 * @brief Initialize an AT host context structure.
 *
 * Common initialization logic for both first and additional instances.
 *
 * @param ctx Context to initialize
 * @param pipe Modem pipe to attach (can be NULL)
 * @return 0 on success, negative error code on failure
 */
static int sm_at_host_ctx_init(struct sm_at_host_ctx *ctx, struct modem_pipe *pipe)
{
	/* Initialize context structure */
	memset(ctx, 0, sizeof(*ctx));

	ctx->at_buf = malloc(AT_BUF_MIN_SIZE);
	if (!ctx->at_buf) {
		LOG_ERR("Failed to allocate %s", "AT command buffer");
		return -ENOMEM;
	}
	ctx->at_buf_size = AT_BUF_MIN_SIZE;

	/* Initialize mutexes */
	k_mutex_init(&ctx->mutex_data);
	k_event_init(&ctx->pipe_event);

	/* Initialize mode */
	ctx->at_mode = SM_AT_COMMAND_MODE;
	atomic_ptr_set(&ctx->pipe, pipe);

	/* Initialize work items and timers */
	k_work_init(&ctx->raw_send_scheduled_work, raw_send_scheduled);
	k_work_init(&ctx->rx_work, at_pipe_rx_work_fn);
	k_work_init(&ctx->poll_ctx.poll_work, sm_at_socket_poll_work_handler);
	k_work_init(&ctx->poll_ctx.idle_work, sm_at_socket_poll_idle_handler);
	k_timer_init(&ctx->data_inactivity_timer, inactivity_timer_handler, NULL);
	k_timer_init(&ctx->idle_timer, idle_timer_handler, NULL);
	sys_slist_init(&ctx->idle_work_list);
	sys_slist_init(&ctx->buffered_urcs);

	return 0;
}

static struct sm_at_host_ctx *sm_at_host_create(struct modem_pipe *pipe)
{
	struct sm_at_host_ctx *ctx;
	int err;

	if (!pipe) {
		LOG_ERR("Cannot create AT host without pipe");
		return NULL;
	}

	bool urcs_queued = !ring_buf_is_empty(&urc_buf);

	/* If the first instance already exists, and is
	 * not attached to any pipe, use it
	 */
	ctx = sm_at_host_get_urc_ctx();
	if (ctx && atomic_ptr_cas(&ctx->pipe, NULL, pipe)) {
		LOG_DBG("Reusing first AT host ctx=%p pipe=%p", (void *)ctx, (void *)pipe);
		atomic_set(&ctx->executing_lock, 0);
		modem_pipe_attach(pipe, at_pipe_event_handler, ctx);
		if (urcs_queued) {
			sm_at_host_event_notify(ctx, SM_EVENT_URC);
		}
		return ctx;
	}

	/* Allocate new instance from heap */
	ctx = malloc(sizeof(*ctx));
	if (!ctx) {
		LOG_ERR("Failed to allocate %s", "AT host context");
		return NULL;
	}

	/* Initialize the context */
	err = sm_at_host_ctx_init(ctx, pipe);
	if (err) {
		free(ctx);
		return NULL;
	}

	/* Add to instance list */
	K_SPINLOCK(&sm_at_host_lock) {
		sys_slist_append(&instance_list, &ctx->node);
	}

	modem_pipe_attach(pipe, at_pipe_event_handler, ctx);

	LOG_INF("Created AT host ctx=%p pipe=%p", (void *)ctx, (void *)pipe);
	return ctx;
}

static void send_urcs(struct sm_at_host_ctx *ctx)
{
	if (!ctx || (ctx != sm_at_host_get_urc_ctx() && !urc_mode_all_channels())) {
		/* URC CTX have changed, ignore this event */
		return;
	}

	/* Drains may be started from several threads. Serialize them so that the chunk buffer
	 * stays owned until the transmission finishes and URCs are sent in order.
	 */
	static K_MUTEX_DEFINE(urc_drain_mutex);
	static uint8_t urc_chunk[512];
	size_t len;

	k_mutex_lock(&urc_drain_mutex, K_FOREVER);

	while (true) {
		/* Dequeue under the lock, as producers may reset the buffer while we transmit. */
		K_SPINLOCK(&sm_at_host_lock) {
			len = ring_buf_get(&urc_buf, urc_chunk, sizeof(urc_chunk));
		}
		if (len == 0) {
			break;
		}

		int send = sm_at_host_pipe_tx_blocking(ctx, urc_chunk, len);

		if (send < len) {
			LOG_ERR("URC send failed: %d ctx=%p", send, (void *)ctx);
		}
	}

	k_mutex_unlock(&urc_drain_mutex);
}

static void sm_at_host_work_fn(struct k_work *work)
{
	struct sm_at_host_msg msg;

	while (k_msgq_get(&sm_at_host_msgq, &msg, K_NO_WAIT) == 0) {
		struct sm_at_host_ctx *ctx = sm_at_ctx_check(msg.ctx) ? msg.ctx : NULL;
		atomic_val_t events = msg.sm_event;

		if (ctx && events) {
			events |= atomic_clear(&ctx->event_pending);
		}

		switch (msg.pipe_event) {
		case SM_PIPE_EVENT_OPENED:
			if (ctx) {
				struct modem_pipe *current = atomic_ptr_get(&ctx->pipe);

				if (current && current != msg.pipe) {
					LOG_ERR("Pipe mismatch on ctx=%p pipe=%p event_pipe=%p",
						(void *)ctx, (void *)current, (void *)msg.pipe);
					break;
				}
				if (!atomic_ptr_cas(&ctx->pipe, NULL, msg.pipe)) {
					LOG_ERR("Ctx already attached ctx=%p pipe=%p event_pipe=%p",
						(void *)ctx, (void *)current, (void *)msg.pipe);
					break;
				}
				modem_pipe_attach(msg.pipe, at_pipe_event_handler, ctx);
				LOG_DBG("AT ctx %p reopened pipe %p", (void *)ctx,
					(void *)msg.pipe);
				break;
			}
			sm_at_host_create(msg.pipe);
			break;
		case SM_PIPE_EVENT_CLOSED:
			/* NOTE: If close event is pushed into message queue but not processed
			 * before context is attached to a new pipe, we need to ignore the event
			 */
			if (ctx) {
				if (atomic_ptr_cas(&ctx->pipe, NULL, (void *)0xdeadbeef)) {
					if (msg.pipe->user_data == ctx) {
						/* Detach, in case new user have not attached yet */
						LOG_DBG("Detached ctx from pipe %p",
							(void *)msg.pipe);
						modem_pipe_attach(msg.pipe, null_pipe_handler,
								  NULL);
					}
					sm_at_host_destroy(ctx);
				} else {
					LOG_DBG("Ignoring close: pipe=%p ctx=%p cur=%p",
						(void *)msg.pipe, (void *)ctx,
						(void *)atomic_ptr_get(&ctx->pipe));
				}
			} else {
				if (msg.pipe->callback == at_pipe_event_handler) {
					/* Detach, in case new user have not attached yet */
					modem_pipe_attach(msg.pipe, null_pipe_handler, NULL);
					LOG_DBG("Detached from pipe %p", (void *)msg.pipe);
				}
			}
			break;
		default:
			break;
		}

		if (events & (SM_EVENT_URC | SM_EVENT_AT_MODE)) {
			/* Don't interrupt AT command execution */
			if (is_idle(ctx)) {
				idle_work(ctx);
			} else  {
				check_idle_timer(ctx, false);
			}
		}
	}
}

void sm_at_host_queue_idle_work(struct modem_pipe *pipe, struct k_work *work)
{
	struct sm_at_host_ctx *ctx = sm_at_host_get_ctx_from(pipe);

	if (!ctx) {
		LOG_ERR("No ctx for pipe %p", (void *)pipe);
		return;
	}
	if (k_work_is_pending(work)) {
		LOG_ERR("Work %p already pending", (void *)work);
		return;
	}

	K_SPINLOCK(&sm_at_host_lock) {
		if (!sys_slist_find(&ctx->idle_work_list, &work->node, &(sys_snode_t *){0})) {
			sys_slist_append(&ctx->idle_work_list, &work->node);
		}
	}
	if (is_idle(ctx)) {
		sm_at_host_event_notify(ctx, SM_EVENT_URC);
	}
}

static int sm_at_host_destroy(struct sm_at_host_ctx *ctx)
{
	struct k_work_sync sync;

	if (!ctx) {
		return -EINVAL;
	}

	if (!sm_at_ctx_check(ctx)) {
		return -EINVAL;
	}

	if (current_ctx == ctx) {
		LOG_ERR("Cannot destroy current AT host context");
		return -EPERM;
	}

	/* Cannot destroy first instance */
	if (sys_slist_len(&instance_list) == 1) {
		LOG_DBG("Cannot destroy first AT host");
		/* Destroy the pipe reference so we don't send to a closed pipe */
		atomic_ptr_set(&ctx->pipe, NULL);
		return -EPERM;
	}

	/* Stop timers */
	k_timer_stop(&ctx->idle_timer);
	k_timer_stop(&ctx->data_inactivity_timer);
	k_work_cancel_sync(&ctx->rx_work, &sync);
	k_work_cancel_sync(&ctx->raw_send_scheduled_work, &sync);

	/* Remove from instance list and free buffered URCs */
	K_SPINLOCK(&sm_at_host_lock) {
		sys_snode_t *node;
		sys_snode_t *next;
		struct urc_msg *msg;

		sys_slist_find_and_remove(&instance_list, &ctx->node);
		SYS_SLIST_FOR_EACH_NODE_SAFE(&ctx->buffered_urcs, node, next) {
			msg = CONTAINER_OF(node, struct urc_msg, node);
			free(msg);
		}
	}

	LOG_INF("Destroyed AT host ctx=%p", (void *)ctx);

	/* Free the context */
	free(ctx->data_rb_buf);
	free(ctx->at_buf);
	free(ctx);

	return 0;
}

static int sm_at_host_init(void)
{
	struct modem_pipe *pipe = sm_uart_pipe_get();
	struct sm_at_host_ctx *ctx;
	int err;

	if (!pipe) {
		LOG_ERR("No UART pipe");
		return -ENODEV;
	}

	ctx = sm_at_host_create(pipe);
	if (!ctx) {
		LOG_ERR("Failed to create AT host context");
		return -ENOMEM;
	}

	/* Open the pipe */
	err = modem_pipe_open(pipe, K_FOREVER);
	if (err) {
		LOG_ERR("Failed to open AT pipe: %d", err);
		modem_pipe_release(pipe);
		sm_at_host_destroy(ctx);
		return err;
	}

	LOG_INF("AT host init done");
	return 0;
}
SYS_INIT(sm_at_host_init, APPLICATION, 0);

SM_AT_CMD_CUSTOM(xdatactrl, "AT#XDATACTRL", handle_at_datactrl);
STATIC int handle_at_datactrl(enum at_parser_cmd_type cmd_type, struct at_parser *parser, uint32_t)
{
	int ret = 0;
	uint16_t min_time_limit = get_min_data_mode_idle_timeout_ms();
	uint16_t time_limit;
	struct sm_at_host_ctx *ctx = sm_at_host_get_current();

	switch (cmd_type) {
	case AT_PARSER_CMD_TYPE_SET:
		ret = at_parser_num_get(parser, 1, &time_limit);
		if (ret) {
			return ret;
		}
		if (time_limit < min_time_limit) {
			LOG_ERR("Invalid time_limit val=%d min=%d", time_limit, min_time_limit);
			return -EINVAL;
		}
		ctx->data_mode.time_limit = time_limit;
		break;

	case AT_PARSER_CMD_TYPE_READ:
		rsp_send("\r\n#XDATACTRL: %d,%d\r\n", ctx->data_mode.time_limit, min_time_limit);
		break;

	case AT_PARSER_CMD_TYPE_TEST:
		rsp_send("\r\n#XDATACTRL=<time_limit>\r\n");
		break;

	default:
		break;
	}

	return ret;
}

#if defined(CONFIG_SM_CMUX)

SM_AT_CMD_CUSTOM(xcmuxurc, "AT#XCMUXURC", handle_at_xcmuxurc);
STATIC int handle_at_xcmuxurc(enum at_parser_cmd_type cmd_type, struct at_parser *parser, uint32_t)
{	int ret = 0;
	uint16_t channel;

	switch (cmd_type) {
	case AT_PARSER_CMD_TYPE_SET:
		ret = at_parser_num_get(parser, 1, &channel);
		if (ret) {
			return ret;
		}
		if (channel > CONFIG_SM_CMUX_CHANNEL_COUNT && channel != URC_ALL_CHANNELS) {
			return -EINVAL;
		}
		struct sm_at_host_ctx *previous = sm_at_host_get_urc_ctx();
		urc_channel = channel;
		/* Retrigger, in case we have buffered URCs while pipe changed */
		check_idle_timer(urc_mode_all_channels() ? previous : sm_at_host_get_urc_ctx(),
				 false);
		break;
	case AT_PARSER_CMD_TYPE_READ:
		rsp_send("\r\n#XCMUXURC: %d\r\n", urc_channel);
		break;
	case AT_PARSER_CMD_TYPE_TEST:
		rsp_send("\r\n#XCMUXURC=<channel>\r\n");
		break;
	default:
		break;
	}
	return ret;
}
#endif /* CONFIG_SM_CMUX */
