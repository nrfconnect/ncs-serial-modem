.. _SM_AT_MQTT:

MQTT client AT commands
***********************

.. contents::
   :local:
   :depth: 1

This page describes the AT commands used to operate the MQTT client.

.. only:: not nrf91m1

   The MQTT client supports MQTT v3.1.1 and, as an experimental feature, MQTT v5.0.
   MQTT v3.1.1 is the default.
   To use MQTT v5.0, set the ``<version>`` parameter of ``#XMQTTCFG`` to ``5``.
   MQTT v5.0 requires the :ref:`CONFIG_SM_MQTTC_VERSION_5_0 <CONFIG_SM_MQTTC_VERSION_5_0>` Kconfig option, which is enabled by default.
   Examples use MQTT v3.1.1 unless stated otherwise.

   .. rubric:: Supported MQTT v5.0 features

   The AT commands support the following MQTT v5.0 features:

   * Session Expiry Interval and the Session Present flag, with ``#XMQTTCFG`` and ``#XMQTTEVT``.
   * Message Expiry Interval, with ``#XMQTTPUB``, ``#XMQTTPUBEMPTY``, ``#XMQTTMSG``, and ``#XMQTTWILL``.
   * Reason codes of acknowledgments and of DISCONNECT packets from the broker, with ``#XMQTTEVT``.
   * Payload Format Indicator, Content Type, Response Topic, Correlation Data, and User Property.
     :ref:`SM_AT_MQTT_XMQTTPUBPROP` sets them for outgoing messages, and :ref:`SM_AT_MQTT_XMQTTMSGPROP` reports them for incoming messages.
   * Will Delay Interval, with :ref:`SM_AT_MQTT_XMQTTWILL`.
   * Topic aliases for outgoing messages.

   The AT commands do not support other MQTT v5.0 properties, subscription options, or enhanced authentication.

   .. rubric:: Broker limits

   With MQTT v5.0, the broker announces its limits in the CONNACK packet.
   The client applies the following limits for the rest of the connection:

   * **Capabilities and Keep Alive.**
     The client applies Server Keep Alive and enforces Maximum QoS, Retain Available, Wildcard Subscription Available, and Shared Subscription Available.
     Maximum QoS limits publications, not the QoS of subscriptions.
     If the broker omits a capability, the client assumes QoS 2 and support for retained messages and wildcard and shared subscriptions.
   * **Maximum Packet Size.**
     The client checks the size of publish, subscribe, and unsubscribe requests, including the headers and the payload.
     A limit below 4 bytes is too small for the acknowledgments, so the client closes the connection.
     If the property is absent, only the protocol and local buffer limits apply.
   * **Receive Maximum.**
     The broker's limit applies to unacknowledged QoS 1 and QoS 2 publications together, and it defaults to 65,535.
     QoS 0 publications do not count toward the limit.
     A publication stops counting when PUBACK, PUBCOMP, or a PUBREC with a failure reason code arrives.
     The client does not queue requests, so retry after an acknowledgment arrives.
     The limit for incoming publications is fixed at 65,535.
   * **Topic Alias Maximum.**
     The client assigns topic aliases to the first topics it publishes to, up to the broker's limit or :ref:`CONFIG_SM_MQTTC_TOPIC_ALIAS_MAX <CONFIG_SM_MQTTC_TOPIC_ALIAS_MAX>`, whichever is lower.
     Later publications to those topics omit the topic name.
     The client can publish to any number of topics, and publications to topics without an alias carry the full topic name.
     An alias stays with its topic until the connection ends.

   Requests that exceed these limits return ``ERROR``, and the client sends no packet.
   In data mode, ``#XDATAMODE: -1`` reports the failure when data mode ends.

   The limits, topic aliases, and the count of unacknowledged publications apply to one MQTT connection.
   Each new connection with ``#XMQTTCON`` starts again from the values in its CONNACK.

   .. rubric:: Packet identifiers and topic aliases

   Publications, subscriptions, and unsubscriptions share one packet identifier sequence.
   With MQTT v5.0, the client does not reuse a packet identifier until its acknowledgment arrives.

   By default, the client does not accept topic aliases from the broker, so incoming messages always have full topic names.
   To enable incoming topic aliases, set the MQTT library option :kconfig:option:`CONFIG_MQTT_TOPIC_ALIAS_MAX`.
   The alias buffer size :kconfig:option:`CONFIG_MQTT_TOPIC_ALIAS_STRING_MAX` then defaults to :ref:`CONFIG_SM_MQTTC_MESSAGE_BUFFER_LEN <CONFIG_SM_MQTTC_MESSAGE_BUFFER_LEN>`, so that every incoming topic fits.

.. only:: nrf91m1

   .. note::

      The MQTT client holds no internal state information for publish and subscribe.
      It will not retransmit packets or guarantee packet delivery according to QoS classes.
      This deviates from MQTT v3.1.1.

.. only:: not nrf91m1

   .. note::

      The MQTT client does not store the messages it publishes.
      It does not retransmit packets or guarantee packet delivery according to QoS classes.
      This deviates from MQTT v3.1.1 and MQTT v5.0.
      With MQTT v5.0, the client only keeps the packet identifiers that wait for an acknowledgment.
      It uses them to apply the broker's Receive Maximum limit to publications and to avoid reusing a packet identifier before its acknowledgment arrives.

.. _SM_AT_MQTT_XMQTTEVT:

MQTT event notification #XMQTTEVT
=================================

MQTT client AT commands report protocol events as unsolicited notifications:

Unsolicited notification
------------------------

.. only:: nrf91m1

   ::

      #XMQTTEVT: <evt_type>,<result>

.. only:: not nrf91m1

   ::

      #XMQTTEVT: <evt_type>,<result>[,<detail>[,<session_expiry>]]

   MQTT v5.0 adds an event-specific ``<detail>`` field, and ``<session_expiry>`` for CONNACK, described below.
   MQTT v3.1.1 notifications retain the two-field format.

The parameters and their defined values are the following:

