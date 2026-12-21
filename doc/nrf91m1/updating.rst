.. raw:: latex

   \nordicStartAppendices

.. _nrf91m1_update_procedures:

Firmware update procedures
##########################

.. contents::
   :local:
   :depth: 2

This section describes how to update the firmware of the |SM| and how to verify that the update succeeded.
It covers the update of the application firmware, the modem firmware, and the MCUboot second-stage bootloader.

Update methods
**************

The following methods are available for delivering an update image to the |SM|:

.. list-table::
   :header-rows: 1
   :widths: 40 15 15 15 15

   * - Method
     - Application
     - MCUboot
     - Modem delta
     - Modem full
   * - DFU over UART (:ref:`DFU_AT_commands`)
     - Yes
     - Yes
     - Yes
     - Yes
   * - FOTA from an HTTP(S) server (:ref:`SM_AT_FOTA`)
     - Yes
     - Yes
     - Yes
     - No
   * - nRF Cloud FOTA (:ref:`SM_AT_NRFCLOUDFOTA`)
     - Yes
     - Yes |badge_nrf91m1_v2_0_1|
     - Yes |badge_nrf91m1_v2_0_1|
     - No

With DFU over UART, the host must store the update image and stream it to the |SM|.
In the field, make sure that the host has the image available in its own storage before it starts the update.
For example, the host can store the image in its flash memory or file system.
With the FOTA methods, the |SM| downloads the image itself from the server, so the host does not need to store it.

With DFU over UART and FOTA from an HTTP or HTTPS server, you must provide your own infrastructure to host the update images and deliver them to the device.
nRF Cloud FOTA does not require your own infrastructure because it uses the nRF Cloud infrastructure to host the update images.

In all methods, the |SM| first stores the update fully and then activates it with a reset.

.. _nrf91m1_update_images:

nRF91M1 images
**************

The update procedures use the application firmware images and the modem firmware images listed in this section.
Both are delivered in zip packages.
Unzip a package to get the images that the update procedures send to the |SM|.

Application firmware images
===========================

.. note::
   The :file:`serial_modem_nrf91m1_2.0.1.zip` package is not yet available on the downloads page as the release was postponed.

The application firmware packages are available on the `nRF91M1 Downloads`_ page.
The nRF91M1 SiPs are always programmed in production with the application firmware v2.0.0.
The latest release is v2.0.1.
The :file:`serial_modem_nrf91m1_2.0.1.zip` package contains the images that the update procedures send to the |SM|.
It also contains the production image :file:`serial_modem_nrf91m1_2.0.0.hex`, which you program to the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board to start from the same state as the SiP, and the modem firmware package (see :ref:`nrf91m1_update_modem_images`).
The :file:`serial_modem_nrf91m1_2.0.0.zip` package contains the files related to the v2.0.0 firmware image.
Both packages contain debug symbols and checksums.

Update the application firmware from v2.0.0 to the latest release, and test the update to the ``FOTA-TEST`` image and back to the latest release.

.. note::
   The :file:`serial_modem_nrf91m1_2.0.1.zip` package might not be available on the downloads page immediately after the documentation is published.
   If you cannot find it, check again later.

.. list-table::
   :header-rows: 1
   :widths: 25 35 40

   * - Package
     - Image
     - Description
   * - :file:`serial_modem_nrf91m1_2.0.1.zip`
     - :file:`serial_modem_nrf91m1_2.0.0.hex`
     - The firmware image that is programmed to the nRF91M1 module in production.
       Use it to program the nRF91M1 firmware v2.0.0 to the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board (see :ref:`nrf91m1_update_dk`).
   * -
     - :file:`serial_modem_nrf91m1_2.0.1.bin`
     - Application update image v2.0.1.
       Use it to update the application from v2.0.0 to v2.0.1 and to update back from the ``FOTA-TEST`` image (see :ref:`nrf91m1_update_application`).
   * -
     - :file:`serial_modem_nrf91m1_2.0.1-FOTA-TEST.bin`
     - Test application update image, with the ``FOTA-TEST`` customer version text.
       Use it to test the application update from v2.0.1 (see :ref:`nrf91m1_update_application`).
   * -
     - :file:`mcuboot_nrf91m1_s0_v3.bin`
     - MCUboot version 3 update image for slot ``s0``.
       Use it to update MCUboot (see :ref:`nrf91m1_update_mcuboot`).
   * -
     - :file:`mcuboot_nrf91m1_s1_v3.bin`
     - MCUboot version 3 update image for slot ``s1``.
       Use it to update MCUboot (see :ref:`nrf91m1_update_mcuboot`).
   * - :file:`serial_modem_nrf91m1_2.0.0.zip`
     - Files related to the v2.0.0 firmware image
     - The package of the production firmware v2.0.0.

.. _nrf91m1_update_modem_images:

Modem firmware images
=====================

The modem firmware packages are available on the `nRF9151 Downloads`_ page.
Each package contains the modem firmware and the images that the update procedures send to the |SM|.
The :file:`mfw_nrf91x1_2.0.4.zip` package is also included in the application firmware package.
You can also program a whole package to the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board (see :ref:`nrf91m1_update_dk`).

