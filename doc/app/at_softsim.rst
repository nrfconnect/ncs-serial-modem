.. _SM_AT_SOFTSIM:

SoftSIM AT commands
*******************

.. contents::
   :local:
   :depth: 1

.. note::

   These AT commands are :ref:`Experimental <nrf:software_maturity>`.

This page describes the AT commands for SoftSIM, which uses the `Onomondo SoftSIM`_ library.
The SoftSIM replaces the physical SIM card with a SIM implementation that runs on the application core.
The SIM profile is stored in a dedicated flash partition, and the SIM keys are stored in the TF-M Internal Trusted Storage.

.. note::
   The SoftSIM module configures the modem to use the software SIM slot with the ``AT%CSUS=2`` command at startup, and ``AT+CFUN=0`` saves this selection to the modem's non-volatile memory (NVM).
   Erasing or reprogramming the application core (even with ``--recover``) does not reset the modem NVM.
   If you later program firmware without SoftSIM support, run ``AT%CSUS=0`` (while the modem is in minimal function mode, ``AT+CFUN=0``) followed by ``AT+CFUN=0`` to switch the modem back to the physical SIM card.

.. rubric:: Enabling the SoftSIM module

The SoftSIM module is an optional project in the west manifest.
To enable it, complete the following steps:

1. Add the ``softsim`` group to the manifest group filter:

   .. code-block:: console

      west config manifest.group-filter -- +softsim

#. Update the west workspace:

   .. code-block:: console

      west update

.. rubric:: Building the |SM| with SoftSIM

To build the |SM| with SoftSIM, use the following files and options:

* The :file:`overlay-softsim.conf` Kconfig fragment from the SoftSIM module, which contains the SoftSIM settings.
* The :file:`softsim.conf` Kconfig fragment, which contains the |SM| settings for SoftSIM.
* The :file:`softsim-nrf9151.overlay` flash partition overlay.
  MCUboot also needs this overlay.
* The :file:`softsim-sram-nrf9151.overlay` SRAM overlay.
* The ``CONFIG_SM_NRF_CLOUD=n`` Kconfig option, because the application with nRF Cloud support does not fit in the smaller image slot.

See the following example build command:

.. code-block:: console

   west build -p -b nrf9151dk/nrf9151/ns -- '-DEXTRA_CONF_FILE=${ZEPHYR_SOFTSIM_MODULE_DIR}/overlay-softsim.conf;softsim.conf' -DEXTRA_DTC_OVERLAY_FILE="softsim-nrf9151.overlay;softsim-sram-nrf9151.overlay" -Dmcuboot_EXTRA_DTC_OVERLAY_FILE=<absolute-path-to-app>/softsim-nrf9151.overlay -DSB_CONFIG_SOFTSIM_BUNDLE_TEMPLATE_HEX=y -DCONFIG_SM_NRF_CLOUD=n

.. rubric:: Programming the SoftSIM filesystem template

A new or fully erased device needs the SoftSIM filesystem template in the ``nvs_storage`` partition.
Without the template, the SoftSIM filesystem fails to initialize and the ``#XSOFTSIMPROVISION`` set command returns ``ERROR``.
The build generates the template in the :file:`build/app/onomondo-softsim/template.hex` file.
The ``SB_CONFIG_SOFTSIM_BUNDLE_TEMPLATE_HEX`` option also merges the template with the firmware into the :file:`build/merged.hex` file.

With ``SB_CONFIG_SOFTSIM_BUNDLE_TEMPLATE_HEX=y``, ``west flash`` programs both the firmware and the template.
You can also program the firmware and template on a new device with the :file:`build/merged.hex` file:

.. code-block:: console

   nrfutil device program --firmware build/merged.hex --options chip_erase_mode=ERASE_ALL

To add the template to a device that already runs the firmware, program only the template:

.. code-block:: console

   nrfutil device program --firmware build/app/onomondo-softsim/template.hex --options chip_erase_mode=ERASE_RANGES_TOUCHED_BY_FIRMWARE

.. note::
   Programming the template overwrites the SoftSIM filesystem, which erases a provisioned profile.
   Before updating a provisioned device with ``west flash``, rebuild with ``-DSB_CONFIG_SOFTSIM_BUNDLE_TEMPLATE_HEX=n``.
   Alternatively, use a firmware update that does not include the template.

Provision SoftSIM profile #XSOFTSIMPROVISION
============================================

The ``#XSOFTSIMPROVISION`` command provisions a SoftSIM profile and reports whether a profile is provisioned.

Set command
-----------

The set command provisions a SoftSIM profile.
The modem must be in the power-off functional mode (``AT+CFUN=0``).
The modem uses the new SIM identity when it is activated the next time.

Syntax
~~~~~~

::

   AT#XSOFTSIMPROVISION=<profile>

The parameter and its defined values are the following:

<profile>
   string.
   It contains the SoftSIM profile as a hexadecimal string, as provided by Onomondo.
   The profile contains the IMSI, ICCID, and SIM keys.
   The maximum length is 512 characters.

   * With ``AT#XLOG=1``, the |SM| redacts the profile from the UART log.
   * With ``AT#XLOG=2``, the |SM| logs the AT commands as raw hex dumps, which include the profile.
     Do not use ``AT#XLOG=2`` when you provision a profile.

   See :ref:`sm_logging_levels` for more information.

Response syntax
~~~~~~~~~~~~~~~

::

   OK

The command returns ``ERROR`` if the modem is not in the power-off functional mode, or if the profile is not valid.

Example
~~~~~~~

::

   AT+CFUN=0
   OK

   AT#XSOFTSIMPROVISION="0112082943051220435931021498..."
   OK

   AT+CFUN=1
   OK

Read command
------------

The read command reports whether a SoftSIM profile is provisioned.

Syntax
~~~~~~

::

   AT#XSOFTSIMPROVISION?

Response syntax
~~~~~~~~~~~~~~~

::

   #XSOFTSIMPROVISION: <provisioned>

The parameter and its defined values are the following:

<provisioned>
   Integer.
   It can have one of the following values:

   * ``0`` - No SoftSIM profile is provisioned.
   * ``1`` - A SoftSIM profile is provisioned.

Example
~~~~~~~

::

   AT#XSOFTSIMPROVISION?

   #XSOFTSIMPROVISION: 1

   OK

Test command
------------

The test command returns the command syntax.

Syntax
~~~~~~

::

   AT#XSOFTSIMPROVISION=?

Response syntax
~~~~~~~~~~~~~~~

::

   #XSOFTSIMPROVISION: <profile>

Example
~~~~~~~

::

   AT#XSOFTSIMPROVISION=?

   #XSOFTSIMPROVISION: <profile>

   OK
