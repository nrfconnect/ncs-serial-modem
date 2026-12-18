/*
 * Copyright (c) 2020 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <zephyr/logging/log.h>
#include <zephyr/kernel.h>
#include <stdlib.h>
#include <zephyr/net/mqtt.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/tls_credentials.h>
#include <zephyr/net/socket_ncs.h>
#include "sm_util.h"
#include "sm_at_host.h"

LOG_MODULE_REGISTER(sm_mqtt, CONFIG_SM_LOG_LEVEL);

/* At most 255: the topic alias table stores topic lengths in uint8_t. */
#define MQTT_MAX_TOPIC_LEN	128
#define MQTT_MAX_CID_LEN	64
#define MQTT_MAX_WILL_MSG_LEN   128

#define SM_DEFAULT_CID		"sm_default_client_id"

/* Initial value of clean session flag is done this way also in MQTT library.*/
#define MQTT_CLEAN_SESSION_INIT (IS_ENABLED(CONFIG_MQTT_CLEAN_SESSION) ? 1U : 0U)

#define SM_MQTT_VERSION_DEFAULT MQTT_VERSION_3_1_1

/* MQTT 5.0 section 2.4: reason codes from 0x80 indicate failure. */
#define SM_MQTT_REASON_CODE_FAILURE 0x80

/* Largest Remaining Length of a packet: a Variable Byte Integer has at most four bytes with
 * seven value bits each, 2^28 - 1 (MQTT 5.0 section 1.5.5, MQTT 3.1.1 section 2.2.3).
 */
#define SM_MQTT_REMAINING_LENGTH_MAX 268435455U

/* Sizes of MQTT packet fields, for the Maximum Packet Size checks (MQTT 5.0 section 1.5). */
#define SM_MQTT_CONTROL_BYTE_LEN 1 /* Packet type and flags of the Fixed Header */
#define SM_MQTT_PACKET_ID_LEN    2 /* Two Byte Integer */
#define SM_MQTT_STR_LEN_LEN      2 /* Length prefix of a UTF-8 string or binary data */
#define SM_MQTT_PROP_ID_LEN      1 /* Property identifier */
#define SM_MQTT_SUB_OPTIONS_LEN  1 /* Subscription options of a SUBSCRIBE topic */
#define SM_MQTT_VBI_VALUE_BITS   7 /* Value bits in each byte of a Variable Byte Integer */

/* Smallest usable Maximum Packet Size. The largest fixed-size packets that the client sends,
 * acknowledgments with a packet identifier and DISCONNECT with a reason code, take 4 bytes.
 * Other packets are checked when they are sent.
 */
#define SM_MQTT_PACKET_SIZE_MIN 4

/* A hexadecimal string has two digits for each byte. */
#define SM_HEX_DIGITS_PER_BYTE 2

/* Expiry and delay intervals that the host sets are limited to INT32_MAX seconds, about
 * 68 years.
 * A Session Expiry Interval of UINT32_MAX does not expire (MQTT 5.0 section 3.1.2.11.2), and
 * the AT interface uses -1 for it.
 */
#define SM_MQTT_INTERVAL_MAX INT32_MAX
#define SM_MQTT_EXPIRY_NEVER -1

/* Number of outgoing topic aliases; 0 compiles the alias code out. */
#if defined(CONFIG_MQTT_VERSION_5_0) && defined(CONFIG_SM_MQTTC_TOPIC_ALIAS_MAX)
#define SM_MQTT_TOPIC_ALIASES CONFIG_SM_MQTTC_TOPIC_ALIAS_MAX
#else
#define SM_MQTT_TOPIC_ALIASES 0
#endif

#if defined(CONFIG_MQTT_VERSION_5_0)
/* MQTT 5.0 property identifiers, used as <type> in #XMQTTPUBPROP and #XMQTTMSGPROP. */
enum sm_mqtt_prop_type {
	SM_MQTT_PROP_CLEAR = 0x00, /* #XMQTTPUBPROP only: clear all properties */
	SM_MQTT_PROP_PAYLOAD_FORMAT = 0x01,
	SM_MQTT_PROP_CONTENT_TYPE = 0x03,
	SM_MQTT_PROP_RESPONSE_TOPIC = 0x08,
	SM_MQTT_PROP_CORRELATION_DATA = 0x09,
	SM_MQTT_PROP_USER = 0x26,
};

/* Payload Format Indicator values (MQTT 5.0 section 3.3.2.3.2). */
#define SM_MQTT_PAYLOAD_FORMAT_UTF8 1
#endif

/**@brief MQTT client operations. */
enum sm_mqttcon_operation {
	MQTTC_DISCONNECT,
	MQTTC_CONNECT,
	MQTTC_CONNECT6,
};

/**@brief MQTT subscribe operations. */
enum sm_mqttsub_operation {
	AT_MQTTSUB_UNSUB,
	AT_MQTTSUB_SUB
};
/* All ctx access is lock-free because every user runs on sm_work_q and is thus serialized:
 * AT command handlers, mqtt_poll_work and mqtt_keepalive_work.
 */
static struct sm_mqtt_ctx {
	int family; /* Socket address family */

	bool connected;
	bool disconnect_requested;
	/* An AT#XMQTTPUB payload is being collected in data mode, possibly on another CMUX
	 * channel. Its publication state is shared, so other publish and connect commands
	 * return -EBUSY until data mode ends.
	 */
	bool pub_datamode;
	struct mqtt_utf8 username;
	struct mqtt_utf8 password;
	sec_tag_t sec_tag;
	bool session_cache; /* TLS session cache for resumption, only with sec_tag */
	union {
		struct sockaddr_in  broker;
		struct sockaddr_in6 broker6;
	};
	struct modem_pipe *pipe;
	/* Incoming PUBLISH state: valid from mqtt_input() return until drain completes */
	size_t publish_payload_remaining;
	size_t rx_topic_len; /* > 0 until the #XMQTTMSG header is sent */
	int protocol_error;
#if defined(CONFIG_MQTT_VERSION_5_0)
	bool msg_prop_report; /* AT#XMQTTMSGPROP: report properties of incoming messages */
	uint32_t maximum_packet_size;
	uint16_t receive_maximum;
	uint8_t maximum_qos;
	bool retain_available;
	bool wildcard_sub_available;
	bool shared_sub_available;
#if SM_MQTT_TOPIC_ALIASES > 0
	uint16_t topic_alias_max; /* Usable outgoing aliases: local and broker limit */
#endif /* SM_MQTT_TOPIC_ALIASES > 0 */
#endif /* CONFIG_MQTT_VERSION_5_0 */
} ctx;

static uint16_t mqtt_broker_port;
static uint16_t mqtt_configured_keepalive;
static char mqtt_clientid[MQTT_MAX_CID_LEN + 1];

/* Will set with AT#XMQTTWILL, followed by its topic and message. */
struct mqtt_will {
	struct mqtt_topic topic;
	struct mqtt_utf8 message;
	uint32_t delay;  /* MQTT 5.0 Will Delay Interval */
	uint32_t expiry; /* MQTT 5.0 Message Expiry Interval */
	uint8_t retain;
	uint8_t data[];
};
static struct mqtt_will *mqtt_will;

#if defined(CONFIG_MQTT_VERSION_5_0)
/* Packet identifier in use by an unacknowledged QoS 1/2 PUBLISH, SUBSCRIBE or UNSUBSCRIBE. */
struct mqtt_inflight {
	struct mqtt_inflight *next;
	uint16_t message_id;
	uint8_t ack_evt; /* enum mqtt_evt_type that completes the exchange */
};
#endif

struct mqtt_conn {
	uint8_t rx[CONFIG_SM_MQTTC_MESSAGE_BUFFER_LEN];
	uint8_t tx[CONFIG_SM_MQTTC_MESSAGE_BUFFER_LEN];
	/* Holds an incoming topic, which fits the receive buffer, and then payload chunks. */
	uint8_t payload_drain[CONFIG_SM_MQTTC_MESSAGE_BUFFER_LEN];
	uint8_t pub_topic[MQTT_MAX_TOPIC_LEN];
	char broker_url[SM_MAX_DNS_LEN + 1];
	char username[SM_MAX_USERNAME + 1];
	char password[SM_MAX_PASSWORD + 1];
	struct mqtt_publish_param pub_param;
	uint16_t message_id; /* Last assigned packet identifier */
#if defined(CONFIG_MQTT_VERSION_5_0)
	struct mqtt_inflight *inflight;
	uint16_t inflight_count; /* QoS 1/2 PUBLISH entries, for Receive Maximum */
	/* Values of the properties in pub_param.prop that AT#XMQTTPUBPROP set */
	uint8_t pub_prop_buf[CONFIG_SM_MQTTC_PUB_PROP_BUF_SIZE];
	uint16_t pub_prop_used;
	/* Incoming PUBLISH, for its properties. They point to rx, which keeps them until
	 * the next mqtt_input() call, after the header is sent.
	 */
	struct mqtt_publish_param rx_publish;
#if SM_MQTT_TOPIC_ALIASES > 0
	/* Outgoing aliases in assignment order; alias N is aliases[N - 1]. */
	struct {
		uint8_t topic[MQTT_MAX_TOPIC_LEN];
		uint8_t len; /* 0 while unassigned */
	} aliases[SM_MQTT_TOPIC_ALIASES];
	uint16_t alias_new; /* Alias that pub_param assigns, recorded once sent */
#endif /* SM_MQTT_TOPIC_ALIASES > 0 */
#endif /* CONFIG_MQTT_VERSION_5_0 */
};
static struct mqtt_conn *mqtt_conn;
#if defined(CONFIG_MQTT_VERSION_5_0)
BUILD_ASSERT(CONFIG_SM_MQTTC_PUB_PROP_BUF_SIZE <= UINT16_MAX);
#endif

/* The mqtt client struct */
static struct mqtt_client client;

#if defined(CONFIG_MQTT_VERSION_5_0)
static struct mqtt_inflight *mqtt_inflight_find(uint16_t message_id)
{
	if (mqtt_conn == NULL) {
		return NULL;
	}
	for (struct mqtt_inflight *item = mqtt_conn->inflight; item != NULL; item = item->next) {
		if (item->message_id == message_id) {
			return item;
		}
	}
	return NULL;
}

/* A QoS 1 publication waits for PUBACK, and a QoS 2 publication for PUBREC and then PUBCOMP. */
static bool mqtt_inflight_is_publish(uint8_t ack_evt)
{
	return ack_evt == MQTT_EVT_PUBACK || ack_evt == MQTT_EVT_PUBREC ||
	       ack_evt == MQTT_EVT_PUBCOMP;
}