.. list-table::
   :header-rows: 1
   :widths: 25 35 40

   * - Package
     - Image
     - Description
   * - :file:`mfw_nrf91x1_2.0.4.zip`
     - The whole package
     - Modem firmware ``mfw_nrf91x1`` v2.0.4.
       Use it to program the modem firmware to the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board.
   * -
     - :file:`mfw_nrf91x1_update_from_2.0.4_to_2.0.4-FOTA-TEST.bin`
     - Delta update image from ``2.0.4`` to ``2.0.4-FOTA-TEST``.
       Use it to test the modem delta update (see :ref:`nrf91m1_update_modem_delta`).
   * -
     - :file:`mfw_nrf91x1_update_from_2.0.4-FOTA-TEST_to_2.0.4.bin`
     - Delta update image from ``2.0.4-FOTA-TEST`` to ``2.0.4``.
       Use it to test the modem delta update (see :ref:`nrf91m1_update_modem_delta`).
   * - :file:`mfw_nrf9151-ntn_1.0.2.zip`
     - The whole package
     - Modem firmware ``mfw_nrf9151-ntn`` v1.0.2.
       Use it to program the modem firmware to the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board.
   * -
     - :file:`mfw_nrf9151-ntn_1.0.2.cbor`
     - Full modem firmware image.
       Use it to update the modem firmware to ``mfw_nrf9151-ntn`` with the full modem update (see :ref:`nrf91m1_update_modem_full`).
   * -
     - :file:`mfw_nrf9151-ntn_update_from_1.0.2_to_1.0.2-FOTA-TEST.bin`
     - Delta update image from ``1.0.2`` to ``1.0.2-FOTA-TEST``.
       Use it to test the modem delta update after the full modem update to ``mfw_nrf9151-ntn`` (see :ref:`nrf91m1_update_modem_delta`).
   * -
     - :file:`mfw_nrf9151-ntn_update_from_1.0.2-FOTA-TEST_to_1.0.2.bin`
     - Delta update image from ``1.0.2-FOTA-TEST`` to ``1.0.2``.
       Use it to test the modem delta update after the full modem update to ``mfw_nrf9151-ntn`` (see :ref:`nrf91m1_update_modem_delta`).

.. _nrf91m1_update_rollback:

Rollback protection
*******************

The update images are protected against rollback.
The nRF91M1 firmware rejects an application image that has a lower version than the running application.
It also rejects an MCUboot image that has a lower version than the running MCUboot.

The modem has ``AT%XPRODDONE=1`` set, so the modem firmware can only be updated forward with a delta or a full modem update.
For this purpose, ``mfw_nrf9151-ntn`` is considered a newer version than ``mfw_nrf91x1`` v2.0.4 and any future ``mfw_nrf91x1`` v2.x.x releases.

In addition, the nRF91M1 SiP has the access port protection (APPROTECT) and the erase protection (ERASEPROTECT) enabled in the UICR.
This means that you cannot recover or erase the |SM|, and you cannot program any firmware to it through SWD.
The firmware on the |SM| can be changed only with the update methods described in this section.

.. important::
   Every update to higher version is permanent.
   You cannot return to an earlier application, MCUboot, or modem firmware version.

.. _nrf91m1_update_dk:

Testing updates with the nRF9151 DK or nRF9151 SMA DK
*****************************************************

You can use the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board or the `nRF9151 SMA DK`_ to try the update procedures without the one-way limitations of the |SM| described in :ref:`nrf91m1_update_rollback`.
The nRF91M1 firmware does not set APPROTECT or ERASEPROTECT, and the modem does not have ``AT%XPRODDONE`` set.
This means that you can always program the DK again with any firmware, including any modem firmware, and return to an earlier version that way.
The rollback protection of the application and MCUboot in the nRF91M1 firmware still applies on the DK while the firmware is running, so the updates themselves cannot go backwards.

To set up the DK, follow the instructions in :ref:`nrf91m1_uart_nrf9151dk` with the following packages:

* Modem firmware: :file:`mfw_nrf91x1_2.0.4.zip`
* Application firmware: :file:`serial_modem_nrf91m1_2.0.1.zip`, which contains the :file:`serial_modem_nrf91m1_2.0.0.hex` image that you program to the DK

The `Quick Start app`_ programs the v2.0.0 production image and the modem firmware v2.0.4.

See :ref:`nrf91m1_update_images` for the contents of the packages.

The update procedures in this section work the same way on the DK as on the |SM|.
To repeat a procedure, or to start from an earlier firmware version, program the :file:`serial_modem_nrf91m1_2.0.0.hex` image to the DK again.
To return to an earlier modem firmware version, program the modem firmware package again.
If programming fails, erase the DK using the `Programmer app`_ and try again.

.. _nrf91m1_update_dfu_host:

Updating with the DFU host script
=================================

The `sm_dfu_host.py`_ script is a quick way to test the DFU over UART updates with the DK.
It sends the update image to the |SM| using the DFU AT commands.
The script does not require the |NCS|.
It is a Python script that needs only Python and the packages listed in the `sm_dfu_host.py requirements`_ file.
See :ref:`sm_dfu_host_example` for the full usage.

Connect the DK as described in :ref:`nrf91m1_uart_dk`, and use the serial port of VCOM0 and the baud rate ``115200``.
The following commands show the update of each image type:

.. code-block:: none

   python sm_dfu_host.py --port <serial_port> --baudrate 115200 --type application --file <image.bin>
   python sm_dfu_host.py --port <serial_port> --baudrate 115200 --type mcuboot-bootloader --file <image.bin>
   python sm_dfu_host.py --port <serial_port> --baudrate 115200 --type modem-delta --file <image.bin>
   python sm_dfu_host.py --port <serial_port> --baudrate 115200 --type modem-full --file <image.cbor>

After the transfer, activate the update with a reset.

.. _nrf91m1_update_application:

Application update
******************

The application update has two scenarios, which you can perform with each update method:

