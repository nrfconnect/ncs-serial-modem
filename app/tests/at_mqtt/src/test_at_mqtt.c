/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/**
 * @file test_at_mqtt.c
 *
 * Unit tests for sm_at_mqtt.c.
 *
 * Covers:
 *   - Basic MQTT flow: AT#XMQTTCFG (set/read), AT#XMQTTCON connect/read/
 *     disconnect, AT#XMQTTPUB, AT#XMQTTSUB, AT#XMQTTUNSUB.
 *   - Reception of an incoming PUBLISH whose payload is delivered by the MQTT
 *     library in several parts, including a -EAGAIN that forces the drain to
 *     span multiple socket poll-callback invocations.
 *
 * The MQTT library is mocked with CMock. The socket poll callback registered
 * via SO_POLLCB is captured from the zsock_setsockopt() mock and invoked from
 * the test to simulate socket-readable events; the resulting work runs on
 * sm_work_q, so k_sleep() is used to let it complete.
 */

#include "unity.h"
#include <zephyr/kernel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include "sm_at_host.h"
#include "uart_stub.h"

/* CMock-generated mocks */
#include "cmock_nrf_modem_at.h"
#include "zephyr/net/cmock_socket.h"
#include "zephyr/net/cmock_mqtt.h"

#include <zephyr/net/socket_ncs.h>
#include <zephyr/net/mqtt.h>

/* Response capture helpers (stubs/sm_at_host_stubs.c) */
extern const char *get_captured_response(void);
extern size_t get_captured_response_len(void);
extern void clear_captured_response(void);
extern void mqtt_evt_handler(struct mqtt_client *const c, const struct mqtt_evt *evt);
extern int mqtt_check_packet_size(size_t remaining);
extern int mqtt_message_id_next(void);

/* Poll callback registered by sm_at_mqtt.c via SO_POLLCB. */
static socket_ncs_pollcb_t mqtt_pollcb;

/* Simulated incoming PUBLISH, consumed by the mqtt_input/read stubs. */
static const char *pub_topic_in;
static const char *pub_payload_in;
static size_t pub_payload_len;
static size_t pub_payload_off;
static bool eagain_emitted;
/* Message Expiry Interval of the simulated incoming PUBLISH, 0 when absent. */
static uint32_t pub_msg_expiry_in;
/* QoS of the simulated incoming PUBLISH. */
static uint8_t pub_qos_in;
/* Optional hook that adds properties to the simulated incoming PUBLISH. */
static void (*pub_props_in)(struct mqtt_publish_param *param);
/* Bytes expected ahead of the #XMQTTMSG header, such as #XMQTTMSGPROP lines. */
static const uint8_t *frame_prefix;
static size_t frame_prefix_len;

/* zsock_setsockopt stub: capture the SO_POLLCB callback, accept everything. */
static int setsockopt_stub(int socket, int level, int option_name,
			   const void *option_value, net_socklen_t option_len, int calls)
{
	if (option_name == SO_POLLCB && option_value != NULL) {
		const struct socket_ncs_pollcb *pcb = option_value;

		mqtt_pollcb = pcb->callback;
	}
	return 0;
}

/* zsock_getaddrinfo stub: resolve any host to a fixed IPv4 address. */
static int getaddrinfo_stub(const char *host, const char *service,
			    const struct zsock_addrinfo *hints,
			    struct zsock_addrinfo **res, int calls)
{
	/* The address storage must be large enough for the full struct
	 * net_sockaddr that util_resolve_host() copies out of ai_addr.
	 */
	static struct {
		struct zsock_addrinfo ai;
		union {
			struct net_sockaddr sa;
			struct net_sockaddr_in sa_in;
			struct net_sockaddr_in6 sa_in6;
		} addr;
	} result;

	memset(&result, 0, sizeof(result));
	result.addr.sa_in.sin_family = AF_INET;
	result.addr.sa_in.sin_port = net_htons(1883);
	result.addr.sa_in.sin_addr.s_addr = net_htonl(0xC0A80001); /* 192.168.0.1 */

	result.ai.ai_family = AF_INET;
	result.ai.ai_socktype = SOCK_STREAM;
	result.ai.ai_protocol = IPPROTO_TCP;
	result.ai.ai_addrlen = sizeof(result.addr.sa_in);
	result.ai.ai_addr = &result.addr.sa;
	result.ai.ai_next = NULL;

	*res = &result.ai;
	return 0;
}

/* mqtt_input stub: deliver a single MQTT_EVT_PUBLISH to the client callback. */
static int mqtt_input_stub(struct mqtt_client *client, int calls)
{
	struct mqtt_evt evt;

	memset(&evt, 0, sizeof(evt));
	evt.type = MQTT_EVT_PUBLISH;
	evt.result = 0;
	evt.param.publish.message.topic.qos = pub_qos_in;
	evt.param.publish.message.topic.topic.utf8 = (uint8_t *)pub_topic_in;
	evt.param.publish.message.topic.topic.size = strlen(pub_topic_in);
	evt.param.publish.message.payload.len = pub_payload_len;
	evt.param.publish.message_id = 1;
#if defined(CONFIG_MQTT_VERSION_5_0)
	evt.param.publish.prop.message_expiry_interval = pub_msg_expiry_in;
	evt.param.publish.prop.rx.has_message_expiry_interval = pub_msg_expiry_in != 0;
#endif
	if (pub_props_in != NULL) {
		pub_props_in(&evt.param.publish);
	}

	client->evt_cb(client, &evt);
	return 0;
}

/* mqtt_read_publish_payload stub: hand back the payload in 5-byte chunks and
 * return -EAGAIN once at the halfway point so the drain must resume on a later
 * poll-callback invocation.
 */
static int mqtt_read_payload_stub(struct mqtt_client *client, void *buffer, size_t length,
				  int calls)
{
	size_t remaining = pub_payload_len - pub_payload_off;
	size_t chunk;

	if (remaining == 0) {
		return 0;
	}

	if (!eagain_emitted && pub_payload_off >= pub_payload_len / 2) {
		eagain_emitted = true;
		return -EAGAIN;
	}

	chunk = MIN(remaining, (size_t)5);
	chunk = MIN(chunk, length);
	memcpy(buffer, pub_payload_in + pub_payload_off, chunk);
	pub_payload_off += chunk;
	return (int)chunk;
}

void setUp(void)
{
	clear_captured_response();

	mqtt_pollcb = NULL;
	pub_topic_in = NULL;
	pub_payload_in = NULL;
	pub_payload_len = 0;
	pub_payload_off = 0;
	eagain_emitted = false;
	pub_msg_expiry_in = 0;
	pub_qos_in = MQTT_QOS_0_AT_MOST_ONCE;
	pub_props_in = NULL;
	frame_prefix = NULL;
	frame_prefix_len = 0;

	__cmock_zsock_setsockopt_Stub(setsockopt_stub);
	__cmock_mqtt_keepalive_time_left_IgnoreAndReturn(60000);
#if defined(CONFIG_MQTT_VERSION_5_0)
	/* Property reporting is global state; a failed test must not leave it on. */
	send_at_command("AT#XMQTTMSGPROP=0\r\n");
#endif
	/* So is the Will. */
	send_at_command("AT#XMQTTWILL=\"\"\r\n");
	clear_captured_response();
}

void tearDown(void)
{
	/* Let any pending sm_work_q work run before the next test. */
	k_sleep(K_MSEC(1));

	__cmock_zsock_setsockopt_Stub(NULL);
	__cmock_zsock_getaddrinfo_Stub(NULL);
	__cmock_mqtt_input_Stub(NULL);
	__cmock_mqtt_read_publish_payload_Stub(NULL);
}

/* Connect to the broker (non-secure) and assert success. */
static void mqtt_connect_ok(void)
{
	const char *resp;

	__cmock_zsock_getaddrinfo_Stub(getaddrinfo_stub);
	__cmock_zsock_freeaddrinfo_Ignore();
	__cmock_mqtt_connect_ExpectAnyArgsAndReturn(0);

	send_at_command("AT#XMQTTCON=1,\"user\",\"pass\",\"broker.example.com\",1883\r\n");

	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));
	TEST_ASSERT_NOT_NULL(mqtt_pollcb);
}

/*
 * Test: Basic MQTT command flow.
 * - Configure, connect, publish, subscribe, unsubscribe, disconnect.
 */
void test_mqtt_basic(void)
{
	const char *resp;

	/* Configure client id, keep-alive and clean-session. */
	send_at_command("AT#XMQTTCFG=\"test_client\",60,1\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));

	/* Read back the configuration. */
	clear_captured_response();
	send_at_command("AT#XMQTTCFG?\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTCFG:"));
	TEST_ASSERT_NOT_NULL(strstr(resp, "test_client"));
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));

	/* Connect to the broker. */
	clear_captured_response();
	mqtt_connect_ok();

	/* Read the connection status. */
	clear_captured_response();
	send_at_command("AT#XMQTTCON?\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTCON: 1"));
	TEST_ASSERT_NOT_NULL(strstr(resp, "broker.example.com"));

	/* Publish a message. */
	clear_captured_response();
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTPUB=\"my/topic\",\"hello\",0,0\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));

	/* Subscribe to a topic. */
	clear_captured_response();
	__cmock_mqtt_subscribe_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTSUB=\"my/topic\",0\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));

	/* Unsubscribe. */
	clear_captured_response();
	__cmock_mqtt_unsubscribe_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTUNSUB=\"my/topic\"\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));

	/* Disconnect. */
	clear_captured_response();
	__cmock_mqtt_disconnect_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTCON=0\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));
}

static uint8_t connect_protocol_version;
static struct mqtt_client *connected_client;

/* Will of the last CONNECT; the topic and message stay valid until the Will changes. */
static struct {
	const struct mqtt_topic *topic;
	const struct mqtt_utf8 *message;
	uint8_t retain;
	uint32_t delay;
	uint32_t expiry;
} connect_will;

static int mqtt_connect_version_stub(struct mqtt_client *client, int num_calls)
{
	ARG_UNUSED(num_calls);

	connect_protocol_version = client->protocol_version;
	connected_client = client;
	connect_will.topic = client->will_topic;
	connect_will.message = client->will_message;
	connect_will.retain = client->will_retain;
#if defined(CONFIG_MQTT_VERSION_5_0)
	connect_will.delay = client->will_prop.will_delay_interval;
	connect_will.expiry = client->will_prop.message_expiry_interval;
#endif
	return 0;
}

/* Configure with cfg_cmd, connect, and check the CONNECT protocol version. */
static void mqtt_connect_version(const char *cfg_cmd, uint8_t expected_version)
{
	const char *resp;

	connect_protocol_version = 0;

	send_at_command(cfg_cmd);
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));

	clear_captured_response();
	__cmock_zsock_getaddrinfo_Stub(getaddrinfo_stub);
	__cmock_zsock_freeaddrinfo_Ignore();
	__cmock_mqtt_connect_Stub(mqtt_connect_version_stub);
	send_at_command("AT#XMQTTCON=1,\"user\",\"pass\",\"broker.example.com\",1883\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));
	TEST_ASSERT_EQUAL_UINT8(expected_version, connect_protocol_version);
	__cmock_mqtt_connect_Stub(NULL);
	clear_captured_response();
}

static void mqtt_disconnect_ok(void)
{
	const char *resp;

	clear_captured_response();
	__cmock_mqtt_disconnect_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTCON=0\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));
	clear_captured_response();
}

/* Configure with cfg_cmd, connect, check the CONNECT protocol version, disconnect. */
static void mqtt_connect_with_version(const char *cfg_cmd, uint8_t expected_version)
{
	mqtt_connect_version(cfg_cmd, expected_version);
	mqtt_disconnect_ok();
}

static void assert_mqtt_utf8(const char *expected, const struct mqtt_utf8 *actual)
{
	TEST_ASSERT_NOT_NULL(actual);
	TEST_ASSERT_EQUAL_UINT(strlen(expected), actual->size);
	TEST_ASSERT_EQUAL_MEMORY(expected, actual->utf8, actual->size);
}

static int forwarding_getaddrinfo_stub(const char *host, const char *service,
				       const struct zsock_addrinfo *hints,
				       struct zsock_addrinfo **res, int calls)
{
	TEST_ASSERT_EQUAL_STRING("forward.example.com", host);
	TEST_ASSERT_EQUAL_STRING("2883:0", service);
	TEST_ASSERT_EQUAL_INT(AF_INET, hints->ai_family);

	int ret = getaddrinfo_stub(host, service, hints, res, calls);
	struct net_sockaddr_in *addr = (struct net_sockaddr_in *)(*res)->ai_addr;

	addr->sin_port = net_htons(2883);
	return ret;
}

static void connect_parameter_forwarding(uint8_t version)
{
	static const struct {
		const char *command;
		const char *username;
		const char *password;
	} cases[] = {
		{"AT#XMQTTCON=1,\"alice\",\"secret\",\"forward.example.com\",2883\r\n", "alice",
		 "secret"},
		{"AT#XMQTTCON=1,\"bob\",\"\",\"forward.example.com\",2883\r\n", "bob", NULL},
		{"AT#XMQTTCON=1,\"\",\"ignored\",\"forward.example.com\",2883\r\n", NULL, NULL},
		{"AT#XMQTTCON=1,\"\",\"\",\"forward.example.com\",2883\r\n", NULL, NULL},
	};
	char command[96];

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		snprintf(command, sizeof(command), "AT#XMQTTCFG=\"forward-client\",123,%u,%u\r\n",
			 (unsigned int)(i % 2), version);
		clear_captured_response();
		send_at_command(command);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
		clear_captured_response();
		__cmock_zsock_getaddrinfo_Stub(forwarding_getaddrinfo_stub);
		__cmock_zsock_freeaddrinfo_Ignore();
		__cmock_mqtt_connect_Stub(mqtt_connect_version_stub);
		connected_client = NULL;
		send_at_command(cases[i].command);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
		TEST_ASSERT_NOT_NULL(connected_client);
		TEST_ASSERT_EQUAL_UINT8(version, connected_client->protocol_version);
		assert_mqtt_utf8("forward-client", &connected_client->client_id);
		TEST_ASSERT_EQUAL_UINT16(123, connected_client->keepalive);
		TEST_ASSERT_EQUAL_UINT8(i % 2, connected_client->clean_session);
		if (cases[i].username != NULL) {
			assert_mqtt_utf8(cases[i].username, connected_client->user_name);
		} else {
			TEST_ASSERT_NULL(connected_client->user_name);
		}
		if (cases[i].password != NULL) {
			assert_mqtt_utf8(cases[i].password, connected_client->password);
		} else {
			TEST_ASSERT_NULL(connected_client->password);
		}
		TEST_ASSERT_EQUAL_INT(MQTT_TRANSPORT_NON_SECURE, connected_client->transport.type);
		const struct net_sockaddr_in *broker = connected_client->broker;

		TEST_ASSERT_NOT_NULL(broker);
		TEST_ASSERT_EQUAL_INT(AF_INET, broker->sin_family);
		TEST_ASSERT_EQUAL_UINT16(net_htons(2883), broker->sin_port);
		TEST_ASSERT_EQUAL_HEX32(net_htonl(0xC0A80001), broker->sin_addr.s_addr);
		TEST_ASSERT_NOT_NULL(connected_client->rx_buf);
		TEST_ASSERT_NOT_NULL(connected_client->tx_buf);
		TEST_ASSERT_EQUAL_UINT(CONFIG_SM_MQTTC_MESSAGE_BUFFER_LEN,
				       connected_client->rx_buf_size);
		TEST_ASSERT_EQUAL_UINT(CONFIG_SM_MQTTC_MESSAGE_BUFFER_LEN,
				       connected_client->tx_buf_size);
		TEST_ASSERT_TRUE(connected_client->evt_cb == mqtt_evt_handler);
		__cmock_mqtt_connect_Stub(NULL);
		mqtt_disconnect_ok();
	}
}

void test_mqtt_connect_parameter_forwarding(void)
{
	connect_parameter_forwarding(MQTT_VERSION_3_1_1);
}

void test_mqtt_connect_parameter_forwarding_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	connect_parameter_forwarding(MQTT_VERSION_5_0);
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

static uint8_t forwarding_qos;
static uint8_t forwarding_retain;
static uint16_t forwarding_message_id;
static unsigned int forwarding_calls;

static int forwarding_publish_stub(struct mqtt_client *client,
				   const struct mqtt_publish_param *param, int calls)
{
	ARG_UNUSED(calls);

	TEST_ASSERT_EQUAL_PTR(connected_client, client);
	assert_mqtt_utf8("out/topic", &param->message.topic.topic);
	TEST_ASSERT_EQUAL_UINT8(forwarding_qos, param->message.topic.qos);
	TEST_ASSERT_EQUAL_UINT8(forwarding_retain, param->retain_flag);
	TEST_ASSERT_EQUAL_UINT8(0, param->dup_flag);
	TEST_ASSERT_EQUAL_UINT(7, param->message.payload.len);
	TEST_ASSERT_EQUAL_MEMORY("payload", param->message.payload.data, 7);
	TEST_ASSERT_NOT_EQUAL(0, param->message_id);
	if (forwarding_calls > 0) {
		TEST_ASSERT_EQUAL_UINT16(forwarding_message_id + 1, param->message_id);
	}
	forwarding_message_id = param->message_id;
	forwarding_calls++;
	return 0;
}

static void publish_parameter_forwarding(uint8_t version)
{
	char command[96];

	snprintf(command, sizeof(command), "AT#XMQTTCFG=\"test_client\",60,1,%u\r\n", version);
	mqtt_connect_version(command, version);
	forwarding_calls = 0;
	forwarding_qos = 0;
	forwarding_retain = 0;
	__cmock_mqtt_publish_Stub(forwarding_publish_stub);
	send_at_command("AT#XMQTTPUB=\"out/topic\",\"payload\"\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	for (uint8_t qos = 0; qos <= 2; qos++) {
		for (uint8_t retain = 0; retain <= 1; retain++) {
			forwarding_qos = qos;
			forwarding_retain = retain;
			snprintf(command, sizeof(command),
				 "AT#XMQTTPUB=\"out/topic\",\"payload\",%u,%u\r\n", qos, retain);
			clear_captured_response();
			send_at_command(command);
			TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
		}
	}
	TEST_ASSERT_EQUAL_UINT(7, forwarding_calls);
	__cmock_mqtt_publish_Stub(NULL);
	mqtt_disconnect_ok();
}

void test_mqtt_publish_parameter_forwarding(void)
{
	publish_parameter_forwarding(MQTT_VERSION_3_1_1);
#if defined(CONFIG_MQTT_VERSION_5_0)
	publish_parameter_forwarding(MQTT_VERSION_5_0);
#endif
}

static int forwarding_subscription_stub(struct mqtt_client *client,
					const struct mqtt_subscription_list *param, int calls)
{
	ARG_UNUSED(calls);

	TEST_ASSERT_EQUAL_PTR(connected_client, client);
	TEST_ASSERT_EQUAL_UINT(1, param->list_count);
	TEST_ASSERT_NOT_NULL(param->list);
	assert_mqtt_utf8("sensors/+/data/#", &param->list[0].topic);
	TEST_ASSERT_EQUAL_UINT8(forwarding_qos, param->list[0].qos);
	TEST_ASSERT_NOT_EQUAL(0, param->message_id);
	if (forwarding_calls > 0) {
		TEST_ASSERT_EQUAL_UINT16(forwarding_message_id + 1, param->message_id);
	}
	forwarding_message_id = param->message_id;
	forwarding_calls++;
	return 0;
}