static int mqtt_inflight_add(uint16_t message_id, uint8_t ack_evt)
{
	struct mqtt_inflight *item = malloc(sizeof(*item));

	if (item == NULL) {
		return -ENOMEM;
	}
	*item = (struct mqtt_inflight){
		.next = mqtt_conn->inflight,
		.message_id = message_id,
		.ack_evt = ack_evt,
	};
	mqtt_conn->inflight = item;
	if (mqtt_inflight_is_publish(ack_evt)) {
		mqtt_conn->inflight_count++;
	}
	return 0;
}

static void mqtt_inflight_remove(uint16_t message_id)
{
	if (mqtt_conn == NULL) {
		return;
	}
	struct mqtt_inflight **link = &mqtt_conn->inflight;

	while (*link != NULL) {
		struct mqtt_inflight *item = *link;

		if (item->message_id == message_id) {
			*link = item->next;
			if (mqtt_inflight_is_publish(item->ack_evt)) {
				mqtt_conn->inflight_count--;
			}
			free(item);
			return;
		}
		link = &item->next;
	}
}

/* Release the packet identifier if ack_evt is the one its exchange is waiting for. */
static void mqtt_inflight_ack(uint16_t message_id, uint8_t ack_evt)
{
	if (client.protocol_version != MQTT_VERSION_5_0) {
		return;
	}
	struct mqtt_inflight *item = mqtt_inflight_find(message_id);

	if (item != NULL && item->ack_evt == ack_evt) {
		mqtt_inflight_remove(message_id);
	}
}
#endif

/* SUBSCRIBE, UNSUBSCRIBE and QoS 1/2 PUBLISH share one packet identifier space from 1 to 65535
 * (MQTT 3.1.1 section 2.3.1, MQTT 5.0 section 2.2.1). Returns an identifier not in use by an
 * MQTT 5.0 exchange.
 */
STATIC int mqtt_message_id_next(void)
{
	for (uint16_t attempts = 0; attempts < UINT16_MAX; attempts++) {
		mqtt_conn->message_id++;
		if (mqtt_conn->message_id == 0) {
			mqtt_conn->message_id = 1;
		}
#if defined(CONFIG_MQTT_VERSION_5_0)
		if (client.protocol_version == MQTT_VERSION_5_0 &&
		    mqtt_inflight_find(mqtt_conn->message_id) != NULL) {
			continue;
		}
#endif
		return mqtt_conn->message_id;
	}
	/* Unreachable in practice: memory runs out long before 65535 exchanges are in flight. */
	return -EAGAIN;
}

#if defined(CONFIG_MQTT_VERSION_5_0)

/* Defaults for the limits a CONNACK can set: they apply when a property is absent. */
static void mqtt_server_limits_reset(void)
{
	ctx.maximum_packet_size = UINT32_MAX;
	ctx.receive_maximum = UINT16_MAX;
	ctx.maximum_qos = MQTT_QOS_2_EXACTLY_ONCE;
	ctx.retain_available = true;
	ctx.wildcard_sub_available = true;
	ctx.shared_sub_available = true;
#if SM_MQTT_TOPIC_ALIASES > 0
	ctx.topic_alias_max = 0;
#endif
}

#if SM_MQTT_TOPIC_ALIASES > 0
/* Initialize the aliases of a new connection from its CONNACK. Aliases are valid for one
 * network connection.
 */
static void mqtt_alias_init(const struct mqtt_connack_param *connack)
{
	if (mqtt_conn != NULL) {
		memset(mqtt_conn->aliases, 0, sizeof(mqtt_conn->aliases));
		mqtt_conn->alias_new = 0;
	}
	if (connack->prop.rx.has_topic_alias_maximum) {
		ctx.topic_alias_max = MIN(connack->prop.topic_alias_maximum, SM_MQTT_TOPIC_ALIASES);
	}
}

/* Use the alias of a known topic, or assign the next free alias. Without a free alias,
 * the topic is sent in full. Called after pub_param holds the full topic.
 */
static void mqtt_alias_select(void)
{
	struct mqtt_publish_param *param = &mqtt_conn->pub_param;
	const uint8_t *topic = param->message.topic.topic.utf8;
	size_t len = param->message.topic.topic.size;

	param->prop.topic_alias = 0;
	mqtt_conn->alias_new = 0;
	if (client.protocol_version != MQTT_VERSION_5_0 || len == 0) {
		return;
	}
	for (uint16_t i = 0; i < ctx.topic_alias_max; i++) {
		if (mqtt_conn->aliases[i].len == 0) {
			/* Aliases are assigned in order, so later ones are free too. */
			mqtt_conn->alias_new = i + 1;
			param->prop.topic_alias = i + 1;
			return;
		}
		if (mqtt_conn->aliases[i].len == len &&
		    memcmp(mqtt_conn->aliases[i].topic, topic, len) == 0) {
			param->prop.topic_alias = i + 1;
			param->message.topic.topic.size = 0;
			return;
		}
	}
}

/* Record an assigned alias once the PUBLISH that carries its topic was sent. */
static void mqtt_alias_commit(void)
{
	const struct mqtt_utf8 *topic = &mqtt_conn->pub_param.message.topic.topic;
	uint16_t alias = mqtt_conn->alias_new;

	if (alias == 0) {
		return;
	}
	mqtt_conn->aliases[alias - 1].len = topic->size;
	memcpy(mqtt_conn->aliases[alias - 1].topic, topic->utf8, topic->size);
	mqtt_conn->alias_new = 0;
	LOG_DBG("MQTT topic alias %u assigned", alias);
}
#endif /* SM_MQTT_TOPIC_ALIASES > 0 */
#endif /* CONFIG_MQTT_VERSION_5_0 */

/* Encoded length of a Variable Byte Integer (MQTT 5.0 section 1.5.5). */
static size_t mqtt_vbi_len(size_t value)
{
	size_t len = 0;

	do {
		len++;
		value >>= SM_MQTT_VBI_VALUE_BITS;
	} while (value != 0);
	return len;
}

/* Check an outgoing packet against the broker's Maximum Packet Size. Remaining Length excludes
 * the control byte and its own variable-width encoding.
 * The MQTT library sends a DISCONNECT on its own when it detects a protocol error, and that
 * packet bypasses this check. Covering it would need a library change.
 */
STATIC int mqtt_check_packet_size(size_t remaining)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	if (client.protocol_version != MQTT_VERSION_5_0) {
		return 0;
	}
	if (remaining <= SM_MQTT_REMAINING_LENGTH_MAX) {
		size_t packet_size = SM_MQTT_CONTROL_BYTE_LEN + mqtt_vbi_len(remaining) + remaining;

		if (packet_size <= ctx.maximum_packet_size) {
			return 0;
		}
	}
	LOG_ERR("MQTT packet too large: remaining=%zu, maximum=%u", remaining,
		ctx.maximum_packet_size);
	return -EMSGSIZE;
#else
	ARG_UNUSED(remaining);
#endif
	return 0;
}

#if defined(CONFIG_MQTT_VERSION_5_0)
/* Send a #XMQTTMSGPROP notification with a string value. Strings are not escaped. */
static void mqtt_msg_prop_str_send(uint8_t type, const struct mqtt_utf8 *value)
{
	rsp_send_to(ctx.pipe, "\r\n#XMQTTMSGPROP: %u,\"%.*s\"\r\n", type, (int)value->size,
		    value->utf8);
}

/* Send the Correlation Data as a hexadecimal string, converted in chunks. */
static void mqtt_msg_prop_hex_send(const struct mqtt_binstr *value)
{
	char hex[65];
	size_t done = 0;

	rsp_send_to(ctx.pipe, "\r\n#XMQTTMSGPROP: %u,\"", SM_MQTT_PROP_CORRELATION_DATA);
	while (done < value->len) {
		size_t n = MIN((sizeof(hex) - 1) / SM_HEX_DIGITS_PER_BYTE, value->len - done);

		data_send(ctx.pipe, hex, bin2hex(value->data + done, n, hex, sizeof(hex)));
		done += n;
	}
	data_send(ctx.pipe, "\"\r\n", 3);
}

/* Send the reported properties of the incoming PUBLISH ahead of its #XMQTTMSG header. */
static void mqtt_msg_props_send(void)
{
	const struct mqtt_publish_param *param = &mqtt_conn->rx_publish;

	if (!ctx.msg_prop_report) {
		return;
	}
	if (param->prop.rx.has_payload_format_indicator) {
		rsp_send_to(ctx.pipe, "\r\n#XMQTTMSGPROP: %u,%u\r\n", SM_MQTT_PROP_PAYLOAD_FORMAT,
			    param->prop.payload_format_indicator);
	}
	if (param->prop.rx.has_content_type) {
		mqtt_msg_prop_str_send(SM_MQTT_PROP_CONTENT_TYPE, &param->prop.content_type);
	}
	if (param->prop.rx.has_response_topic) {
		mqtt_msg_prop_str_send(SM_MQTT_PROP_RESPONSE_TOPIC, &param->prop.response_topic);
	}
	if (param->prop.rx.has_correlation_data) {
		mqtt_msg_prop_hex_send(&param->prop.correlation_data);
	}
	/* The library fills user properties from the start of the array. */
	for (size_t i = 0; param->prop.rx.has_user_prop && i < ARRAY_SIZE(param->prop.user_prop) &&
			   param->prop.user_prop[i].name.utf8 != NULL;
	     i++) {
		const struct mqtt_utf8_pair *user = &param->prop.user_prop[i];

		rsp_send_to(ctx.pipe, "\r\n#XMQTTMSGPROP: %u,\"%.*s\",\"%.*s\"\r\n",
			    SM_MQTT_PROP_USER, (int)user->name.size, user->name.utf8,
			    (int)user->value.size, user->value.utf8);
	}
}
#endif

/**@brief Function to handle received publish event.
 */