* Update from v2.0.0 to the latest release v2.0.1.
  The |SM| comes from production with v2.0.0, and you need the :file:`serial_modem_nrf91m1_2.0.1.bin` image from the :file:`serial_modem_nrf91m1_2.0.1.zip` package.
  This update to a newer application version can be done in development or as a real field update.
* Test update from the latest release v2.0.1 with the :file:`serial_modem_nrf91m1_2.0.1-FOTA-TEST.bin` image, and then back with the :file:`serial_modem_nrf91m1_2.0.1.bin` image.
  This update between images of the same version is only a test.
  Both images have the application version ``2.0.1``, but the :file:`serial_modem_nrf91m1_2.0.1-FOTA-TEST.bin` image has the customer version text ``FOTA-TEST``.
  The ``AT#XSMVER`` command returns the application version and the customer version text if there is one (see :ref:`SM_AT_XSMVER`).
  This makes the update visible in the ``AT#XSMVER`` response.

Use these procedures to verify your update path before you deploy your own application updates.
In production, the host must also supervise the activation of an application update, as described in :ref:`sm_app_update_activation`.

Application update with DFU over UART
=====================================

.. tabs::

   .. group-tab:: v2.0.0 to v2.0.1

      #. Verify the current application version:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.0","3.4.1"
            OK

      #. Send the :file:`serial_modem_nrf91m1_2.0.1.bin` image to the |SM| using the DFU AT commands (``AT#XDFUINIT=0``, ``AT#XDFUWRITE=0``, and ``AT#XDFUAPPLY=0``).
         See :ref:`DFU_AT_commands` for the full command sequence.
         When you test with the DK, you can use the DFU host script instead (see :ref:`nrf91m1_update_dfu_host`).

      #. Reset the |SM| to activate the new application.
         For example, use the :ref:`SM_AT_XRESET` AT command or a pin reset:

         .. code-block:: none

            AT#XRESET
            OK
            Ready

      #. Verify that the update succeeded:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.1","3.4.3"
            OK

   .. group-tab:: v2.0.1 to v2.0.1 FOTA-TEST and back

      #. Verify the current application version:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.1","3.4.3"
            OK

      #. Send the :file:`serial_modem_nrf91m1_2.0.1-FOTA-TEST.bin` image to the |SM| using the DFU AT commands (``AT#XDFUINIT=0``, ``AT#XDFUWRITE=0``, and ``AT#XDFUAPPLY=0``).
         See :ref:`DFU_AT_commands` for the full command sequence.
         When you test with the DK, you can use the DFU host script instead (see :ref:`nrf91m1_update_dfu_host`).

      #. Reset the |SM| to activate the new application.
         For example, use the :ref:`SM_AT_XRESET` AT command or a pin reset:

         .. code-block:: none

            AT#XRESET
            OK
            Ready

      #. Verify that the update succeeded.
         The customer version text ``FOTA-TEST`` is visible in the response.

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.1","3.4.3","FOTA-TEST"
            OK

      #. Repeat steps 2 and 3 with the :file:`serial_modem_nrf91m1_2.0.1.bin` image to update back.

      #. Verify that the update succeeded.
         The customer version text is no longer present in the response.

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.1","3.4.3"
            OK

Application update with FOTA from an HTTP server
================================================

.. tabs::

   .. group-tab:: v2.0.0 to v2.0.1

      #. Verify the current application version:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.0","3.4.1"
            OK

      #. Upload the :file:`serial_modem_nrf91m1_2.0.1.bin` image to your HTTP(S) server.
         For HTTPS, provision the server certificate to the |SM| and note its security tag.

      #. Download the image using ``AT#XFOTA=1``.
         Wait for the ``#XFOTA: 4,0`` notification, which indicates that the image is downloaded and waiting for activation.

         .. code-block:: none

            AT+CFUN=1
            OK

            AT#XFOTA=1,"https://remote.host/fota/serial_modem_nrf91m1_2.0.1.bin",42
            OK
            #XFOTA: 1,0,0
            ...
            #XFOTA: 4,0

      #. Set the modem to minimal function mode before the reset:

         .. code-block:: none

            AT+CFUN=0
            OK

      #. Reset the |SM| and verify that the update succeeded:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.1","3.4.3"
            OK

   .. group-tab:: v2.0.1 to v2.0.1 FOTA-TEST and back

      #. Verify the current application version:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.1","3.4.3"
            OK

      #. Upload the :file:`serial_modem_nrf91m1_2.0.1-FOTA-TEST.bin` image to your HTTP(S) server.
         For HTTPS, provision the server certificate to the |SM| and note its security tag.

      #. Download the image using ``AT#XFOTA=1``.
         Wait for the ``#XFOTA: 4,0`` notification, which indicates that the image is downloaded and waiting for activation.

         .. code-block:: none

            AT+CFUN=1
            OK

            AT#XFOTA=1,"https://remote.host/fota/serial_modem_nrf91m1_2.0.1-FOTA-TEST.bin",42
            OK
            #XFOTA: 1,0,0
            ...
            #XFOTA: 4,0

      #. Set the modem to minimal function mode before the reset:

         .. code-block:: none

            AT+CFUN=0
            OK

      #. Reset the |SM| and verify that the customer version text ``FOTA-TEST`` is visible in the response:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.1","3.4.3","FOTA-TEST"
            OK

      #. Repeat steps 2 to 5 with the :file:`serial_modem_nrf91m1_2.0.1.bin` image to update back.

      #. Verify that the customer version text is no longer present in the response:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.1","3.4.3"
            OK

See :ref:`SM_AT_FOTA` for the full description of the command and its notifications.