static void subscription_parameter_forwarding(uint8_t version)
{
	char command[80];

	snprintf(command, sizeof(command), "AT#XMQTTCFG=\"test_client\",60,1,%u\r\n", version);
	mqtt_connect_version(command, version);
	forwarding_calls = 0;
	__cmock_mqtt_subscribe_Stub(forwarding_subscription_stub);
	__cmock_mqtt_unsubscribe_Stub(forwarding_subscription_stub);
	for (uint8_t qos = 0; qos <= 2; qos++) {
		forwarding_qos = qos;
		snprintf(command, sizeof(command), "AT#XMQTTSUB=\"sensors/+/data/#\",%u\r\n", qos);
		clear_captured_response();
		send_at_command(command);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	}
	forwarding_qos = 0;
	clear_captured_response();
	send_at_command("AT#XMQTTUNSUB=\"sensors/+/data/#\"\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	TEST_ASSERT_EQUAL_UINT(4, forwarding_calls);
	__cmock_mqtt_subscribe_Stub(NULL);
	__cmock_mqtt_unsubscribe_Stub(NULL);
	mqtt_disconnect_ok();
}

void test_mqtt_subscription_parameter_forwarding(void)
{
	subscription_parameter_forwarding(MQTT_VERSION_3_1_1);
#if defined(CONFIG_MQTT_VERSION_5_0)
	subscription_parameter_forwarding(MQTT_VERSION_5_0);
#endif
}

/* Pass evt to the MQTT event handler and return the URC output. */
static const char *inject_mqtt_evt(const struct mqtt_evt *evt)
{
	clear_captured_response();
	mqtt_evt_handler(NULL, evt);
	k_sleep(K_MSEC(50));
	/* The URC was sent from the work queue without a waiter for its tx_done credit. */
	uart_stub_tx_done_reset();

	return get_captured_response();
}

static void assert_mqtt_disconnected(void)
{
	clear_captured_response();
	send_at_command("AT#XMQTTCON?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XMQTTCON: 0\r\n"));

	clear_captured_response();
	send_at_command("AT#XMQTTPUB=\"my/topic\",\"hello\",0,0\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
}

static void assert_mqtt_reconnects(void)
{
	clear_captured_response();
	mqtt_connect_ok();
	mqtt_disconnect_ok();
}

#if defined(CONFIG_MQTT_VERSION_5_0)
static void set_server_packet_limit(uint32_t maximum)
{
	struct mqtt_evt evt = {
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.maximum_packet_size = maximum,
		.param.connack.prop.rx.has_maximum_packet_size = true,
	};

	inject_mqtt_evt(&evt);
}

static struct mqtt_evt packet_limit_event;

static int packet_limit_input_stub(struct mqtt_client *client, int calls)
{
	ARG_UNUSED(calls);

	client->evt_cb(client, &packet_limit_event);
	return 0;
}

static void receive_packet_limit_event(void)
{
	struct socket_ncs_pollcb_params params = {
		.fd = 0,
		.events = ZSOCK_POLLIN,
		.revents = ZSOCK_POLLIN,
	};

	__cmock_mqtt_input_Stub(packet_limit_input_stub);
	TEST_ASSERT_NOT_NULL(mqtt_pollcb);
	mqtt_pollcb(&params);
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_reset();
}

static uint16_t inflight_ids[8];
static size_t inflight_calls;
static int inflight_publish_result;

static int inflight_publish_stub(struct mqtt_client *c, const struct mqtt_publish_param *param,
				 int calls)
{
	ARG_UNUSED(c);
	ARG_UNUSED(calls);
	TEST_ASSERT_LESS_THAN(ARRAY_SIZE(inflight_ids), inflight_calls);
	inflight_ids[inflight_calls++] = param->message_id;
	return inflight_publish_result;
}

static void receive_maximum_connect(uint16_t maximum)
{
	struct mqtt_evt evt = {
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.rx.has_receive_maximum = true,
		.param.connack.prop.receive_maximum = maximum,
	};

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	inject_mqtt_evt(&evt);
	inflight_calls = 0;
	inflight_publish_result = 0;
	__cmock_mqtt_publish_Stub(inflight_publish_stub);
}

static void inflight_command(const char *command, bool allowed)
{
	clear_captured_response();
	send_at_command(command);
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), allowed ? "OK" : "ERROR"));
}
#endif

void test_mqtt_receive_maximum_qos1(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	receive_maximum_connect(2);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	inflight_command("AT#XMQTTPUBEMPTY=\"t\",1\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", false);
	inflight_command("AT#XMQTTPUBEMPTY=\"t\",2\r\n", false);
	inflight_command("AT#XMQTTPUB=\"t\",\"\",1,0,3\r\n", false);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",0\r\n", true);
	TEST_ASSERT_EQUAL_UINT(3, inflight_calls);

	struct mqtt_evt evt = {
		.type = MQTT_EVT_PUBACK,
		.param.puback.message_id = 60000,
	};

	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", false);
	evt.param.puback.message_id = inflight_ids[1];
	evt.result = -EBADMSG;
	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", false);
	evt.result = 0;
	evt.param.puback.reason_code = 0x80;
	inject_mqtt_evt(&evt);
	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", false);
	evt.param.puback.message_id = inflight_ids[0];
	inject_mqtt_evt(&evt);
	inflight_publish_result = -EIO;
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", false);
	inflight_publish_result = 0;
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	TEST_ASSERT_EQUAL_UINT(6, inflight_calls);
	__cmock_mqtt_publish_Stub(NULL);
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_receive_maximum_qos2(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	receive_maximum_connect(1);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",2\r\n", true);
	struct mqtt_evt evt = {
		.type = MQTT_EVT_PUBACK,
		.param.puback.message_id = inflight_ids[0],
	};

	inject_mqtt_evt(&evt);
	evt.type = MQTT_EVT_PUBCOMP;
	evt.param.pubcomp.message_id = inflight_ids[0];
	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", false);
	evt.type = MQTT_EVT_PUBREC;
	evt.param.pubrec.message_id = inflight_ids[0];
	evt.param.pubrec.reason_code = 0;
	__cmock_mqtt_publish_qos2_release_ExpectAnyArgsAndReturn(-EIO);
	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", false);
	__cmock_mqtt_publish_qos2_release_ExpectAnyArgsAndReturn(0);
	inject_mqtt_evt(&evt);
	__cmock_mqtt_publish_qos2_release_ExpectAnyArgsAndReturn(0);
	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",2\r\n", false);
	evt.type = MQTT_EVT_PUBCOMP;
	evt.param.pubcomp.message_id = inflight_ids[0];
	evt.result = -EBADMSG;
	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",2\r\n", false);
	evt.result = 0;
	inject_mqtt_evt(&evt);
	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",2\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",2\r\n", false);
	evt.type = MQTT_EVT_PUBREC;
	evt.param.pubrec.message_id = inflight_ids[1];
	evt.param.pubrec.reason_code = 0x80;
	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUBEMPTY=\"t\",1\r\n", true);
	TEST_ASSERT_EQUAL_UINT(3, inflight_calls);
	__cmock_mqtt_publish_Stub(NULL);
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

static uint16_t packet_ids[8];
static size_t packet_id_calls;

static void packet_id_record(uint16_t message_id)
{
	TEST_ASSERT_LESS_THAN(ARRAY_SIZE(packet_ids), packet_id_calls);
	packet_ids[packet_id_calls++] = message_id;
}

static int packet_id_publish_stub(struct mqtt_client *c, const struct mqtt_publish_param *param,
				  int calls)
{
	ARG_UNUSED(c);
	ARG_UNUSED(calls);
	packet_id_record(param->message_id);
	return 0;
}

static int packet_id_subscription_stub(struct mqtt_client *c,
				       const struct mqtt_subscription_list *param, int calls)
{
	ARG_UNUSED(c);
	ARG_UNUSED(calls);
	packet_id_record(param->message_id);
	return 0;
}

static void packet_id_subscription_stubs(bool enable)
{
	packet_id_calls = 0;
	__cmock_mqtt_subscribe_Stub(enable ? packet_id_subscription_stub : NULL);
	__cmock_mqtt_unsubscribe_Stub(enable ? packet_id_subscription_stub : NULL);
}

static void packet_id_command(const char *command)
{
	clear_captured_response();
	send_at_command(command);
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
}

static void packet_id_shared_sequence(uint8_t version)
{
	char command[64];

	snprintf(command, sizeof(command), "AT#XMQTTCFG=\"test_client\",60,1,%u\r\n", version);
	mqtt_connect_version(command, version);
	packet_id_subscription_stubs(true);
	__cmock_mqtt_publish_Stub(packet_id_publish_stub);
	packet_id_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n");
	packet_id_command("AT#XMQTTSUB=\"t\",1\r\n");
	packet_id_command("AT#XMQTTPUB=\"t\",\"x\",2\r\n");
	packet_id_command("AT#XMQTTUNSUB=\"t\"\r\n");
	TEST_ASSERT_EQUAL_UINT(4, packet_id_calls);
	for (size_t i = 1; i < packet_id_calls; i++) {
		TEST_ASSERT_EQUAL_UINT16(packet_ids[0] + i, packet_ids[i]);
	}
	__cmock_mqtt_publish_Stub(NULL);
	packet_id_subscription_stubs(false);
	mqtt_disconnect_ok();
}

void test_mqtt_packet_id_shared_sequence(void)
{
	packet_id_shared_sequence(MQTT_VERSION_3_1_1);
#if defined(CONFIG_MQTT_VERSION_5_0)
	packet_id_shared_sequence(MQTT_VERSION_5_0);
#endif
}