static void handle_mqtt_publish_evt(const struct mqtt_evt *evt)
{
	uint8_t qos = evt->param.publish.message.topic.qos;
	int err = 0;

	/* Send QoS acknowledgments */
	if (qos == MQTT_QOS_1_AT_LEAST_ONCE) {
		const struct mqtt_puback_param ack = {
			.message_id = evt->param.publish.message_id
		};

		err = mqtt_publish_qos1_ack(&client, &ack);
		if (err) {
			LOG_ERR("QoS1 ack failed: %d", err);
		}
	} else if (qos == MQTT_QOS_2_EXACTLY_ONCE) {
		const struct mqtt_pubrec_param ack = {
			.message_id = evt->param.publish.message_id
		};

		err = mqtt_publish_qos2_receive(&client, &ack);
		if (err) {
			LOG_ERR("QoS2 receive failed: %d", err);
		}
	}

	/* Incoming QoS 2 packet identifiers are not tracked, so a redelivered message can be
	 * forwarded twice. This deviates from MQTT v3.1.1 and v5.0.
	 */

	/* Copy topic into payload_drain now; the next mqtt_input() call reuses rx_buf.
	 * payload_drain is not used for draining until after the topic has been forwarded.
	 * The library rejects topics that do not fit its receive buffer, so the topic fits.
	 */
	ctx.rx_topic_len =
		MIN(evt->param.publish.message.topic.topic.size, sizeof(mqtt_conn->payload_drain));
	memcpy(mqtt_conn->payload_drain, evt->param.publish.message.topic.topic.utf8,
	       ctx.rx_topic_len);
	ctx.publish_payload_remaining = evt->param.publish.message.payload.len;
#if defined(CONFIG_MQTT_VERSION_5_0)
	/* For MQTT 3.1.1, rx_publish stays zeroed from the allocation of the connection. */
	if (client.protocol_version == MQTT_VERSION_5_0) {
		mqtt_conn->rx_publish = evt->param.publish;
	}
#endif
}

/* Drain as much publish payload as is available without blocking.
 * Returns 0 when complete, -EAGAIN when more data is needed.
 */
static int drain_publish_payload(struct mqtt_client *const c)
{
	while (ctx.publish_payload_remaining > 0) {
		int ret = mqtt_read_publish_payload(c, mqtt_conn->payload_drain,
					     sizeof(mqtt_conn->payload_drain));

		if (ret == -EAGAIN) {
			return -EAGAIN;
		}
		if (ret <= 0) {
			break;
		}
		data_send(ctx.pipe, mqtt_conn->payload_drain, ret);
		ctx.publish_payload_remaining -= ret;
	}

	ctx.publish_payload_remaining = 0;
	return 0;
}

static void mqtt_msg_header_send(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	if (mqtt_conn->rx_publish.prop.rx.has_message_expiry_interval) {
		rsp_send_to(ctx.pipe, "\r\n#XMQTTMSG: %zu,%zu,%u\r\n", ctx.rx_topic_len,
			    ctx.publish_payload_remaining,
			    mqtt_conn->rx_publish.prop.message_expiry_interval);
		return;
	}
#endif
	rsp_send_to(ctx.pipe, "\r\n#XMQTTMSG: %zu,%zu\r\n", ctx.rx_topic_len,
		    ctx.publish_payload_remaining);
}

/* Event-specific MQTT 5.0 detail, or -1 when there is none to report. */
static int mqtt_evt_detail(const struct mqtt_evt *evt)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	const struct mqtt_binstr *codes;

	if (client.protocol_version != MQTT_VERSION_5_0 || evt->result != 0) {
		return -1;
	}

	/* The ack parameter structs of each group start with the same members, so they can
	 * be read through the first one (C11 6.5.2.3).
	 */
	switch (evt->type) {
	case MQTT_EVT_CONNACK:
		return evt->param.connack.session_present_flag != 0;
	case MQTT_EVT_PUBACK:
	case MQTT_EVT_PUBREC:
	case MQTT_EVT_PUBREL:
	case MQTT_EVT_PUBCOMP:
		return evt->param.puback.reason_code;
	case MQTT_EVT_SUBACK:
	case MQTT_EVT_UNSUBACK:
		/* AT#XMQTTSUB and AT#XMQTTUNSUB take one topic, so there is one reason code. */
		codes = &evt->param.suback.return_codes;
		return codes->len == 0 ? -1 : codes->data[0];
	default:
		return -1;
	}
#else
	ARG_UNUSED(evt);
	return -1;
#endif
}

/* AT form of a Session Expiry Interval. A broker can return any 32-bit value, and values above
 * SM_MQTT_INTERVAL_MAX, including UINT32_MAX, are reported as not expiring.
 */
static int32_t mqtt_session_expiry_at(uint32_t expiry)
{
	return expiry > SM_MQTT_INTERVAL_MAX ? SM_MQTT_EXPIRY_NEVER : (int32_t)expiry;
}

/* Get the Session Expiry Interval of a CONNACK. The broker's value replaces the requested
 * one (MQTT 5.0 section 3.2.2.3.2).
 */
static bool mqtt_connack_expiry(const struct mqtt_evt *evt, uint32_t *expiry)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	if (evt->type == MQTT_EVT_CONNACK &&
	    evt->param.connack.prop.rx.has_session_expiry_interval) {
		*expiry = evt->param.connack.prop.session_expiry_interval;
		return true;
	}
#else
	ARG_UNUSED(evt);
	ARG_UNUSED(expiry);
#endif
	return false;
}

#if defined(CONFIG_MQTT_VERSION_5_0)
/* Apply the server limits and capabilities of a successful MQTT 5.0 CONNACK. */
static void mqtt_connack_apply(const struct mqtt_connack_param *connack)
{
	mqtt_server_limits_reset();
#if SM_MQTT_TOPIC_ALIASES > 0
	mqtt_alias_init(connack);
#endif
	if (connack->prop.rx.has_receive_maximum) {
		ctx.receive_maximum = connack->prop.receive_maximum;
		if (ctx.receive_maximum == 0) {
			LOG_ERR("Invalid MQTT receive maximum: 0");
			ctx.protocol_error = -EBADMSG;
		}
	}
	if (connack->prop.rx.has_maximum_qos) {
		ctx.maximum_qos = connack->prop.maximum_qos;
	}
	if (connack->prop.rx.has_retain_available) {
		ctx.retain_available = connack->prop.retain_available != 0;
	}
	if (connack->prop.rx.has_wildcard_sub_available) {
		ctx.wildcard_sub_available = connack->prop.wildcard_sub_available != 0;
	}
	if (connack->prop.rx.has_shared_sub_available) {
		ctx.shared_sub_available = connack->prop.shared_sub_available != 0;
	}
	if (connack->prop.rx.has_maximum_packet_size) {
		ctx.maximum_packet_size = connack->prop.maximum_packet_size;
		if (ctx.maximum_packet_size < SM_MQTT_PACKET_SIZE_MIN) {
			LOG_ERR("Unusable MQTT maximum packet size: %u", ctx.maximum_packet_size);
			ctx.protocol_error = -EMSGSIZE;
		}
	}
	if (connack->prop.rx.has_server_keep_alive) {
		client.keepalive = connack->prop.server_keep_alive;
		LOG_INF("MQTT server keep alive: %u", client.keepalive);
	}
}
#endif

/**@brief MQTT client event handler
 */
void mqtt_evt_handler(struct mqtt_client *const c, const struct mqtt_evt *evt)
{
	int ret;
	int detail;

	ret = evt->result;
	if (ret == 0 && evt->type >= MQTT_EVT_PUBACK && evt->type <= MQTT_EVT_UNSUBACK) {
		/* message_id is the first member of every ack parameter struct (C11 6.5.2.3). */
		LOG_DBG("MQTT ack type=%d id=%u", evt->type, evt->param.puback.message_id);
	}

	switch (evt->type) {
	case MQTT_EVT_CONNACK:
		if (evt->result != 0) {
			ctx.connected = false;
		}
#if defined(CONFIG_MQTT_VERSION_5_0)
		if (evt->result == 0 && client.protocol_version == MQTT_VERSION_5_0) {
			mqtt_connack_apply(&evt->param.connack);
		}
#endif
		break;

	case MQTT_EVT_DISCONNECT:
		ctx.connected = false;
		break;

	case MQTT_EVT_PUBLISH:
		handle_mqtt_publish_evt(evt);
		break;

#if defined(CONFIG_MQTT_VERSION_5_0)
	case MQTT_EVT_PUBACK:
	case MQTT_EVT_PUBCOMP:
	case MQTT_EVT_SUBACK:
	case MQTT_EVT_UNSUBACK:
		if (evt->result == 0) {
			/* message_id is the first member of every ack parameter struct. */
			mqtt_inflight_ack(evt->param.puback.message_id, evt->type);
		}
		break;
#endif

	case MQTT_EVT_PUBREC:
		if (evt->result != 0) {
			break;
		}
#if defined(CONFIG_MQTT_VERSION_5_0)
		/* MQTT 5.0 section 4.3.3: no PUBREL after a PUBREC failure reason code. */
		if (evt->param.pubrec.reason_code >= SM_MQTT_REASON_CODE_FAILURE) {
			mqtt_inflight_ack(evt->param.pubrec.message_id, MQTT_EVT_PUBREC);
			break;
		}
#endif
		{
			struct mqtt_pubrel_param param = {.message_id =
								  evt->param.pubrec.message_id};
			ret = mqtt_publish_qos2_release(&client, &param);
#if defined(CONFIG_MQTT_VERSION_5_0)
			if (ret == 0 && client.protocol_version == MQTT_VERSION_5_0) {
				struct mqtt_inflight *item =
					mqtt_inflight_find(evt->param.pubrec.message_id);

				if (item != NULL && (item->ack_evt == MQTT_EVT_PUBREC ||
						     item->ack_evt == MQTT_EVT_PUBCOMP)) {
					item->ack_evt = MQTT_EVT_PUBCOMP;
				}
			}
#endif
		}
		break;

	case MQTT_EVT_PUBREL:
		if (evt->result != 0) {
			break;
		}
		{
			struct mqtt_pubcomp_param param = {.message_id =
								   evt->param.pubrel.message_id};
			ret = mqtt_publish_qos2_complete(&client, &param);
		}
		break;

	default:
		break;
	}

	/* #XMQTTEVT for MQTT_EVT_PUBLISH is sent after the payload in mqtt_poll_work_handler.
	 * It cannot be buffered here via urc_send_to: sm_at_host_lock() flushes pending URCs,
	 * which would place it ahead of the #XMQTTMSG header and payload.
	 */
	if (evt->type != MQTT_EVT_PUBLISH) {
		uint32_t expiry;

		/* Local errors are reported as -1. Positive values are broker codes. */
		if (ret < 0) {
			LOG_WRN("MQTT event %d failed: %d", evt->type, ret);
			ret = -1;
		}
		detail = mqtt_evt_detail(evt);
		if (detail >= 0 && mqtt_connack_expiry(evt, &expiry)) {
			urc_send_to(ctx.pipe, "\r\n#XMQTTEVT: %d,%d,%d,%d\r\n", evt->type, ret,
				    detail, mqtt_session_expiry_at(expiry));
		} else if (detail >= 0) {
			urc_send_to(ctx.pipe, "\r\n#XMQTTEVT: %d,%d,%d\r\n", evt->type, ret,
				    detail);
		} else {
			urc_send_to(ctx.pipe, "\r\n#XMQTTEVT: %d,%d\r\n", evt->type, ret);
		}
	}
}