Application update with nRF Cloud FOTA
======================================

Before you use nRF Cloud FOTA, you must provision and claim the device in nRF Cloud.
See :ref:`SM_AT_PROVISIONING` for the provisioning AT commands and the claiming procedure.

nRF Cloud shows the application version of the device as, for example, ``2.0.0+0``, and you must name the release with the version of the image.
The ``+0`` part is not used in the version check when updating the application, and ``AT#XSMVER`` does not show it.

.. tabs::

   .. group-tab:: v2.0.0 to v2.0.1

      #. In the application firmware project, make sure that the hardware version ``nrf9151dk`` exists in the project settings (**Project Settings** > **Hardware**).
         If it does not exist, create it.

      #. Create a cohort for the device and assign the device to it.

      #. Create a full release in the application firmware project with the version ``2.0.1+0``, and add an OTA payload to it with the following values:

         * Hardware version: ``nrf9151dk``
         * Software type: ``app``
         * File: :file:`serial_modem_nrf91m1_2.0.1.bin`

      #. Create an activation for the release.
         Select the cohort that you created.
         See `nRF Cloud over-the-air updates`_ for more information.

      #. Verify the current application version:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.0","3.4.1"
            OK

      #. Check that the update is available, then download it:

         .. code-block:: none

            AT+CFUN=1
            OK

            AT#XNRFCLOUDFOTA=4
            OK
            #XNRFCLOUDFOTA: 0,0,1

            AT#XNRFCLOUDFOTA=1
            OK
            ...
            #XNRFCLOUDFOTA: 4,0

      #. Set the modem to minimal function mode before the reset:

         .. code-block:: none

            AT+CFUN=0
            OK

      #. Reset the |SM| and verify that the update succeeded:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.1","3.4.3"
            OK

   .. group-tab:: v2.0.1 to v2.0.1 FOTA-TEST and back

      .. note::
         In this example procedure, both application images have the version ``2.0.1+0``, so nRF Cloud does not offer the release by default.
         The **Repeatedly Return Latest Release** setting of the cohort makes nRF Cloud offer it anyway.
         This setting should only be used for development and testing purposes.
         On a real firmware update the version number is increased.

      #. In the application firmware project, make sure that the hardware version ``nrf9151dk`` exists in the project settings (**Project Settings** > **Hardware**).
         If it does not exist, create it.

      #. Create a cohort for the device and assign the device to it.
         Do not use the default cohort, because the next step changes the behavior of the whole cohort.

      #. In the settings of the cohort, turn on **Repeatedly Return Latest Release**.
         The setting makes nRF Cloud offer the latest release even if the device already runs it.
         Use it only for cohorts that are used for testing.

      #. Create a full release in the application firmware project with the version ``2.0.1+0``, and add an OTA payload to it with the following values:

         * Hardware version: ``nrf9151dk``
         * Software type: ``app``
         * File: :file:`serial_modem_nrf91m1_2.0.1-FOTA-TEST.bin`

      #. Create an activation for the release.
         Select the cohort that you created.
         See `nRF Cloud over-the-air updates`_ for more information.

      #. Verify the current application version:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.1","3.4.3"
            OK

      #. Check that the update is available, then download it:

         .. code-block:: none

            AT+CFUN=1
            OK

            AT#XNRFCLOUDFOTA=4
            OK
            #XNRFCLOUD: 1,0
            #XNRFCLOUDFOTA: 0,0,1

            AT#XNRFCLOUDFOTA=1
            OK
            ...
            #XNRFCLOUDFOTA: 4,0

      #. Disconnect from nRF Cloud, and set the modem to minimal function mode before the reset:

         .. code-block:: none

            AT#XNRFCLOUD=0
            OK
            #XNRFCLOUD: 0,0

            AT+CFUN=0
            OK

      #. Reset the |SM| and verify that the customer version text ``FOTA-TEST`` is visible in the response:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.1","3.4.3","FOTA-TEST"
            OK

      #. Delete the OTA payload from the release, and add an OTA payload with the hardware version ``nrf9151dk``, the software type ``app``, and the :file:`serial_modem_nrf91m1_2.0.1.bin` file to the same release.
         The release and its activation stay the same.
         Then repeat steps 7 and 8, and reset the |SM|.

      #. Verify that the customer version text is no longer present in the response:

         .. code-block:: none

            AT#XSMVER
            #XSMVER: "v2.0.1","3.4.3"
            OK

      #. Abort the activation of the release for the cohort and delete the OTA payload.
         Turn off **Repeatedly Return Latest Release** for the cohort.

See :ref:`SM_AT_NRFCLOUDFOTA` for the full description of the command and its notifications.

.. _nrf91m1_update_modem_delta:

Modem delta update
******************

A delta update patches the modem firmware that runs on the |SM| to a newer version.
The delta image is specific to the version it updates from.
The delta images are included in the modem firmware packages (see :ref:`nrf91m1_update_images`).
In this procedure, use the images from :file:`mfw_nrf91x1_2.0.4.zip`.
If you have updated the modem to ``mfw_nrf9151-ntn`` with the full modem update, use the delta images from :file:`mfw_nrf9151-ntn_1.0.2.zip` instead.

The following procedures update the modem firmware from ``nrf91x1_2.0.4`` to ``nrf91x1_2.0.4-FOTA-TEST`` and back.
The ``AT%SHORTSWVER`` command returns the modem firmware version.

Modem delta update with DFU over UART
=====================================

#. Verify that the modem runs the v2.0.4 firmware:

   .. code-block:: none

      AT%SHORTSWVER
      %SHORTSWVER: nrf91x1_2.0.4
      OK