<evt_type>
   Integer.
   The MQTT event type:

   * ``0`` - Connection acknowledgment (CONNACK).
   * ``1`` - Disconnection (DISCONNECT).
     The MQTT client is disconnected from the MQTT broker when the |SM| sends this event.
     If the host receives this event without a preceding ``AT#XMQTTCON=0`` command, the |SM| has already closed the connection.
     The host can connect again with ``AT#XMQTTCON`` without disconnecting first, and ``AT#XMQTTCON=0`` returns ``ERROR``.
   * ``2`` - Incoming publish (PUBLISH).
     A subscribed topic received a message.
     The |SM| delivers the payload in a separate ``#XMQTTMSG`` notification.
     See :ref:`SM_AT_MQTT_XMQTTMSG`.
   * ``3`` - Publish acknowledgment (PUBACK), QoS 1.
   * ``4`` - Publish received (PUBREC), QoS 2.
   * ``5`` - Publish release (PUBREL), QoS 2.
   * ``6`` - Publish complete (PUBCOMP), QoS 2.
   * ``7`` - Subscribe acknowledgment (SUBACK).
   * ``8`` - Unsubscribe acknowledgment (UNSUBACK).
   * ``9`` - Ping response (PINGRESP).
     The |SM| can send this event at any time while connected, when the keep alive interval expires and the client pings the broker.

<result>
   .. only:: nrf91m1

      * ``0`` - Success.
      * *Positive value* - For CONNACK, the MQTT v3.1.1 return code of a rejected connection.
        See `MQTT v3.1.1 Connect Return codes`_.
      * ``-1`` |badge_nrf91m1_v2_0_1| - A local error, for example a network error or a failure to send the next QoS 2 acknowledgment for PUBREC and PUBREL.
        The |SM| log shows the error code.

   .. only:: not nrf91m1

      * ``0`` - The event was processed without a local error.
        For acknowledgment events with MQTT v5.0, check the reason code in ``<detail>`` for the broker's outcome.
      * *Positive value* - A broker-supplied code for CONNACK or DISCONNECT.
        For CONNACK, this is the MQTT v3.1.1 return code or the MQTT v5.0 reason code.
        For a broker-initiated MQTT v5.0 DISCONNECT, this is the reason code.
        See `MQTT v3.1.1 Connect Return codes`_ and `MQTT v5.0 Reason Codes`_.
      * ``-1`` - A local error, for example a network error or a failure to send the next QoS 2 acknowledgment for PUBREC and PUBREL.
        The |SM| log shows the error code.

.. only:: not nrf91m1

   <detail>
      Integer.
      An MQTT v5.0 value that depends on ``<evt_type>``.
      It is absent with MQTT v3.1.1, for a failed event, and for the other event types.

      For a successful CONNACK (``<evt_type>`` ``0``), the Session Present flag:

      * ``0`` - The broker starts a new session.
        The host must subscribe to the required topics.
      * ``1`` - The broker resumes a stored session for this client ID.
        Existing subscriptions are restored without subscribing again.

      For the acknowledgment events PUBACK, PUBREC, PUBREL, PUBCOMP, SUBACK, and UNSUBACK (``<evt_type>`` ``3`` to ``8``), the reason code of the acknowledgment.
      For CONNACK and DISCONNECT, ``<result>`` reports the broker's code instead.

      * Reason codes below ``128`` indicate success, and codes ``128`` or higher indicate failure.
        See `MQTT v5.0 Reason Codes`_ for the values.
      * For SUBACK, ``0``, ``1``, and ``2`` indicate the granted QoS level.
        For example, ``#XMQTTEVT: 7,0,135`` reports a SUBACK that rejects the subscription as not authorized.
      * A ``<result>`` of ``0`` alone does not mean that the broker accepted the request.
      * If PUBREC contains a failure reason code, the client does not send PUBREL, and the QoS 2 exchange ends without PUBCOMP.

   <session_expiry>
      Integer.
      The Session Expiry Interval that the broker uses, in seconds.
      Present only when a successful CONNACK contains it.
      The broker uses this value instead of the one configured with ``#XMQTTCFG``.
      ``-1`` means that the session does not expire.
      Values above ``2147483647`` are also reported as ``-1``.

The commands describe which ``<evt_type>`` values each command can trigger.
All notifications use the syntax documented in this section.

.. only:: not nrf91m1

   Examples
   ~~~~~~~~

   The following examples use MQTT v5.0.

   After a successful connection with a new session:

   ::

      #XMQTTEVT: 0,0,0

   After reconnecting with Clean Start ``0`` while the broker still has the stored session:

   ::

      #XMQTTEVT: 0,0,1

   A subscription that the broker accepts with QoS 1 reports the granted QoS as the SUBACK reason code:

   ::

      AT#XMQTTSUB="nrf91/sm/mqtt/topic1",1
      OK
      #XMQTTEVT: 7,0,1

   A broker can acknowledge a publication with reason code ``16`` (No matching subscribers).
   It can also return ``0`` (Success) when no subscriptions match.

   ::

      AT#XMQTTPUB="nrf91/sm/mqtt/nobody","Test message",1,0
      OK
      #XMQTTEVT: 3,0,16

   A rejected connection reports the CONNACK reason code in ``<result>``.
   For example, ``137`` means Server busy.
   The subsequent DISCONNECT reports a local error.

   ::

      #XMQTTEVT: 0,137
      #XMQTTEVT: 1,-1

MQTT configure #XMQTTCFG
========================

The ``#XMQTTCFG`` command allows you to configure the MQTT client before connecting to a broker.

Set command
-----------

The set command allows you to configure the MQTT client.

Syntax
~~~~~~

.. only:: nrf91m1

   ::

      AT#XMQTTCFG=<client_id>[,<keep_alive>[,<clean_session>]]

.. only:: not nrf91m1

   ::

      AT#XMQTTCFG=<client_id>[,<keep_alive>[,<clean_session>[,<version>[,<session_expiry>]]]]

Omitted parameters use their default values, not the values from the previous configuration.

The parameters and their defined values are the following:

<client_id>
   String.
   The MQTT Client ID.
   If this command is not issued, |SM| uses the default value of ``sm_default_client_id``.

<keep_alive>
   Integer.
   The maximum Keep Alive time in seconds for MQTT.
   The default Keep Alive time is 60 seconds.

   .. only:: not nrf91m1

      With MQTT v5.0, a successful CONNACK can override this interval with the Server Keep Alive property.
      A server value of ``0`` disables keep-alive pings for that connection.
      If the property is absent, the configured interval applies.
      The read command continues to report the configured interval, and each new connection starts with that interval.

<clean_session>
   * ``0`` - Resume an existing session for this client ID, if one exists.
   * ``1`` - Discard any existing session and start a new session.

   The default is ``1``.
   With MQTT v3.1.1, this parameter sets the Clean Session flag.
   A value of ``0`` also tells the broker to keep the session after disconnection.

   .. only:: not nrf91m1

      With MQTT v5.0, it sets the Clean Start flag.
      For MQTT v5.0, ``0`` alone does not tell the broker to keep the session after disconnection.
      Set a nonzero ``<session_expiry>`` to tell the broker to keep the session in disconnection.