static void mqtt_poll_work_handler(struct k_work *work);
static void mqtt_keepalive_work_handler(struct k_work *work);
static void mqtt_poll_cb(const struct socket_ncs_pollcb_params *params);

static void mqtt_conn_release(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	while (mqtt_conn != NULL && mqtt_conn->inflight != NULL) {
		mqtt_inflight_remove(mqtt_conn->inflight->message_id);
	}
#endif
	ctx.username.utf8 = NULL;
	ctx.username.size = 0;
	ctx.password.utf8 = NULL;
	ctx.password.size = 0;
	client.user_name = NULL;
	client.password = NULL;
	client.rx_buf = NULL;
	client.tx_buf = NULL;
#if defined(CONFIG_MQTT_LIB_TLS)
	client.transport.tls.config.hostname = NULL;
#endif
	free(mqtt_conn);
	mqtt_conn = NULL;
}

static atomic_t mqtt_poll_revents;
static K_WORK_DEFINE(mqtt_poll_work, mqtt_poll_work_handler);
static K_WORK_DELAYABLE_DEFINE(mqtt_keepalive_work, mqtt_keepalive_work_handler);

static void mqtt_keepalive_reschedule(void)
{
	if (client.keepalive == 0) {
		k_work_cancel_delayable(&mqtt_keepalive_work);
		return;
	}

	k_work_reschedule_for_queue(&sm_work_q, &mqtt_keepalive_work,
				    K_MSEC(mqtt_keepalive_time_left(&client)));
}

/* Common teardown once the MQTT library connection is closed or aborted. */
static void mqtt_connection_close(void)
{
	k_work_cancel_delayable(&mqtt_keepalive_work);
	ctx.connected = false;
	if (ctx.rx_topic_len == 0 && ctx.publish_payload_remaining > 0) {
		/* drain_publish_payload spanned multiple poll work invocations:
		 * the topic header was forwarded and the pipe is held locked. Release it.
		 */
		sm_at_host_unlock(ctx.pipe);
	}
	ctx.rx_topic_len = 0;
	ctx.publish_payload_remaining = 0;
	client.broker = NULL;
	mqtt_conn_release();
}

static void mqtt_connection_abort(int err)
{
	LOG_ERR("MQTT connection aborted: %d", err);
	(void)mqtt_abort(&client);
	mqtt_connection_close();
}

static int mqtt_arm_poll_cb(void)
{
	int fd;

#if defined(CONFIG_MQTT_LIB_TLS)
	fd = (client.transport.type == MQTT_TRANSPORT_SECURE)
		? client.transport.tls.sock
		: client.transport.tcp.sock;
#else
	fd = client.transport.tcp.sock;
#endif

	struct socket_ncs_pollcb pcb = {
		.callback = mqtt_poll_cb,
		.events = ZSOCK_POLLIN,
		.oneshot = true,
	};

	int err = zsock_setsockopt(fd, SOL_SOCKET, SO_POLLCB, &pcb, sizeof(pcb));

	if (err < 0) {
		LOG_ERR("SO_POLLCB error: %d", -errno);
		return -errno;
	}
	return 0;
}

/* Called in IRQ context */
static void mqtt_poll_cb(const struct socket_ncs_pollcb_params *params)
{
	atomic_or(&mqtt_poll_revents, params->revents);
	k_work_submit_to_queue(&sm_work_q, &mqtt_poll_work);
}

static void mqtt_poll_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	uint32_t revents = atomic_clear(&mqtt_poll_revents);
	int err = 0;

	if (!ctx.connected) {
		return;
	}

	if (revents & ZSOCK_POLLIN) {
		if (ctx.rx_topic_len == 0 && ctx.publish_payload_remaining == 0) {
			err = mqtt_input(&client);
			if (err == 0) {
				err = ctx.protocol_error;
			}
			if (err != 0) {
				LOG_ERR("MQTT input failed: %d", err);
				goto abort;
			}
			if (!ctx.connected) {
				/* A broker DISCONNECT closes the transport, but mqtt_input()
				 * still succeeds.
				 */
				mqtt_connection_close();
				return;
			}
		}

		if (ctx.rx_topic_len > 0 || ctx.publish_payload_remaining > 0) {
			if (ctx.rx_topic_len > 0) {
				sm_at_host_lock(ctx.pipe);
				/* Use rsp_send_to (immediate) so the header precedes the
				 * payload; urc_send_to buffers and would trail the data.
				 */
#if defined(CONFIG_MQTT_VERSION_5_0)
				mqtt_msg_props_send();
#endif
				mqtt_msg_header_send();
				data_send(ctx.pipe, mqtt_conn->payload_drain, ctx.rx_topic_len);
				data_send(ctx.pipe, "\r\n", 2);
				ctx.rx_topic_len = 0;
			}
			if (drain_publish_payload(&client) == -EAGAIN) {
				(void)mqtt_arm_poll_cb();
				return;
			}
			data_send(ctx.pipe, "\r\n", 2);
			rsp_send_to(ctx.pipe, "\r\n#XMQTTEVT: %d,0\r\n", MQTT_EVT_PUBLISH);
			sm_at_host_unlock(ctx.pipe);
		}

		/* Reschedule keepalive from now after receiving data. */
		mqtt_keepalive_reschedule();
	}

	/* MQTT v3.1.1: Note that a Server is permitted to disconnect a Client that it
	 * determines to be inactive or non-responsive at any time, regardless of the
	 * Keep Alive value provided by that Client.
	 */
	if (revents & ZSOCK_POLLERR) {
		LOG_ERR("ZSOCK_POLLERR");
		err = -EIO;
		goto abort;
	}
	if (revents & ZSOCK_POLLHUP) {
		LOG_ERR("ZSOCK_POLLHUP");
		err = -ECONNRESET;
		goto abort;
	}
	if (revents & ZSOCK_POLLNVAL) {
		if (ctx.disconnect_requested) {
			/* MQTT library closed the socket during disconnect. */
			return;
		}
		LOG_ERR("ZSOCK_POLLNVAL");
		err = -ENOTCONN;
		goto abort;
	}

	/* Re-arm oneshot poll callback for next event. */
	(void)mqtt_arm_poll_cb();
	return;

abort:
	mqtt_connection_abort(err);
}

static void mqtt_keepalive_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!ctx.connected || client.keepalive == 0) {
		return;
	}

	/* MQTT v3.1.1: If a Client does not receive a PINGRESP Packet within a
	 * reasonable amount of time after it has sent a PINGREQ, it SHOULD close
	 * the Network Connection to the Server.
	 */
	if (client.unacked_ping > 1) {
		LOG_ERR("MQTT ping nack: %d", client.unacked_ping);
		mqtt_connection_abort(-ENETRESET);
		return;
	}

	int err = mqtt_live(&client);

	if (err != 0 && err != -EAGAIN) {
		LOG_ERR("MQTT keepalive failed: %d", err);
		mqtt_connection_abort(err);
		return;
	}

	mqtt_keepalive_reschedule();
}

/**@brief Resolves the configured hostname and
 * initializes the MQTT broker structure
 */
static int broker_init(void)
{
	int err;
	struct sockaddr sa = {
		.sa_family = AF_UNSPEC
	};

	err = util_resolve_host(0, mqtt_conn->broker_url, mqtt_broker_port, ctx.family, &sa);
	if (err) {
		return -EAGAIN;
	}
	if (sa.sa_family == NET_AF_INET) {
		ctx.broker = *(struct sockaddr_in *)&sa;
	} else {
		ctx.broker6 = *(struct sockaddr_in6 *)&sa;
	}

	return 0;
}

static bool mqtt_version_supported(uint16_t version)
{
	return version == MQTT_VERSION_3_1_1 ||
	       (IS_ENABLED(CONFIG_MQTT_VERSION_5_0) && version == MQTT_VERSION_5_0);
}

/**@brief Configure the MQTT client structure
 *
 * The configuration, including the client ID, is applied only when all parameters are valid.
 */
static int do_mqtt_config(const char *client_id, uint16_t keep_alive, uint16_t clean_session,
			  uint16_t version, uint32_t session_expiry)
{
	if (ctx.connected) {
		return -EINVAL;
	}
	if (clean_session != 0 && clean_session != 1) {
		return -EINVAL;
	}
	if (!mqtt_version_supported(version) ||
	    (session_expiry != 0 && version != MQTT_VERSION_5_0)) {
		return -EINVAL;
	}

	/* Init MQTT client */
	mqtt_client_init(&client);

	/* Overrides the default of mqtt_client_init(), which depends on library support. */
	client.protocol_version = (uint8_t)version;
	client.evt_cb = mqtt_evt_handler;

	/* MQTT client id configuration */
	strcpy(mqtt_clientid, client_id);
	client.client_id.utf8 = mqtt_clientid;
	client.client_id.size = strlen(mqtt_clientid);

	/* MQTT buffers are assigned in do_mqtt_connect() once mqtt_conn is allocated. */

	/* MQTT Keep Alive configuration */
	client.keepalive = keep_alive;
	mqtt_configured_keepalive = keep_alive;
	/* MQTT Clean Session configuration, validated as 0 or 1 above */
	client.clean_session = clean_session;
#if defined(CONFIG_MQTT_VERSION_5_0)
	client.prop.session_expiry_interval = session_expiry;
#endif

	return 0;
}

/* Set the Will of the next CONNECT. mqtt_client_init() in do_mqtt_config() clears it. */
static void mqtt_will_apply(void)
{
	struct mqtt_will *will = mqtt_will;

	client.will_topic = will != NULL ? &will->topic : NULL;
	client.will_message = will != NULL ? &will->message : NULL;
	client.will_retain = will != NULL ? will->retain : 0;
#if defined(CONFIG_MQTT_VERSION_5_0)
	client.will_prop.will_delay_interval = will != NULL ? will->delay : 0;
	client.will_prop.message_expiry_interval = will != NULL ? will->expiry : 0;
#endif
}