#. Send the :file:`mfw_nrf91x1_update_from_2.0.4_to_2.0.4-FOTA-TEST.bin` delta image to the |SM| using the DFU AT commands (``AT#XDFUINIT=1``, ``AT#XDFUWRITE=1``, and ``AT#XDFUAPPLY=1``).
   See :ref:`DFU_AT_commands` for the full command sequence.
   When you test with the DK, you can use the DFU host script instead (see :ref:`nrf91m1_update_dfu_host`).

#. Reset the |SM| or only the modem to activate the new modem firmware.
   To reset only the modem, use the :ref:`SM_AT_XMODEMRESET` AT command:

   .. code-block:: none

      AT#XMODEMRESET
      #XMODEMRESET: 0
      OK

#. Verify that the modem runs the ``2.0.4-FOTA-TEST`` firmware:

   .. code-block:: none

      AT%SHORTSWVER
      %SHORTSWVER: nrf91x1_2.0.4-FOTA-TEST
      OK

#. Repeat steps 2 and 3 with the :file:`mfw_nrf91x1_update_from_2.0.4-FOTA-TEST_to_2.0.4.bin` delta image to update back to v2.0.4.

#. Verify that the modem runs the v2.0.4 firmware again:

   .. code-block:: none

      AT%SHORTSWVER
      %SHORTSWVER: nrf91x1_2.0.4
      OK

Modem delta update with FOTA from an HTTP server
================================================

#. Verify that the modem runs the v2.0.4 firmware:

   .. code-block:: none

      AT%SHORTSWVER
      %SHORTSWVER: nrf91x1_2.0.4
      OK

#. Upload the :file:`mfw_nrf91x1_update_from_2.0.4_to_2.0.4-FOTA-TEST.bin` delta image to your HTTP(S) server.
   For HTTPS, provision the server certificate to the |SM| and note its security tag.

#. Download the image using ``AT#XFOTA=2``.
   Wait for the ``#XFOTA: 4,0`` notification, which indicates that the image is downloaded and waiting for activation.

   .. code-block:: none

      AT+CFUN=1
      OK

      AT#XFOTA=2,"https://remote.host/fota/mfw_nrf91x1_update_from_2.0.4_to_2.0.4-FOTA-TEST.bin",42
      OK
      #XFOTA: 1,0,0
      ...
      #XFOTA: 4,0

#. Set the modem to minimal function mode before the reset:

   .. code-block:: none

      AT+CFUN=0
      OK

#. Reset the |SM| or only the modem with the :ref:`SM_AT_XMODEMRESET` AT command to activate the new modem firmware.

#. Verify that the modem runs the ``2.0.4-FOTA-TEST`` firmware:

   .. code-block:: none

      AT%SHORTSWVER
      %SHORTSWVER: nrf91x1_2.0.4-FOTA-TEST
      OK

#. Repeat steps 2 to 6 with the :file:`mfw_nrf91x1_update_from_2.0.4-FOTA-TEST_to_2.0.4.bin` delta image to update back to v2.0.4.

#. Verify that the modem runs the v2.0.4 firmware again:

   .. code-block:: none

      AT%SHORTSWVER
      %SHORTSWVER: nrf91x1_2.0.4
      OK

See :ref:`SM_AT_FOTA` for the full description of the command and its notifications.

Modem delta update with nRF Cloud FOTA
======================================

|badge_nrf91m1_v2_0_1|

Before you use nRF Cloud FOTA, you must provision and claim the device in nRF Cloud.
For the provisioning AT commands and the claiming procedure, see :ref:`SM_AT_PROVISIONING`.

The modem firmware is a component of the application, with the software type ``mfw``.
You add the modem firmware images as component payloads to a full release of the application firmware.
For the full description of the command and its notifications, see :ref:`SM_AT_NRFCLOUDFOTA`.
For more information about the component payloads, see `nRF Cloud multi-component OTA`_.

.. note::
   The release version must be the application version that the device reports to nRF Cloud, which is ``2.0.1+0`` in this procedure.
   The component version must exactly match the version that the modem reports, for example, ``mfw_nrf91x1_2.0.4``.
   The release can contain only component payloads, so you do not need to upload an application image.

.. note::
   nRF Cloud does not offer a delta update to a lower version, and it considers ``mfw_nrf91x1_2.0.4-FOTA-TEST`` lower than ``mfw_nrf91x1_2.0.4``.
   Therefore, the first update in this procedure, from ``2.0.4`` to ``2.0.4-FOTA-TEST``, uses a payload without a delta base version and the **Bypass Version Checks** setting of the cohort.
   This is needed only because the images are for testing.
   Real updates to a newer version, including the update back to ``2.0.4`` in this procedure, are normal component delta updates that do not need the setting.

#. Make sure that the hardware version ``nrf9151dk`` exists in the project settings (**Project Settings** > **Hardware**).
   If it does not exist, create it with Primary Software Type **app**.
   Add software type ``mfw`` to Additional Software Types.

#. Create a cohort for the device and assign the device to it.
   Do not use the default cohort, because the next step changes the version checks of the whole cohort.

#. In the settings of the cohort, turn on **Bypass Version Checks**.

   With this setting, nRF Cloud offers the full release with the highest version, even when that version is lower than the version that the device runs.
   Use it only for cohorts that are used for testing.

#. Create a full release in the application firmware project with the version ``2.0.1+0``.