.. only:: not nrf91m1

   <version>
      Integer.
      The MQTT protocol version.

      * ``4`` - MQTT v3.1.1 (default).
      * ``5`` - MQTT v5.0.

   <session_expiry>
      Integer.
      The MQTT v5.0 Session Expiry Interval in seconds, from ``0`` to ``2147483647``.
      It controls how long the broker keeps the session after the network connection closes.

      * ``0`` - End the session when the network connection closes (default).
      * ``-1`` - The session does not expire.

      A nonzero value requires ``<version>`` to be ``5``.
      The broker can use a different interval, which the CONNACK ``#XMQTTEVT`` reports.
      To resume a stored session, reconnect with the same client ID and ``<clean_session>`` set to ``0`` before the session expires.
      Check the Session Present flag in :ref:`SM_AT_MQTT_XMQTTEVT` to determine whether the broker resumes the session.
      Broker-side session storage does not add client-side retransmission or delivery guarantees.

Examples
~~~~~~~~

::

   AT#XMQTTCFG="MyMQTT-Client-ID",300,1
   OK

.. only:: not nrf91m1

   Configure MQTT v5.0 with a new session that ends on disconnection:

   ::

      AT#XMQTTCFG="MyMQTT-Client-ID",300,1,5
      OK

   Configure MQTT v5.0 to resume a session and keep it for one hour after disconnection:

   ::

      AT#XMQTTCFG="MyMQTT-Client-ID",300,0,5,3600
      OK

Read command
------------

The read command shows MQTT client configuration information.

Syntax
~~~~~~

::

   AT#XMQTTCFG?

Response syntax
~~~~~~~~~~~~~~~

.. only:: nrf91m1

   ::

      #XMQTTCFG: <client_id>,<keep_alive>,<clean_session>

.. only:: not nrf91m1

   ::

      #XMQTTCFG: <client_id>,<keep_alive>,<clean_session>,<version>,<session_expiry>

The parameters and their defined values are the following:

<client_id>
   String.
   The MQTT Client ID.

<keep_alive>
   Integer.
   The maximum Keep Alive time in seconds for MQTT.

.. only:: nrf91m1

   <clean_session>
      * ``0`` - Connect to a MQTT broker using a persistent session.
      * ``1`` - Connect to a MQTT broker using a clean session.

.. only:: not nrf91m1

   <clean_session>
      The configured Clean Session (MQTT v3.1.1) or Clean Start (MQTT v5.0) flag.

   <version>
      * ``4`` - MQTT v3.1.1.
      * ``5`` - MQTT v5.0.

   <session_expiry>
      Integer.
      The configured MQTT v5.0 Session Expiry Interval in seconds.
      ``-1`` means that the session does not expire.
      The value is ``0`` with MQTT v3.1.1.

Examples
~~~~~~~~

.. only:: nrf91m1

   ::

      AT#XMQTTCFG?
      #XMQTTCFG: "MyMQTT-Client-ID",60,0
      OK

.. only:: not nrf91m1

   ::

      AT#XMQTTCFG?
      #XMQTTCFG: "MyMQTT-Client-ID",300,0,5,3600
      OK

Test command
------------

The test command tests the existence of the command and provides information about the type of its subparameters.

Syntax
~~~~~~

::

   AT#XMQTTCFG=?

Response syntax
~~~~~~~~~~~~~~~

.. only:: nrf91m1

   ::

      #XMQTTCFG: <client_id>,<keep_alive>,<clean_session>

.. only:: not nrf91m1

   ::

      #XMQTTCFG: <client_id>,<keep_alive>,<clean_session>,<version>,<session_expiry>

Examples
~~~~~~~~

.. only:: nrf91m1

   ::

      AT#XMQTTCFG=?
      #XMQTTCFG: <client_id>,<keep_alive>,<clean_session>
      OK

.. only:: not nrf91m1

   ::

      AT#XMQTTCFG=?
      #XMQTTCFG: <client_id>,<keep_alive>,<clean_session>,<version>,<session_expiry>
      OK


MQTT connect #XMQTTCON
======================

The ``#XMQTTCON`` command allows you to connect to and disconnect from the MQTT broker.

This command can send ``#XMQTTEVT`` with the following ``<evt_type>`` values:

* ``0`` (CONNACK) - When the broker accepts or rejects a connect request (``<op>`` ``1`` or ``2``).
  ``<result>`` is ``0`` when the broker accepts the connection, and a positive code from the broker when it rejects it.
* ``1`` - After a disconnect request (``<op>`` ``0``), when the broker closes the connection, or when the client disconnects for other reasons.
* ``9`` - While connected, when the broker responds to a keep alive ping.

See :ref:`SM_AT_MQTT_XMQTTEVT` for the notification syntax and parameter descriptions.

|badge_nrf91m1_v2_0_1| The connect request includes the Will set with :ref:`SM_AT_MQTT_XMQTTWILL`.

Set command
-----------

The set command allows you to connect to and disconnect from the MQTT broker.

.. note::

   The ``#XMQTTCON`` command uses default PDN connection with ID ``0``.
   Raw sockets must not use the PDN connection at the same time.
   See :ref:`SM_AT_SOCKET_RAW_SOCKET_LIMITATION` for more information.

Syntax
~~~~~~

::

   AT#XMQTTCON=<op>[,<username>,<password>,<url>,<port>[,<sec_tag>[,<session_cache>]]]

The parameters and their defined values are the following:

<op>
   * ``0`` - Disconnect from the MQTT broker.
   * ``1`` - Connect to the MQTT broker using IP protocol family version 4.
   * ``2`` - Connect to the MQTT broker using IP protocol family version 6.

<username>
   String.
   The MQTT client username.

<password>
   String.
   The MQTT client password in cleartext.

<url>
   String.
   The MQTT broker hostname.

<port>
   Integer.
   An unsigned 16-bit integer (0 - 65535) indicating the MQTT broker port.

<sec_tag>
   Integer.
   The credential of the security tag used for establishing a secure connection.

<session_cache> |badge_nrf91m1_v2_0_1|
   Integer.
   TLS session caching, which lets the next connection resume the TLS session with a shorter handshake if the broker supports it.
   Requires ``<sec_tag>``.

   * ``0`` - Disabled (default).
   * ``1`` - Enabled.

