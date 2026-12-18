Release notes for |SM| v2.0.1 (working draft)
#############################################

.. note::
   This is a working draft.
   The |SM| v2.0.1 release has not been published yet, and the contents of this page are subject to change.

This page lists changes and updates as compared to the latest official release (v2.0.0).
For more information refer to the following section.

Changelog
*********

This release is based on the |NCS| v3.4.3 release.

* Added:

  * MCUboot second-stage bootloader update support in the ``AT#XNRFCLOUDFOTA`` command.
  * The ``AT#XMQTTWILL`` and ``AT#XMQTTPUBEMPTY`` commands.
  * MQTT 5.0 support enabled with the ``CONFIG_SM_MQTTC_VERSION_5_0`` Kconfig option.
    MQTT 3.1.1 remains the default.

    * The ``AT#XMQTTPUBPROP`` and ``AT#XMQTTMSGPROP`` commands.
    * The ``<version>`` and ``<session_expiry>`` parameters to the ``AT#XMQTTCFG`` command.
    * The ``<msg_expiry>`` parameter to the ``AT#XMQTTPUB`` command, and the ``<with_will>`` parameter to the ``AT#XMQTTCON`` command.
    * Reason codes in the ``#XMQTTEVT`` notification.

  * Support for TLS session cache in the ``AT#XMQTTCON`` command.
  * Support for SoftSIM with the ``AT#XSOFTSIMPROVISION`` command to provision a SoftSIM profile.
  * Support for nuSIM.
  * The ``AT#XPING`` command to have a Kconfig option ``CONFIG_SM_ICMP`` to disable it.
  * The ``AT#XFOTA`` and ``AT#XDFU`` commands to have Kconfig options ``CONFIG_SM_FOTA`` and ``CONFIG_SM_DFU`` to disable them.

* Updated:

  * The ``AT#XNRFCLOUD=1`` command to reuse an existing nRF Cloud CoAP connection instead of reconnecting.
  * The ``AT#XNRFCLOUD=0`` command to close also a connection opened by the ``AT#XNRFCLOUDFOTA`` command.
  * The ``AT#XNRFCLOUDFOTA`` command to send the ``#XNRFCLOUD: 1,0`` notification when it opens the nRF Cloud connection.
  * The |SM| Kconfig menu structure.

* Fixed:

  * An issue where MCUboot did not fully validate the image header and TLV sizes and offsets before processing an update image.
    In certain configurations, a specially crafted update image could cause MCUboot to fault during image validation and prevent the device from booting.
  * An issue in MCUboot where the serial recovery boot request was not cleared, causing the device to enter serial recovery mode on every reboot until a power cycle or pin reset.
  * An issue where an interrupted MCUboot update could cause MCUboot to fail on every boot when CONFIG_ASSERT or image encryption is enabled.
  * An issue with the ``AT#XDFU``, ``AT#XFOTA``, and ``AT#XNRFCLOUDFOTA`` commands where the last flash page was not cleared when scheduling a DFU update, which could leave stale data from a previous operation.
  * An issue where nRF Cloud observability data was not timestamped after ``AT#XNRFCLOUD=1``.
  * An issue where the ``AT#XNRFCLOUD?`` command reported no connection although the connection had been opened by the ``AT#XNRFCLOUDFOTA`` command.
  * Storing of the modem fault information, so that it survives resets and is uploaded to nRF Cloud after reconnecting with the ``AT#XNRFCLOUDOBS*`` commands.
  * Resuming of a partially downloaded modem image in the ``AT#XNRFCLOUDFOTA`` command.
  * An issue where the project key of the ``AT#XNRFCLOUDFOTA`` command was logged in plain text.
  * An issue where the modem DFU area could be overwritten by the FOTA commands while a delta modem DFU was in progress.
  * The documentation of the FOTA error codes of the ``AT#XFOTA`` command.
  * An issue where GNSS with cloud assistance could start before the time was valid.
  * An issue where nRF Cloud A-GNSS periodic date and time updates could stop permanently if the time was obtained shortly before a scheduled update.
  * An issue where DNS queries for ``AT#XSOCKET`` or ``AT#XSSOCKET`` commands used the +CGDCONT ``<cid>`` instead of the PDN ID of the PDN connection.
  * Several issues in the ``AT#XPING`` command, such as accepting forged or malformed echo replies and using the incorrect PDN for both DNS queries and echo requests.