#. Add an OTA payload to the release.
   In the **Add OTA payload** dialog, select the **Component** tab, and use the following values:

   * **Hardware version**: ``nrf9151dk``
   * **Software type**: ``mfw``
   * **Component version**: ``mfw_nrf91x1_2.0.4-FOTA-TEST``
   * **Delta base version**: Leave empty.
   * **File**: :file:`mfw_nrf91x1_update_from_2.0.4_to_2.0.4-FOTA-TEST.bin`

   The file is a delta image from ``2.0.4``, which applies only to a modem that runs ``2.0.4``.
   Leaving the delta base version empty makes nRF Cloud register the payload as a full payload.

#. Create an activation for the release.
   Select the cohort that you created.
   See `nRF Cloud over-the-air updates`_ for more information.

#. Verify that the modem runs the v2.0.4 firmware:

   .. code-block:: none

      AT%SHORTSWVER
      %SHORTSWVER: nrf91x1_2.0.4
      OK

#. Poll for the update with the ``AT#XNRFCLOUDFOTA=6`` command, and download it when it is available.
   The ``#XNRFCLOUDFOTA: 0,0,1`` notification means that an update is available.

   .. code-block:: none

      AT+CFUN=1
      OK

      AT#XNRFCLOUDFOTA=6
      OK
      #XNRFCLOUD: 1,0
      #XNRFCLOUDFOTA: 0,0,1

      AT#XNRFCLOUDFOTA=2
      OK
      ...
      #XNRFCLOUDFOTA: 4,0

#. Disconnect from nRF Cloud, and set the modem to minimal function mode before the reset:

   .. code-block:: none

      AT#XNRFCLOUD=0
      OK
      #XNRFCLOUD: 0,0

      AT+CFUN=0
      OK

#. To activate the new modem firmware, reset the |SM|, or reset only the modem with the :ref:`SM_AT_XMODEMRESET` AT command.

#. Verify that the modem runs the ``2.0.4-FOTA-TEST`` firmware:

   .. code-block:: none

      AT%SHORTSWVER
      %SHORTSWVER: nrf91x1_2.0.4-FOTA-TEST
      OK

#. In the settings of the cohort, turn off **Bypass Version Checks**.

#. Add an OTA payload to the same release.
   In the **Add OTA payload** dialog, first enter the hardware version, which enables the **Component** tab.
   Then select the **Component** tab, and use the following values:

   * **Hardware version**: ``nrf9151dk``
   * **Software type**: ``mfw``
   * **Component version**: ``mfw_nrf91x1_2.0.4``
   * **Delta base version**: ``mfw_nrf91x1_2.0.4-FOTA-TEST``
   * **File**: :file:`mfw_nrf91x1_update_from_2.0.4-FOTA-TEST_to_2.0.4.bin`

   The update back to ``2.0.4`` is an update to a higher version, so it is a normal component delta update.
   Make sure that the activation of the release for the cohort is still active.
   Then repeat steps 8, 9, and 10.

#. Verify that the modem runs the v2.0.4 firmware again:

   .. code-block:: none

      AT%SHORTSWVER
      %SHORTSWVER: nrf91x1_2.0.4
      OK

#. Optional: abort the activation of the release for the cohort, and delete the payloads from the release.
   nRF Cloud does not offer the test payloads to the device again, because the version check is on again and the modem already runs the highest version.

.. _nrf91m1_update_modem_full:

Modem full update
*****************

A full update replaces the whole modem firmware.
The full modem update is available only with DFU over UART.
The |SM| can only be updated forward to a newer modem firmware version (see :ref:`nrf91m1_update_rollback`).
The full modem firmware image is :file:`mfw_nrf9151-ntn_1.0.2.cbor` in the :file:`mfw_nrf9151-ntn_1.0.2.zip` package (see :ref:`nrf91m1_update_images`).

.. caution::
   The full modem update can make the modem unusable.
   If the update fails after the first 8 kB block of firmware data has been programmed, the modem remains unusable until a successful update is performed.
   Use the full modem update only to update from ``mfw_nrf91x1`` to ``mfw_nrf9151-ntn``.
   Nordic Semiconductor highly recommends performing this update in your production line, where you can control the connection between the host and the |SM|, and the power supply.

Modem full update with DFU over UART
====================================

#. Verify that the modem runs the v2.0.4 firmware:

   .. code-block:: none

      AT%SHORTSWVER
      %SHORTSWVER: nrf91x1_2.0.4
      OK

#. Send the :file:`mfw_nrf9151-ntn_1.0.2.cbor` image to the |SM| using the DFU AT commands (``AT#XDFUINIT=2``, ``AT#XDFUWRITE=2``, and ``AT#XDFUAPPLY=2``).
   The update has a bootloader segment and a firmware segment, and the |SM| reboots into bootloader mode after ``AT#XDFUINIT=2``.
   See :ref:`DFU_AT_commands` for the full command sequence.
   When you test with the DK, you can use the DFU host script instead (see :ref:`nrf91m1_update_dfu_host`).

#. Wait for the |SM| to reboot after the firmware segment is applied:

   .. code-block:: none

      Ready

#. Verify that the modem runs the ``mfw_nrf9151-ntn`` firmware:

   .. code-block:: none

      AT%SHORTSWVER
      %SHORTSWVER: nrf9151-ntn_1.0.2
      OK

.. _nrf91m1_update_mcuboot:

MCUboot update
**************

The |SM| has two copies of the MCUboot second-stage bootloader, in slots ``s0`` and ``s1``.
An update always writes the new MCUboot to the inactive slot, and the |SM| switches to it after a reset.
For this reason, the |SM| needs an MCUboot image built for the inactive slot, and the image names end with ``_s1`` for the ``s1`` slot.