.. only:: not nrf91m1

   With ``<op>`` ``0``, the command takes one optional parameter:

   ::

      AT#XMQTTCON=0[,<with_will>]

   <with_will>
      Integer.

      * ``0`` - Normal disconnection (default).
        The broker discards the Will message.
      * ``1`` - Disconnect with Will Message (MQTT v5.0 reason code ``4``).
        The broker publishes the Will message set with :ref:`SM_AT_MQTT_XMQTTWILL`.
        Requires MQTT v5.0.

Examples
~~~~~~~~

::

   AT#XMQTTCFG="MyMQTT-Client-ID",300,1
   OK

   AT#XMQTTCON=1,"","","mqtt.server.com",1883
   OK
   #XMQTTEVT: 0,0

   Keep alive expires and broker responds to our ping:
   #XMQTTEVT: 9,0

::

   AT#XMQTTCON=0
   OK
   #XMQTTEVT: 1,0

When the MQTT broker closes the connection, the client is already disconnected.
Connect again without ``AT#XMQTTCON=0``:

::

   #XMQTTEVT: 1,-1

   AT#XMQTTCON=1,"","","mqtt.server.com",1883
   OK
   #XMQTTEVT: 0,0

Connect with TLS using the security tag ``42`` and TLS session caching.
After a disconnect, the next connection with session caching can resume the TLS session:

::

   AT#XMQTTCON=1,"","","mqtt.server.com",8883,42,1
   OK
   #XMQTTEVT: 0,0

   AT#XMQTTCON=0
   OK
   #XMQTTEVT: 1,0

   AT#XMQTTCON=1,"","","mqtt.server.com",8883,42,1
   OK
   #XMQTTEVT: 0,0

Read command
------------

The read command shows MQTT client information.

Syntax
~~~~~~

::

   AT#XMQTTCON?

Response syntax
~~~~~~~~~~~~~~~

::

   #XMQTTCON: <status>[,<client_id>,<url>,<port>[,<sec_tag>,<session_cache>]]

The parameters and their defined values are the following:

<status>
   * ``0`` - MQTT is not connected.
   * ``1`` - MQTT is connected.

<client_id>
   String.
   The MQTT client ID.
   Present only when ``<status>`` is ``1``.

<url>
   String.
   The MQTT broker hostname.
   Present only when ``<status>`` is ``1``.

<port>
   Integer.
   An unsigned 16-bit integer (0 - 65535) indicating the MQTT broker port.
   Present only when ``<status>`` is ``1``.

<sec_tag>
   Integer.
   The credential of the security tag used for establishing a secure connection.
   Present only when ``<status>`` is ``1`` and the connection uses a security tag.

<session_cache> |badge_nrf91m1_v2_0_1|
   Integer.
   Whether TLS session caching is enabled for the connection.
   Present only when ``<sec_tag>`` is present.

   * ``0`` - Disabled.
   * ``1`` - Enabled.

Examples
~~~~~~~~

::

   AT#XMQTTCON?
   #XMQTTCON: 1,"MyMQTT-Client-ID","mqtt.server.com",1883
   OK

::

   AT#XMQTTCON?
   #XMQTTCON: 1,"MyMQTT-Client-ID","mqtt.server.com",8883,42,1
   OK

Test command
------------

The test command tests the existence of the command and provides information about the type of its subparameters.

Syntax
~~~~~~

::

   AT#XMQTTCON=?

Response syntax
~~~~~~~~~~~~~~~

::

   #XMQTTCON: (list of op),<username>,<password>,<url>,<port>,<sec_tag>,<session_cache>

Examples
~~~~~~~~

::

   AT#XMQTTCON=?
   #XMQTTCON: (0,1,2),<username>,<password>,<url>,<port>,<sec_tag>,<session_cache>
   OK

.. _SM_AT_MQTT_XMQTTMSG:

Incoming message notification #XMQTTMSG
=======================================

When the MQTT client has successfully subscribed to a topic using :ref:`SM_AT_MQTT_XMQTTSUB` and a message is published on that topic, the |SM| sends ``#XMQTTMSG`` unsolicited notification.

Unsolicited notification
------------------------

.. only:: nrf91m1

   ::

      #XMQTTMSG: <topic_length>,<message_length>
      <topic_received>
      <message>

.. only:: not nrf91m1

   ::

      #XMQTTMSG: <topic_length>,<message_length>[,<msg_expiry>]
      <topic_received>
      <message>

The parameters and their defined values are the following:

<topic_length>
   Integer.
   The length of the ``<topic_received>`` field.

<message_length>
   Integer.
   The length of the ``<message>`` field.

.. only:: not nrf91m1

   <msg_expiry>
      Integer.
      The remaining MQTT v5.0 Message Expiry Interval in seconds.
      This field is present only when the received message contains the property.

<topic_received>
   String.
   The topic that received the message.

<message>
   Raw payload bytes.
   The message received from the topic, forwarded without conversion or escaping.
   Read exactly ``<message_length>`` bytes, as the payload can contain NUL bytes and line breaks.

.. only:: not nrf91m1

   With MQTT v5.0, ``#XMQTTMSGPROP`` notifications can precede ``#XMQTTMSG``.
   See :ref:`SM_AT_MQTT_XMQTTMSGPROP`.

   The following example shows a message that was published with a Message Expiry Interval of 3600 seconds and waited 60 seconds at the broker before delivery:

   ::

      #XMQTTMSG: 13,9,3540
      nrf91/sm/cmd1
      {"led":1}
      #XMQTTEVT: 2,0

.. _SM_AT_MQTT_XMQTTSUB:

MQTT subscribe #XMQTTSUB
========================

The ``#XMQTTSUB`` command allows you to subscribe to an MQTT topic.

When the broker acknowledges a subscribe request, the |SM| sends ``#XMQTTEVT`` with ``<evt_type>`` ``7`` (SUBACK).

.. only:: not nrf91m1

   With MQTT v5.0, ``<detail>`` gives the granted QoS or the reason for rejection.

When a message is published on a subscribed topic, the |SM| sends ``#XMQTTMSG`` and ``#XMQTTEVT`` with ``<evt_type>`` ``2`` (PUBLISH).
For incoming QoS 2 messages, the |SM| also sends ``#XMQTTEVT`` with ``<evt_type>`` ``5`` (PUBREL).

See :ref:`SM_AT_MQTT_XMQTTEVT` and :ref:`SM_AT_MQTT_XMQTTMSG` for the notification syntax and parameter descriptions.