void test_mqtt_packet_id_subscription_tracking_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	receive_maximum_connect(1);
	packet_id_subscription_stubs(true);
	/* Pending subscriptions do not consume Receive Maximum slots. */
	inflight_command("AT#XMQTTSUB=\"t\",1\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", false);

	/* Acknowledgments of the wrong type do not release packet identifiers. */
	struct mqtt_evt evt = {
		.type = MQTT_EVT_SUBACK,
		.param.suback.message_id = inflight_ids[0],
	};

	inject_mqtt_evt(&evt);
	evt = (struct mqtt_evt){
		.type = MQTT_EVT_PUBACK,
		.param.puback.message_id = packet_ids[0],
	};
	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", false);
	evt.param.puback.message_id = inflight_ids[0];
	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	TEST_ASSERT_EQUAL_UINT(2, inflight_calls);
	TEST_ASSERT_NOT_EQUAL(packet_ids[0], inflight_ids[0]);
	TEST_ASSERT_NOT_EQUAL(packet_ids[0], inflight_ids[1]);
	__cmock_mqtt_publish_Stub(NULL);
	packet_id_subscription_stubs(false);
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_packet_id_skips_pending_subscriptions_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	bool released[2] = {false, false};
	int id;

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	packet_id_subscription_stubs(true);
	packet_id_command("AT#XMQTTSUB=\"t\",1\r\n");
	packet_id_command("AT#XMQTTUNSUB=\"t\"\r\n");
	TEST_ASSERT_EQUAL_UINT(2, packet_id_calls);

	/* Wrap the whole identifier space: pending identifiers are never reassigned. */
	for (uint32_t i = 0; i < UINT16_MAX; i++) {
		id = mqtt_message_id_next();
		TEST_ASSERT_GREATER_THAN_INT(0, id);
		TEST_ASSERT_NOT_EQUAL(packet_ids[0], id);
		TEST_ASSERT_NOT_EQUAL(packet_ids[1], id);
	}

	struct mqtt_evt evt = {
		.type = MQTT_EVT_SUBACK,
		.param.suback.message_id = packet_ids[0],
	};

	inject_mqtt_evt(&evt);
	evt = (struct mqtt_evt){
		.type = MQTT_EVT_UNSUBACK,
		.param.unsuback.message_id = packet_ids[1],
	};
	inject_mqtt_evt(&evt);
	for (uint32_t i = 0; i < UINT16_MAX; i++) {
		id = mqtt_message_id_next();
		released[0] |= id == packet_ids[0];
		released[1] |= id == packet_ids[1];
	}
	TEST_ASSERT_TRUE(released[0]);
	TEST_ASSERT_TRUE(released[1]);
	packet_id_subscription_stubs(false);
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_receive_maximum_reset_and_legacy(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	receive_maximum_connect(1);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", false);
	mqtt_disconnect_ok();
	mqtt_connect_ok();
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	struct mqtt_evt evt = {
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.receive_maximum = 0,
	};

	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	mqtt_disconnect_ok();
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	evt.param.connack.prop.rx.has_receive_maximum = true;
	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	__cmock_mqtt_publish_Stub(NULL);
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_receive_maximum_zero(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	packet_limit_event = (struct mqtt_evt){
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.rx.has_receive_maximum = true,
		.param.connack.prop.receive_maximum = 0,
		.param.connack.prop.rx.has_maximum_packet_size = true,
		.param.connack.prop.maximum_packet_size = 100,
	};
	__cmock_mqtt_abort_ExpectAnyArgsAndReturn(0);
	receive_packet_limit_event();
	assert_mqtt_disconnected();
	assert_mqtt_reconnects();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_receive_maximum_datamode(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	receive_maximum_connect(1);
	inflight_command("AT#XMQTTPUB=\"t\",\"\",1,0,3\r\n", true);
	clear_captured_response();
	uart_stub_rx_nowait((const uint8_t *)"abc", 3);
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_reset();
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XDATAMODE: 0\r\n"));
	TEST_ASSERT_EQUAL_UINT(1, inflight_calls);
	inflight_command("AT#XMQTTPUB=\"t\",\"\",2,0,3\r\n", false);
	inflight_command("AT#XMQTTCFG?\r\n", true);
	struct mqtt_evt evt = {
		.type = MQTT_EVT_PUBACK,
		.param.puback.message_id = inflight_ids[0],
	};

	inject_mqtt_evt(&evt);
	inflight_command("AT#XMQTTPUB=\"t\",\"\",2,0,3\r\n", true);
	clear_captured_response();
	uart_stub_rx_nowait((const uint8_t *)"abc", 3);
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_reset();
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XDATAMODE: 0\r\n"));
	TEST_ASSERT_EQUAL_UINT(2, inflight_calls);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", false);
	__cmock_mqtt_publish_Stub(NULL);
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_receive_maximum_abort_reset(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	receive_maximum_connect(1);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",2\r\n", true);
	struct socket_ncs_pollcb_params params = {
		.fd = 0,
		.events = ZSOCK_POLLIN,
		.revents = ZSOCK_POLLHUP,
	};

	__cmock_mqtt_abort_ExpectAnyArgsAndReturn(0);
	mqtt_pollcb(&params);
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_reset();
	assert_mqtt_disconnected();
	mqtt_connect_ok();
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",2\r\n", true);
	TEST_ASSERT_EQUAL_UINT(3, inflight_calls);
	__cmock_mqtt_publish_Stub(NULL);
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

static int empty_publish_stub(struct mqtt_client *client, const struct mqtt_publish_param *param,
			      int calls)
{
	ARG_UNUSED(calls);

	TEST_ASSERT_EQUAL_PTR(connected_client, client);
	assert_mqtt_utf8("empty/topic", &param->message.topic.topic);
	TEST_ASSERT_EQUAL_UINT8(forwarding_qos, param->message.topic.qos);
	TEST_ASSERT_EQUAL_UINT8(forwarding_retain, param->retain_flag);
	TEST_ASSERT_EQUAL_UINT8(0, param->dup_flag);
	TEST_ASSERT_EQUAL_UINT(0, param->message.payload.len);
	TEST_ASSERT_NOT_NULL(param->message.payload.data);
	TEST_ASSERT_NOT_EQUAL(0, param->message_id);
	if (forwarding_calls != 0) {
		TEST_ASSERT_EQUAL_UINT16(forwarding_message_id + 1, param->message_id);
	}
	forwarding_message_id = param->message_id;
	forwarding_calls++;
	return 0;
}

static void publish_empty_version(uint8_t version)
{
	char command[96];

	snprintf(command, sizeof(command), "AT#XMQTTCFG=\"test_client\",60,1,%u\r\n", version);
	mqtt_connect_version(command, version);
	forwarding_calls = 0;
	forwarding_qos = 0;
	forwarding_retain = 0;
	__cmock_mqtt_publish_Stub(empty_publish_stub);
	send_at_command("AT#XMQTTPUBEMPTY=\"empty/topic\"\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	for (uint8_t qos = 0; qos <= 2; qos++) {
		for (uint8_t retain = 0; retain <= 1; retain++) {
			forwarding_qos = qos;
			forwarding_retain = retain;
			snprintf(command, sizeof(command),
				 "AT#XMQTTPUBEMPTY=\"empty/topic\",%u,%u\r\n", qos, retain);
			clear_captured_response();
			send_at_command(command);
			TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
			TEST_ASSERT_NULL(strstr(get_captured_response(), "#XDATAMODE"));
		}
	}
	forwarding_qos = 1;
	forwarding_retain = 0;
	clear_captured_response();
	send_at_command("AT#XMQTTPUBEMPTY=\"empty/topic\",1\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	TEST_ASSERT_EQUAL_UINT(8, forwarding_calls);
	__cmock_mqtt_publish_Stub(NULL);
	clear_captured_response();
	send_at_command("AT#XMQTTCFG?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	mqtt_disconnect_ok();
}

void test_mqtt_publish_empty(void)
{
	publish_empty_version(MQTT_VERSION_3_1_1);
#if defined(CONFIG_MQTT_VERSION_5_0)
	publish_empty_version(MQTT_VERSION_5_0);
#endif
}

void test_mqtt_publish_empty_invalid_parameters(void)
{
	static const char *const commands[] = {
		"AT#XMQTTPUBEMPTY=\"\"\r\n",
		"AT#XMQTTPUBEMPTY=\"empty/topic\",3\r\n",
		"AT#XMQTTPUBEMPTY=\"empty/topic\",-1\r\n",
		"AT#XMQTTPUBEMPTY=\"empty/topic\",0,2\r\n",
		"AT#XMQTTPUBEMPTY=\"empty/topic\",0,-1\r\n",
		"AT#XMQTTPUBEMPTY=\"empty/topic\",\"bad\"\r\n",
		"AT#XMQTTPUBEMPTY=\"empty/topic\",0,0,1\r\n",
		"AT#XMQTTPUBEMPTY=\"empty/topic\",0,0,0,1\r\n",
		"AT#XMQTTPUBEMPTY?\r\n",
		"AT#XMQTTPUBEMPTY\r\n",
	};

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	for (size_t i = 0; i < ARRAY_SIZE(commands); i++) {
		clear_captured_response();
		send_at_command(commands[i]);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	}
	clear_captured_response();
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(-EIO);
	send_at_command("AT#XMQTTPUBEMPTY=\"empty/topic\"\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	mqtt_disconnect_ok();
	send_at_command("AT#XMQTTPUBEMPTY=\"empty/topic\"\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	clear_captured_response();
	send_at_command("AT#XMQTTPUBEMPTY=?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(),
				    "#XMQTTPUBEMPTY: <topic>,(0,1,2),(0,1)" IF_ENABLED(
					    CONFIG_MQTT_VERSION_5_0, ("[,<msg_expiry>]")) "\r\n"));
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
}

static void publish_topic_name_validation(uint8_t version)
{
	static const char *const invalid[] = {
		"AT#XMQTTPUB=\"\",\"x\"\r\n",          "AT#XMQTTPUB=\"\",\"\",0,0,3\r\n",
		"AT#XMQTTPUB=\"+\",\"x\"\r\n",         "AT#XMQTTPUB=\"#\",\"x\"\r\n",
		"AT#XMQTTPUB=\"a/+/b\",\"x\"\r\n",     "AT#XMQTTPUB=\"a/#\",\"x\",1\r\n",
		"AT#XMQTTPUB=\"a/b+\",\"\",0,0,3\r\n", "AT#XMQTTPUBEMPTY=\"a/+\"\r\n",
		"AT#XMQTTPUBEMPTY=\"#\",1,1\r\n",
	};
	static const char *const valid[] = {
		"AT#XMQTTPUB=\"a//b\",\"x\"\r\n",
		"AT#XMQTTPUB=\"/\",\"x\"\r\n",
		"AT#XMQTTPUB=\"$sys-like/a\",\"x\"\r\n",
	};
	char command[64];

	snprintf(command, sizeof(command), "AT#XMQTTCFG=\"test_client\",60,1,%u\r\n", version);
	mqtt_connect_version(command, version);
	/* No mqtt_publish() expectation: an invalid topic must not reach the library. */
	for (size_t i = 0; i < ARRAY_SIZE(invalid); i++) {
		clear_captured_response();
		send_at_command(invalid[i]);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	}
	/* Accepted commands also show that rejected data mode requests did not enter data mode. */
	for (size_t i = 0; i < ARRAY_SIZE(valid); i++) {
		__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
		clear_captured_response();
		send_at_command(valid[i]);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	}
	mqtt_disconnect_ok();
}

void test_mqtt_publish_topic_name_validation(void)
{
	publish_topic_name_validation(MQTT_VERSION_3_1_1);
#if defined(CONFIG_MQTT_VERSION_5_0)
	publish_topic_name_validation(MQTT_VERSION_5_0);
#endif
}

/*
 * Test: AT#XMQTTPUB rejects parameters beyond <msg_expiry>, like AT#XMQTTPUBEMPTY.
 */
void test_mqtt_publish_too_many_parameters(void)
{
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	/* No mqtt_publish() expectation: the request must not reach the library. */
	clear_captured_response();
	send_at_command("AT#XMQTTPUB=\"t\",\"x\",0,0,0,0,1\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	clear_captured_response();
	send_at_command("AT#XMQTTPUB=\"t\",\"\",0,0,3,0,1\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	/* All six parameters are still accepted. */
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	clear_captured_response();
	send_at_command("AT#XMQTTPUB=\"t\",\"x\",0,0,0,0\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	mqtt_disconnect_ok();
}

void test_mqtt_publish_empty_server_limits(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	struct mqtt_evt evt = {
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.rx.has_maximum_qos = true,
		.param.connack.prop.rx.has_retain_available = true,
	};

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	inject_mqtt_evt(&evt);
	send_at_command("AT#XMQTTPUBEMPTY=\"t\",1,0\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	clear_captured_response();
	send_at_command("AT#XMQTTPUBEMPTY=\"t\",0,1\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	clear_captured_response();
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTPUBEMPTY=\"t\",0,0\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));

	for (unsigned int qos = 0; qos <= 2; qos++) {
		char command[64];
		uint32_t size = qos == 0 ? 6 : 8;

		snprintf(command, sizeof(command), "AT#XMQTTPUBEMPTY=\"t\",%u,1\r\n", qos);
		set_server_packet_limit(size - 1);
		send_at_command(command);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
		set_server_packet_limit(size);
		__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
		send_at_command(command);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	}
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_maximum_packet_size_publish(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	char command[80];

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	for (unsigned int qos = 0; qos <= 2; qos++) {
		for (unsigned int retain = 0; retain <= 1; retain++) {
			/* Topic length, topic, optional identifier, property length, payload,
			 * and a two-byte fixed header.
			 */
			uint32_t size = qos == 0 ? 7 : 9;

			snprintf(command, sizeof(command), "AT#XMQTTPUB=\"t\",\"x\",%u,%u\r\n", qos,
				 retain);
			set_server_packet_limit(size - 1);
			send_at_command(command);
			TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
			set_server_packet_limit(size);
			__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
			send_at_command(command);
			TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
		}
	}
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_server_publish_capabilities(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	struct mqtt_evt evt = {
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.rx.has_maximum_qos = true,
		.param.connack.prop.rx.has_retain_available = true,
	};
	char command[96];

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	for (uint8_t maximum = 0; maximum <= 1; maximum++) {
		for (uint8_t available = 0; available <= 1; available++) {
			evt.param.connack.prop.maximum_qos = maximum;
			evt.param.connack.prop.retain_available = available;
			inject_mqtt_evt(&evt);
			for (unsigned int qos = 0; qos <= 2; qos++) {
				for (unsigned int retain = 0; retain <= 1; retain++) {
					bool allowed = qos <= maximum && (!retain || available);

					if (allowed) {
						__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
					}
					snprintf(command, sizeof(command),
						 "AT#XMQTTPUB=\"t\",\"x\",%u,%u\r\n", qos, retain);
					clear_captured_response();
					send_at_command(command);
					TEST_ASSERT_NOT_NULL(strstr(get_captured_response(),
								    allowed ? "OK" : "ERROR"));
				}
			}
			/* Rejected data-mode commands must not switch the host out of AT mode. */
			clear_captured_response();
			send_at_command("AT#XMQTTPUB=\"t\",\"\",2,0,1\r\n");
			TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
			if (!available) {
				clear_captured_response();
				send_at_command("AT#XMQTTPUB=\"t\",\"\",0,1\r\n");
				TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
			}
		}
	}
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_server_subscription_capabilities(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	static const struct {
		const char *filter;
		bool wildcard;
		bool shared;
	} cases[] = {
		{"sensors/data", false, false},
		{"sensors/+", true, false},
		{"sensors/#", true, false},
		{"$share/group/sensors/data", false, true},
		{"$share/group/sensors/+", true, true},
		{"$share/group/sensors/#", true, true},
		{"other/$share/group/data", false, false},
		{"$sharex/group/data", false, false},
	};
	struct mqtt_evt evt = {
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.rx.has_maximum_qos = true,
		.param.connack.prop.rx.has_wildcard_sub_available = true,
		.param.connack.prop.rx.has_shared_sub_available = true,
	};
	char command[120];

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	for (unsigned int wildcard = 0; wildcard <= 1; wildcard++) {
		for (unsigned int shared = 0; shared <= 1; shared++) {
			evt.param.connack.prop.wildcard_sub_available = wildcard;
			evt.param.connack.prop.shared_sub_available = shared;
			inject_mqtt_evt(&evt);
			for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
				bool allowed = (!cases[i].wildcard || wildcard) &&
					       (!cases[i].shared || shared);

				for (unsigned int qos = 0; qos <= 2; qos++) {
					if (allowed) {
						__cmock_mqtt_subscribe_ExpectAnyArgsAndReturn(0);
					}
					snprintf(command, sizeof(command),
						 "AT#XMQTTSUB=\"%s\",%u\r\n", cases[i].filter, qos);
					clear_captured_response();
					send_at_command(command);
					TEST_ASSERT_NOT_NULL(strstr(get_captured_response(),
								    allowed ? "OK" : "ERROR"));
				}
				__cmock_mqtt_unsubscribe_ExpectAnyArgsAndReturn(0);
				snprintf(command, sizeof(command), "AT#XMQTTUNSUB=\"%s\"\r\n",
					 cases[i].filter);
				clear_captured_response();
				send_at_command(command);
				TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
			}
		}
	}
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

#if defined(CONFIG_MQTT_VERSION_5_0)
static void assert_mqtt_unrestricted_requests(void)
{
	clear_captured_response();
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTPUB=\"t\",\"x\",2,1\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	clear_captured_response();
	__cmock_mqtt_subscribe_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTSUB=\"$share/group/t/#\",2\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
}
#endif

void test_mqtt_server_capabilities_defaults_reset_and_isolation(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	struct mqtt_evt evt = {
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.rx.has_maximum_qos = true,
		.param.connack.prop.rx.has_retain_available = true,
		.param.connack.prop.rx.has_wildcard_sub_available = true,
		.param.connack.prop.rx.has_shared_sub_available = true,
	};

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	inject_mqtt_evt(&evt);
	mqtt_disconnect_ok();
	/* No reconfiguration: negotiated capabilities must not survive reconnect. */
	mqtt_connect_ok();
	assert_mqtt_unrestricted_requests();
	/* Zero property values without presence flags must use protocol defaults. */
	evt.param.connack.prop.rx.has_maximum_qos = false;
	evt.param.connack.prop.rx.has_retain_available = false;
	evt.param.connack.prop.rx.has_wildcard_sub_available = false;
	evt.param.connack.prop.rx.has_shared_sub_available = false;
	inject_mqtt_evt(&evt);
	assert_mqtt_unrestricted_requests();
	mqtt_disconnect_ok();

	evt.param.connack.prop.rx.has_maximum_qos = true;
	evt.param.connack.prop.rx.has_retain_available = true;
	evt.param.connack.prop.rx.has_wildcard_sub_available = true;
	evt.param.connack.prop.rx.has_shared_sub_available = true;
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	inject_mqtt_evt(&evt);
	assert_mqtt_unrestricted_requests();
	mqtt_disconnect_ok();

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	evt.result = 0x89;
	inject_mqtt_evt(&evt);
	/* Failed CONNACK does not install restrictions. */
	assert_mqtt_reconnects();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_maximum_packet_size_remaining_length_boundaries(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	static const struct {
		size_t remaining;
		uint32_t size;
	} cases[] = {
		{127, 129},         {128, 131},         {16383, 16386},         {16384, 16388},
		{2097151, 2097155}, {2097152, 2097157}, {268435455, 268435460},
	};

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		set_server_packet_limit(cases[i].size);
		TEST_ASSERT_EQUAL_INT(0, mqtt_check_packet_size(cases[i].remaining));
		TEST_ASSERT_EQUAL_INT(-EMSGSIZE, mqtt_check_packet_size(cases[i].remaining + 1));
		set_server_packet_limit(cases[i].size - 1);
		TEST_ASSERT_EQUAL_INT(-EMSGSIZE, mqtt_check_packet_size(cases[i].remaining));
	}
	set_server_packet_limit(UINT32_MAX);
	TEST_ASSERT_EQUAL_INT(-EMSGSIZE, mqtt_check_packet_size(SIZE_MAX));
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_maximum_packet_size_publish_header_growth(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	char payload[125];
	char command[180];

	memset(payload, 'x', sizeof(payload));
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	for (size_t len = 123; len <= 124; len++) {
		uint32_t size = len == 123 ? 129 : 131;

		payload[len] = '\0';
		snprintf(command, sizeof(command), "AT#XMQTTPUB=\"t\",\"%s\",0,0\r\n", payload);
		set_server_packet_limit(size - 1);
		send_at_command(command);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
		set_server_packet_limit(size);
		__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
		send_at_command(command);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
		payload[len] = 'x';
	}
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

#if defined(CONFIG_MQTT_VERSION_5_0)
static uint32_t expiry_seen[4];
static size_t expiry_calls;

static int expiry_publish_stub(struct mqtt_client *c, const struct mqtt_publish_param *param,
			       int calls)
{
	ARG_UNUSED(c);
	ARG_UNUSED(calls);
	TEST_ASSERT_LESS_THAN(ARRAY_SIZE(expiry_seen), expiry_calls);
	expiry_seen[expiry_calls++] = param->prop.message_expiry_interval;
	return 0;
}
#endif

void test_mqtt_publish_message_expiry_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	static const uint32_t expected[] = {3600, 0, 60, INT32_MAX};
	static const char *const invalid[] = {
		"AT#XMQTTPUB=\"t\",\"x\",0,0,0,-1\r\n",
		"AT#XMQTTPUB=\"t\",\"x\",0,0,0,\"bad\"\r\n",
		"AT#XMQTTPUB=\"t\",\"x\",0,0,0,2147483648\r\n",
		"AT#XMQTTPUBEMPTY=\"t\",0,0,-1\r\n",
		"AT#XMQTTPUBEMPTY=\"t\",0,0,4294967295\r\n",
	};

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	expiry_calls = 0;
	__cmock_mqtt_publish_Stub(expiry_publish_stub);
	packet_id_command("AT#XMQTTPUB=\"t\",\"x\",1,0,0,3600\r\n");
	/* The interval applies to one publication only. */
	packet_id_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n");
	packet_id_command("AT#XMQTTPUBEMPTY=\"t\",0,0,60\r\n");
	packet_id_command("AT#XMQTTPUB=\"t\",\"\",0,0,3,2147483647\r\n");
	clear_captured_response();
	uart_stub_rx_nowait((const uint8_t *)"abc", 3);
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_reset();
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XDATAMODE: 0\r\n"));
	TEST_ASSERT_EQUAL_UINT(ARRAY_SIZE(expected), expiry_calls);
	TEST_ASSERT_EQUAL_UINT32_ARRAY(expected, expiry_seen, ARRAY_SIZE(expected));
	for (size_t i = 0; i < ARRAY_SIZE(invalid); i++) {
		clear_captured_response();
		send_at_command(invalid[i]);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	}
	TEST_ASSERT_EQUAL_UINT(ARRAY_SIZE(expected), expiry_calls);
	__cmock_mqtt_publish_Stub(NULL);

	/* The property adds five bytes to the packet size check. */
	set_server_packet_limit(11);
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	packet_id_command("AT#XMQTTPUB=\"t\",\"x\",0,0,0,0\r\n");
	clear_captured_response();
	send_at_command("AT#XMQTTPUB=\"t\",\"x\",0,0,0,3600\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	set_server_packet_limit(12);
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	packet_id_command("AT#XMQTTPUB=\"t\",\"x\",0,0,0,3600\r\n");
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_publish_message_expiry_3_1_1(void)
{
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	clear_captured_response();
	send_at_command("AT#XMQTTPUB=\"t\",\"x\",0,0,0,3600\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	clear_captured_response();
	send_at_command("AT#XMQTTPUBEMPTY=\"t\",0,0,3600\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	packet_id_command("AT#XMQTTPUB=\"t\",\"x\",0,0,0,0\r\n");
	mqtt_disconnect_ok();
}

#if defined(CONFIG_MQTT_VERSION_5_0)
static struct {
	uint16_t alias;
	char topic[16];
} alias_seen[8];
static size_t alias_calls;
static int alias_publish_result;

static int alias_publish_stub(struct mqtt_client *c, const struct mqtt_publish_param *param,
			      int calls)
{
	ARG_UNUSED(c);
	ARG_UNUSED(calls);
	TEST_ASSERT_LESS_THAN(ARRAY_SIZE(alias_seen), alias_calls);
	TEST_ASSERT_LESS_THAN(sizeof(alias_seen[0].topic), param->message.topic.topic.size);
	alias_seen[alias_calls].alias = param->prop.topic_alias;
	memcpy(alias_seen[alias_calls].topic, param->message.topic.topic.utf8,
	       param->message.topic.topic.size);
	alias_seen[alias_calls].topic[param->message.topic.topic.size] = '\0';
	alias_calls++;
	return alias_publish_result;
}

static void alias_connect_evt(const struct mqtt_evt *connack)
{
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	inject_mqtt_evt(connack);
	memset(alias_seen, 0, sizeof(alias_seen));
	alias_calls = 0;
	alias_publish_result = 0;
	__cmock_mqtt_publish_Stub(alias_publish_stub);
}

static void alias_connect(bool has_maximum, uint16_t maximum)
{
	struct mqtt_evt evt = {
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.rx.has_topic_alias_maximum = has_maximum,
		.param.connack.prop.topic_alias_maximum = maximum,
	};

	alias_connect_evt(&evt);
}

static void alias_publish(const char *topic, bool allowed)
{
	char command[48];

	snprintf(command, sizeof(command), "AT#XMQTTPUB=\"%s\",\"x\"\r\n", topic);
	inflight_command(command, allowed);
}

/* Check the topic and alias of the i-th sent PUBLISH; "" means the alias replaced it. */
static void assert_alias(size_t i, uint16_t alias, const char *topic)
{
	TEST_ASSERT_LESS_THAN(alias_calls, i);
	TEST_ASSERT_EQUAL_UINT16(alias, alias_seen[i].alias);
	TEST_ASSERT_EQUAL_STRING(topic, alias_seen[i].topic);
}

static void alias_disconnect(void)
{
	__cmock_mqtt_publish_Stub(NULL);
	mqtt_disconnect_ok();
}
#endif

void test_mqtt_topic_alias_assignment_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	/* The broker allows more aliases than the local limit of 2. */
	alias_connect(true, 10);
	alias_publish("t/a", true);
	alias_publish("t/a", true);
	alias_publish("t/b", true);
	/* No free alias: the topic is sent in full, without reassigning an alias. */
	alias_publish("t/c", true);
	alias_publish("t/b", true);
	inflight_command("AT#XMQTTPUBEMPTY=\"t/a\"\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t/b\",\"\",0,0,3\r\n", true);
	clear_captured_response();
	uart_stub_rx_nowait((const uint8_t *)"abc", 3);
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_reset();
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XDATAMODE: 0\r\n"));
	TEST_ASSERT_EQUAL_UINT(7, alias_calls);
	assert_alias(0, 1, "t/a");
	assert_alias(1, 1, "");
	assert_alias(2, 2, "t/b");
	assert_alias(3, 0, "t/c");
	assert_alias(4, 2, "");
	assert_alias(5, 1, "");
	assert_alias(6, 2, "");
	alias_disconnect();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_topic_alias_broker_limit_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	/* Absent or zero Topic Alias Maximum: no aliases. */
	alias_connect(false, 10);
	alias_publish("t/a", true);
	alias_publish("t/a", true);
	assert_alias(0, 0, "t/a");
	assert_alias(1, 0, "t/a");
	alias_disconnect();
	alias_connect(true, 0);
	alias_publish("t/a", true);
	alias_publish("t/a", true);
	assert_alias(1, 0, "t/a");
	alias_disconnect();

	/* The broker limit applies when it is below the local limit. */
	alias_connect(true, 1);
	alias_publish("t/a", true);
	alias_publish("t/b", true);
	alias_publish("t/a", true);
	assert_alias(0, 1, "t/a");
	assert_alias(1, 0, "t/b");
	assert_alias(2, 1, "");
	alias_disconnect();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_topic_alias_reset_and_failure_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	alias_connect(true, 2);
	/* A failed send does not record the alias. */
	alias_publish_result = -EIO;
	alias_publish("t/a", false);
	alias_publish_result = 0;
	alias_publish("t/a", true);
	alias_publish("t/a", true);
	assert_alias(0, 1, "t/a");
	assert_alias(1, 1, "t/a");
	assert_alias(2, 1, "");
	alias_disconnect();

	/* Aliases do not survive a new network connection. */
	alias_connect(true, 2);
	alias_publish("t/a", true);
	assert_alias(0, 1, "t/a");
	alias_disconnect();

	/* MQTT 3.1.1 has no topic aliases. */
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	alias_calls = 0;
	__cmock_mqtt_publish_Stub(alias_publish_stub);
	alias_publish("t/a", true);
	alias_publish("t/a", true);
	assert_alias(0, 0, "t/a");
	assert_alias(1, 0, "t/a");
	alias_disconnect();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_topic_alias_packet_size_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	struct mqtt_evt evt = {
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.rx.has_topic_alias_maximum = true,
		.param.connack.prop.topic_alias_maximum = 2,
		.param.connack.prop.rx.has_maximum_packet_size = true,
		.param.connack.prop.maximum_packet_size = 18,
	};

	alias_connect_evt(&evt);
	/* Assigning an alias adds three bytes: 2 + 9 + 1 + 1 + 3 = 16, packet size 18. */
	inflight_command("AT#XMQTTPUB=\"topic/abc\",\"x\"\r\n", true);
	/* The alias replaces the topic: 2 + 0 + 10 + 1 + 3 = 16, without it 22. */
	inflight_command("AT#XMQTTPUB=\"topic/abc\",\"0123456789\"\r\n", true);
	/* 2 + 10 + 1 + 1 + 3 = 17, packet size 19, but 16 without the new alias. */
	inflight_command("AT#XMQTTPUB=\"topic/abcd\",\"x\"\r\n", false);
	/* The rejected request did not consume alias 2. */
	inflight_command("AT#XMQTTPUB=\"topic/abd\",\"x\"\r\n", true);
	TEST_ASSERT_EQUAL_UINT(3, alias_calls);
	assert_alias(0, 1, "topic/abc");
	assert_alias(1, 1, "");
	assert_alias(2, 2, "topic/abd");
	alias_disconnect();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_maximum_packet_size_subscriptions(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	set_server_packet_limit(8);
	send_at_command("AT#XMQTTSUB=\"t\",2\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	set_server_packet_limit(9);
	__cmock_mqtt_subscribe_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTSUB=\"t\",2\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	set_server_packet_limit(7);
	send_at_command("AT#XMQTTUNSUB=\"t\"\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	set_server_packet_limit(8);
	__cmock_mqtt_unsubscribe_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTUNSUB=\"t\"\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_maximum_packet_size_negotiation_and_reset(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	struct mqtt_evt evt = {
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.maximum_packet_size = 1,
	};

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	inject_mqtt_evt(&evt);
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTPUB=\"t\",\"x\"\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	set_server_packet_limit(2);
	send_at_command("AT#XMQTTPUB=\"t\",\"x\"\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	mqtt_disconnect_ok();

	/* Reconnect without reconfiguring: the previous broker's limit must not persist. */
	mqtt_connect_ok();
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTPUB=\"t\",\"x\"\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	mqtt_disconnect_ok();

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	evt.param.connack.prop.rx.has_maximum_packet_size = true;
	inject_mqtt_evt(&evt);
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTPUB=\"t\",\"x\"\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	mqtt_disconnect_ok();

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	evt.result = 0x89;
	inject_mqtt_evt(&evt);
	TEST_ASSERT_EQUAL_INT(0, mqtt_check_packet_size(7));
	/* A rejected CONNACK already marks the client disconnected. */
	assert_mqtt_reconnects();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_maximum_packet_size_mandatory_acknowledgments(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	for (size_t i = 0; i < 4; i++) {
		mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
		packet_limit_event = (struct mqtt_evt){0};
		switch (i) {
		case 0:
		case 1:
			packet_limit_event.type = MQTT_EVT_PUBLISH;
			packet_limit_event.param.publish.message.topic.qos =
				i == 0 ? MQTT_QOS_1_AT_LEAST_ONCE : MQTT_QOS_2_EXACTLY_ONCE;
			packet_limit_event.param.publish.message.topic.topic =
				(struct mqtt_utf8)MQTT_UTF8_LITERAL("t");
			packet_limit_event.param.publish.message_id = 1;
			break;
		case 2:
			packet_limit_event.type = MQTT_EVT_PUBREC;
			packet_limit_event.param.pubrec.message_id = 1;
			break;
		default:
			packet_limit_event.type = MQTT_EVT_PUBREL;
			packet_limit_event.param.pubrel.message_id = 1;
			break;
		}
		set_server_packet_limit(4);
		switch (i) {
		case 0:
			__cmock_mqtt_publish_qos1_ack_ExpectAnyArgsAndReturn(0);
			break;
		case 1:
			__cmock_mqtt_publish_qos2_receive_ExpectAnyArgsAndReturn(0);
			break;
		case 2:
			__cmock_mqtt_publish_qos2_release_ExpectAnyArgsAndReturn(0);
			break;
		default:
			__cmock_mqtt_publish_qos2_complete_ExpectAnyArgsAndReturn(0);
			break;
		}
		/* The smallest usable limit fits every acknowledgment. */
		receive_packet_limit_event();
		mqtt_disconnect_ok();
	}
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_maximum_packet_size_invalid_or_unusable_limit(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	/* A limit below 4 bytes cannot fit the acknowledgments, so the client disconnects. */
	for (uint32_t limit = 0; limit <= 4; limit++) {
		mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
		packet_limit_event = (struct mqtt_evt){
			.type = MQTT_EVT_CONNACK,
			.param.connack.prop.maximum_packet_size = limit,
			.param.connack.prop.rx.has_maximum_packet_size = true,
		};
		if (limit < 4) {
			__cmock_mqtt_abort_ExpectAnyArgsAndReturn(0);
		}
		receive_packet_limit_event();
		if (limit < 4) {
			TEST_ASSERT_NULL(connected_client->rx_buf);
			assert_mqtt_disconnected();
		} else {
			mqtt_disconnect_ok();
		}
	}
	assert_mqtt_reconnects();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_dns_failure_recovery(void)
{
	send_at_command("AT#XMQTTCFG=\"test_client\",60,1,4\r\n");
	clear_captured_response();
	__cmock_zsock_getaddrinfo_ExpectAnyArgsAndReturn(DNS_EAI_AGAIN);
	__cmock_zsock_gai_strerror_ExpectAndReturn(DNS_EAI_AGAIN, "Temporary failure");
	send_at_command("AT#XMQTTCON=1,\"user\",\"pass\",\"broker.example.com\",1883\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	assert_mqtt_disconnected();
	assert_mqtt_reconnects();
}

void test_mqtt_connect_failure_recovery(void)
{
	send_at_command("AT#XMQTTCFG=\"test_client\",60,1,4\r\n");
	clear_captured_response();
	__cmock_zsock_getaddrinfo_Stub(getaddrinfo_stub);
	__cmock_zsock_freeaddrinfo_Ignore();
	__cmock_mqtt_connect_ExpectAnyArgsAndReturn(-ECONNREFUSED);
	send_at_command("AT#XMQTTCON=1,\"user\",\"pass\",\"broker.example.com\",1883\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	assert_mqtt_disconnected();
	assert_mqtt_reconnects();
}

static int setsockopt_fail_stub(int socket, int level, int option_name, const void *option_value,
				net_socklen_t option_len, int calls)
{
	errno = EIO;
	return -1;
}

/*
 * Test: Failing to arm the poll callback after a successful connect aborts the library
 * connection instead of leaving its socket open.
 */
void test_mqtt_connect_poll_arm_failure_recovery(void)
{
	send_at_command("AT#XMQTTCFG=\"test_client\",60,1,4\r\n");
	clear_captured_response();
	__cmock_zsock_getaddrinfo_Stub(getaddrinfo_stub);
	__cmock_zsock_freeaddrinfo_Ignore();
	__cmock_mqtt_connect_ExpectAnyArgsAndReturn(0);
	__cmock_zsock_setsockopt_Stub(setsockopt_fail_stub);
	__cmock_mqtt_abort_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTCON=1,\"user\",\"pass\",\"broker.example.com\",1883\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	__cmock_zsock_setsockopt_Stub(setsockopt_stub);
	assert_mqtt_disconnected();
	assert_mqtt_reconnects();
}

static void mqtt_poll_failure(short revents)
{
	struct socket_ncs_pollcb_params params = {
		.fd = 0,
		.events = ZSOCK_POLLIN,
		.revents = revents,
	};

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	__cmock_mqtt_abort_ExpectAnyArgsAndReturn(0);
	TEST_ASSERT_NOT_NULL(mqtt_pollcb);
	mqtt_pollcb(&params);
	k_sleep(K_MSEC(50));
	uart_stub_tx_done_drain();
	TEST_ASSERT_NULL(connected_client->rx_buf);
	TEST_ASSERT_NULL(connected_client->tx_buf);
	TEST_ASSERT_NULL(connected_client->broker);
	assert_mqtt_disconnected();
	assert_mqtt_reconnects();
}

void test_mqtt_poll_error_recovery(void)
{
	mqtt_poll_failure(ZSOCK_POLLERR);
}

void test_mqtt_poll_hangup_recovery(void)
{
	mqtt_poll_failure(ZSOCK_POLLHUP);
}

void test_mqtt_poll_invalid_recovery(void)
{
	mqtt_poll_failure(ZSOCK_POLLNVAL);
}

void test_mqtt_input_failure_recovery(void)
{
	__cmock_mqtt_input_ExpectAnyArgsAndReturn(-EBADMSG);
	mqtt_poll_failure(ZSOCK_POLLIN);
}

void test_mqtt_disconnect_failure_recovery(void)
{
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	__cmock_mqtt_disconnect_ExpectAnyArgsAndReturn(-ENOTCONN);
	__cmock_mqtt_abort_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTCON=0\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	TEST_ASSERT_NULL(connected_client->rx_buf);
	TEST_ASSERT_NULL(connected_client->broker);
	assert_mqtt_disconnected();
	assert_mqtt_reconnects();
}

void test_mqtt_broker_disconnect_recovery(void)
{
	struct mqtt_evt evt = {.type = MQTT_EVT_DISCONNECT};
	const char *resp;

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	resp = inject_mqtt_evt(&evt);
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTEVT: 1,0\r\n"));
	assert_mqtt_disconnected();
	assert_mqtt_reconnects();
}

/* Transport of the last CONNECT. */
static struct {
	enum mqtt_transport_type type;
	sec_tag_t sec_tag;
	int session_cache;
} connect_tls;

static int mqtt_connect_tls_stub(struct mqtt_client *client, int num_calls)
{
	const struct mqtt_sec_config *cfg = &client->transport.tls.config;

	ARG_UNUSED(num_calls);

	connect_tls.type = client->transport.type;
	connect_tls.sec_tag = cfg->sec_tag_count > 0 ? cfg->sec_tag_list[0] : SEC_TAG_TLS_INVALID;
	connect_tls.session_cache = cfg->session_cache;
	return 0;
}

/* Connect over TLS with con_cmd, check the read response, and disconnect. */
static void mqtt_connect_tls(const char *con_cmd, const char *expected_read)
{
	memset(&connect_tls, 0, sizeof(connect_tls));
	send_at_command("AT#XMQTTCFG=\"test_client\",60,1\r\n");
	clear_captured_response();
	__cmock_zsock_getaddrinfo_Stub(getaddrinfo_stub);
	__cmock_zsock_freeaddrinfo_Ignore();
	__cmock_mqtt_connect_Stub(mqtt_connect_tls_stub);
	send_at_command(con_cmd);
	__cmock_mqtt_connect_Stub(NULL);
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	TEST_ASSERT_EQUAL(MQTT_TRANSPORT_SECURE, connect_tls.type);
	TEST_ASSERT_EQUAL_INT(42, connect_tls.sec_tag);

	clear_captured_response();
	send_at_command("AT#XMQTTCON?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), expected_read));
	mqtt_disconnect_ok();
}

/*
 * Test: <session_cache> enables the TLS session cache for one connection only.
 */
void test_mqtt_connect_tls_session_cache(void)
{
	mqtt_connect_tls("AT#XMQTTCON=1,\"\",\"\",\"broker.example.com\",8883,42,1\r\n",
			 "#XMQTTCON: 1,\"test_client\",\"broker.example.com\",8883,42,1\r\n");
	TEST_ASSERT_EQUAL(TLS_SESSION_CACHE_ENABLED, connect_tls.session_cache);

	mqtt_connect_tls("AT#XMQTTCON=1,\"\",\"\",\"broker.example.com\",8883,42\r\n",
			 "#XMQTTCON: 1,\"test_client\",\"broker.example.com\",8883,42,0\r\n");
	TEST_ASSERT_EQUAL(TLS_SESSION_CACHE_DISABLED, connect_tls.session_cache);

	mqtt_connect_tls("AT#XMQTTCON=1,\"\",\"\",\"broker.example.com\",8883,42,1\r\n",
			 "#XMQTTCON: 1,\"test_client\",\"broker.example.com\",8883,42,1\r\n");
	mqtt_connect_tls("AT#XMQTTCON=1,\"\",\"\",\"broker.example.com\",8883,42,0\r\n",
			 "#XMQTTCON: 1,\"test_client\",\"broker.example.com\",8883,42,0\r\n");
	TEST_ASSERT_EQUAL(TLS_SESSION_CACHE_DISABLED, connect_tls.session_cache);

	send_at_command("AT#XMQTTCON=?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), ",<sec_tag>,<session_cache>\r\n"));
}

/*
 * Test: <session_cache> is rejected without a security tag or with an invalid value.
 */
void test_mqtt_connect_tls_session_cache_invalid(void)
{
	static const char *const cmds[] = {
		"AT#XMQTTCON=1,\"\",\"\",\"broker.example.com\",8883,42,2\r\n",
		"AT#XMQTTCON=1,\"\",\"\",\"broker.example.com\",1883,,1\r\n",
		"AT#XMQTTCON=1,\"\",\"\",\"broker.example.com\",1883,-1,1\r\n",
	};

	for (size_t i = 0; i < ARRAY_SIZE(cmds); i++) {
		clear_captured_response();
		send_at_command(cmds[i]);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
		assert_mqtt_disconnected();
	}
	assert_mqtt_reconnects();
}

/*
 * Test: The client connects using MQTT 3.1.1 when the version is omitted.
 */
void test_mqtt_connect_default_version(void)
{
	mqtt_connect_with_version("AT#XMQTTCFG=\"test_client\",60,1\r\n", MQTT_VERSION_3_1_1);
}

/*
 * Test: The client connects using MQTT 3.1.1 when version 4 is given.
 */
void test_mqtt_connect_version_3_1_1(void)
{
	mqtt_connect_with_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
}

/*
 * Test: Version 5 is accepted only when the library supports MQTT 5.0.
 */
void test_mqtt_connect_version_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	const char *resp;

	mqtt_connect_with_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);

	send_at_command("AT#XMQTTCFG?\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTCFG: \"test_client\",60,1,5"));
#else
	const char *resp;

	send_at_command("AT#XMQTTCFG=\"test_client\",60,1,5\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "ERROR"));
#endif
}

/*
 * Test: Unsupported version values are rejected and the read command
 * reports the version.
 */
void test_mqtt_config_version(void)
{
	const char *resp;

	send_at_command("AT#XMQTTCFG=\"test_client\",60,1,3\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "ERROR"));

	clear_captured_response();
	send_at_command("AT#XMQTTCFG=\"test_client\",60,1,6\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "ERROR"));

	clear_captured_response();
	send_at_command("AT#XMQTTCFG=\"test_client\",30,0\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));

	clear_captured_response();
	send_at_command("AT#XMQTTCFG?\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTCFG: \"test_client\",30,0" IF_ENABLED(
						  CONFIG_MQTT_VERSION_5_0, (",4,0")) "\r\n"));

	clear_captured_response();
	send_at_command("AT#XMQTTCFG=?\r\n");
	resp = get_captured_response();
	const char *syntax = "#XMQTTCFG: <client_id>,<keep_alive>,<clean_session>" IF_ENABLED(
		CONFIG_MQTT_VERSION_5_0, (",<version>,<session_expiry>")) "\r\n";

	TEST_ASSERT_NOT_NULL(strstr(resp, syntax));
}

static void assert_client_id(const char *expected)
{
	char line[96];

	snprintf(line, sizeof(line), "#XMQTTCFG: \"%s\",", expected);
	clear_captured_response();
	send_at_command("AT#XMQTTCFG?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), line));
}

/*
 * Test: A rejected AT#XMQTTCFG does not change the client ID used for the next connection.
 */
void test_mqtt_config_rejected_keeps_client_id(void)
{
	static const char *const rejected[] = {
		"AT#XMQTTCFG=\"second_id\",60,1,6\r\n",
		"AT#XMQTTCFG=\"second_id\",60,2\r\n",
		/* Values that a cast to uint8_t would turn into 0 and 1. */
		"AT#XMQTTCFG=\"second_id\",60,256\r\n",
		"AT#XMQTTCFG=\"second_id\",60,257\r\n",
		"AT#XMQTTCFG=\"second_id\",60,1,4,10\r\n",
		"AT#XMQTTCFG=\"second_id\",\"bad\"\r\n",
		/* 65 characters, one more than the maximum. */
		"AT#XMQTTCFG=\"client id with sixty-five characters is one longer than "
		"the limit\"\r\n",
	};

	send_at_command("AT#XMQTTCFG=\"first_id\",60,1\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	for (size_t i = 0; i < ARRAY_SIZE(rejected); i++) {
		clear_captured_response();
		send_at_command(rejected[i]);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
		assert_client_id("first_id");
	}

	clear_captured_response();
	connected_client = NULL;
	__cmock_zsock_getaddrinfo_Stub(getaddrinfo_stub);
	__cmock_zsock_freeaddrinfo_Ignore();
	__cmock_mqtt_connect_Stub(mqtt_connect_version_stub);
	send_at_command("AT#XMQTTCON=1,\"user\",\"pass\",\"broker.example.com\",1883\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	__cmock_mqtt_connect_Stub(NULL);
	TEST_ASSERT_NOT_NULL(connected_client);
	TEST_ASSERT_EQUAL_UINT(strlen("first_id"), connected_client->client_id.size);
	TEST_ASSERT_EQUAL_MEMORY("first_id", connected_client->client_id.utf8, strlen("first_id"));

	/* Configuration is rejected while connected. */
	clear_captured_response();
	send_at_command("AT#XMQTTCFG=\"second_id\",60,1\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	assert_client_id("first_id");
	mqtt_disconnect_ok();
}

/*
 * Test: A session expiry interval is accepted only with MQTT 5.0.
 */
void test_mqtt_config_session_expiry(void)
{
	const char *resp;

	send_at_command("AT#XMQTTCFG=\"test_client\",60,0,4,300\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "ERROR"));

	clear_captured_response();
	send_at_command("AT#XMQTTCFG=\"test_client\",60,0,4,0\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));

	clear_captured_response();
	send_at_command("AT#XMQTTCFG=\"test_client\",60,0,5,300\r\n");
	resp = get_captured_response();
#if defined(CONFIG_MQTT_VERSION_5_0)
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));

	clear_captured_response();
	send_at_command("AT#XMQTTCFG?\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTCFG: \"test_client\",60,0,5,300\r\n"));

	/* Reconfiguring without the parameter resets the interval. */
	clear_captured_response();
	send_at_command("AT#XMQTTCFG=\"test_client\",60,0,5\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));

	clear_captured_response();
	send_at_command("AT#XMQTTCFG?\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTCFG: \"test_client\",60,0,5,0\r\n"));

	/* -1 means that the session does not expire. Other values are limited to INT32_MAX. */
	static const struct {
		const char *value;
		const char *read;
	} values[] = {
		{"-1", ",5,-1\r\n"},  {"2147483647", ",5,2147483647\r\n"},
		{"-2", NULL},         {"2147483648", NULL},
		{"4294967295", NULL},
	};
	char command[64];

	for (size_t i = 0; i < ARRAY_SIZE(values); i++) {
		snprintf(command, sizeof(command), "AT#XMQTTCFG=\"test_client\",60,0,5,%s\r\n",
			 values[i].value);
		clear_captured_response();
		send_at_command(command);
		resp = get_captured_response();
		TEST_ASSERT_NOT_NULL(strstr(resp, values[i].read != NULL ? "OK" : "ERROR"));
		if (values[i].read != NULL) {
			clear_captured_response();
			send_at_command("AT#XMQTTCFG?\r\n");
			TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), values[i].read));
		}
	}
#else
	TEST_ASSERT_NOT_NULL(strstr(resp, "ERROR"));
#endif
}

/*
 * Test: MQTT 3.1.1 events keep the two-field #XMQTTEVT format.
 */
void test_mqtt_evt_no_reason_code_3_1_1(void)
{
	const char *resp;
	struct mqtt_evt evt = {
		.type = MQTT_EVT_PUBACK,
		.result = 0,
		.param.puback.message_id = 1,
	};
	char expected[32];

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);

	resp = inject_mqtt_evt(&evt);
	snprintf(expected, sizeof(expected), "#XMQTTEVT: %d,0\r\n", MQTT_EVT_PUBACK);
	TEST_ASSERT_NOT_NULL(strstr(resp, expected));

	evt = (struct mqtt_evt){
		.type = MQTT_EVT_CONNACK,
		.param.connack.session_present_flag = 1,
	};
	resp = inject_mqtt_evt(&evt);
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTEVT: 0,0\r\n"));
	evt.param.connack.session_present_flag = 0;
	resp = inject_mqtt_evt(&evt);
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTEVT: 0,0\r\n"));

	mqtt_disconnect_ok();
}

void test_mqtt_connack_session_present_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	const char *resp;
	struct mqtt_evt evt = {.type = MQTT_EVT_CONNACK};

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,0,5,300\r\n", MQTT_VERSION_5_0);

	resp = inject_mqtt_evt(&evt);
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTEVT: 0,0,0\r\n"));

	evt.param.connack.session_present_flag = 1;
	resp = inject_mqtt_evt(&evt);
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTEVT: 0,0,1\r\n"));

	/* The broker's Session Expiry Interval follows Session Present. */
	evt.param.connack.prop.rx.has_session_expiry_interval = true;
	evt.param.connack.prop.session_expiry_interval = 120;
	resp = inject_mqtt_evt(&evt);
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTEVT: 0,0,1,120\r\n"));
	evt.param.connack.prop.session_expiry_interval = UINT32_MAX;
	resp = inject_mqtt_evt(&evt);
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTEVT: 0,0,1,-1\r\n"));
	/* Broker values above INT32_MAX are reported as not expiring. */
	evt.param.connack.prop.session_expiry_interval = 3000000000U;
	resp = inject_mqtt_evt(&evt);
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTEVT: 0,0,1,-1\r\n"));
	evt.param.connack.prop.rx.has_session_expiry_interval = false;

	mqtt_disconnect_ok();

	evt.result = 0x89;
	resp = inject_mqtt_evt(&evt);
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTEVT: 0,137\r\n"));

	evt.result = -EINVAL;
	resp = inject_mqtt_evt(&evt);
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTEVT: 0,-1\r\n"));
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_server_keep_alive(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	struct mqtt_evt evt = {.type = MQTT_EVT_CONNACK};
	const char *resp;

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);

	evt.param.connack.prop.server_keep_alive = 10;
	inject_mqtt_evt(&evt);
	TEST_ASSERT_EQUAL_UINT16(60, connected_client->keepalive);

	evt.param.connack.prop.rx.has_server_keep_alive = true;
	inject_mqtt_evt(&evt);
	TEST_ASSERT_EQUAL_UINT16(10, connected_client->keepalive);

	clear_captured_response();
	send_at_command("AT#XMQTTCFG?\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "#XMQTTCFG: \"test_client\",60,1,5,0\r\n"));

	evt.param.connack.prop.server_keep_alive = 120;
	inject_mqtt_evt(&evt);
	TEST_ASSERT_EQUAL_UINT16(120, connected_client->keepalive);

	evt.param.connack.prop.server_keep_alive = 0;
	inject_mqtt_evt(&evt);
	TEST_ASSERT_EQUAL_UINT16(0, connected_client->keepalive);
	mqtt_disconnect_ok();

	clear_captured_response();
	__cmock_zsock_getaddrinfo_Stub(getaddrinfo_stub);
	__cmock_zsock_freeaddrinfo_Ignore();
	__cmock_mqtt_connect_Stub(mqtt_connect_version_stub);
	send_at_command("AT#XMQTTCON=1,\"user\",\"pass\",\"broker.example.com\",1883\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	TEST_ASSERT_EQUAL_UINT16(60, connected_client->keepalive);
	__cmock_mqtt_connect_Stub(NULL);
	mqtt_disconnect_ok();

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	evt.result = 0x89;
	evt.param.connack.prop.server_keep_alive = 10;
	inject_mqtt_evt(&evt);
	TEST_ASSERT_EQUAL_UINT16(60, connected_client->keepalive);

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	evt.result = 0;
	inject_mqtt_evt(&evt);
	TEST_ASSERT_EQUAL_UINT16(60, connected_client->keepalive);
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

#if defined(CONFIG_MQTT_VERSION_5_0)
static K_SEM_DEFINE(keepalive_calls, 0, 10);
static uint16_t server_keepalive;

static int keepalive_time_left_stub(const struct mqtt_client *client, int calls)
{
	ARG_UNUSED(calls);

	return client->keepalive == 0 ? -1 : client->keepalive * 1000;
}

static int keepalive_live_stub(struct mqtt_client *client, int calls)
{
	ARG_UNUSED(calls);

	TEST_ASSERT_EQUAL_UINT16(server_keepalive, client->keepalive);
	k_sem_give(&keepalive_calls);
	return 0;
}

static int keepalive_connack_stub(struct mqtt_client *client, int calls)
{
	struct mqtt_evt evt = {
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop = {
				.server_keep_alive = server_keepalive,
				.rx.has_server_keep_alive = true,
			},
	};

	ARG_UNUSED(calls);
	client->evt_cb(client, &evt);
	return 0;
}

static void receive_server_keepalive(uint16_t interval)
{
	struct socket_ncs_pollcb_params params = {
		.fd = 0,
		.events = ZSOCK_POLLIN,
		.revents = ZSOCK_POLLIN,
	};

	server_keepalive = interval;
	__cmock_mqtt_input_Stub(keepalive_connack_stub);
	TEST_ASSERT_NOT_NULL(mqtt_pollcb);
	mqtt_pollcb(&params);
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_drain();
	TEST_ASSERT_EQUAL_UINT16(interval, connected_client->keepalive);
}

static void start_keepalive_test(const char *cfg_cmd)
{
	k_sem_reset(&keepalive_calls);
	__cmock_mqtt_keepalive_time_left_Stub(keepalive_time_left_stub);
	__cmock_mqtt_live_Stub(keepalive_live_stub);
	mqtt_connect_version(cfg_cmd, MQTT_VERSION_5_0);
}
#endif

void test_mqtt_server_keep_alive_reschedules_work(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	start_keepalive_test("AT#XMQTTCFG=\"test_client\",60,1,5\r\n");
	receive_server_keepalive(1);

	/* Both executions must precede the original 60-second deadline. */
	TEST_ASSERT_NOT_EQUAL(0, k_sem_take(&keepalive_calls, K_MSEC(500)));
	TEST_ASSERT_EQUAL_INT(0, k_sem_take(&keepalive_calls, K_SECONDS(2)));
	TEST_ASSERT_EQUAL_INT(0, k_sem_take(&keepalive_calls, K_SECONDS(2)));

	mqtt_disconnect_ok();
	k_sem_reset(&keepalive_calls);
	TEST_ASSERT_NOT_EQUAL(0, k_sem_take(&keepalive_calls, K_SECONDS(2)));
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_maximum_packet_size_keepalive(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	start_keepalive_test("AT#XMQTTCFG=\"test_client\",60,1,5\r\n");
	server_keepalive = 1;
	/* Keep-alive pings work with the smallest usable limit. */
	packet_limit_event = (struct mqtt_evt){
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.maximum_packet_size = 4,
		.param.connack.prop.server_keep_alive = 1,
		.param.connack.prop.rx.has_maximum_packet_size = true,
		.param.connack.prop.rx.has_server_keep_alive = true,
	};
	receive_packet_limit_event();
	TEST_ASSERT_EQUAL_INT(0, k_sem_take(&keepalive_calls, K_SECONDS(2)));
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_server_keep_alive_zero_stops_work(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	start_keepalive_test("AT#XMQTTCFG=\"test_client\",1,1,5\r\n");
	receive_server_keepalive(1);
	TEST_ASSERT_EQUAL_INT(0, k_sem_take(&keepalive_calls, K_SECONDS(2)));

	receive_server_keepalive(0);
	k_sem_reset(&keepalive_calls);
	TEST_ASSERT_NOT_EQUAL(0, k_sem_take(&keepalive_calls, K_SECONDS(2)));
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_server_keep_alive_enables_work(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	start_keepalive_test("AT#XMQTTCFG=\"test_client\",0,1,5\r\n");
	TEST_ASSERT_NOT_EQUAL(0, k_sem_take(&keepalive_calls, K_MSEC(100)));

	receive_server_keepalive(1);
	TEST_ASSERT_EQUAL_INT(0, k_sem_take(&keepalive_calls, K_SECONDS(2)));
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

/*
 * Test: MQTT 5.0 acknowledgment reason codes are reported in #XMQTTEVT.
 */
void test_mqtt_evt_reason_codes_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	const char *resp;
	uint8_t suback_rc = 0x87;
	uint8_t unsuback_rc = 0x11;
	struct mqtt_evt evt;
	char expected[32];

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);

	/* PUBACK: No matching subscribers. */
	evt = (struct mqtt_evt){
		.type = MQTT_EVT_PUBACK,
		.param.puback = {.message_id = 1, .reason_code = 0x10},
	};
	resp = inject_mqtt_evt(&evt);
	snprintf(expected, sizeof(expected), "#XMQTTEVT: %d,0,16\r\n", MQTT_EVT_PUBACK);
	TEST_ASSERT_NOT_NULL(strstr(resp, expected));

	/* SUBACK: Not authorized. */
	evt = (struct mqtt_evt){
		.type = MQTT_EVT_SUBACK,
		.param.suback = {.message_id = 2, .return_codes = {.data = &suback_rc, .len = 1}},
	};
	resp = inject_mqtt_evt(&evt);
	snprintf(expected, sizeof(expected), "#XMQTTEVT: %d,0,135\r\n", MQTT_EVT_SUBACK);
	TEST_ASSERT_NOT_NULL(strstr(resp, expected));

	/* UNSUBACK: No subscription existed. */
	evt = (struct mqtt_evt){
		.type = MQTT_EVT_UNSUBACK,
		.param.unsuback = {.message_id = 3,
				   .reason_codes = {.data = &unsuback_rc, .len = 1}},
	};
	resp = inject_mqtt_evt(&evt);
	snprintf(expected, sizeof(expected), "#XMQTTEVT: %d,0,17\r\n", MQTT_EVT_UNSUBACK);
	TEST_ASSERT_NOT_NULL(strstr(resp, expected));

	/* A failed decode reports the error without a reason code. */
	evt = (struct mqtt_evt){
		.type = MQTT_EVT_PUBACK,
		.result = -EINVAL,
	};
	resp = inject_mqtt_evt(&evt);
	snprintf(expected, sizeof(expected), "#XMQTTEVT: %d,-1\r\n", MQTT_EVT_PUBACK);
	TEST_ASSERT_NOT_NULL(strstr(resp, expected));

	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

/*
 * Test: A PUBREC with a failure reason code is not followed by PUBREL.
 */
void test_mqtt_pubrec_failure_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	const char *resp;
	struct mqtt_evt evt;
	char expected[32];

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);

	/* Success: PUBREL is sent. */
	__cmock_mqtt_publish_qos2_release_ExpectAnyArgsAndReturn(0);
	evt = (struct mqtt_evt){
		.type = MQTT_EVT_PUBREC,
		.param.pubrec = {.message_id = 5, .reason_code = 0},
	};
	resp = inject_mqtt_evt(&evt);
	snprintf(expected, sizeof(expected), "#XMQTTEVT: %d,0,0\r\n", MQTT_EVT_PUBREC);
	TEST_ASSERT_NOT_NULL(strstr(resp, expected));

	/* Quota exceeded: no PUBREL. CMock fails the test on an unexpected call. */
	evt = (struct mqtt_evt){
		.type = MQTT_EVT_PUBREC,
		.param.pubrec = {.message_id = 6, .reason_code = 0x97},
	};
	resp = inject_mqtt_evt(&evt);
	snprintf(expected, sizeof(expected), "#XMQTTEVT: %d,0,151\r\n", MQTT_EVT_PUBREC);
	TEST_ASSERT_NOT_NULL(strstr(resp, expected));

	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_ack_decode_errors(void)
{
	static const enum mqtt_evt_type types[] = {
		MQTT_EVT_PUBACK,  MQTT_EVT_PUBREC, MQTT_EVT_PUBREL,
		MQTT_EVT_PUBCOMP, MQTT_EVT_SUBACK, MQTT_EVT_UNSUBACK,
	};
	char expected[48];

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	for (size_t i = 0; i < ARRAY_SIZE(types); i++) {
		struct mqtt_evt evt = {.type = types[i], .result = -EBADMSG};

		snprintf(expected, sizeof(expected), "#XMQTTEVT: %d,-1\r\n", types[i]);
		TEST_ASSERT_NOT_NULL(strstr(inject_mqtt_evt(&evt), expected));
	}
	mqtt_disconnect_ok();

#if defined(CONFIG_MQTT_VERSION_5_0)
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	for (size_t i = 0; i < ARRAY_SIZE(types); i++) {
		struct mqtt_evt evt = {.type = types[i], .result = -EBADMSG};

		snprintf(expected, sizeof(expected), "#XMQTTEVT: %d,-1\r\n", types[i]);
		TEST_ASSERT_NOT_NULL(strstr(inject_mqtt_evt(&evt), expected));
	}
	mqtt_disconnect_ok();
#endif
}

void test_mqtt_ack_format_3_1_1(void)
{
	struct mqtt_evt events[] = {
		{.type = MQTT_EVT_PUBACK, .param.puback.message_id = 1},
		{.type = MQTT_EVT_PUBREC, .param.pubrec.message_id = 2},
		{.type = MQTT_EVT_PUBREL, .param.pubrel.message_id = 3},
		{.type = MQTT_EVT_PUBCOMP, .param.pubcomp.message_id = 4},
		{.type = MQTT_EVT_SUBACK},
		{.type = MQTT_EVT_UNSUBACK},
	};
	char expected[48];

#if defined(CONFIG_MQTT_VERSION_5_0)
	uint8_t reason = 0x80;

	events[0].param.puback.reason_code = 0x80;
	events[1].param.pubrec.reason_code = 0x10;
	events[2].param.pubrel.reason_code = 0x92;
	events[3].param.pubcomp.reason_code = 0x92;
	events[4].param.suback.return_codes.data = &reason;
	events[4].param.suback.return_codes.len = 1;
	events[5].param.unsuback.reason_codes.data = &reason;
	events[5].param.unsuback.reason_codes.len = 1;
#endif

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	__cmock_mqtt_publish_qos2_release_ExpectAnyArgsAndReturn(0);
	__cmock_mqtt_publish_qos2_complete_ExpectAnyArgsAndReturn(0);
	for (size_t i = 0; i < ARRAY_SIZE(events); i++) {
		snprintf(expected, sizeof(expected), "#XMQTTEVT: %d,0\r\n", events[i].type);
		TEST_ASSERT_NOT_NULL(strstr(inject_mqtt_evt(&events[i]), expected));
	}
	mqtt_disconnect_ok();
}

void test_mqtt_ack_reason_code_matrix_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	uint8_t reason = 0;
	struct mqtt_evt events[] = {
		{.type = MQTT_EVT_PUBACK},
		{.type = MQTT_EVT_PUBREC},
		{.type = MQTT_EVT_PUBREL},
		{.type = MQTT_EVT_PUBCOMP},
		{.type = MQTT_EVT_SUBACK, .param.suback.return_codes = {.data = &reason, .len = 1}},
		{.type = MQTT_EVT_UNSUBACK,
		 .param.unsuback.reason_codes = {.data = &reason, .len = 1}},
	};
	char expected[48];

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	for (size_t pass = 0; pass < 2; pass++) {
		reason = pass == 0 ? 0 : 0x80;
		events[0].param.puback.reason_code = reason;
		events[1].param.pubrec.reason_code = reason;
		events[2].param.pubrel.reason_code = pass == 0 ? 0 : 0x92;
		events[3].param.pubcomp.reason_code = pass == 0 ? 0 : 0x92;
		if (pass == 0) {
			__cmock_mqtt_publish_qos2_release_ExpectAnyArgsAndReturn(0);
		}
		__cmock_mqtt_publish_qos2_complete_ExpectAnyArgsAndReturn(0);
		for (size_t i = 0; i < ARRAY_SIZE(events); i++) {
			int code = pass != 0 && (i == 2 || i == 3) ? 0x92 : reason;

			snprintf(expected, sizeof(expected), "#XMQTTEVT: %d,0,%d\r\n",
				 events[i].type, code);
			TEST_ASSERT_NOT_NULL(strstr(inject_mqtt_evt(&events[i]), expected));
		}
	}

	events[4].param.suback.return_codes.len = 0;
	events[4].param.suback.return_codes.data = NULL;
	TEST_ASSERT_NOT_NULL(strstr(inject_mqtt_evt(&events[4]), "#XMQTTEVT: 7,0\r\n"));
	events[5].param.unsuback.reason_codes.len = 0;
	events[5].param.unsuback.reason_codes.data = NULL;
	TEST_ASSERT_NOT_NULL(strstr(inject_mqtt_evt(&events[5]), "#XMQTTEVT: 8,0\r\n"));
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_qos2_send_errors_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	struct mqtt_evt evt = {
		.type = MQTT_EVT_PUBREC,
		.param.pubrec = {.message_id = 7, .reason_code = 0x10},
	};

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	__cmock_mqtt_publish_qos2_release_ExpectAnyArgsAndReturn(-EIO);
	TEST_ASSERT_NOT_NULL(strstr(inject_mqtt_evt(&evt), "#XMQTTEVT: 4,-1,16\r\n"));

	evt = (struct mqtt_evt){
		.type = MQTT_EVT_PUBREL,
		.param.pubrel = {.message_id = 8, .reason_code = 0x92},
	};
	__cmock_mqtt_publish_qos2_complete_ExpectAnyArgsAndReturn(-EIO);
	TEST_ASSERT_NOT_NULL(strstr(inject_mqtt_evt(&evt), "#XMQTTEVT: 5,-1,146\r\n"));

	/* Exercise the numeric failure threshold, independent of packet validity checks. */
	evt = (struct mqtt_evt){
		.type = MQTT_EVT_PUBREC,
		.param.pubrec = {.message_id = 9, .reason_code = 127},
	};
	__cmock_mqtt_publish_qos2_release_ExpectAnyArgsAndReturn(0);
	TEST_ASSERT_NOT_NULL(strstr(inject_mqtt_evt(&evt), "#XMQTTEVT: 4,0,127\r\n"));
	evt.param.pubrec.reason_code = 128;
	TEST_ASSERT_NOT_NULL(strstr(inject_mqtt_evt(&evt), "#XMQTTEVT: 4,0,128\r\n"));
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

void test_mqtt_broker_disconnect_reason_codes_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	static const int results[] = {0, 0x8e, -ECONNRESET};
	char expected[48];

	for (size_t i = 0; i < ARRAY_SIZE(results); i++) {
		struct mqtt_evt evt = {.type = MQTT_EVT_DISCONNECT, .result = results[i]};

		mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
		/* Broker codes are reported as is, and local errors as -1. */
		snprintf(expected, sizeof(expected), "#XMQTTEVT: 1,%d\r\n", MAX(results[i], -1));
		TEST_ASSERT_NOT_NULL(strstr(inject_mqtt_evt(&evt), expected));
		assert_mqtt_disconnected();
	}
	assert_mqtt_reconnects();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

#if defined(CONFIG_MQTT_VERSION_5_0)
static uint32_t connect_session_expiry;

static int mqtt_connect_session_stub(struct mqtt_client *client, int num_calls)
{
	ARG_UNUSED(num_calls);

	connect_session_expiry = client->prop.session_expiry_interval;
	return 0;
}
#endif

/*
 * Test: The session expiry interval is passed to the MQTT library.
 */
void test_mqtt_connect_session_expiry_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	const char *resp;

	connect_session_expiry = 0;

	send_at_command("AT#XMQTTCFG=\"test_client\",60,0,5,3600\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));

	clear_captured_response();
	__cmock_zsock_getaddrinfo_Stub(getaddrinfo_stub);
	__cmock_zsock_freeaddrinfo_Ignore();
	__cmock_mqtt_connect_Stub(mqtt_connect_session_stub);
	send_at_command("AT#XMQTTCON=1,\"user\",\"pass\",\"broker.example.com\",1883\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));
	TEST_ASSERT_EQUAL_UINT32(3600, connect_session_expiry);
	__cmock_mqtt_connect_Stub(NULL);

	mqtt_disconnect_ok();

	/* -1 sends the value that does not expire. */
	send_at_command("AT#XMQTTCFG=\"test_client\",60,0,5,-1\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	clear_captured_response();
	__cmock_mqtt_connect_Stub(mqtt_connect_session_stub);
	send_at_command("AT#XMQTTCON=1,\"user\",\"pass\",\"broker.example.com\",1883\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, connect_session_expiry);
	__cmock_mqtt_connect_Stub(NULL);

	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

/*
 * Test: Incoming PUBLISH whose payload is delivered in several parts.
 * - The read stub returns the payload in small chunks and injects one -EAGAIN,
 *   forcing the drain to resume on a second poll-callback invocation.
 * - The full topic, full payload and the terminating #XMQTTEVT must be output.
 */
void test_mqtt_publish_received_in_parts(void)
{
	const char *resp;
	struct socket_ncs_pollcb_params params = {
		.fd = 0,
		.events = ZSOCK_POLLIN,
		.revents = ZSOCK_POLLIN,
	};

	mqtt_connect_ok();

	pub_topic_in = "device/data";
	pub_payload_in = "0123456789ABCDEFGHIJ"; /* 20 bytes */
	pub_payload_len = strlen(pub_payload_in);
	pub_payload_off = 0;
	eagain_emitted = false;

	__cmock_mqtt_input_Stub(mqtt_input_stub);
	__cmock_mqtt_read_publish_payload_Stub(mqtt_read_payload_stub);

	clear_captured_response();

	/* First readable event: PUBLISH header + topic, drain until -EAGAIN. */
	TEST_ASSERT_NOT_NULL(mqtt_pollcb);
	mqtt_pollcb(&params);
	k_sleep(K_MSEC(20));

	/* Second readable event: resume and finish draining the payload. */
	TEST_ASSERT_NOT_NULL(mqtt_pollcb);
	mqtt_pollcb(&params);
	k_sleep(K_MSEC(20));

	resp = get_captured_response();

	const char *hdr = strstr(resp, "#XMQTTMSG:");
	const char *topic = strstr(resp, "device/data");
	const char *payload = strstr(resp, "0123456789ABCDEFGHIJ");
	const char *evt = strstr(resp, "#XMQTTEVT:");

	TEST_ASSERT_NOT_NULL(hdr);
	TEST_ASSERT_NOT_NULL(topic);
	TEST_ASSERT_NOT_NULL(payload);
	TEST_ASSERT_NOT_NULL(evt);

	/* Framing order: length header before topic/payload, completion event last. */
	TEST_ASSERT_TRUE(hdr < topic);
	TEST_ASSERT_TRUE(topic < payload);
	TEST_ASSERT_TRUE(payload < evt);

	/* The whole payload must have been consumed from the library. */
	TEST_ASSERT_EQUAL_UINT(pub_payload_len, pub_payload_off);

	/* Drain the stale tx_done semaphore credit left by the poll-work transmits.
	 * mqtt_pollcb() was called directly (no uart_stub_rx waiter), so tx_done_work
	 * fired without being consumed, which would cause the next send_at_command to
	 * return before its response is ready.
	 */
	uart_stub_tx_done_drain();

	/* Disconnect. */
	clear_captured_response();
	__cmock_mqtt_disconnect_ExpectAnyArgsAndReturn(0);
	send_at_command("AT#XMQTTCON=0\r\n");
	resp = get_captured_response();
	TEST_ASSERT_NOT_NULL(strstr(resp, "OK"));
}

static const uint8_t binary_payload[] = {'A', 0, '\r', '\n', 0xff, '"', 'Z'};
static size_t published_bytes;
static size_t expected_publish_size;

static int binary_publish_stub(struct mqtt_client *client, const struct mqtt_publish_param *param,
			       int calls)
{
	ARG_UNUSED(calls);

	TEST_ASSERT_EQUAL_PTR(connected_client, client);
	assert_mqtt_utf8("my/topic", &param->message.topic.topic);
	TEST_ASSERT_EQUAL_UINT8(MQTT_QOS_0_AT_MOST_ONCE, param->message.topic.qos);
	TEST_ASSERT_EQUAL_UINT8(0, param->retain_flag);
	TEST_ASSERT_EQUAL_UINT8(0, param->dup_flag);
	TEST_ASSERT_NOT_EQUAL(0, param->message_id);
	TEST_ASSERT_EQUAL_UINT(expected_publish_size, param->message.payload.len);
	for (size_t i = 0; i < expected_publish_size; i++) {
		TEST_ASSERT_EQUAL_HEX8(binary_payload[i % sizeof(binary_payload)],
				       ((const uint8_t *)param->message.payload.data)[i]);
	}
	published_bytes += param->message.payload.len;
	return 0;
}

void test_mqtt_maximum_packet_size_datamode(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	uint8_t terminated[sizeof(binary_payload) + 3];

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	set_server_packet_limit(19);
	send_at_command("AT#XMQTTPUB=\"my/topic\",\"\",0,0,7\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	clear_captured_response();
	send_at_command("AT#XMQTTCFG?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));

	set_server_packet_limit(20);
	published_bytes = 0;
	expected_publish_size = sizeof(binary_payload);
	__cmock_mqtt_publish_Stub(binary_publish_stub);
	send_at_command("AT#XMQTTPUB=\"my/topic\",\"\",0,0,7\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	clear_captured_response();
	uart_stub_rx_nowait(binary_payload, sizeof(binary_payload));
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_reset();
	TEST_ASSERT_EQUAL_UINT(sizeof(binary_payload), published_bytes);
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XDATAMODE: 0\r\n"));
	__cmock_mqtt_publish_Stub(NULL);

	set_server_packet_limit(19);
	send_at_command("AT#XMQTTPUB=\"my/topic\",\"\",0,0\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	clear_captured_response();
	memcpy(terminated, binary_payload, sizeof(binary_payload));
	memcpy(terminated + sizeof(binary_payload), "+++", 3);
	uart_stub_rx_nowait(terminated, sizeof(terminated));
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_reset();
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XDATAMODE: -1\r\n"));
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

static void publish_binary_datamode(size_t len)
{
	char command[96];
	uint8_t chunk[64];

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	published_bytes = 0;
	expected_publish_size = len;
	__cmock_mqtt_publish_Stub(binary_publish_stub);
	snprintf(command, sizeof(command), "AT#XMQTTPUB=\"my/topic\",\"\",0,0,%zu\r\n", len);
	send_at_command(command);
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	clear_captured_response();

	for (size_t offset = 0; offset < len;) {
		size_t count = MIN(sizeof(chunk), len - offset);

		for (size_t i = 0; i < count; i++) {
			chunk[i] = binary_payload[(offset + i) % sizeof(binary_payload)];
		}
		TEST_ASSERT_EQUAL_UINT(0, published_bytes);
		uart_stub_rx_nowait(chunk, count);
		k_sleep(K_MSEC(1));
		offset += count;
	}
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_reset();
	TEST_ASSERT_EQUAL_UINT(len, published_bytes);
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XDATAMODE: 0\r\n"));
	__cmock_mqtt_publish_Stub(NULL);
	mqtt_disconnect_ok();
}

void test_mqtt_datamode_fragmented_binary(void)
{
	publish_binary_datamode(sizeof(binary_payload) * 20);
}

void test_mqtt_datamode_buffer_limit(void)
{
	publish_binary_datamode(CONFIG_SM_DATAMODE_BUF_SIZE);
}

void test_mqtt_datamode_invalid_lengths(void)
{
	char oversized[96];
	static const char *const commands[] = {
		"AT#XMQTTPUB=\"my/topic\",\"\",0,0,-1\r\n",
		"AT#XMQTTPUB=\"my/topic\",\"hello\",0,0,5\r\n",
	};

	snprintf(oversized, sizeof(oversized), "AT#XMQTTPUB=\"my/topic\",\"\",0,0,%u\r\n",
		 CONFIG_SM_DATAMODE_BUF_SIZE + 1U);
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	for (size_t i = 0; i < ARRAY_SIZE(commands); i++) {
		clear_captured_response();
		send_at_command(commands[i]);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	}
	clear_captured_response();
	send_at_command(oversized);
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	/* Invalid commands must not leave the host in data mode. */
	mqtt_disconnect_ok();
}

/* expiry_field is the expected optional third #XMQTTMSG field, including the comma. */
/* Receive one PUBLISH on pub_topic_in ("device/data" by default) and check the framing.
 * expiry_field is the expected optional third #XMQTTMSG field, including the comma.
 */
static void receive_framed(const uint8_t *payload, size_t len, uint8_t version,
			   const char *expiry_field)
{
	struct socket_ncs_pollcb_params params = {
		.fd = 0,
		.events = ZSOCK_POLLIN,
		.revents = ZSOCK_POLLIN,
	};
	static char header[CONFIG_SM_MQTTC_MESSAGE_BUFFER_LEN + 64];
	char command[64];
	static const char trailer[] = "\r\n\r\n#XMQTTEVT: 2,0\r\n";
	const uint8_t *captured;
	size_t header_len;

	snprintf(command, sizeof(command), "AT#XMQTTCFG=\"test_client\",60,1,%u\r\n", version);
	mqtt_connect_version(command, version);
	if (pub_topic_in == NULL) {
		pub_topic_in = "device/data";
	}
	pub_payload_in = (const char *)payload;
	pub_payload_len = len;
	__cmock_mqtt_input_Stub(mqtt_input_stub);
	__cmock_mqtt_read_publish_payload_Stub(mqtt_read_payload_stub);
	clear_captured_response();
	mqtt_pollcb(&params);
	k_sleep(K_MSEC(20));
	if (pub_payload_off < len) {
		mqtt_pollcb(&params);
		k_sleep(K_MSEC(20));
	}
	uart_stub_tx_done_reset();
	header_len = snprintf(header, sizeof(header), "\r\n#XMQTTMSG: %zu,%zu%s\r\n%s\r\n",
			      strlen(pub_topic_in), len, expiry_field, pub_topic_in);
	TEST_ASSERT_LESS_THAN_UINT(sizeof(header), header_len);
	captured = (const uint8_t *)get_captured_response();
	TEST_ASSERT_EQUAL_UINT(frame_prefix_len + header_len + len + sizeof(trailer) - 1,
			       get_captured_response_len());
	if (frame_prefix_len > 0) {
		TEST_ASSERT_EQUAL_MEMORY(frame_prefix, captured, frame_prefix_len);
		captured += frame_prefix_len;
	}
	TEST_ASSERT_EQUAL_MEMORY(header, captured, header_len);
	if (len > 0) {
		TEST_ASSERT_EQUAL_MEMORY(payload, captured + header_len, len);
	}
	TEST_ASSERT_EQUAL_MEMORY(trailer, captured + header_len + len, sizeof(trailer) - 1);
	mqtt_disconnect_ok();
}

static void receive_framed_payload(const uint8_t *payload, size_t len)
{
	receive_framed(payload, len, MQTT_VERSION_3_1_1, "");
}

void test_mqtt_incoming_binary_framing(void)
{
	receive_framed_payload(binary_payload, sizeof(binary_payload));
}

/*
 * Test: An incoming topic longer than the 128-byte publish topic limit is forwarded in full.
 */
void test_mqtt_incoming_long_topic(void)
{
	static const uint8_t payload[] = "hello";
	static char topic[401];

	for (size_t i = 0; i < sizeof(topic) - 1; i++) {
		topic[i] = (i % 10 == 9) ? '/' : 'a' + (i % 10);
	}
	topic[sizeof(topic) - 1] = '\0';
	pub_topic_in = topic;
	receive_framed(payload, sizeof(payload) - 1, MQTT_VERSION_3_1_1, "");
}

/*
 * Test: A failed PUBACK or PUBREC send is logged and the message is still forwarded.
 */
void test_mqtt_incoming_ack_send_failure(void)
{
	static const uint8_t payload[] = "hello";

	pub_qos_in = MQTT_QOS_1_AT_LEAST_ONCE;
	__cmock_mqtt_publish_qos1_ack_ExpectAnyArgsAndReturn(-EIO);
	receive_framed(payload, sizeof(payload) - 1, MQTT_VERSION_3_1_1, "");

	pub_payload_off = 0;
	eagain_emitted = false;
	pub_qos_in = MQTT_QOS_2_EXACTLY_ONCE;
	__cmock_mqtt_publish_qos2_receive_ExpectAnyArgsAndReturn(-EIO);
	receive_framed(payload, sizeof(payload) - 1, MQTT_VERSION_3_1_1, "");
}

void test_mqtt_incoming_empty_payload(void)
{
	receive_framed_payload(NULL, 0);
}

void test_mqtt_incoming_message_expiry(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	static const uint8_t payload[] = "hello";

	receive_framed(payload, sizeof(payload) - 1, MQTT_VERSION_5_0, "");
	pub_payload_off = 0;
	eagain_emitted = false;
	pub_msg_expiry_in = 3600;
	receive_framed(payload, sizeof(payload) - 1, MQTT_VERSION_5_0, ",3600");
	pub_payload_off = 0;
	eagain_emitted = false;
	pub_msg_expiry_in = UINT32_MAX;
	receive_framed(payload, sizeof(payload) - 1, MQTT_VERSION_5_0, ",4294967295");
	/* MQTT 3.1.1 has no properties, so the format stays unchanged. */
	pub_payload_off = 0;
	eagain_emitted = false;
	receive_framed(payload, sizeof(payload) - 1, MQTT_VERSION_3_1_1, "");
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

#if defined(CONFIG_MQTT_VERSION_5_0)
static void set_msg_prop_report(bool enable)
{
	clear_captured_response();
	send_at_command(enable ? "AT#XMQTTMSGPROP=1\r\n" : "AT#XMQTTMSGPROP=0\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	clear_captured_response();
}

static void all_props_in(struct mqtt_publish_param *param)
{
	/* Binary data, longer than one 32-byte hex conversion chunk. */
	static const uint8_t correlation[] = {
		0x00, '\r', '\n', 0xff, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
		0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23,
		0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f,
	};

	param->prop.payload_format_indicator = 1;
	param->prop.rx.has_payload_format_indicator = true;
	param->prop.content_type = (struct mqtt_utf8)MQTT_UTF8_LITERAL("application/json");
	param->prop.rx.has_content_type = true;
	param->prop.response_topic = (struct mqtt_utf8)MQTT_UTF8_LITERAL("resp/t");
	param->prop.rx.has_response_topic = true;
	param->prop.correlation_data.data = (uint8_t *)correlation;
	param->prop.correlation_data.len = sizeof(correlation);
	param->prop.rx.has_correlation_data = true;
	param->prop.user_prop[0].name = (struct mqtt_utf8)MQTT_UTF8_LITERAL("k1");
	param->prop.user_prop[0].value = (struct mqtt_utf8)MQTT_UTF8_LITERAL("v1");
	/* An empty value is valid. */
	param->prop.user_prop[1].name = (struct mqtt_utf8)MQTT_UTF8_LITERAL("name");
	param->prop.user_prop[1].value = (struct mqtt_utf8){.utf8 = (uint8_t *)"", .size = 0};
	param->prop.rx.has_user_prop = true;
}

/* The Correlation Data of all_props_in() as a hexadecimal string. */
#define CORRELATION_HEX "000d0aff101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f"

static void format_only_in(struct mqtt_publish_param *param)
{
	param->prop.payload_format_indicator = 0;
	param->prop.rx.has_payload_format_indicator = true;
}
#endif

/*
 * Test: With AT#XMQTTMSGPROP=1, the properties of an incoming MQTT 5.0 message are reported
 * ahead of #XMQTTMSG, including binary Correlation Data and an empty user property value.
 */
void test_mqtt_incoming_properties_reported(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	static const uint8_t payload[] = "{\"a\":1}";
	static const uint8_t expected[] = "\r\n#XMQTTMSGPROP: 1,1\r\n"
					  "\r\n#XMQTTMSGPROP: 3,\"application/json\"\r\n"
					  "\r\n#XMQTTMSGPROP: 8,\"resp/t\"\r\n"
					  "\r\n#XMQTTMSGPROP: 9,\"" CORRELATION_HEX "\"\r\n"
					  "\r\n#XMQTTMSGPROP: 38,\"k1\",\"v1\"\r\n"
					  "\r\n#XMQTTMSGPROP: 38,\"name\",\"\"\r\n";

	set_msg_prop_report(true);
	pub_props_in = all_props_in;
	pub_msg_expiry_in = 60;
	frame_prefix = expected;
	frame_prefix_len = sizeof(expected) - 1;
	/* The read stub pauses halfway, so the payload is forwarded in two poll rounds. */
	receive_framed(payload, sizeof(payload) - 1, MQTT_VERSION_5_0, ",60");

	pub_payload_off = 0;
	eagain_emitted = false;
	pub_msg_expiry_in = 0;
	pub_props_in = format_only_in;
	frame_prefix = (const uint8_t *)"\r\n#XMQTTMSGPROP: 1,0\r\n";
	frame_prefix_len = strlen((const char *)frame_prefix);
	receive_framed(payload, sizeof(payload) - 1, MQTT_VERSION_5_0, "");
	set_msg_prop_report(false);
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

/*
 * Test: Properties are not reported by default or with MQTT 3.1.1, so the output is unchanged.
 */
void test_mqtt_incoming_properties_not_reported(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	static const uint8_t payload[] = "hello";

	pub_props_in = all_props_in;
	receive_framed(payload, sizeof(payload) - 1, MQTT_VERSION_5_0, "");

	pub_payload_off = 0;
	eagain_emitted = false;
	set_msg_prop_report(true);
	receive_framed(payload, sizeof(payload) - 1, MQTT_VERSION_3_1_1, "");
	set_msg_prop_report(false);
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

/*
 * Test: AT#XMQTTMSGPROP set, read, and test commands. The setting does not need a connection.
 */
void test_mqtt_msg_prop_command(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	static const char *const invalid[] = {
		"AT#XMQTTMSGPROP=2\r\n",   "AT#XMQTTMSGPROP=-1\r\n", "AT#XMQTTMSGPROP=\"1\"\r\n",
		"AT#XMQTTMSGPROP=1,0\r\n", "AT#XMQTTMSGPROP\r\n",
	};

	clear_captured_response();
	send_at_command("AT#XMQTTMSGPROP?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XMQTTMSGPROP: 0\r\n"));
	set_msg_prop_report(true);
	send_at_command("AT#XMQTTMSGPROP?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XMQTTMSGPROP: 1\r\n"));
	for (size_t i = 0; i < ARRAY_SIZE(invalid); i++) {
		clear_captured_response();
		send_at_command(invalid[i]);
		TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	}
	clear_captured_response();
	send_at_command("AT#XMQTTMSGPROP?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XMQTTMSGPROP: 1\r\n"));
	clear_captured_response();
	send_at_command("AT#XMQTTMSGPROP=?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XMQTTMSGPROP: (0,1)\r\n"));
	set_msg_prop_report(false);
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

#if defined(CONFIG_MQTT_VERSION_5_0)
static struct mqtt_publish_param pub_prop_seen;
static size_t pub_prop_calls;

static int pub_prop_publish_stub(struct mqtt_client *c, const struct mqtt_publish_param *param,
				 int calls)
{
	ARG_UNUSED(c);
	ARG_UNUSED(calls);
	pub_prop_seen = *param;
	pub_prop_calls++;
	return 0;
}

/* The values point to the connection's property buffer, which the next AT#XMQTTPUBPROP
 * overwrites, so check them before setting new properties.
 */
static void assert_no_pub_props(void)
{
	TEST_ASSERT_EQUAL_UINT8(0, pub_prop_seen.prop.payload_format_indicator);
	TEST_ASSERT_EQUAL_UINT(0, pub_prop_seen.prop.content_type.size);
	TEST_ASSERT_EQUAL_UINT(0, pub_prop_seen.prop.response_topic.size);
	TEST_ASSERT_EQUAL_UINT(0, pub_prop_seen.prop.correlation_data.len);
	TEST_ASSERT_EQUAL_UINT(0, pub_prop_seen.prop.user_prop[0].name.size);
}

/* Command with a quoted parameter of len repetitions of fill. */
static void pub_prop_long_command(char *buf, size_t size, uint16_t type, size_t len, char fill)
{
	int n = snprintf(buf, size, "AT#XMQTTPUBPROP=%u,\"", type);

	TEST_ASSERT_LESS_OR_EQUAL_UINT(size, n + len + 4);
	memset(buf + n, fill, len);
	strcpy(buf + n + len, "\"\r\n");
}
#endif

/*
 * Test: AT#XMQTTPUBPROP properties reach the next publication only, for inline, data mode,
 * and empty publications. Setting a property again replaces it, an empty value removes it,
 * type 0 clears all, and a rejected publish command also clears them.
 */
void test_mqtt_pub_prop_publish(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	static const uint8_t correlation[] = {0x00, 0xff, '\r', '\n'};

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	__cmock_mqtt_publish_Stub(pub_prop_publish_stub);
	pub_prop_calls = 0;

	inflight_command("AT#XMQTTPUBPROP=1,1\r\n", true);
	inflight_command("AT#XMQTTPUBPROP=3,\"text/plain\"\r\n", true);
	inflight_command("AT#XMQTTPUBPROP=3,\"application/json\"\r\n", true);
	inflight_command("AT#XMQTTPUBPROP=8,\"resp/topic\"\r\n", true);
	inflight_command("AT#XMQTTPUBPROP=9,\"00Ff0d0A\"\r\n", true);
	inflight_command("AT#XMQTTPUBPROP=38,\"k1\",\"v1\"\r\n", true);
	inflight_command("AT#XMQTTPUBPROP=38,\"k1\",\"v2\"\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"{}\",1\r\n", true);
	TEST_ASSERT_EQUAL_UINT(1, pub_prop_calls);
	TEST_ASSERT_EQUAL_UINT8(1, pub_prop_seen.prop.payload_format_indicator);
	assert_mqtt_utf8("application/json", &pub_prop_seen.prop.content_type);
	assert_mqtt_utf8("resp/topic", &pub_prop_seen.prop.response_topic);
	TEST_ASSERT_EQUAL_UINT(sizeof(correlation), pub_prop_seen.prop.correlation_data.len);
	TEST_ASSERT_EQUAL_MEMORY(correlation, pub_prop_seen.prop.correlation_data.data,
				 sizeof(correlation));
	assert_mqtt_utf8("k1", &pub_prop_seen.prop.user_prop[0].name);
	assert_mqtt_utf8("v1", &pub_prop_seen.prop.user_prop[0].value);
	assert_mqtt_utf8("k1", &pub_prop_seen.prop.user_prop[1].name);
	assert_mqtt_utf8("v2", &pub_prop_seen.prop.user_prop[1].value);

	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	assert_no_pub_props();

	inflight_command("AT#XMQTTPUBPROP=3,\"text/plain\"\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"\",0,0,3\r\n", true);
	clear_captured_response();
	uart_stub_rx_nowait((const uint8_t *)"abc", 3);
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_reset();
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XDATAMODE: 0\r\n"));
	assert_mqtt_utf8("text/plain", &pub_prop_seen.prop.content_type);
	inflight_command("AT#XMQTTPUBEMPTY=\"t\"\r\n", true);
	assert_no_pub_props();

	inflight_command("AT#XMQTTPUBPROP=1,1\r\n", true);
	inflight_command("AT#XMQTTPUBPROP=3,\"text/plain\"\r\n", true);
	inflight_command("AT#XMQTTPUBPROP=3,\"\"\r\n", true);
	inflight_command("AT#XMQTTPUBEMPTY=\"t\",1\r\n", true);
	TEST_ASSERT_EQUAL_UINT8(1, pub_prop_seen.prop.payload_format_indicator);
	TEST_ASSERT_EQUAL_UINT(0, pub_prop_seen.prop.content_type.size);

	inflight_command("AT#XMQTTPUBPROP=8,\"resp/topic\"\r\n", true);
	inflight_command("AT#XMQTTPUBPROP=38,\"k\",\"v\"\r\n", true);
	inflight_command("AT#XMQTTPUBPROP=0\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\"\r\n", true);
	assert_no_pub_props();

	inflight_command("AT#XMQTTPUBPROP=8,\"resp/topic\"\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t/+\",\"x\"\r\n", false);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\"\r\n", true);
	assert_no_pub_props();
	TEST_ASSERT_EQUAL_UINT(7, pub_prop_calls);
	__cmock_mqtt_publish_Stub(NULL);
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

/*
 * Test: AT#XMQTTPUBPROP rejects invalid values, user properties over the library limit,
 * and values over the buffer size, without using buffer space. It needs an MQTT 5.0
 * connection.
 */
void test_mqtt_pub_prop_invalid(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	static const char *const invalid[] = {
		"AT#XMQTTPUBPROP=2,1\r\n",
		"AT#XMQTTPUBPROP=1,2\r\n",
		"AT#XMQTTPUBPROP=1\r\n",
		"AT#XMQTTPUBPROP=1,1,1\r\n",
		"AT#XMQTTPUBPROP=0,1\r\n",
		"AT#XMQTTPUBPROP=3\r\n",
		"AT#XMQTTPUBPROP=8,\"a/+\"\r\n",
		"AT#XMQTTPUBPROP=8,\"a/#\"\r\n",
		"AT#XMQTTPUBPROP=9,\"0\"\r\n",
		"AT#XMQTTPUBPROP=9,\"zz\"\r\n",
		"AT#XMQTTPUBPROP=38,\"k\"\r\n",
		"AT#XMQTTPUBPROP=38,\"\",\"v\"\r\n",
		"AT#XMQTTPUBPROP=38,\"k\",\"\"\r\n",
		"AT#XMQTTPUBPROP?\r\n",
	};
	char command[CONFIG_SM_MQTTC_PUB_PROP_BUF_SIZE + 32];

	inflight_command("AT#XMQTTPUBPROP=1,1\r\n", false);
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	inflight_command("AT#XMQTTPUBPROP=1,1\r\n", false);
	mqtt_disconnect_ok();

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	for (size_t i = 0; i < ARRAY_SIZE(invalid); i++) {
		inflight_command(invalid[i], false);
	}
	clear_captured_response();
	send_at_command("AT#XMQTTPUBPROP=?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XMQTTPUBPROP: (0,1,3,8,9,38)\r\n"));

	for (size_t i = 0; i < CONFIG_MQTT_USER_PROPERTIES_MAX; i++) {
		inflight_command("AT#XMQTTPUBPROP=38,\"k\",\"v\"\r\n", true);
	}
	inflight_command("AT#XMQTTPUBPROP=38,\"k\",\"v\"\r\n", false);

	/* Rejected values do not use buffer space, so a full-size value still fits. */
	inflight_command("AT#XMQTTPUBPROP=0\r\n", true);
	inflight_command("AT#XMQTTPUBPROP=38,\"k\",\"\"\r\n", false);
	inflight_command("AT#XMQTTPUBPROP=8,\"a/+\"\r\n", false);
	inflight_command("AT#XMQTTPUBPROP=9,\"0g\"\r\n", false);
	pub_prop_long_command(command, sizeof(command), 3, CONFIG_SM_MQTTC_PUB_PROP_BUF_SIZE, 'a');
	inflight_command(command, true);
	inflight_command("AT#XMQTTPUBPROP=8,\"r\"\r\n", false);
	inflight_command("AT#XMQTTPUBPROP=0\r\n", true);
	pub_prop_long_command(command, sizeof(command), 9, 2, 'a');
	inflight_command(command, true);
	pub_prop_long_command(command, sizeof(command), 3, CONFIG_SM_MQTTC_PUB_PROP_BUF_SIZE - 1,
			      'a');
	inflight_command(command, true);
	inflight_command("AT#XMQTTPUBPROP=3,\"\"\r\n", true);
	inflight_command("AT#XMQTTPUBPROP=38,\"k\",\"v\"\r\n", false);
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

/*
 * Test: The packet size check counts the properties, with a two-byte Property Length
 * when the properties exceed 127 bytes.
 */
void test_mqtt_pub_prop_packet_size(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	char command[CONFIG_SM_MQTTC_PUB_PROP_BUF_SIZE + 32];

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	/* 2 + 1 + 1 + 1 + 3 + 2 = 10 remaining, packet size 12. */
	set_server_packet_limit(11);
	inflight_command("AT#XMQTTPUBPROP=3,\"ab\"\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\"\r\n", false);
	set_server_packet_limit(12);
	inflight_command("AT#XMQTTPUBPROP=3,\"ab\"\r\n", true);
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\"\r\n", true);

	/* User property 1 + 2 + 1 + 2 + 1: 2 + 1 + 1 + 7 = 11 remaining, packet size 13. */
	set_server_packet_limit(12);
	inflight_command("AT#XMQTTPUBPROP=38,\"k\",\"v\"\r\n", true);
	inflight_command("AT#XMQTTPUBEMPTY=\"t\"\r\n", false);
	set_server_packet_limit(13);
	inflight_command("AT#XMQTTPUBPROP=38,\"k\",\"v\"\r\n", true);
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	inflight_command("AT#XMQTTPUBEMPTY=\"t\",0,0,0\r\n", true);

	/* Content Type 3 + 120, Payload Format Indicator 2, and Message Expiry Interval 5 make
	 * 130 bytes of properties: 2 + 1 + 1 + 2 + 130 = 136 remaining, packet size 139.
	 */
	set_server_packet_limit(138);
	pub_prop_long_command(command, sizeof(command), 3, 120, 'a');
	inflight_command(command, true);
	inflight_command("AT#XMQTTPUBPROP=1,1\r\n", true);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",0,0,0,60\r\n", false);
	set_server_packet_limit(139);
	inflight_command(command, true);
	inflight_command("AT#XMQTTPUBPROP=1,1\r\n", true);
	__cmock_mqtt_publish_ExpectAnyArgsAndReturn(0);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",0,0,0,60\r\n", true);
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

static void will_command(const char *command, bool ok)
{
	clear_captured_response();
	send_at_command(command);
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), ok ? "OK" : "ERROR"));
}

static void will_read(const char *expected)
{
	clear_captured_response();
	send_at_command("AT#XMQTTWILL?\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), expected));
}

/* Will command with a topic and a message of the given lengths. */
static void will_long_command(char *buf, size_t size, size_t topic_len, size_t msg_len)
{
	size_t n = strlen("AT#XMQTTWILL=\"");

	TEST_ASSERT_LESS_OR_EQUAL_UINT(size, n + topic_len + msg_len + 8);
	memcpy(buf, "AT#XMQTTWILL=\"", n);
	memset(buf + n, 't', topic_len);
	n += topic_len;
	memcpy(buf + n, "\",\"", 3);
	n += 3;
	memset(buf + n, 'm', msg_len);
	strcpy(buf + n + msg_len, "\"\r\n");
}

static void assert_connect_will(const char *topic, const char *msg, uint8_t qos, uint8_t retain)
{
	TEST_ASSERT_NOT_NULL(connect_will.topic);
	assert_mqtt_utf8(topic, &connect_will.topic->topic);
	TEST_ASSERT_EQUAL_UINT8(qos, connect_will.topic->qos);
	TEST_ASSERT_NOT_NULL(connect_will.message);
	TEST_ASSERT_EQUAL_UINT(strlen(msg), connect_will.message->size);
	if (strlen(msg) > 0) {
		TEST_ASSERT_EQUAL_MEMORY(msg, connect_will.message->utf8, strlen(msg));
	}
	TEST_ASSERT_EQUAL_UINT8(retain, connect_will.retain);
}

/*
 * Test: AT#XMQTTWILL sets the Will of later connections, and an empty topic clears the Will.
 * The Will cannot change while connected.
 */
void test_mqtt_will_connect(void)
{
	will_read("#XMQTTWILL: \"\"\r\n");
	will_command("AT#XMQTTWILL=\"dev/status\",\"offline\",1,1\r\n", true);
	will_read("#XMQTTWILL: \"dev/status\",1,1,0,0,7\r\noffline\r\n");
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	assert_connect_will("dev/status", "offline", MQTT_QOS_1_AT_LEAST_ONCE, 1);

	will_command("AT#XMQTTWILL=\"dev/gone\"\r\n", false);
	will_command("AT#XMQTTWILL=\"\"\r\n", false);
	will_read("#XMQTTWILL: \"dev/status\",1,1,0,0,7\r\noffline\r\n");
	mqtt_disconnect_ok();
	will_command("AT#XMQTTWILL=\"dev/gone\"\r\n", true);
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	assert_connect_will("dev/gone", "", MQTT_QOS_0_AT_MOST_ONCE, 0);

	mqtt_disconnect_ok();
	will_command("AT#XMQTTWILL=\"\"\r\n", true);
	will_read("#XMQTTWILL: \"\"\r\n");
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	TEST_ASSERT_NULL(connect_will.topic);
	TEST_ASSERT_NULL(connect_will.message);
	mqtt_disconnect_ok();

#if defined(CONFIG_MQTT_VERSION_5_0)
	send_at_command("AT#XMQTTCFG=\"test_client\",60,1,5\r\n");
	will_command("AT#XMQTTWILL=\"dev/status\",\"\",2,0,30,4294967295\r\n", false);
	will_command("AT#XMQTTWILL=\"dev/status\",\"\",2,0,2147483648,0\r\n", false);
	will_command("AT#XMQTTWILL=\"dev/status\",\"\",2,0,2147483647,0\r\n", true);
	will_read("#XMQTTWILL: \"dev/status\",2,0,2147483647,0,0\r\n\r\n");
	will_command("AT#XMQTTWILL=\"dev/status\",\"\",2,0,30,2147483647\r\n", true);
	will_read("#XMQTTWILL: \"dev/status\",2,0,30,2147483647,0\r\n\r\n");
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	assert_connect_will("dev/status", "", MQTT_QOS_2_EXACTLY_ONCE, 0);
	TEST_ASSERT_EQUAL_UINT32(30, connect_will.delay);
	TEST_ASSERT_EQUAL_UINT32(INT32_MAX, connect_will.expiry);
	mqtt_disconnect_ok();
#endif
}

/*
 * Test: AT#XMQTTWILL rejects invalid values and keeps the earlier Will. The MQTT 5.0
 * intervals need MQTT 5.0 selected with AT#XMQTTCFG.
 */
void test_mqtt_will_invalid(void)
{
	static const char *const invalid[] = {
		"AT#XMQTTWILL=\"a/+\",\"m\"\r\n",      "AT#XMQTTWILL=\"a/#\",\"m\"\r\n",
		"AT#XMQTTWILL=\"a\",\"m\",3\r\n",      "AT#XMQTTWILL=\"a\",\"m\",0,2\r\n",
		"AT#XMQTTWILL=\"a\",\"m\",0,0,-1\r\n", "AT#XMQTTWILL=\"a\",\"m\",0,0,0,0,0\r\n",
		"AT#XMQTTWILL=\"a\",\"m\",0,0,1\r\n",  "AT#XMQTTWILL=\"a\",\"m\",0,0,0,1\r\n",
		"AT#XMQTTWILL=\"\",\"m\"\r\n",         "AT#XMQTTWILL\r\n",
	};
	char command[200];
	char expected[200];

	send_at_command("AT#XMQTTCFG=\"test_client\",60,1,4\r\n");
	will_command("AT#XMQTTWILL=\"keep\",\"me\",1\r\n", true);
	for (size_t i = 0; i < ARRAY_SIZE(invalid); i++) {
		will_command(invalid[i], false);
	}
	will_long_command(command, sizeof(command), 129, 1);
	will_command(command, false);
	will_long_command(command, sizeof(command), 1, 129);
	will_command(command, false);
	will_read("#XMQTTWILL: \"keep\",1,0,0,0,2\r\nme\r\n");

	will_long_command(command, sizeof(command), 128, 1);
	will_command(command, true);
	will_long_command(command, sizeof(command), 1, 128);
	will_command(command, true);
	/* The read response has the full 128-byte message on the line after the parameters. */
	snprintf(expected, sizeof(expected), "#XMQTTWILL: \"t\",0,0,0,0,128\r\n%.*s\r\n", 128,
		 command + strlen("AT#XMQTTWILL=\"t\",\""));
	will_read(expected);

	clear_captured_response();
	send_at_command("AT#XMQTTWILL=?\r\n");
	TEST_ASSERT_NOT_NULL(
		strstr(get_captured_response(),
		       "#XMQTTWILL: <topic>,<msg>,(0,1,2),(0,1)" IF_ENABLED(CONFIG_MQTT_VERSION_5_0,
					       ("[,<will_delay>[,<msg_expiry>]]")) "\r\n"));
}

static bool disconnect_param_given;
static int disconnect_reason;

static int disconnect_reason_stub(struct mqtt_client *client,
				  const struct mqtt_disconnect_param *param, int calls)
{
	ARG_UNUSED(client);
	ARG_UNUSED(calls);
	disconnect_param_given = param != NULL;
#if defined(CONFIG_MQTT_VERSION_5_0)
	disconnect_reason = param != NULL ? param->reason_code : -1;
#endif
	return 0;
}

static void disconnect_command(const char *command, bool with_will)
{
	disconnect_param_given = !with_will;
	disconnect_reason = -1;
	__cmock_mqtt_disconnect_Stub(disconnect_reason_stub);
	clear_captured_response();
	send_at_command(command);
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "OK"));
	TEST_ASSERT_EQUAL(with_will, disconnect_param_given);
	if (with_will) {
		TEST_ASSERT_EQUAL_INT(MQTT_DISCONNECT_WITH_WILL_MSG, disconnect_reason);
	}
	__cmock_mqtt_disconnect_Stub(NULL);
	assert_mqtt_disconnected();
}

/*
 * Test: AT#XMQTTCON=0,1 sends DISCONNECT with reason code 0x04 (with Will Message) on an
 * MQTT 5.0 connection. MQTT 3.1.1 has no reason codes, so the parameter must be 0 there.
 */
void test_mqtt_disconnect_with_will(void)
{
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	clear_captured_response();
	send_at_command("AT#XMQTTCON=0,1\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	disconnect_command("AT#XMQTTCON=0,0\r\n", false);

#if defined(CONFIG_MQTT_VERSION_5_0)
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	clear_captured_response();
	send_at_command("AT#XMQTTCON=0,2\r\n");
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "ERROR"));
	disconnect_command("AT#XMQTTCON=0,1\r\n", true);
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	disconnect_command("AT#XMQTTCON=0\r\n", false);
#endif
}

extern int handle_at_mqtt_connect(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				  uint32_t param_count);

/*
 * Test: A graceful disconnect while an incoming payload is only partly forwarded, for example
 * from another CMUX channel, releases the pipe and clears the receive state.
 */
void test_mqtt_disconnect_during_payload_drain(void)
{
	static const uint8_t payload[] = "0123456789abcdefghij";
	struct socket_ncs_pollcb_params params = {
		.fd = 0,
		.events = ZSOCK_POLLIN,
		.revents = ZSOCK_POLLIN,
	};
	struct at_parser parser;
	size_t count;

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	pub_topic_in = "device/data";
	pub_payload_in = (const char *)payload;
	pub_payload_len = sizeof(payload) - 1;
	__cmock_mqtt_input_Stub(mqtt_input_stub);
	__cmock_mqtt_read_publish_payload_Stub(mqtt_read_payload_stub);
	mqtt_pollcb(&params);
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_reset();
	/* The read stub paused halfway, so the pipe stays locked for the rest of the payload. */
	TEST_ASSERT_LESS_THAN_UINT(pub_payload_len, pub_payload_off);

	/* The locked pipe does not parse commands, so call the handler as another channel would. */
	TEST_ASSERT_EQUAL_INT(0, at_parser_init(&parser, "AT#XMQTTCON=0"));
	TEST_ASSERT_EQUAL_INT(0, at_parser_cmd_count_get(&parser, &count));
	__cmock_mqtt_disconnect_ExpectAnyArgsAndReturn(0);
	TEST_ASSERT_EQUAL_INT(0, handle_at_mqtt_connect(AT_PARSER_CMD_TYPE_SET, &parser, count));

	/* The pipe accepts commands again. */
	assert_mqtt_disconnected();
	/* The next connection frames a new message without leftovers from the old one. */
	pub_payload_off = 0;
	eagain_emitted = false;
	receive_framed(payload, sizeof(payload) - 1, MQTT_VERSION_3_1_1, "");
}

extern int handle_at_mqtt_publish(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				  uint32_t param_count);
extern int handle_at_mqtt_publish_empty(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
					uint32_t param_count);
#if defined(CONFIG_MQTT_VERSION_5_0)
extern int handle_at_mqtt_pub_prop(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
				   uint32_t param_count);
#endif

typedef int (*at_handler_t)(enum at_parser_cmd_type cmd_type, struct at_parser *parser,
			    uint32_t param_count);

/* Run a command as another CMUX channel would, bypassing the channel in data mode. */
static int other_channel_cmd(at_handler_t handler, const char *command)
{
	struct at_parser parser;
	enum at_parser_cmd_type type;
	size_t count;

	TEST_ASSERT_EQUAL_INT(0, at_parser_init(&parser, command));
	TEST_ASSERT_EQUAL_INT(0, at_parser_cmd_count_get(&parser, &count));
	TEST_ASSERT_EQUAL_INT(0, at_parser_cmd_type_get(&parser, &type));
	return handler(type, &parser, count);
}

static char shared_pub_topic[16];
static uint8_t shared_pub_qos;
#if defined(CONFIG_MQTT_VERSION_5_0)
static bool shared_pub_has_content_type;
#endif
static size_t shared_pub_calls;

static int capture_pub(struct mqtt_client *c, const struct mqtt_publish_param *param, int calls)
{
	ARG_UNUSED(c);
	ARG_UNUSED(calls);
	TEST_ASSERT_LESS_THAN_UINT(sizeof(shared_pub_topic), param->message.topic.topic.size);
	memcpy(shared_pub_topic, param->message.topic.topic.utf8, param->message.topic.topic.size);
	shared_pub_topic[param->message.topic.topic.size] = '\0';
	shared_pub_qos = param->message.topic.qos;
#if defined(CONFIG_MQTT_VERSION_5_0)
	shared_pub_has_content_type = param->prop.content_type.size != 0;
#endif
	shared_pub_calls++;
	return 0;
}

static void datamode_payload(const char *expected)
{
	clear_captured_response();
	uart_stub_rx_nowait((const uint8_t *)"abc", 3);
	k_sleep(K_MSEC(20));
	uart_stub_tx_done_reset();
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), expected));
}

/*
 * Test: While AT#XMQTTPUB collects its payload in data mode, publish commands and a new
 * connection from another CMUX channel are rejected, so the payload goes out with its own
 * topic, QoS, and properties. The commands work again once data mode ends.
 */
void test_mqtt_publish_datamode_other_channel(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	packet_id_command("AT#XMQTTPUBPROP=3,\"text/plain\"\r\n");
#else
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
#endif
	shared_pub_calls = 0;
	__cmock_mqtt_publish_Stub(capture_pub);
	packet_id_command("AT#XMQTTPUB=\"a/topic\",\"\",1,0,3\r\n");

	TEST_ASSERT_EQUAL_INT(-EBUSY, other_channel_cmd(handle_at_mqtt_publish_empty,
							"AT#XMQTTPUBEMPTY=\"b\",2,1"));
	TEST_ASSERT_EQUAL_INT(-EBUSY,
			      other_channel_cmd(handle_at_mqtt_publish, "AT#XMQTTPUB=\"b\",\"x\""));
	/* Invalid read forms must not clear the pending publication's properties either. */
	TEST_ASSERT_EQUAL_INT(-EBUSY, other_channel_cmd(handle_at_mqtt_publish, "AT#XMQTTPUB?"));
	TEST_ASSERT_EQUAL_INT(-EBUSY,
			      other_channel_cmd(handle_at_mqtt_publish_empty, "AT#XMQTTPUBEMPTY?"));
	clear_captured_response();
	TEST_ASSERT_EQUAL_INT(0, other_channel_cmd(handle_at_mqtt_publish, "AT#XMQTTPUB=?"));
	TEST_ASSERT_EQUAL_INT(
		0, other_channel_cmd(handle_at_mqtt_publish_empty, "AT#XMQTTPUBEMPTY=?"));
#if defined(CONFIG_MQTT_VERSION_5_0)
	TEST_ASSERT_EQUAL_INT(-EBUSY,
			      other_channel_cmd(handle_at_mqtt_pub_prop, "AT#XMQTTPUBPROP=0"));
#endif
	datamode_payload("#XDATAMODE: 0\r\n");
	TEST_ASSERT_EQUAL_UINT(1, shared_pub_calls);
	TEST_ASSERT_EQUAL_STRING("a/topic", shared_pub_topic);
	TEST_ASSERT_EQUAL_UINT8(MQTT_QOS_1_AT_LEAST_ONCE, shared_pub_qos);
#if defined(CONFIG_MQTT_VERSION_5_0)
	TEST_ASSERT_TRUE(shared_pub_has_content_type);
#endif
	packet_id_command("AT#XMQTTPUBEMPTY=\"b\"\r\n");
	TEST_ASSERT_EQUAL_UINT(2, shared_pub_calls);

	/* Disconnecting stays possible, but a new connection waits until data mode ends. */
	packet_id_command("AT#XMQTTPUB=\"a/topic\",\"\",0,0,3\r\n");
	__cmock_mqtt_disconnect_ExpectAnyArgsAndReturn(0);
	TEST_ASSERT_EQUAL_INT(0, other_channel_cmd(handle_at_mqtt_connect, "AT#XMQTTCON=0"));
	TEST_ASSERT_EQUAL_INT(
		-EBUSY, other_channel_cmd(handle_at_mqtt_connect,
					  "AT#XMQTTCON=1,\"\",\"\",\"broker.example.com\",1883"));
	datamode_payload("#XDATAMODE: -");
	TEST_ASSERT_EQUAL_UINT(2, shared_pub_calls);
	__cmock_mqtt_publish_Stub(NULL);
	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	mqtt_disconnect_ok();
}

#if defined(CONFIG_MQTT_VERSION_5_0)
struct flush_pub {
	uint16_t id;
	uint16_t topic_size;
	uint16_t alias;
	bool content_type;
};
static struct flush_pub flush_pubs[4];
static size_t flush_calls;

static int flush_pub_stub(struct mqtt_client *c, const struct mqtt_publish_param *param, int calls)
{
	ARG_UNUSED(c);
	ARG_UNUSED(calls);
	TEST_ASSERT_LESS_THAN_UINT(ARRAY_SIZE(flush_pubs), flush_calls);
	flush_pubs[flush_calls++] = (struct flush_pub){
		.id = param->message_id,
		.topic_size = param->message.topic.topic.size,
		.alias = param->prop.topic_alias,
		.content_type = param->prop.content_type.size != 0,
	};
	return 0;
}
#endif

/*
 * Test: When inactivity flushes send one data mode payload as several QoS 2 publications,
 * each gets its own packet identifier and the command's topic alias and properties. Each
 * QoS 2 exchange releases its Receive Maximum slot.
 */
void test_mqtt_publish_datamode_flushes_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	struct mqtt_evt evt = {
		.type = MQTT_EVT_CONNACK,
		.param.connack.prop.rx.has_receive_maximum = true,
		.param.connack.prop.receive_maximum = 3,
		.param.connack.prop.rx.has_topic_alias_maximum = true,
		.param.connack.prop.topic_alias_maximum = 1,
	};

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,5\r\n", MQTT_VERSION_5_0);
	inject_mqtt_evt(&evt);
	flush_calls = 0;
	__cmock_mqtt_publish_Stub(flush_pub_stub);
	/* Assign the alias, so that the data mode publications omit the topic. */
	packet_id_command("AT#XMQTTPUBEMPTY=\"t\"\r\n");
	packet_id_command("AT#XMQTTPUBPROP=3,\"text/plain\"\r\n");
	packet_id_command("AT#XMQTTPUB=\"t\",\"\",2,0,9\r\n");
	/* The idle timeout is about 32 ms, so each pause flushes the bytes received so far. */
	uart_stub_rx_nowait((const uint8_t *)"abc", 3);
	k_sleep(K_MSEC(100));
	uart_stub_rx_nowait((const uint8_t *)"def", 3);
	k_sleep(K_MSEC(100));
	datamode_payload("#XDATAMODE: 0\r\n");
	TEST_ASSERT_EQUAL_UINT(4, flush_calls);
	for (size_t i = 1; i < flush_calls; i++) {
		TEST_ASSERT_EQUAL_UINT16(0, flush_pubs[i].topic_size);
		TEST_ASSERT_EQUAL_UINT16(1, flush_pubs[i].alias);
		TEST_ASSERT_TRUE(flush_pubs[i].content_type);
		for (size_t j = 1; j < i; j++) {
			TEST_ASSERT_NOT_EQUAL(flush_pubs[j].id, flush_pubs[i].id);
		}
	}

	for (size_t i = 1; i < flush_calls; i++) {
		evt = (struct mqtt_evt){
			.type = MQTT_EVT_PUBREC,
			.param.pubrec.message_id = flush_pubs[i].id,
		};
		__cmock_mqtt_publish_qos2_release_ExpectAnyArgsAndReturn(0);
		inject_mqtt_evt(&evt);
		evt = (struct mqtt_evt){
			.type = MQTT_EVT_PUBCOMP,
			.param.pubcomp.message_id = flush_pubs[i].id,
		};
		inject_mqtt_evt(&evt);
	}
	/* All three Receive Maximum slots are free again. */
	flush_calls = 0;
	for (size_t i = 0; i < 3; i++) {
		inflight_command("AT#XMQTTPUBEMPTY=\"t\",1\r\n", true);
	}
	inflight_command("AT#XMQTTPUBEMPTY=\"t\",1\r\n", false);
	__cmock_mqtt_publish_Stub(NULL);
	mqtt_disconnect_ok();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

/*
 * Test: A broker DISCONNECT that mqtt_input() decodes successfully tears down the connection,
 * releasing the connection buffers and the in-flight publications.
 */
void test_mqtt_broker_disconnect_input_5_0(void)
{
#if defined(CONFIG_MQTT_VERSION_5_0)
	receive_maximum_connect(1);
	inflight_command("AT#XMQTTPUB=\"t\",\"x\",1\r\n", true);
	__cmock_mqtt_publish_Stub(NULL);
	packet_limit_event = (struct mqtt_evt){
		.type = MQTT_EVT_DISCONNECT,
		.result = 0x8e,
	};
	clear_captured_response();
	receive_packet_limit_event();
	TEST_ASSERT_NOT_NULL(strstr(get_captured_response(), "#XMQTTEVT: 1,142\r\n"));
	TEST_ASSERT_NULL(connected_client->rx_buf);
	TEST_ASSERT_NULL(connected_client->broker);
	assert_mqtt_disconnected();
	assert_mqtt_reconnects();
#else
	TEST_IGNORE_MESSAGE("Requires CONFIG_MQTT_VERSION_5_0");
#endif
}

/*
 * Test: The test commands answer without an MQTT connection.
 */
void test_mqtt_test_commands_disconnected(void)
{
	static const char *const commands[][2] = {
		{"AT#XMQTTCFG=?\r\n", "#XMQTTCFG: <client_id>"},
		{"AT#XMQTTCON=?\r\n", "#XMQTTCON: (0,1,2)"},
		{"AT#XMQTTSUB=?\r\n", "#XMQTTSUB: <topic>,(0,1,2)\r\n"},
		{"AT#XMQTTUNSUB=?\r\n", "#XMQTTUNSUB: <topic>\r\n"},
		{"AT#XMQTTPUB=?\r\n",
		 "#XMQTTPUB: <topic>,<msg>,(0,1,2),(0,1)[,<data_len>" IF_ENABLED(
			 CONFIG_MQTT_VERSION_5_0, ("[,<msg_expiry>]")) "]\r\n"},
		 {"AT#XMQTTPUBEMPTY=?\r\n", "#XMQTTPUBEMPTY: <topic>"},
		 {"AT#XMQTTWILL=?\r\n", "#XMQTTWILL: <topic>"},
#if defined(CONFIG_MQTT_VERSION_5_0)
		 {"AT#XMQTTPUBPROP=?\r\n", "#XMQTTPUBPROP: (0,1,3,8,9,38)\r\n"},
		 {"AT#XMQTTMSGPROP=?\r\n", "#XMQTTMSGPROP: (0,1)\r\n"},
#endif
		};

	assert_mqtt_disconnected();
	for (size_t i = 0; i < ARRAY_SIZE(commands); i++) {
		clear_captured_response();
		send_at_command(commands[i][0]);
		TEST_ASSERT_NOT_NULL_MESSAGE(strstr(get_captured_response(), commands[i][1]),
					     commands[i][0]);
		TEST_ASSERT_NOT_NULL_MESSAGE(strstr(get_captured_response(), "OK"), commands[i][0]);
	}
}

/*
 * Test: Packet identifiers use the whole range from 1 to 65535 and wrap to 1, also with
 * MQTT 3.1.1.
 */
void test_mqtt_packet_id_range_3_1_1(void)
{
	int first;
	int id = 0;

	mqtt_connect_version("AT#XMQTTCFG=\"test_client\",60,1,4\r\n", MQTT_VERSION_3_1_1);
	first = mqtt_message_id_next();
	TEST_ASSERT_EQUAL_INT(1, first);
	for (uint32_t i = 1; i < UINT16_MAX; i++) {
		id = mqtt_message_id_next();
	}
	TEST_ASSERT_EQUAL_INT(UINT16_MAX, id);
	TEST_ASSERT_EQUAL_INT(1, mqtt_message_id_next());
	mqtt_disconnect_ok();
}

extern int unity_main(void);

int main(void)
{
	(void)unity_main();

	return 0;
}