The number of MCUboot updates is limited by the number of available monotonic counter slots, which is 40.
Before you deploy MCUboot updates in production, see :ref:`sm_mcuboot_update_risks` for the risks and the recommended testing and rollout.

The following procedures update MCUboot from version 1 to version 3.
The MCUboot images in this document update MCUboot to a version that is on par with the |NCS| v3.4.3 release.
The update to MCUboot version 3 can be done in development or as a real field update.
The |SM| always runs MCUboot version 1 from slot ``s0``, so the first update goes to slot ``s1``.
Always verify the active slot before you send an image, because the image must be built for the inactive slot.
The image for slot ``s0`` is :file:`mcuboot_nrf91m1_s0_v3.bin`, and the image for slot ``s1`` is :file:`mcuboot_nrf91m1_s1_v3.bin`.

The ``AT#XBOOTINFO`` command (see :ref:`SM_AT_XBOOTINFO`) returns the following information:

* ``AT#XBOOTINFO=0`` returns the MCUboot version, which is also the monotonic counter value that prevents rollback.
* ``AT#XBOOTINFO=1`` returns the active MCUboot slot: ``0`` for ``s0`` and ``1`` for ``s1``.

MCUboot update with DFU over UART
=================================

#. Verify the current MCUboot version and the active slot:

   .. code-block:: none

      AT#XBOOTINFO=0
      #XBOOTINFO: 1
      OK

      AT#XBOOTINFO=1
      #XBOOTINFO: 0
      OK

   MCUboot version 1 always runs from slot ``s0``, so the inactive slot is ``s1``.
   If MCUboot has been updated before, the inactive slot can be ``s0`` as well.
   Use the image for the inactive slot, which is ``s1`` in the example output.

#. Send the :file:`mcuboot_nrf91m1_s1_v3.bin` image to the |SM| using the DFU AT commands (``AT#XDFUINIT=3``, ``AT#XDFUWRITE=3``, and ``AT#XDFUAPPLY=3``).
   See :ref:`DFU_AT_commands` for the full command sequence.
   When you test with the DK, you can use the DFU host script instead (see :ref:`nrf91m1_update_dfu_host`).

#. Reset the |SM|.

#. Verify that MCUboot version 3 runs from the slot that was inactive before the update.
   In the example output, it runs from slot ``s1``:

   .. code-block:: none

      AT#XBOOTINFO=0
      #XBOOTINFO: 3
      OK

      AT#XBOOTINFO=1
      #XBOOTINFO: 1
      OK

MCUboot update with FOTA from an HTTP server
============================================

#. Verify the current MCUboot version and the active slot:

   .. code-block:: none

      AT#XBOOTINFO=0
      #XBOOTINFO: 1
      OK

      AT#XBOOTINFO=1
      #XBOOTINFO: 0
      OK

   MCUboot version 1 always runs from slot ``s0``, so the inactive slot is ``s1``.
   If MCUboot has been updated before, the inactive slot can be ``s0`` as well.
   Use the image for the inactive slot, which is ``s1`` in the example output.

#. Upload the :file:`mcuboot_nrf91m1_s1_v3.bin` image to your HTTP(S) server.
   For HTTPS, provision the server certificate to the |SM| and note its security tag.

#. Download the image using ``AT#XFOTA=5``.
   Wait for the ``#XFOTA: 4,0`` notification, which indicates that the image is downloaded and waiting for activation.

   .. code-block:: none

      AT+CFUN=1
      OK

      AT#XFOTA=5,"https://remote.host/fota/mcuboot_nrf91m1_s1_v3.bin",42
      OK
      #XFOTA: 1,0,0
      ...
      #XFOTA: 4,0

#. Set the modem to minimal function mode before the reset:

   .. code-block:: none

      AT+CFUN=0
      OK

#. Reset the |SM|.

#. Verify that MCUboot version 3 runs from the slot that was inactive before the update.
   In the example output, it runs from slot ``s1``:

   .. code-block:: none

      AT#XBOOTINFO=0
      #XBOOTINFO: 3
      OK

      AT#XBOOTINFO=1
      #XBOOTINFO: 1
      OK

See :ref:`SM_AT_FOTA` for the full description of the command and its notifications.

MCUboot update with nRF Cloud FOTA
==================================

|badge_nrf91m1_v2_0_1|

Before you use nRF Cloud FOTA, you must provision and claim the device in nRF Cloud.
For the provisioning AT commands and the claiming procedure, see :ref:`SM_AT_PROVISIONING`.

The MCUboot images are components of the application, like the modem firmware.
Each slot has its own image, and therefore its own software type: ``mcuboot-s0`` for the images for slot ``s0``, and ``mcuboot-s1`` for the images for slot ``s1``.
The |SM| checks the software type of the inactive slot.
The component version is the MCUboot version, which ``AT#XBOOTINFO=0`` returns.
You add the MCUboot images as component payloads to a full release of the application firmware.
MCUboot images are always full payloads, not delta payloads.
For the full description of the command and its notifications, see :ref:`SM_AT_NRFCLOUDFOTA`.
For more information about the component payloads, see `nRF Cloud multi-component OTA`_.

.. note::
   The release version must be the application version that the device reports to nRF Cloud, which is ``2.0.1+0`` in this procedure.
   The release can contain only component payloads, so you do not need to upload an application image.
   By default, nRF Cloud offers a component payload only when its version is higher than the version that the device reports.