Set command
-----------

The set command allows you to subscribe to an MQTT topic.

Syntax
~~~~~~

::

   AT#XMQTTSUB=<topic>,<qos>

The parameters and their defined values are the following:

<topic>
   String.
   The topic to subscribe to.

<qos>
   The MQTT Quality of Service type.

   * ``0`` - Lowest Quality of Service.
     No acknowledgment of the reception is needed for the published message.
   * ``1`` - Medium Quality of Service.
     If the acknowledgment of the reception is expected for the published message, publishing duplicate messages is permitted.
   * ``2`` - Highest Quality of Service.
     The acknowledgment of the reception is expected and the message should be published only once.

Examples
~~~~~~~~

::

   AT#XMQTTSUB="nrf91/sm/mqtt/topic0",0
   OK
   #XMQTTEVT: 7,0

   Message with QoS0 is received:
   #XMQTTMSG: 21,7
   nrf91/sm/mqtt/topic0
   message
   #XMQTTEVT: 2,0

::

   AT#XMQTTSUB="nrf91/sm/mqtt/topic1",1
   OK
   #XMQTTEVT: 7,0

   Message with QoS1 is received:
   #XMQTTMSG: 21,7
   nrf91/sm/mqtt/topic1
   message

   #XMQTTEVT: 2,0

::

   AT#XMQTTSUB="nrf91/sm/mqtt/topic2",2
   OK
   #XMQTTEVT: 7,0

   Message with QoS2 is received:
   #XMQTTMSG: 21,7
   nrf91/sm/mqtt/topic2
   message

   #XMQTTEVT: 2,0

   #XMQTTEVT: 5,0

Read command
------------

The read command is not supported.

Test command
------------

The test command tests the existence of the command and provides information about the type of its subparameters.

|badge_nrf91m1_v2_0_1| The test command does not require an active MQTT connection.

::

   AT#XMQTTSUB=?
   #XMQTTSUB: <topic>,(0,1,2)
   OK

MQTT unsubscribe #XMQTTUNSUB
============================

The ``#XMQTTUNSUB`` command allows you to unsubscribe from an MQTT topic.

When the broker acknowledges an unsubscribe request, the |SM| sends ``#XMQTTEVT`` with ``<evt_type>`` ``8`` (UNSUBACK).

.. only:: not nrf91m1

   With MQTT v5.0, ``<detail>`` gives the reason code of the result.

See :ref:`SM_AT_MQTT_XMQTTEVT` for the notification syntax and parameter descriptions.

Set command
-----------

The set command allows you to unsubscribe from an MQTT topic.

Syntax
~~~~~~

::

   AT#XMQTTUNSUB=<topic>


The parameters and their defined values are the following:

<topic>
   String.
   The topic to unsubscribe from.

Examples
~~~~~~~~

::

   AT#XMQTTUNSUB="nrf91/sm/mqtt/topic0"
   OK
   #XMQTTEVT: 8,0

Read command
------------

The read command is not supported.

Test command
------------

The test command tests the existence of the command and provides information about the type of its subparameters.

|badge_nrf91m1_v2_0_1| The test command does not require an active MQTT connection.

::

   AT#XMQTTUNSUB=?
   #XMQTTUNSUB: <topic>
   OK

.. _SM_AT_MQTT_XMQTTPUB:

MQTT publish #XMQTTPUB
======================

The ``#XMQTTPUB`` command allows you to publish messages on MQTT topics.

Depending on the QoS level, this command can send ``#XMQTTEVT`` with the following ``<evt_type>`` values:

.. only:: nrf91m1

   * ``3`` - QoS 1 (PUBACK).
   * ``4`` and ``6`` - QoS 2 (PUBREC, then PUBCOMP).

.. only:: not nrf91m1

   * ``3`` - QoS 1 (PUBACK).
   * ``4`` and ``6`` - QoS 2 (PUBREC, then PUBCOMP unless PUBREC contains a failure reason code).

QoS ``0`` does not produce an ``#XMQTTEVT`` notification.

See :ref:`SM_AT_MQTT_XMQTTEVT` for the notification syntax and parameter descriptions.

Set command
-----------

The set command allows you to publish messages on MQTT topics.

Syntax
~~~~~~

.. only:: nrf91m1

   ::

      AT#XMQTTPUB=<topic>[,<msg>[,<qos>[,<retain>[,<data_len>]]]]

.. only:: not nrf91m1

   ::

      AT#XMQTTPUB=<topic>[,<msg>[,<qos>[,<retain>[,<data_len>[,<msg_expiry>]]]]]

The parameters and their defined values are the following:

<topic>
   String.
   The topic on which data is published.
   The topic must not be empty or contain the wildcard characters ``+`` or ``#``.

<msg>
   String.
   The payload on the topic being published.
   If the payload is empty (for example, ``""``), |SM| enters :ref:`sm_data_mode`.

   |badge_nrf91m1_v2_0_1| To publish a zero-length payload, use :ref:`SM_AT_MQTT_XMQTTPUBEMPTY`.

<qos>
   * ``0`` - Lowest Quality of Service (default value).
     No acknowledgment of the reception is needed for the published message.
   * ``1`` - Medium Quality of Service.
     If the acknowledgment of the reception is expected for the published message, publishing duplicate messages is permitted.
   * ``2`` - Highest Quality of Service.
     The acknowledgment of the reception is expected and the message should be published only once.

<retain>
   Integer.
   Its default value is ``0``.
   When ``1``, it indicates that the broker should store the message persistently.

<data_len>
   Integer.
   Optional, only used when ``<msg>`` is empty (data mode).
   Sets the number of bytes of payload to publish in data mode.
   When the required number of bytes are received, the payload is published and the data mode is exited.
   With a non-empty ``<msg>``, set ``<data_len>`` to ``0``.

   .. only:: not nrf91m1

      The termination command :ref:`CONFIG_SM_DATAMODE_TERMINATOR <CONFIG_SM_DATAMODE_TERMINATOR>` is not used in this case.
      The value must not exceed the value configured in the :ref:`CONFIG_SM_DATAMODE_BUF_SIZE <CONFIG_SM_DATAMODE_BUF_SIZE>` Kconfig option, as the payload must fit within the data mode buffer to be published as a single message.

   .. only:: nrf91m1

      The termination command ``+++`` is not used in this case.
      The value must not exceed 4096 bytes, as the payload must fit within the data mode buffer to be published as a single message.

   The value ``0`` is equivalent to omitting the parameter.
   Specifying a non-zero ``<data_len>`` together with a non-empty ``<msg>`` results in an error.
   If the host pauses for longer than the data mode time limit, the |SM| publishes the bytes received so far as a separate message.
   See :ref:`sm_data_mode` for the time limit.
   With the value ``0``, data mode ends with the termination command.
   If no payload precedes the termination command, nothing is published.

   |badge_nrf91m1_v2_0_1| To publish a zero-length payload, use :ref:`SM_AT_MQTT_XMQTTPUBEMPTY`.