static int do_mqtt_connect(void)
{
	int err;

	ctx.pipe = sm_at_host_get_current_pipe();

	client.rx_buf = mqtt_conn->rx;
	client.rx_buf_size = sizeof(mqtt_conn->rx);
	client.tx_buf = mqtt_conn->tx;
	client.tx_buf_size = sizeof(mqtt_conn->tx);

	/* Init MQTT broker */
	err = broker_init();
	if (err) {
		goto fail;
	}

	/* MQTT client configuration */
	if (ctx.family == NET_AF_INET) {
		client.broker = &ctx.broker;
	} else {
		client.broker = &ctx.broker6;
	}
	client.password = NULL;
	if (ctx.username.size > 0) {
		client.user_name = &ctx.username;
		if (ctx.password.size > 0) {
			client.password = &ctx.password;
		}
	} else {
		client.user_name = NULL;
		/* ignore password if no user_name */
	}
#if defined(CONFIG_MQTT_LIB_TLS)
	if (ctx.sec_tag != SEC_TAG_TLS_INVALID) {
		struct mqtt_sec_config *tls_config;

		tls_config = &(client.transport).tls.config;
		tls_config->peer_verify   = TLS_PEER_VERIFY_REQUIRED;
		tls_config->cipher_list   = NULL;
		tls_config->cipher_count  = 0;
		tls_config->sec_tag_count = 1;
		tls_config->sec_tag_list  = (int *)&ctx.sec_tag;
		tls_config->hostname      = mqtt_conn->broker_url;
		tls_config->session_cache =
			ctx.session_cache ? TLS_SESSION_CACHE_ENABLED : TLS_SESSION_CACHE_DISABLED;
		client.transport.type     = MQTT_TRANSPORT_SECURE;
	} else {
		client.transport.type     = MQTT_TRANSPORT_NON_SECURE;
	}
#else
	client.transport.type = MQTT_TRANSPORT_NON_SECURE;
#endif

	/* Connect to MQTT broker */
	client.keepalive = mqtt_configured_keepalive;
	mqtt_will_apply();
	ctx.protocol_error = 0;
#if defined(CONFIG_MQTT_VERSION_5_0)
	mqtt_server_limits_reset();
#endif
	err = mqtt_connect(&client);
	if (err != 0) {
		LOG_ERR("MQTT connect failed: %d", err);
		goto fail;
	}

	ctx.connected = true;
	ctx.disconnect_requested = false;

	err = mqtt_arm_poll_cb();
	if (err) {
		/* The library connection is open, so abort it rather than only freeing buffers. */
		mqtt_connection_abort(err);
		return err;
	}

	mqtt_keepalive_reschedule();

	return 0;

fail:
	mqtt_conn_release();
	return err;
}

/* with_will: MQTT 5.0 reason code 0x04, the broker publishes the Will despite the DISCONNECT. */
static int do_mqtt_disconnect(bool with_will)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	const struct mqtt_disconnect_param will_param = {
		.reason_code = MQTT_DISCONNECT_WITH_WILL_MSG,
	};
	const struct mqtt_disconnect_param *param = with_will ? &will_param : NULL;
#else
	const struct mqtt_disconnect_param *param = NULL;
#endif
	int err;

	if (!ctx.connected) {
		return -ENOTCONN;
	}

	ctx.disconnect_requested = true;
	err = mqtt_disconnect(&client, param);
	if (err) {
		/* A graceful DISCONNECT is not always possible. mqtt_disconnect()
		 * checks verify_tx_state(), so it fails with -ENOTCONN whenever the
		 * CONNACK has not arrived yet, and it fails on a broken link. Close
		 * the connection anyway: mqtt_abort() has no such check, and leaving
		 * ctx.connected set would strand the client with no way out.
		 */
		LOG_WRN("MQTT disconnect failed: %d, aborting", err);
		mqtt_connection_abort(err);
		return 0;
	}

	mqtt_connection_close();

	return 0;
}

#if defined(CONFIG_MQTT_VERSION_5_0)
/* Encoded length of a string or binary property; the library omits empty values. */
static size_t mqtt_prop_str_len(size_t len)
{
	return len != 0 ? SM_MQTT_PROP_ID_LEN + SM_MQTT_STR_LEN_LEN + len : 0;
}

/* Encoded length of the PUBLISH properties; the library omits zero and empty values. */
static size_t mqtt_pub_props_len(const struct mqtt_publish_param *param)
{
	const struct mqtt_utf8_pair *user = param->prop.user_prop;
	size_t len = mqtt_prop_str_len(param->prop.content_type.size) +
		     mqtt_prop_str_len(param->prop.response_topic.size) +
		     mqtt_prop_str_len(param->prop.correlation_data.len);

	if (param->prop.payload_format_indicator != 0) {
		len += SM_MQTT_PROP_ID_LEN + sizeof(uint8_t);
	}
	if (param->prop.message_expiry_interval != 0) {
		len += SM_MQTT_PROP_ID_LEN + sizeof(uint32_t);
	}
	if (param->prop.topic_alias != 0) {
		len += SM_MQTT_PROP_ID_LEN + sizeof(uint16_t);
	}
	/* AT#XMQTTPUBPROP stores non-empty user properties from the start of the array. */
	for (size_t i = 0; i < ARRAY_SIZE(param->prop.user_prop) && user[i].name.size != 0; i++) {
		len += SM_MQTT_PROP_ID_LEN + 2 * SM_MQTT_STR_LEN_LEN + user[i].name.size +
		       user[i].value.size;
	}
	return len;
}

/* Clear the properties that AT#XMQTTPUBPROP set; they apply to one publish command. */
static void mqtt_pub_props_clear(void)
{
	if (mqtt_conn != NULL) {
		memset(&mqtt_conn->pub_param.prop, 0, sizeof(mqtt_conn->pub_param.prop));
		mqtt_conn->pub_prop_used = 0;
	}
}
#endif

static int mqtt_check_publish(size_t msg_len)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	if (client.protocol_version == MQTT_VERSION_5_0) {
		if (mqtt_conn->pub_param.message.topic.qos > ctx.maximum_qos ||
		    (mqtt_conn->pub_param.retain_flag && !ctx.retain_available)) {
			LOG_ERR("MQTT publish exceeds server limits: max_qos=%u retain=%d",
				ctx.maximum_qos, ctx.retain_available);
			return -ENOTSUP;
		}
		if (mqtt_conn->pub_param.message.topic.qos != MQTT_QOS_0_AT_MOST_ONCE &&
		    mqtt_conn->inflight_count >= ctx.receive_maximum) {
			LOG_WRN("MQTT receive maximum reached: %u", ctx.receive_maximum);
			return -EAGAIN;
		}
	}
#endif
	/* Topic length field, topic, and payload. QoS 1/2 add a two-byte packet identifier, and
	 * MQTT 5.0 adds the Property Length and the properties.
	 */
	size_t remaining =
		SM_MQTT_STR_LEN_LEN + mqtt_conn->pub_param.message.topic.topic.size + msg_len;

	if (mqtt_conn->pub_param.message.topic.qos != MQTT_QOS_0_AT_MOST_ONCE) {
		remaining += SM_MQTT_PACKET_ID_LEN;
	}
	if (client.protocol_version == MQTT_VERSION_5_0) {
		size_t props = 0;

#if defined(CONFIG_MQTT_VERSION_5_0)
		props = mqtt_pub_props_len(&mqtt_conn->pub_param);
#endif
		remaining += mqtt_vbi_len(props) + props;
	}
	return mqtt_check_packet_size(remaining);
}

static int do_mqtt_publish(uint8_t *msg, size_t msg_len)
{
	int err;

	if (!ctx.connected || mqtt_conn == NULL) {
		return -ENOTCONN;
	}

	err = mqtt_check_publish(msg_len);
	if (err != 0) {
		return err;
	}
	/* Data mode can flush one command's payload as several publications, so each one
	 * needs its own packet identifier.
	 */
	err = mqtt_message_id_next();
	if (err < 0) {
		return err;
	}
	mqtt_conn->pub_param.message_id = (uint16_t)err;

	/* MQTT client does not store packets, so we will not retransmit packets
	 * that are lacking response. This deviates from MQTT v3.1.1 and v5.0.
	 */
	mqtt_conn->pub_param.message.payload.data = msg;
	mqtt_conn->pub_param.message.payload.len  = msg_len;

#if defined(CONFIG_MQTT_VERSION_5_0)
	bool tracked = false;
	uint16_t message_id = mqtt_conn->pub_param.message_id;

	if (client.protocol_version == MQTT_VERSION_5_0 &&
	    mqtt_conn->pub_param.message.topic.qos != MQTT_QOS_0_AT_MOST_ONCE) {
		uint8_t ack_evt = mqtt_conn->pub_param.message.topic.qos == MQTT_QOS_1_AT_LEAST_ONCE
					  ? MQTT_EVT_PUBACK
					  : MQTT_EVT_PUBREC;

		err = mqtt_inflight_add(message_id, ack_evt);
		if (err != 0) {
			return err;
		}
		tracked = true;
	}
#endif /* CONFIG_MQTT_VERSION_5_0 */
	err = mqtt_publish(&client, &mqtt_conn->pub_param);
#if defined(CONFIG_MQTT_VERSION_5_0)
	/* Later data mode flushes reuse the properties. Data mode clears them when it ends. */
	if (!ctx.pub_datamode) {
		mqtt_pub_props_clear();
	}
#if SM_MQTT_TOPIC_ALIASES > 0
	if (err == 0) {
		mqtt_alias_commit();
	}
#endif /* SM_MQTT_TOPIC_ALIASES > 0 */
	if (err != 0 && tracked) {
		mqtt_inflight_remove(message_id);
	}
#endif /* CONFIG_MQTT_VERSION_5_0 */
	return err;
}

static bool mqtt_topic_has_wildcard(const uint8_t *topic, size_t len)
{
	return memchr(topic, '+', len) != NULL || memchr(topic, '#', len) != NULL;
}

#if defined(CONFIG_MQTT_VERSION_5_0)
#define SM_MQTT_SHARE_PREFIX "$share/"

/* A CONNACK can declare wildcard or shared subscriptions unavailable (MQTT 5.0 sections
 * 3.2.2.3.10 and 3.2.2.3.12). The broker would then close the connection with reason code
 * 0xA2 or 0x9E, so reject such a subscription locally without sending it.
 */
static bool mqtt_subscription_supported(const uint8_t *topic, size_t len)
{
	const size_t prefix_len = sizeof(SM_MQTT_SHARE_PREFIX) - 1;
	bool shared = len >= prefix_len && memcmp(topic, SM_MQTT_SHARE_PREFIX, prefix_len) == 0;
	bool wildcard = mqtt_topic_has_wildcard(topic, len);

	if ((shared && !ctx.shared_sub_available) || (wildcard && !ctx.wildcard_sub_available)) {
		LOG_ERR("MQTT subscription exceeds server limits: wildcard=%d shared=%d",
			ctx.wildcard_sub_available, ctx.shared_sub_available);
		return false;
	}
	return true;
}
#endif