#. Make sure that the hardware version ``nrf9151dk`` exists in the project settings (**Project Settings** > **Hardware**).
   If it does not exist, create it with Primary Software Type **app**.
   Add software types ``mcuboot-s0`` and ``mcuboot-s1`` to Additional Software Types.

#. Optional: create a cohort for the device.
   You can also use the default cohort.

#. Verify the current MCUboot version and the active slot:

   .. code-block:: none

      AT#XBOOTINFO=0
      #XBOOTINFO: 1
      OK

      AT#XBOOTINFO=1
      #XBOOTINFO: 0
      OK

   MCUboot version 1 always runs from slot ``s0``, so the inactive slot is ``s1``, and the software type is ``mcuboot-s1``.
   If MCUboot has been updated before, the inactive slot can be ``s0`` as well, and the software type is ``mcuboot-s0``.

#. Create a full release in the application firmware project with the version ``2.0.1+0``, or use the existing release that has this version.

#. Add two OTA payloads to the release, one for each slot, so that the release works regardless of which slot is active.
   In the **Add OTA payload** dialog, first enter the hardware version, which enables the **Component** tab.
   Then select the **Component** tab, and use the following values for the slot ``s1`` payload:

   * **Hardware version**: ``nrf9151dk``
   * **Software type**: ``mcuboot-s1``
   * **Component version**: ``3``
   * **Delta base version**: Leave empty
   * **File**: :file:`mcuboot_nrf91m1_s1_v3.bin`

   Add the payload for slot ``s0`` in the same way, with the following values:

   * **Hardware version**: ``nrf9151dk``
   * **Software type**: ``mcuboot-s0``
   * **Component version**: ``3``
   * **Delta base version**: Leave empty
   * **File**: :file:`mcuboot_nrf91m1_s0_v3.bin`

   The |SM| checks only the payload with the software type of its inactive slot, which you checked earlier with ``AT#XBOOTINFO=1``.

#. Create an activation for the release, or make sure that the existing activation is active.
   Select the cohort that you created, or the default cohort.
   See `nRF Cloud over-the-air updates`_ for more information.

#. Check that the update is available, then download it:

   .. code-block:: none

      AT+CFUN=1
      OK

      AT#XNRFCLOUDFOTA=7
      OK
      #XNRFCLOUD: 1,0
      #XNRFCLOUDFOTA: 0,0,1

      AT#XNRFCLOUDFOTA=3
      OK
      ...
      #XNRFCLOUDFOTA: 4,0

#. Disconnect from nRF Cloud, and set the modem to minimal function mode before the reset:

   .. code-block:: none

      AT#XNRFCLOUD=0
      OK
      #XNRFCLOUD: 0,0

      AT+CFUN=0
      OK

#. Reset the |SM|.

#. Verify that MCUboot version 3 runs from the slot that was inactive before the update.
   In the example output, it runs from slot ``s1``:

   .. code-block:: none

      AT#XBOOTINFO=0
      #XBOOTINFO: 3
      OK

      AT#XBOOTINFO=1
      #XBOOTINFO: 1
      OK

#. Optional: delete the payloads from the release, or abort the activation of the release for the cohort.
   nRF Cloud does not offer the payloads to the device again, because the device already runs MCUboot version 3.

Updating the same version to slot s0 (optional)
===============================================

This procedure is optional and mainly provided for testing.
When the |SM| runs MCUboot version 3 from slot ``s1``, you can update the same version to slot ``s0``.
You can use this to test the update to slot ``s0`` with the images in this document.

#. Verify that MCUboot version 3 runs from slot ``s1``:

   .. code-block:: none

      AT#XBOOTINFO=0
      #XBOOTINFO: 3
      OK

      AT#XBOOTINFO=1
      #XBOOTINFO: 1
      OK

#. Send ``mcuboot_nrf91m1_s0_v3.bin``, the MCUboot version 3 image for slot ``s0``, to the |SM| in the same way as in the previous procedures.

   |badge_nrf91m1_v2_0_1|

   With nRF Cloud FOTA, nRF Cloud does not offer a component version that the device already runs.
   To make nRF Cloud offer it, turn on **Repeatedly Return Latest Release** in the settings of the cohort.
   Then, make sure that the release has the OTA payload with the software type ``mcuboot-s0``, the component version ``3``, and the :file:`mcuboot_nrf91m1_s0_v3.bin` file, and update with ``AT#XNRFCLOUDFOTA=3``.
   Use the setting only for cohorts that are used for testing, and turn it off after the test.

#. Close the nRF Cloud connection with ``AT#XNRFCLOUD=0`` if it is open, and set the modem to minimal function mode before the reset:

   .. code-block:: none

      AT+CFUN=0
      OK

#. Reset the |SM|.

   .. note::
      Because the MCUboot version does not increase, the notification after the reset reports the error ``1``, which means that the MCUboot version did not change.
      For example, the |SM| reports ``#XFOTA: 5,1,1`` or ``#XNRFCLOUDFOTA: 5,1,1``.
      In this procedure, the update has still succeeded.
      Verify the result with the ``AT#XBOOTINFO`` command, as in the next step.

#. Verify that MCUboot version 3 runs from slot ``s0``:

   .. code-block:: none

      AT#XBOOTINFO=0
      #XBOOTINFO: 3
      OK

      AT#XBOOTINFO=1
      #XBOOTINFO: 0
      OK

The |SM| does not apply an MCUboot image that is built for the active slot, or whose version is lower than the running MCUboot version.
The |SM| accepts an image with the same version as the running MCUboot only when you send it to slot ``s0`` while slot ``s1`` is active.
When slot ``s0`` is active, you cannot update the same version.