.. only:: not nrf91m1

   <msg_expiry>
      Integer.
      MQTT v5.0 Message Expiry Interval in seconds, from ``0`` to ``2147483647``.
      The default value ``0`` means that the message does not expire.

   To send other MQTT v5.0 properties with the message, set them with :ref:`SM_AT_MQTT_XMQTTPUBPROP` before this command.

Examples
~~~~~~~~

::

   AT#XMQTTPUB="nrf91/sm/mqtt/topic0","Test message with QoS 0",0,0
   OK

.. only:: not nrf91m1

   Publish a message that expires after one hour, using MQTT v5.0:

   ::

      AT#XMQTTPUB="nrf91/sm/mqtt/topic0","Test message with expiry",1,0,0,3600
      OK
      #XMQTTEVT: 3,0,0

::

   AT#XMQTTPUB="nrf91/sm/mqtt/topic0"
   OK
   {"msg":"Test Json publish"}+++
   #XDATAMODE: 0

::

   AT#XMQTTPUB="nrf91/sm/mqtt/topic0","",0,0,23
   OK
   Test message, 23 bytes.
   #XDATAMODE: 0

::

   AT#XMQTTPUB="nrf91/sm/mqtt/topic1","Test message with QoS 1",1,0
   OK
   #XMQTTEVT: 3,0

::

   AT#XMQTTPUB="nrf91/sm/mqtt/topic2","",2,0
   OK
   Test message with QoS 2+++
   #XDATAMODE: 0
   #XMQTTEVT: 4,0
   #XMQTTEVT: 6,0

Read command
------------

The read command is not supported.

Test command
------------

The test command tests the existence of the command and provides information about the type of its subparameters.

|badge_nrf91m1_v2_0_1| The test command does not require an active MQTT connection.

.. only:: nrf91m1

   ::

      AT#XMQTTPUB=?
      #XMQTTPUB: <topic>,<msg>,(0,1,2),(0,1)[,<data_len>]
      OK

.. only:: not nrf91m1

   ::

      AT#XMQTTPUB=?
      #XMQTTPUB: <topic>,<msg>,(0,1,2),(0,1)[,<data_len>[,<msg_expiry>]]
      OK

.. _SM_AT_MQTT_XMQTTPUBEMPTY:

MQTT empty publish #XMQTTPUBEMPTY
=================================

|badge_nrf91m1_v2_0_1|

The ``#XMQTTPUBEMPTY`` command publishes a zero-length payload.
The set command requires an active MQTT connection.

Set command
-----------

.. only:: nrf91m1

   ::

      AT#XMQTTPUBEMPTY=<topic>[,<qos>[,<retain>]]

.. only:: not nrf91m1

   ::

      AT#XMQTTPUBEMPTY=<topic>[,<qos>[,<retain>[,<msg_expiry>]]]

<topic>
   Non-empty string.
   The topic on which the empty payload is published.
   It must not contain the wildcard characters ``+`` or ``#``.

<qos>
   Integer.
   The Quality of Service level, ``0``, ``1``, or ``2``.
   The default is ``0``.

<retain>
   Integer.
   Set to ``0`` (default) for a normal publication or ``1`` to delete the broker's retained message for this topic.
   Connected subscribers can also receive the empty publication.

.. only:: not nrf91m1

   <msg_expiry>
      Integer.
      The MQTT v5.0 Message Expiry Interval in seconds, as described for :ref:`SM_AT_MQTT_XMQTTPUB`.
      The default is ``0``, which sends no Message Expiry Interval.

.. only:: nrf91m1

   The command applies the same broker capability and packet size checks as ``#XMQTTPUB``.

.. only:: not nrf91m1

   The command applies the same broker capability and packet size checks as ``#XMQTTPUB`` and uses the properties set with :ref:`SM_AT_MQTT_XMQTTPUBPROP`.

The command returns ``OK`` when the MQTT library accepts the message for sending, or ``ERROR`` on failure.
A QoS 1 publication produces a PUBACK event.

.. only:: nrf91m1

   A QoS 2 publication produces PUBREC and PUBCOMP events.

.. only:: not nrf91m1

   A QoS 2 publication produces PUBREC and PUBCOMP events, unless PUBREC reports a failure.

For acknowledgment details, see :ref:`SM_AT_MQTT_XMQTTEVT`.

Example
~~~~~~~

.. only:: nrf91m1

   Delete a retained message using QoS 1:

   ::

      AT#XMQTTPUBEMPTY="nrf91/sm/mqtt/topic1",1,1
      OK
      #XMQTTEVT: 3,0

.. only:: not nrf91m1

   Delete a retained message using QoS 1 with MQTT v5.0:

   ::

      AT#XMQTTPUBEMPTY="nrf91/sm/mqtt/topic1",1,1
      OK
      #XMQTTEVT: 3,0,0

Read command
------------

The read command is not supported.

Test command
------------

.. only:: nrf91m1

   ::

      AT#XMQTTPUBEMPTY=?
      #XMQTTPUBEMPTY: <topic>,(0,1,2),(0,1)
      OK

.. only:: not nrf91m1

   ::

      AT#XMQTTPUBEMPTY=?
      #XMQTTPUBEMPTY: <topic>,(0,1,2),(0,1)[,<msg_expiry>]
      OK

.. _SM_AT_MQTT_XMQTTWILL:

MQTT Will #XMQTTWILL
====================

|badge_nrf91m1_v2_0_1|

The ``#XMQTTWILL`` command sets the Will message of the MQTT client.
The client sends the Will message to the broker in the connect request of ``#XMQTTCON``.
The broker publishes the Will message if the connection ends without a disconnect request from the client, for example after a network failure or a missed keep-alive.

.. only:: nrf91m1

   It does not publish the Will message after ``AT#XMQTTCON=0``.

.. only:: not nrf91m1

   It does not publish the Will message after ``AT#XMQTTCON=0``, unless ``AT#XMQTTCON=0,1`` requests it with MQTT v5.0.