static int do_mqtt_subscribe(uint16_t op,
				uint8_t *topic_buf,
				size_t topic_len,
				uint16_t qos)
{
	int err = -EINVAL;
	int message_id;
	struct mqtt_topic subscribe_topic;
	struct mqtt_subscription_list subscription_list = {
		.list = &subscribe_topic,
		.list_count = 1,
	};

	if (qos <= MQTT_QOS_2_EXACTLY_ONCE) {
		subscribe_topic.qos = (uint8_t)qos;
	} else {
		return err;
	}
	subscribe_topic.topic.utf8 = topic_buf;
	subscribe_topic.topic.size = topic_len;

#if defined(CONFIG_MQTT_VERSION_5_0)
	/* Unsubscribing stays allowed, so the client can always remove a subscription. */
	if (client.protocol_version == MQTT_VERSION_5_0 && op == AT_MQTTSUB_SUB &&
	    !mqtt_subscription_supported(topic_buf, topic_len)) {
		return -ENOTSUP;
	}
#endif

	size_t remaining = SM_MQTT_PACKET_ID_LEN + SM_MQTT_STR_LEN_LEN + topic_len +
			   (op == AT_MQTTSUB_SUB ? SM_MQTT_SUB_OPTIONS_LEN : 0);

	/* MQTT 5.0 adds an empty Property Length. */
	if (client.protocol_version == MQTT_VERSION_5_0) {
		remaining += mqtt_vbi_len(0);
	}
	err = mqtt_check_packet_size(remaining);
	if (err != 0) {
		return err;
	}

	message_id = mqtt_message_id_next();
	if (message_id < 0) {
		return message_id;
	}
	subscription_list.message_id = (uint16_t)message_id;
#if defined(CONFIG_MQTT_VERSION_5_0)
	if (client.protocol_version == MQTT_VERSION_5_0) {
		err = mqtt_inflight_add(subscription_list.message_id,
					op == AT_MQTTSUB_SUB ? MQTT_EVT_SUBACK : MQTT_EVT_UNSUBACK);
		if (err != 0) {
			return err;
		}
	}
#endif

	if (op == AT_MQTTSUB_SUB) {
		err = mqtt_subscribe(&client, &subscription_list);
	} else {
		err = mqtt_unsubscribe(&client, &subscription_list);
	}
#if defined(CONFIG_MQTT_VERSION_5_0)
	if (err != 0) {
		mqtt_inflight_remove(subscription_list.message_id);
	}
#endif

	return err;
}

/* Return -EBUSY for any non-test command form while a data mode publication is pending.
 * The publish wrappers clear the shared properties on any error, also for other forms.
 */
static int mqtt_pub_datamode_check(enum at_parser_cmd_type cmd_type)
{
	return (cmd_type != AT_PARSER_CMD_TYPE_TEST && ctx.pub_datamode) ? -EBUSY : 0;
}

SM_AT_CMD_CUSTOM(xmqttcfg, "AT#XMQTTCFG", handle_at_mqtt_config);
STATIC int handle_at_mqtt_config(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				 uint32_t param_count)
{
	int err = -EINVAL;
	uint16_t keep_alive = CONFIG_MQTT_KEEPALIVE;
	uint16_t clean_session = MQTT_CLEAN_SESSION_INIT;
	uint16_t version = SM_MQTT_VERSION_DEFAULT;
	int32_t session_expiry = 0;
	char clientid[sizeof(mqtt_clientid)];

	switch (cmd_type) {
	case AT_PARSER_CMD_TYPE_SET:
		size_t clientid_sz = sizeof(clientid);

		/* Parse into a local buffer: a rejected command keeps the current client ID. */
		err = util_string_get(parser, 1, clientid, &clientid_sz);
		if (err) {
			return err;
		}
		if (param_count > 2) {
			err = at_parser_num_get(parser, 2, &keep_alive);
			if (err) {
				return err;
			}
		}
		if (param_count > 3) {
			err = at_parser_num_get(parser, 3, &clean_session);
			if (err) {
				return err;
			}
		}
		if (param_count > 4) {
			err = at_parser_num_get(parser, 4, &version);
			if (err) {
				return err;
			}
		}
		if (param_count > 5) {
			err = at_parser_num_get(parser, 5, &session_expiry);
			if (err) {
				return err;
			}
			if (session_expiry < SM_MQTT_EXPIRY_NEVER) {
				return -EINVAL;
			}
		}
		err = do_mqtt_config(clientid, keep_alive, clean_session, version,
				     session_expiry == SM_MQTT_EXPIRY_NEVER ? UINT32_MAX
									    : session_expiry);
		break;

	case AT_PARSER_CMD_TYPE_READ:
#if defined(CONFIG_MQTT_VERSION_5_0)
		rsp_send("\r\n#XMQTTCFG: \"%s\",%d,%d,%d,%d\r\n", mqtt_clientid,
			 mqtt_configured_keepalive, client.clean_session, client.protocol_version,
			 mqtt_session_expiry_at(client.prop.session_expiry_interval));
#else
		rsp_send("\r\n#XMQTTCFG: \"%s\",%d,%d\r\n", mqtt_clientid,
			 mqtt_configured_keepalive, client.clean_session);
#endif
		err = 0;
		break;

	case AT_PARSER_CMD_TYPE_TEST:
		rsp_send("\r\n#XMQTTCFG: <client_id>,<keep_alive>,<clean_session>" IF_ENABLED(
			CONFIG_MQTT_VERSION_5_0, (",<version>,<session_expiry>")) "\r\n");
		err = 0;
		break;

	default:
		break;
	}

	return err;
}

SM_AT_CMD_CUSTOM(xmqttcon, "AT#XMQTTCON", handle_at_mqtt_connect);
STATIC int handle_at_mqtt_connect(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				  uint32_t param_count)
{
	int err = -EINVAL;
	uint16_t op;

	switch (cmd_type) {
	case AT_PARSER_CMD_TYPE_SET:
		err = at_parser_num_get(parser, 1, &op);
		if (err) {
			return err;
		}
		if (op == MQTTC_CONNECT || op == MQTTC_CONNECT6)  {
			if (ctx.connected) {
				return -EISCONN;
			}
			err = mqtt_pub_datamode_check(cmd_type);
			if (err != 0) {
				return err;
			}

			if (mqtt_conn != NULL) {
				mqtt_conn_release();  /* Maybe left over after failed I/O */
			}

			mqtt_conn = calloc(1, sizeof(*mqtt_conn));
			if (!mqtt_conn) {
				LOG_ERR("Failed to allocate %s", "MQTT connection");
				return -ENOMEM;
			}

			size_t username_sz = sizeof(mqtt_conn->username);
			size_t password_sz = sizeof(mqtt_conn->password);
			size_t url_sz = sizeof(mqtt_conn->broker_url);

			err = util_string_get(parser, 2, mqtt_conn->username, &username_sz);
			if (err) {
				goto release;
			}
			ctx.username.utf8 = mqtt_conn->username;
			ctx.username.size = username_sz;

			err = util_string_get(parser, 3, mqtt_conn->password, &password_sz);
			if (err) {
				goto release;
			}
			ctx.password.utf8 = mqtt_conn->password;
			ctx.password.size = password_sz;

			err = util_string_get(parser, 4, mqtt_conn->broker_url, &url_sz);
			if (err) {
				goto release;
			}
			err = at_parser_num_get(parser, 5, &mqtt_broker_port);
			if (err) {
				goto release;
			}
			ctx.sec_tag = SEC_TAG_TLS_INVALID;
			ctx.session_cache = false;
			if (param_count > 6) {
				err = at_parser_num_get(parser, 6, &ctx.sec_tag);
				if (err) {
					goto release;
				}
			}
			if (param_count > 7) {
				uint16_t session_cache;

				err = at_parser_num_get(parser, 7, &session_cache);
				if (err) {
					goto release;
				}
				if (session_cache > 1 || ctx.sec_tag == SEC_TAG_TLS_INVALID) {
					err = -EINVAL;
					goto release;
				}
				ctx.session_cache = (session_cache == 1);
			}
			ctx.family = (op == MQTTC_CONNECT) ? NET_AF_INET : NET_AF_INET6;
			err = do_mqtt_connect();
		} else if (op == MQTTC_DISCONNECT) {
			uint16_t with_will = 0;

			if (param_count > 2) {
				err = at_parser_num_get(parser, 2, &with_will);
				if (err) {
					return err;
				}
				/* MQTT 3.1.1 has no DISCONNECT reason codes. */
				if (with_will > 1 ||
				    (with_will && client.protocol_version != MQTT_VERSION_5_0)) {
					return -EINVAL;
				}
			}
			err = do_mqtt_disconnect(with_will == 1);
		} else {
			err = -EINVAL;
		}
		break;

	case AT_PARSER_CMD_TYPE_READ:
		if (ctx.connected) {
			if (ctx.sec_tag != SEC_TAG_TLS_INVALID) {
				rsp_send("\r\n#XMQTTCON: %d,\"%s\",\"%s\",%d,%d,%d\r\n",
					 ctx.connected, mqtt_clientid, mqtt_conn->broker_url,
					 mqtt_broker_port, ctx.sec_tag, ctx.session_cache);
			} else {
				rsp_send("\r\n#XMQTTCON: %d,\"%s\",\"%s\",%d\r\n",
					 ctx.connected, mqtt_clientid, mqtt_conn->broker_url,
					 mqtt_broker_port);
			}
		} else {
			rsp_send("\r\n#XMQTTCON: %d\r\n", ctx.connected);
		}
		err = 0;
		break;

	case AT_PARSER_CMD_TYPE_TEST:
		rsp_send("\r\n#XMQTTCON: (%d,%d,%d),<username>,"
			 "<password>,<url>,<port>,<sec_tag>,<session_cache>\r\n",
			 MQTTC_DISCONNECT, MQTTC_CONNECT, MQTTC_CONNECT6);
		err = 0;
		break;

	default:
		break;
	}

	return err;

release:
	mqtt_conn_release();
	return err;
}

