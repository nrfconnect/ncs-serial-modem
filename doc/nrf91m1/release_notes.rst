:tocdepth: 1

.. raw:: latex

   \nordicStartAppendices
   \nordicHideSectionsInToc

.. _sm_release_notes_nrf91m1:

Release notes
#############

The following sections list the changes for a specific nRF91M1 module application firmware and updatable MCUboot second-stage bootloader release.

Release notes for Serial Modem v2.0.1
*************************************

The Serial Modem v2.0.1 and MCUboot v3 are based on the |NCS| v3.4.3 release.

Serial Modem v2.0.1
-------------------

* Added:

  * MCUboot second-stage bootloader update support in the ``AT#XNRFCLOUDFOTA`` command.
  * The ``AT#XMQTTWILL`` and ``AT#XMQTTPUBEMPTY`` commands.

* Updated:

  * The ``AT#XNRFCLOUD=1`` command to reuse an existing nRF Cloud CoAP connection instead of reconnecting.
  * The ``AT#XNRFCLOUD=0`` command to close also a connection opened by the ``AT#XNRFCLOUDFOTA`` command.
  * The ``AT#XNRFCLOUDFOTA`` command to send the ``#XNRFCLOUD: 1,0`` notification when it opens the nRF Cloud connection.

* Fixed:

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

MCUboot v3
----------

* Fixed an issue where MCUboot did not fully validate the image header and TLV sizes and offsets before processing an update image.
  No impact has been identified for the |SM|.
  The fix adds protection against malformed update images.

Release notes for Serial Modem v2.0.0
*************************************

This is the first official application firmware release for the nRF91M1 module including the MCUboot v1.

It is based on the |NCS| v3.4.1 release.
It is also based on the :ref:`Memfault <nrf:mod_memfault>` SDK v1.45.0 release, which is updated from the v1.40.1 in the |NCS| v3.4.1 release.

.. raw:: latex

   \nordicShowSectionsInToc