The Will message applies to all later connections until the command changes or clears it.
The set command returns ``ERROR`` while connected, because the broker keeps the Will message of the connect request until the connection ends.

Set command
-----------

Syntax
~~~~~~

.. only:: nrf91m1

   ::

      AT#XMQTTWILL=<topic>[,<msg>[,<qos>[,<retain>]]]

.. only:: not nrf91m1

   ::

      AT#XMQTTWILL=<topic>[,<msg>[,<qos>[,<retain>[,<will_delay>[,<msg_expiry>]]]]]

<topic>
   String.
   The topic on which the broker publishes the Will message, up to 128 bytes.
   It must not contain the wildcard characters ``+`` or ``#``.
   An empty string clears the Will message, and the command then takes no other parameters.

<msg>
   String.
   The Will message, up to 128 bytes.
   The default is an empty message.

<qos>
   Integer.
   The Quality of Service level of the Will message, ``0``, ``1``, or ``2``.
   The default is ``0``.

<retain>
   Integer.
   The retain flag that the broker uses when it publishes the Will message.

   * ``0`` - Only clients that are subscribed to the topic at that time receive the Will message (default).
   * ``1`` - The broker also stores the Will message as the retained message of the topic, and sends it to clients that subscribe later.
     For example, a retained ``offline`` status stays visible to new subscribers until the device publishes a new status.

   The Will message is sent in every connect request regardless of this value.

.. only:: not nrf91m1

   <will_delay>
      Integer.
      The MQTT v5.0 Will Delay Interval in seconds, from ``0`` to ``2147483647``.
      The broker publishes the Will message when the interval ends or when the session ends, whichever comes first.
      If the client reconnects before that, the broker does not publish it.
      The default is ``0``, which publishes the Will message without delay.

   <msg_expiry>
      Integer.
      The MQTT v5.0 Message Expiry Interval of the Will message in seconds, from ``0`` to ``2147483647``.
      The default is ``0``, which means that the Will message does not expire.

   Nonzero values of ``<will_delay>`` and ``<msg_expiry>`` require MQTT v5.0, which you select with the ``<version>`` parameter of ``#XMQTTCFG``.

The broker can refuse the connection if it does not support the QoS level or the retain flag of the Will message.

Example
~~~~~~~

::

   AT#XMQTTWILL="nrf91/sm/status","offline",1,1
   OK
   AT#XMQTTCON=1,"","","mqtt.server.com",1883
   OK
   #XMQTTEVT: 0,0

Clear the Will after disconnecting.
The next connect request has no Will message:

::

   AT#XMQTTCON=0
   OK
   #XMQTTEVT: 1,0
   AT#XMQTTWILL=""
   OK

Clearing the Will does not remove a retained Will message that the broker has already published.
To remove it, publish an empty retained message to the topic with :ref:`SM_AT_MQTT_XMQTTPUBEMPTY`.

Read command
------------

The read command shows the Will.

.. only:: nrf91m1

   ::

      AT#XMQTTWILL?
      #XMQTTWILL: <topic>,<qos>,<retain>,0,0,<msg_length>
      <msg>
      OK

.. only:: not nrf91m1

   ::

      AT#XMQTTWILL?
      #XMQTTWILL: <topic>,<qos>,<retain>,<will_delay>,<msg_expiry>,<msg_length>
      <msg>
      OK

Without a Will, the response is ``#XMQTTWILL: ""`` without a message line.
The other parameters are as described for the set command.

.. only:: not nrf91m1

   Without MQTT v5.0 support (:ref:`CONFIG_SM_MQTTC_VERSION_5_0 <CONFIG_SM_MQTTC_VERSION_5_0>` disabled), ``<will_delay>`` and ``<msg_expiry>`` are always ``0``.

<msg_length>
   Integer.
   The length of the Will message in bytes.

<msg>
   The Will message on the line after the parameters, ``<msg_length>`` bytes.
   An empty message gives an empty line.

Example
~~~~~~~

::

   AT#XMQTTWILL?
   #XMQTTWILL: "nrf91/sm/status",1,1,0,0,7
   offline
   OK

Test command
------------

.. only:: nrf91m1

   ::

      AT#XMQTTWILL=?
      #XMQTTWILL: <topic>,<msg>,(0,1,2),(0,1)
      OK

.. only:: not nrf91m1

   ::

      AT#XMQTTWILL=?
      #XMQTTWILL: <topic>,<msg>,(0,1,2),(0,1)[,<will_delay>[,<msg_expiry>]]
      OK