static int mqtt_datamode_callback(uint8_t op, const uint8_t *data, int len, uint8_t flags)
{
	int ret = 0;

	if (op == DATAMODE_SEND) {
		if ((flags & SM_DATAMODE_FLAGS_MORE_DATA) != 0) {
			LOG_ERR("Data mode buffer overflow");
			exit_datamode_handler(sm_at_host_get_current(), -EOVERFLOW);
			return -EOVERFLOW;
		}
		ret = do_mqtt_publish((uint8_t *)data, len);
		if (ret < 0) {
			LOG_ERR("Send failed: %d", ret);
			return ret;
		}
		/* Return the amount of data sent. */
		return len;
	}
	if (op == DATAMODE_EXIT) {
		ctx.pub_datamode = false;
#if defined(CONFIG_MQTT_VERSION_5_0)
		mqtt_pub_props_clear();
#endif
	}

	return 0;
}

static int mqtt_prepare_publish(size_t topic_len, uint16_t qos, uint16_t retain,
				uint32_t msg_expiry)
{
	if (qos > MQTT_QOS_2_EXACTLY_ONCE || retain > 1 || msg_expiry > SM_MQTT_INTERVAL_MAX ||
	    (msg_expiry != 0 && client.protocol_version != MQTT_VERSION_5_0)) {
		return -EINVAL;
	}
	/* A Topic Name must not be empty or contain wildcards (MQTT 5.0 section 3.3.2.1). */
	if (topic_len == 0 || mqtt_topic_has_wildcard(mqtt_conn->pub_topic, topic_len)) {
		return -EINVAL;
	}

	mqtt_conn->pub_param.message.topic.qos = (uint8_t)qos;
	mqtt_conn->pub_param.retain_flag = (uint8_t)retain;
	mqtt_conn->pub_param.message.topic.topic.utf8 = mqtt_conn->pub_topic;
	mqtt_conn->pub_param.message.topic.topic.size = topic_len;
	mqtt_conn->pub_param.dup_flag = 0;
#if defined(CONFIG_MQTT_VERSION_5_0)
	mqtt_conn->pub_param.prop.message_expiry_interval = msg_expiry;
#if SM_MQTT_TOPIC_ALIASES > 0
	mqtt_alias_select();
#endif /* SM_MQTT_TOPIC_ALIASES > 0 */
#endif /* CONFIG_MQTT_VERSION_5_0 */
	return 0;
}

SM_AT_CMD_CUSTOM(xmqttwill, "AT#XMQTTWILL", handle_at_mqtt_will);
STATIC int handle_at_mqtt_will(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
			       uint32_t param_count)
{
	struct mqtt_will *will = NULL;
	const char *topic;
	const char *msg = "";
	size_t topic_len;
	size_t msg_len = 0;
	uint16_t qos = MQTT_QOS_0_AT_MOST_ONCE;
	uint16_t retain = 0;
	uint32_t delay = 0;
	uint32_t expiry = 0;
	int err;

	switch (cmd_type) {
	case AT_PARSER_CMD_TYPE_SET:
		/* The broker keeps the Will of the CONNECT packet until the connection ends. */
		if (ctx.connected) {
			return -EISCONN;
		}
		break;

	case AT_PARSER_CMD_TYPE_READ:
		will = mqtt_will;
		if (will == NULL) {
			rsp_send("\r\n#XMQTTWILL: \"\"\r\n");
		} else {
			/* The message comes from an AT string parameter, so it has no NUL.
			 * Without MQTT 5.0 support, <will_delay> and <msg_expiry> are always 0.
			 */
			rsp_send("\r\n#XMQTTWILL: \"%.*s\",%u,%u,%u,%u,%u\r\n%.*s\r\n",
				 (int)will->topic.topic.size, will->topic.topic.utf8,
				 will->topic.qos, will->retain, will->delay, will->expiry,
				 will->message.size, (int)will->message.size, will->message.utf8);
		}
		return 0;

	case AT_PARSER_CMD_TYPE_TEST:
		rsp_send("\r\n#XMQTTWILL: <topic>,<msg>,(0,1,2),(0,1)" IF_ENABLED(
			CONFIG_MQTT_VERSION_5_0, ("[,<will_delay>[,<msg_expiry>]]")) "\r\n");
		return 0;

	default:
		return -EINVAL;
	}

	/* Command name, <topic>, <msg>, <qos>, <retain>, <will_delay> and <msg_expiry>. */
	if (param_count < 2 || param_count > 7) {
		return -EINVAL;
	}
	err = at_parser_string_ptr_get(parser, 1, &topic, &topic_len);
	if (err == 0 && param_count > 2) {
		err = at_parser_string_ptr_get(parser, 2, &msg, &msg_len);
	}
	if (err == 0 && param_count > 3) {
		err = at_parser_num_get(parser, 3, &qos);
	}
	if (err == 0 && param_count > 4) {
		err = at_parser_num_get(parser, 4, &retain);
	}
	if (err == 0 && param_count > 5) {
		err = at_parser_num_get(parser, 5, &delay);
	}
	if (err == 0 && param_count > 6) {
		err = at_parser_num_get(parser, 6, &expiry);
	}
	if (err) {
		return err;
	}

	/* A Will Topic must not be empty, so an empty topic clears the Will. */
	if (topic_len == 0) {
		if (param_count != 2) {
			return -EINVAL;
		}
	} else {
		if (topic_len > MQTT_MAX_TOPIC_LEN ||
		    mqtt_topic_has_wildcard((const uint8_t *)topic, topic_len) ||
		    msg_len > MQTT_MAX_WILL_MSG_LEN || qos > MQTT_QOS_2_EXACTLY_ONCE ||
		    retain > 1 || delay > SM_MQTT_INTERVAL_MAX || expiry > SM_MQTT_INTERVAL_MAX ||
		    ((delay != 0 || expiry != 0) && client.protocol_version != MQTT_VERSION_5_0)) {
			return -EINVAL;
		}
		will = malloc(sizeof(*will) + topic_len + msg_len);
		if (will == NULL) {
			return -ENOMEM;
		}
		memcpy(will->data, topic, topic_len);
		memcpy(will->data + topic_len, msg, msg_len);
		will->topic.topic.utf8 = will->data;
		will->topic.topic.size = topic_len;
		will->topic.qos = qos;
		will->message.utf8 = will->data + topic_len;
		will->message.size = msg_len;
		will->retain = retain;
		will->delay = delay;
		will->expiry = expiry;
	}
	free(mqtt_will);
	mqtt_will = will;
	/* Keep the client off the freed Will. */
	mqtt_will_apply();
	return 0;
}

#if defined(CONFIG_MQTT_VERSION_5_0)
SM_AT_CMD_CUSTOM(xmqttmsgprop, "AT#XMQTTMSGPROP", handle_at_mqtt_msg_prop);
STATIC int handle_at_mqtt_msg_prop(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				   uint32_t param_count)
{
	uint16_t mode;
	int err;

	switch (cmd_type) {
	case AT_PARSER_CMD_TYPE_SET:
		if (param_count != 2) {
			return -EINVAL;
		}
		err = at_parser_num_get(parser, 1, &mode);
		if (err) {
			return err;
		}
		if (mode > 1) {
			return -EINVAL;
		}
		ctx.msg_prop_report = mode == 1;
		return 0;

	case AT_PARSER_CMD_TYPE_READ:
		rsp_send("\r\n#XMQTTMSGPROP: %d\r\n", ctx.msg_prop_report);
		return 0;

	case AT_PARSER_CMD_TYPE_TEST:
		rsp_send("\r\n#XMQTTMSGPROP: (0,1)\r\n");
		return 0;

	default:
		return -EINVAL;
	}
}

/* Copy a string parameter into pub_prop_buf, converted from hexadecimal if hex is set. */
static int mqtt_pub_prop_store(struct at_parser *parser, size_t index, bool hex,
			       struct mqtt_utf8 *out)
{
	uint8_t *dst = mqtt_conn->pub_prop_buf + mqtt_conn->pub_prop_used;
	const char *str;
	size_t str_len;
	size_t len;
	int err;

	err = at_parser_string_ptr_get(parser, index, &str, &str_len);
	if (err) {
		return err;
	}
	len = hex ? str_len / SM_HEX_DIGITS_PER_BYTE : str_len;
	if (hex && str_len % SM_HEX_DIGITS_PER_BYTE != 0) {
		return -EINVAL;
	}
	if (len > sizeof(mqtt_conn->pub_prop_buf) - mqtt_conn->pub_prop_used) {
		return -ENOMEM;
	}
	if (!hex) {
		memcpy(dst, str, len);
	} else if (len > 0 && hex2bin(str, str_len, dst, len) != len) {
		return -EINVAL;
	}
	mqtt_conn->pub_prop_used += len;
	out->utf8 = dst;
	out->size = len;
	return 0;
}

SM_AT_CMD_CUSTOM(xmqttpubprop, "AT#XMQTTPUBPROP", handle_at_mqtt_pub_prop);
STATIC int handle_at_mqtt_pub_prop(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				   uint32_t param_count)
{
	struct mqtt_publish_param *param;
	struct mqtt_utf8_pair *user = NULL;
	struct mqtt_utf8 name;
	struct mqtt_utf8 str;
	uint16_t used;
	uint16_t type;
	uint16_t value;
	int err;

	if (cmd_type == AT_PARSER_CMD_TYPE_TEST) {
		rsp_send("\r\n#XMQTTPUBPROP: (0,1,3,8,9,38)\r\n");
		return 0;
	}
	if (cmd_type != AT_PARSER_CMD_TYPE_SET) {
		return -EINVAL;
	}
	if (!ctx.connected || client.protocol_version != MQTT_VERSION_5_0) {
		return -ENOTCONN;
	}
	err = mqtt_pub_datamode_check(cmd_type);
	if (err != 0) {
		return err;
	}
	err = at_parser_num_get(parser, 1, &type);
	if (err) {
		return err;
	}
	/* Command name and <type>, then no value to clear, two for a user property, else one. */
	if (param_count != (type == SM_MQTT_PROP_CLEAR ? 2 : type == SM_MQTT_PROP_USER ? 4 : 3)) {
		return -EINVAL;
	}

	param = &mqtt_conn->pub_param;
	used = mqtt_conn->pub_prop_used;
	switch (type) {
	case SM_MQTT_PROP_CLEAR:
		mqtt_pub_props_clear();
		return 0;

	case SM_MQTT_PROP_PAYLOAD_FORMAT:
		err = at_parser_num_get(parser, 2, &value);
		if (err == 0 && value > SM_MQTT_PAYLOAD_FORMAT_UTF8) {
			err = -EINVAL;
		}
		if (err == 0) {
			/* The library omits the default value 0. */
			param->prop.payload_format_indicator = value;
		}
		return err;

	case SM_MQTT_PROP_CONTENT_TYPE:
	case SM_MQTT_PROP_RESPONSE_TOPIC:
	case SM_MQTT_PROP_CORRELATION_DATA:
		err = mqtt_pub_prop_store(parser, 2, type == SM_MQTT_PROP_CORRELATION_DATA, &str);
		/* A Response Topic must not contain wildcards (MQTT 5.0 section 3.3.2.3.5). */
		if (err == 0 && type == SM_MQTT_PROP_RESPONSE_TOPIC &&
		    mqtt_topic_has_wildcard(str.utf8, str.size)) {
			err = -EINVAL;
		}
		break;

	case SM_MQTT_PROP_USER:
		for (size_t i = 0; i < ARRAY_SIZE(param->prop.user_prop); i++) {
			if (param->prop.user_prop[i].name.size == 0) {
				user = &param->prop.user_prop[i];
				break;
			}
		}
		if (user == NULL) {
			return -ENOMEM;
		}
		err = mqtt_pub_prop_store(parser, 2, false, &name);
		if (err == 0) {
			err = mqtt_pub_prop_store(parser, 3, false, &str);
		}
		/* The library stops encoding user properties at an empty name or value. */
		if (err == 0 && (name.size == 0 || str.size == 0)) {
			err = -EINVAL;
		}
		break;

	default:
		return -EINVAL;
	}
	if (err != 0) {
		mqtt_conn->pub_prop_used = used;
		return err;
	}

	/* An empty value removes the property, as the library omits empty values. */
	if (type == SM_MQTT_PROP_CONTENT_TYPE) {
		param->prop.content_type = str;
	} else if (type == SM_MQTT_PROP_RESPONSE_TOPIC) {
		param->prop.response_topic = str;
	} else if (type == SM_MQTT_PROP_CORRELATION_DATA) {
		param->prop.correlation_data.data = (uint8_t *)str.utf8;
		param->prop.correlation_data.len = str.size;
	} else {
		user->name = name;
		user->value = str;
	}
	return 0;
}
#endif

