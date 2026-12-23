.. _SM_AT_WIFI:

Wi-Fi AT commands
*****************

.. contents::
   :local:
   :depth: 1

This page describes Wi-Fi-related AT commands.
They are available on the nRF9251 when the ``CONFIG_SM_WIFI_SCAN`` Kconfig option is enabled.

Scan for Wi-Fi access points #XWIFISCAN
=======================================

The ``#XWIFISCAN`` command starts or cancels a scan for 2.4 GHz Wi-Fi access points.
Before starting a scan, enable Wi-Fi scanning in the modem, for example with ``AT+CFUN=1``, or with ``AT+CFUN=51`` to activate only Wi-Fi scanning.
Wi-Fi scanning and GNSS can be active at the same time only when LTE is also active.
Only one scan can be active at a time.

Set command
-----------

The set command allows you to start or cancel a scan.

Syntax
~~~~~~

::

   AT#XWIFISCAN=<op>[,<channels>[,<dwell_ms>[,<actions>[,<max_aps>]]]]

The parameters and their defined values are the following:

<op>
   Integer.

   * ``0`` - Cancel the ongoing scan.
     No other parameters are allowed.
   * ``1`` - Start a scan.

<channels>
   Integer.
   Bitmap of the channels to scan, where bit 0 is channel 1 and bit 13 is channel 14.
   The value range is ``1`` to ``16383``, or ``65535`` to scan all channels (default).

<dwell_ms>
   Integer.
   The desired scan time per channel, in milliseconds.
   The value ``0`` (default) uses the modem default of 1000 ms.
   Otherwise, the value range is ``100`` to ``65535``.

<actions>
   Integer.
   Bitmap of scan actions.
   The default value is ``0``.

   * Bit 0 (``1``) - Scan only beacons and ignore probe responses.
   * Bit 1 (``2``) - Ignore locally administered MAC addresses.
   * Bit 2 (``4``) - Increase the maximum receiver gain.
   * Bit 3 (``8``) - Enable offline processing.

<max_aps>
   Integer.
   The maximum number of access points to report.
   The value range is ``1`` to ``20``.
   The default value is ``20``.

The scan results are sent as unsolicited notifications to the AT channel that started the scan.
If starting a scan fails after a cancellation, cancel again before you retry.

Unsolicited notification
~~~~~~~~~~~~~~~~~~~~~~~~

The following notification is sent for each access point found:

::

   #XWIFIAP: "<mac>",<rssi>,<channel>,"<ssid_hex>"

The parameters and their defined values are the following:

<mac>
   String.
   The MAC address of the access point.

<rssi>
   Integer.
   The signal strength, in dBm.
   The value ``0`` means that the signal strength was not measured.

<channel>
   Integer.
   The channel of the access point.

<ssid_hex>
   String.
   The SSID in hexadecimal format, up to the first null byte.
   An empty string means that the SSID is empty.

The following notification is sent when the scan ends:

::

   #XWIFISCAN: <status>,<count>,<truncated>

The parameters and their defined values are the following:

<status>
   Integer.

   * ``0`` - Success.
     A scan canceled with ``AT#XWIFISCAN=0`` also reports ``0``, with any access points found before the cancellation.
   * ``2`` - The scan was aborted.
   * ``3`` - The scan timed out.
   * ``4`` - The scan failed.
   * ``6`` - The modem ran out of memory.
   * ``-1`` - Internal error, for example a modem shutdown.
     The |SM| log shows the error code.

<count>
   Integer.
   The number of access points reported.

<truncated>
   Integer.

   * ``0`` - All access points that the modem reported were stored.
   * ``1`` - The modem reported more than ``<max_aps>`` access points and the extra ones were dropped.

Example
~~~~~~~

::

   AT+CFUN=51
   OK
   AT#XWIFISCAN=1
   OK
   #XWIFIAP: "aa:bb:cc:dd:ee:ff",-62,6,"43616665"
   #XWIFISCAN: 0,1,0

Read command
------------

The read command is not supported.

Test command
------------

The test command lists the supported operations and the maximum number of access points.

Example
~~~~~~~

::

   AT#XWIFISCAN=?
   #XWIFISCAN: (0,1),<channels>,<dwell_ms>,<actions>,(1-20)
   OK