.. only:: not nrf91m1

   .. _SM_AT_MQTT_XMQTTPUBPROP:

   Outgoing message properties #XMQTTPUBPROP
   =========================================

   .. note::

      This AT command is :ref:`experimental <nrf:software_maturity>`.

   The ``#XMQTTPUBPROP`` command sets MQTT v5.0 properties for the next ``#XMQTTPUB`` or ``#XMQTTPUBEMPTY`` command.
   The properties apply only to that command.
   The |SM| clears them when the command completes, whether it succeeds or fails.
   When ``#XMQTTPUB`` enters data mode, they apply to every publication sent in data mode, and the |SM| clears them when data mode ends.
   Disconnecting also clears them.
   The set command requires an active MQTT v5.0 connection.
   The command requires :ref:`CONFIG_SM_MQTTC_VERSION_5_0 <CONFIG_SM_MQTTC_VERSION_5_0>`.

   Set command
   -----------

   Syntax
   ~~~~~~

   ::

      AT#XMQTTPUBPROP=0
      AT#XMQTTPUBPROP=1,<payload_format>
      AT#XMQTTPUBPROP=3,<content_type>
      AT#XMQTTPUBPROP=8,<response_topic>
      AT#XMQTTPUBPROP=9,<correlation_data>
      AT#XMQTTPUBPROP=38,<name>,<value>

   The first parameter is the MQTT v5.0 property identifier, as in :ref:`SM_AT_MQTT_XMQTTMSGPROP`:

   * ``0`` - Clear all properties set for the next publication.
   * ``1`` - Payload Format Indicator.
   * ``3`` - Content Type.
   * ``8`` - Response Topic.
   * ``9`` - Correlation Data.
   * ``38`` - User Property. Each command adds one user property.

   <payload_format>
      Tells the receivers how to interpret the payload.
      The broker forwards this indicator to the subscribers together with the message.
      The |SM| does not convert or check the payload, whichever value is set.

      * ``0`` - Unspecified bytes, for example binary data (default).
        The |SM| does not send the property, because the MQTT library omits properties set to their default value.
        A message without the property means the same.
      * ``1`` - UTF-8 encoded character data, for example JSON.
        The payload must be valid UTF-8.
        The broker can reject the publication with reason code ``153`` (Payload format invalid) if it is not.

   <content_type>
      String.
      The content type of the payload, for example ``"application/json"``.

   <response_topic>
      String.
      The topic for a response to the message.
      It must not contain the wildcard characters ``+`` or ``#``.

   <correlation_data>
      String.
      Data that matches a response to the request, as an even number of hexadecimal digits.
      Uppercase and lowercase digits are accepted.
      The |SM| sends it as binary data.

   <name>
      Non-empty string.
      The name of a user property.
      Several user properties can have the same name.

   <value>
      Non-empty string.
      The value of a user property.

   Setting Content Type, Response Topic, or Correlation Data again replaces the earlier value.
   An empty string removes the property.

   The :kconfig:option:`CONFIG_MQTT_USER_PROPERTIES_MAX` Kconfig option of the MQTT library limits the number of user properties.
   The default is ``4``.
   The values set for one publication, including replaced values, must fit in :ref:`CONFIG_SM_MQTTC_PUB_PROP_BUF_SIZE <CONFIG_SM_MQTTC_PUB_PROP_BUF_SIZE>` bytes.
   The topic and the encoded properties must also fit in :ref:`CONFIG_SM_MQTTC_MESSAGE_BUFFER_LEN <CONFIG_SM_MQTTC_MESSAGE_BUFFER_LEN>` bytes.

   The publish command includes the properties in the broker's Maximum Packet Size check.

   Example
   ~~~~~~~

   Publish a JSON request with a Response Topic, Correlation Data, and a user property:

   ::

      AT#XMQTTPUBPROP=1,1
      OK
      AT#XMQTTPUBPROP=3,"application/json"
      OK
      AT#XMQTTPUBPROP=8,"nrf91/sm/rsp"
      OK
      AT#XMQTTPUBPROP=9,"0A1B2C3D"
      OK
      AT#XMQTTPUBPROP=38,"fw","2.0.0"
      OK
      AT#XMQTTPUB="nrf91/sm/req","",1
      OK
      {"get":"temp"}+++
      #XDATAMODE: 0
      #XMQTTEVT: 3,0,0

   Read command
   ------------

   The read command is not supported.

   Test command
   ------------

   ::

      AT#XMQTTPUBPROP=?
      #XMQTTPUBPROP: (0,1,3,8,9,38)
      OK

   .. _SM_AT_MQTT_XMQTTMSGPROP:

   Incoming message properties #XMQTTMSGPROP
   =========================================

   .. note::

      This AT command is :ref:`experimental <nrf:software_maturity>`.

   The ``#XMQTTMSGPROP`` command enables reporting of MQTT v5.0 properties of incoming messages.
   When reporting is enabled, the |SM| sends one ``#XMQTTMSGPROP`` notification for each reported property of an incoming message, before its ``#XMQTTMSG`` notification.
   Reporting is disabled by default.
   The setting takes effect immediately, also during a connection, and stays in effect for later connections.
   MQTT v3.1.1 messages have no properties.
   The command requires :ref:`CONFIG_SM_MQTTC_VERSION_5_0 <CONFIG_SM_MQTTC_VERSION_5_0>`.

   Set command
   -----------

   Syntax
   ~~~~~~

   ::

      AT#XMQTTMSGPROP=<mode>

   <mode>
      * ``0`` - Do not report properties (default).
      * ``1`` - Report properties.

   Read command
   ------------

   ::

      AT#XMQTTMSGPROP?
      #XMQTTMSGPROP: <mode>
      OK

   Test command
   ------------

   ::

      AT#XMQTTMSGPROP=?
      #XMQTTMSGPROP: (0,1)
      OK

   Unsolicited notification
   ------------------------

   The notification syntax depends on the property:

   ::

      #XMQTTMSGPROP: 1,<payload_format>
      #XMQTTMSGPROP: 3,<content_type>
      #XMQTTMSGPROP: 8,<response_topic>
      #XMQTTMSGPROP: 9,<correlation_data>
      #XMQTTMSGPROP: 38,<name>,<value>

   The parameters use the same formats as in :ref:`SM_AT_MQTT_XMQTTPUBPROP`.
   The first parameter is the MQTT v5.0 property identifier.
   Only the properties that the message contains are reported, in the following order:

   * ``1`` - Payload Format Indicator.
   * ``3`` - Content Type.
   * ``8`` - Response Topic.
   * ``9`` - Correlation Data.
   * ``38`` - User Property. One notification for each user property.

   <payload_format>
      Integer.

      * ``0`` - The payload is unspecified bytes.
      * ``1`` - The payload is UTF-8 encoded character data.

   <content_type>
      String.
      The content type of the payload.

   <response_topic>
      String.
      The topic for a response to the message.

   <correlation_data>
      String.
      The binary property value as hexadecimal digits in lowercase, two digits for each byte.

   <name>
      String.
      The name of a user property.

   <value>
      String.
      The value of a user property.
      It can be empty.

   .. note::

      The |SM| does not escape string values.
      A string that contains a quotation mark (``"``) or a line break, which MQTT allows, breaks the notification format.

   The :kconfig:option:`CONFIG_MQTT_USER_PROPERTIES_MAX` Kconfig option of the MQTT library limits the number of reported user properties.
   The default is ``4``.
   Further user properties are not reported.

   Examples
   ~~~~~~~~

   A message with a JSON payload, Content Type ``application/json``, and Payload Format Indicator ``1``:

   ::

      AT#XMQTTMSGPROP=1
      OK
      #XMQTTMSGPROP: 1,1
      #XMQTTMSGPROP: 3,"application/json"
      #XMQTTMSG: 13,9
      nrf91/sm/cmd1
      {"led":1}
      #XMQTTEVT: 2,0

   A request with a Response Topic, Correlation Data, and the user property ``fw`` with the value ``2.0.0``.
   The sender set the Correlation Data with ``AT#XMQTTPUBPROP=9,"7265712D3432"``, which is the text ``req-42``:

   ::

      #XMQTTMSGPROP: 8,"nrf91/sm/rsp"
      #XMQTTMSGPROP: 9,"7265712d3432"
      #XMQTTMSGPROP: 38,"fw","2.0.0"
      #XMQTTMSG: 12,14
      nrf91/sm/req
      {"get":"temp"}
      #XMQTTEVT: 2,0