static int mqtt_publish_empty_command(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				      uint32_t param_count)
{
	int err;
	uint16_t qos = MQTT_QOS_0_AT_MOST_ONCE;
	uint16_t retain = 0;
	uint32_t msg_expiry = 0;
	size_t topic_len = MQTT_MAX_TOPIC_LEN;

	if (cmd_type == AT_PARSER_CMD_TYPE_TEST) {
		rsp_send("\r\n#XMQTTPUBEMPTY: <topic>,(0,1,2),(0,1)" IF_ENABLED(
			CONFIG_MQTT_VERSION_5_0, ("[,<msg_expiry>]")) "\r\n");
		return 0;
	}
	if (cmd_type != AT_PARSER_CMD_TYPE_SET || param_count < 2 || param_count > 5) {
		return -EINVAL;
	}
	if (!ctx.connected) {
		return -ENOTCONN;
	}
	err = util_string_get(parser, 1, mqtt_conn->pub_topic, &topic_len);
	if (err != 0) {
		return err;
	}
	if (param_count > 2) {
		err = at_parser_num_get(parser, 2, &qos);
		if (err != 0) {
			return err;
		}
	}
	if (param_count > 3) {
		err = at_parser_num_get(parser, 3, &retain);
		if (err != 0) {
			return err;
		}
	}
	if (param_count > 4) {
		err = at_parser_num_get(parser, 4, &msg_expiry);
		if (err != 0) {
			return err;
		}
	}
	err = mqtt_prepare_publish(topic_len, qos, retain, msg_expiry);
	if (err != 0) {
		return err;
	}
	/* Keep a valid pointer even for transports that inspect an empty I/O vector. */
	return do_mqtt_publish(mqtt_conn->pub_topic, 0);
}

SM_AT_CMD_CUSTOM(xmqttpubempty, "AT#XMQTTPUBEMPTY", handle_at_mqtt_publish_empty);
STATIC int handle_at_mqtt_publish_empty(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
					uint32_t param_count)
{
	int err = mqtt_pub_datamode_check(cmd_type);

	if (err != 0) {
		return err;
	}
	err = mqtt_publish_empty_command(cmd_type, parser, param_count);
#if defined(CONFIG_MQTT_VERSION_5_0)
	/* do_mqtt_publish() clears the properties once it has sent them. */
	if (err != 0) {
		mqtt_pub_props_clear();
	}
#endif
	return err;
}

static int mqtt_publish_command(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				uint32_t param_count)
{
	int err = -EINVAL;

	uint16_t qos = MQTT_QOS_0_AT_MOST_ONCE;
	uint16_t retain = 0;
	size_t topic_sz = MQTT_MAX_TOPIC_LEN;
	const char *pub_msg_ptr = NULL;
	size_t msg_sz = 0;
	int data_len = 0;
	uint32_t msg_expiry = 0;

	switch (cmd_type) {
	case AT_PARSER_CMD_TYPE_SET:
		if (!ctx.connected) {
			return -ENOTCONN;
		}
		/* Command name, <topic>, <msg>, <qos>, <retain>, <data_len> and <msg_expiry>. */
		if (param_count < 2 || param_count > 7) {
			return -EINVAL;
		}
		err = util_string_get(parser, 1, mqtt_conn->pub_topic, &topic_sz);
		if (err) {
			return err;
		}
		if (param_count > 2) {
			err = at_parser_string_ptr_get(parser, 2, &pub_msg_ptr, &msg_sz);
			if (err) {
				return err;
			}
		}
		if (param_count > 3) {
			err = at_parser_num_get(parser, 3, &qos);
			if (err) {
				return err;
			}
		}
		if (param_count > 4) {
			err = at_parser_num_get(parser, 4, &retain);
			if (err) {
				return err;
			}
		}
		if (param_count > 5) {
			err = at_parser_num_get(parser, 5, &data_len);
			if (err) {
				return err;
			}
			/* The payload must fit in the data mode buffer, as it is
			 * published as a single message.
			 */
			if (data_len < 0 || data_len > CONFIG_SM_DATAMODE_BUF_SIZE) {
				return -EINVAL;
			}
			if (data_len > 0 && msg_sz > 0) {
				/* <data_len> only applies to data mode */
				return -EINVAL;
			}
		}
		if (param_count > 6) {
			err = at_parser_num_get(parser, 6, &msg_expiry);
			if (err) {
				return err;
			}
		}

		err = mqtt_prepare_publish(topic_sz, qos, retain, msg_expiry);
		if (err != 0) {
			return err;
		}
		if (pub_msg_ptr == NULL || msg_sz == 0) {
			/* Publish payload in data mode */
			err = mqtt_check_publish(data_len);
			if (err != 0) {
				return err;
			}
			err = enter_datamode(mqtt_datamode_callback, data_len);
			ctx.pub_datamode = err == 0;
		} else {
			err = do_mqtt_publish((uint8_t *)pub_msg_ptr, msg_sz);
		}
		break;

	case AT_PARSER_CMD_TYPE_TEST:
		rsp_send("\r\n#XMQTTPUB: <topic>,<msg>,(0,1,2),(0,1)[,<data_len>" IF_ENABLED(
			CONFIG_MQTT_VERSION_5_0, ("[,<msg_expiry>]")) "]\r\n");
		err = 0;
		break;

	default:
		break;
	}

	return err;
}

SM_AT_CMD_CUSTOM(xmqttpub, "AT#XMQTTPUB", handle_at_mqtt_publish);
STATIC int handle_at_mqtt_publish(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				  uint32_t param_count)
{
	int err = mqtt_pub_datamode_check(cmd_type);

	if (err != 0) {
		return err;
	}
	err = mqtt_publish_command(cmd_type, parser, param_count);
#if defined(CONFIG_MQTT_VERSION_5_0)
	/* do_mqtt_publish() clears the properties once it has sent them, and data mode
	 * clears them when it ends.
	 */
	if (err != 0) {
		mqtt_pub_props_clear();
	}
#endif
	return err;
}

/* Shared AT#XMQTTSUB and AT#XMQTTUNSUB handling; only AT#XMQTTSUB takes <qos>. */
static int handle_at_mqtt_subscription(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				       uint32_t param_count, uint16_t op)
{
	int err;
	uint16_t qos = 0;
	char topic[MQTT_MAX_TOPIC_LEN];
	size_t topic_sz = sizeof(topic);

	switch (cmd_type) {
	case AT_PARSER_CMD_TYPE_SET:
		if (!ctx.connected) {
			return -ENOTCONN;
		}
		if (param_count != (op == AT_MQTTSUB_SUB ? 3 : 2)) {
			return -EINVAL;
		}
		err = util_string_get(parser, 1, topic, &topic_sz);
		if (err < 0) {
			return err;
		}
		if (op == AT_MQTTSUB_SUB) {
			err = at_parser_num_get(parser, 2, &qos);
			if (err < 0) {
				return err;
			}
		}
		return do_mqtt_subscribe(op, topic, topic_sz, qos);

	case AT_PARSER_CMD_TYPE_TEST:
		if (op == AT_MQTTSUB_SUB) {
			rsp_send("\r\n#XMQTTSUB: <topic>,(0,1,2)\r\n");
		} else {
			rsp_send("\r\n#XMQTTUNSUB: <topic>\r\n");
		}
		return 0;

	default:
		return -EINVAL;
	}
}

SM_AT_CMD_CUSTOM(xmqttsub, "AT#XMQTTSUB", handle_at_mqtt_subscribe);
STATIC int handle_at_mqtt_subscribe(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				    uint32_t param_count)
{
	return handle_at_mqtt_subscription(cmd_type, parser, param_count, AT_MQTTSUB_SUB);
}

SM_AT_CMD_CUSTOM(xmqttunsub, "AT#XMQTTUNSUB", handle_at_mqtt_unsubscribe);
STATIC int handle_at_mqtt_unsubscribe(enum at_parser_cmd_type cmd_type,
				      struct at_parser *parser, uint32_t param_count)
{
	return handle_at_mqtt_subscription(cmd_type, parser, param_count, AT_MQTTSUB_UNSUB);
}

static int sm_at_mqtt_init(void)
{
	memset(&ctx, 0, sizeof(ctx));
	ctx.sec_tag = SEC_TAG_TLS_INVALID;

	do_mqtt_config(SM_DEFAULT_CID, CONFIG_MQTT_KEEPALIVE, MQTT_CLEAN_SESSION_INIT,
		       SM_MQTT_VERSION_DEFAULT, 0);

	return 0;
}
SYS_INIT(sm_at_mqtt_init, APPLICATION, 0);
