.. raw:: latex

   \nordicStartAppendices

.. _nrf91m1_uart_configuration:

UART configuration
##################

.. contents::
   :local:
   :depth: 2

The |SM| is a pre-programmed nRF9151 SiP that runs the Serial Modem application out of the box.

UART interface
**************

The |SM| is controlled by a host processor through a UART interface.
The host sends AT commands and receives responses and notifications over this UART.
When CMUX is enabled, the same UART also carries PPP data frames for network communication.

.. figure:: /images/cellular-serial-setup-nrf91m1.svg
   :alt: UART interface setup

   UART interface setup

The following UART signals are used:

.. list-table::
   :header-rows: 1
   :widths: 15 20 65

   * - Signal
     - Direction
     - Purpose
   * - TX/RX
     - Bidirectional (crossed)
     - Data transmission.
   * - RTS/CTS
     - Bidirectional (crossed)
     - Hardware flow control.
   * - DTR
     - Host to nRF91M1
     - Data Terminal Ready.
       Host signals UART is powered on.
   * - RI
     - nRF91M1 to Host
     - Ring Indicator.
       The nRF91M1 wakes host for incoming data.

The Data Terminal Ready (DTR) and Ring Indicator (RI) signals are the control signals for UART power management, while TX/RX/RTS/CTS are the standard UART signals.

.. important::
   The |SM| has hardware flow control (RTS and CTS) permanently enabled.
   Using the |SM| without connecting RTS and CTS to the host is :ref:`experimental <nrf:software_maturity>` and strongly not recommended.
   See :ref:`uart_without_flow_control` for more information.

.. _nrf91m1_uart_pin_assignment:

|SM| pin assignment
*******************

The following table shows how to connect the UART pins to the corresponding pins on the |SM| (`nRF9151 LGA pin assignments`_):

.. list-table::
   :header-rows: 1

   * - Signal
     - |SiP_pin|
   * - UART0 TX
     - 45
   * - UART0 RX
     - 44 (pull-up)
   * - UART0 RTS
     - 74
   * - UART0 CTS
     - 75 (pull-up)
   * - UART0 DTR
     - 50 (active low, pull-up)
   * - UART0 RI
     - 49 (active low)
   * - UART1 TX
     - 48
   * - UART1 RX
     - 47 (pull-up, not connected to the host)

**AT UART:**

* UART instance: UART0
* Baud rate: 115200
* Hardware flow control: Enabled

**Log / Trace UART:**

* UART instance: UART1
* Baud rate: 1000000
* Hardware flow control: Disabled

.. important::
   Operating the |SM| without hardware flow control is strongly not recommended.
   See :ref:`uart_without_flow_control` for more information.

.. include:: ../uart_configuration.rst
   :start-after: uart_power_pins_start
   :end-before: uart_power_pins_end

.. include:: ../uart_configuration.rst
   :start-after: uart_power_management_start
   :end-before: uart_power_management_end

Zephyr hosts
============

If the host runs Zephyr, you can automate the UART power management with Zephyr's cellular modem driver.

.. only:: html

   See :ref:`Automatic UART power management <main:uart_zephyr_cellular_modem_driver>` for more information.

.. only:: latex

   See `Serial Modem UART Zephyr cellular modem driver auto power`_ for more information.

.. _uart_without_flow_control:

Operating without hardware flow control
***************************************

.. important::
   The use of the |SM| without hardware flow control (RTS/CTS) is :ref:`experimental <nrf:software_maturity>` and strongly not recommended.
   Hardware flow control ensures reliable communication and prevents timing-related issues.
   Without hardware flow control, there is a risk of data loss in UART communication, especially in high-throughput scenarios.

The |SM| has hardware flow control permanently enabled and it cannot be disabled.
To operate without hardware flow control, do the following:

* **Wire the CTS pin to GND** — Wiring CTS to GND holds the line low, allowing the |SM| to transmit.
  Without this, the |SM| sees CTS as high (not clear to send) and does not transmit.

  * **Increased power consumption** — The |SM| has an internal pull-up on the CTS pin that cannot be removed.
    With CTS wired to GND, the pull-up draws current and increases the power consumption while the UART is active.
    See :ref:`uart_pull_up_power`.

* **RTS does not need to be connected** — The RTS pin is not used.

**Key requirements:**

* The host must enable its own UART before asserting DTR.
* To detect when the |SM| is ready to receive, monitor the RI signal (de-asserted when ready) or use a sufficient timeout after DTR assertion.
* See :ref:`Incoming data wake-up <uart_incoming_data_wake_up>` for detailed timing information.
* In boot-up scenarios, the host must wait for the ``"Ready"`` message from the |SM| before sending any data.

**Buffer size:**

The UART receive buffer of the |SM| is fixed to 532 bytes and cannot be configured.

.. _nrf91m1_uart_dk:

Operating with the nRF9151 DK
*****************************

You can flash the nRF91M1 firmware to the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board for development and testing purposes.

.. important::
   The UART stays disabled until the **DTR** pin is asserted, and the |SM| does not respond to AT commands.
   If you ran the `Quick Start app`_ for the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board, **DTR** is asserted by default.
   Otherwise, connect **P0.31** (DTR) to **GND** (see :ref:`nrf91m1_uart_nrf9151dk`).

On the DK, the SiP is an nRF9151, and the UART pins follow the pin mapping of the nRF91M1 as listed in the following table:

.. list-table::
   :header-rows: 1

   * - Signal
     - nrf9151dk pin
   * - UART0 TX
     - P0.27
   * - UART0 RX
     - P0.26 (pull-up)
   * - UART0 RTS
     - P0.14
   * - UART0 CTS
     - P0.15 (pull-up)
   * - UART0 DTR
     - P0.31 (active low, pull-up)
   * - UART0 RI
     - P0.30 (active low)
   * - UART1 TX
     - P0.29

By default on the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board, UART0 is routed to VCOM0 on the interface chip, and UART1 is routed to VCOM1 on the interface chip.
This allows you to use the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board with a PC host for development and testing.

.. _nrf91m1_uart_nrf9151dk:

Run the application firmware on the nRF9151 DK or nRF9151 SMA DK
================================================================

To test the nRF91M1 application firmware on the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board or the `nRF9151 SMA DK`_, complete the following steps:

1. Set up the board with the `Quick Start app`_ v1.16.0 or later in nRF Connect for Desktop.
   You need to do this only once for each board, so skip this step if you have already done it.

   a. Connect the board and open the `Quick Start app`_.
   #. In the :guilabel:`Program` step, select :guilabel:`Serial Modem`.
      The app programs the modem firmware and the nRF91M1 application firmware to the board.
      It also updates the board controller firmware of the board, so that you can control the **DTR** signal with the `Board Configurator app`_.

   The firmware versions that the app programs are not always the latest versions.

#. Program the latest firmware versions to the board with the `Programmer app`_.
   You can skip this step if the versions that the `Quick Start app`_ programmed are the ones you need.

   a. Check the `nRF91M1 Downloads`_ page for newer versions, and download the modem firmware and the application firmware.
   #. Install the `Programmer app`_ in nRF Connect for Desktop.
   #. Program the modem firmware to the board using the `Programmer app`_.
      Follow the instructions for the modem firmware in `Programming nRF91x1 DK firmware`_.
   #. Unzip the application firmware package.
      Program the :file:`.hex` file in the root of the package to the board using the `Programmer app`_.
      Follow the instructions for the application firmware in `Programming nRF91x1 DK firmware`_, which differ from the instructions for the modem firmware.

#. Enable UART0 by asserting the **DTR** signal:

   * If you ran the `Quick Start app`_ for the board, **DTR** is low by default, so no action is needed.
     You can change the **DTR** signal in the `Board Configurator app`_ when the board controller firmware is version 1.2.2 or later.
   * If you did not run the `Quick Start app`_ for the board, connect **P0.31** (DTR) to **GND** using a jumper wire.

#. In the `Board Configurator app`_, set the hardware flow control (HWFC) lines of the virtual COM ports:

   * Enable :guilabel:`VCOM0 HWFC autodetect lines`, because UART0 uses hardware flow control.
     This is the default on new DKs.
   * Disable :guilabel:`VCOM1 HWFC autodetect lines`, because UART1 does not use hardware flow control.
     This is not the default on new DKs.

#. Open a serial terminal on VCOM0 using the settings listed in :ref:`nrf91m1_uart_dk_pc_host`.
#. Press the **RESET** button on the board and wait for the ``Ready`` message.
#. Send ``AT``.
   The |SM| responds with ``OK``.

.. _nrf91m1_uart_dk_pc_host:

PC host
=======

When you use the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board with a PC host, you must assert the **DTR** signal to enable UART0, as described in :ref:`nrf91m1_uart_nrf9151dk`.

When you use a PC serial terminal application (for example, PuTTY, Tera Term, minicom) to send AT commands, configure the terminal as follows:

* UART instance: VCOM0
* Baud rate: 115200
* Hardware flow control: RTS/CTS enabled
* Line terminator: CRLF
* AT command terminator: CR

Ensure that the return key sends the **CR** (Carriage Return) character as the line terminator.
Incoming serial output uses both the **CR** and the **LF** (Line Feed) characters.
These settings are the default configuration for the PuTTY, Tera Term, minicom, and picocom serial terminal applications.

UART1 (VCOM1) carries the log and trace output at 1000000 baud, without hardware flow control.

See :ref:`SM_AT_syntax` for the AT command syntax.

External MCU host
=================

When you use the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board with an external MCU host, you must disable VCOM0 in the `Board Configurator app`_ to release the UART pins for external use.

.. _nrf91m1_uart_cellular_ppp_modem:

Cellular PPP modem
==================

For information on how the |SM| works as a cellular PPP modem, see :ref:`nrf91m1_cellular_modem`.
For information on how to configure a Linux host with the :doc:`nrf9151dk <zephyr:boards/nordic/nrf9151dk/doc/index>` board running nRF91M1 firmware, see `Serial Modem PPP Linux host`_.
For a Zephyr host, see `Serial Modem PPP Zephyr host`_.

.. include:: ../uart_configuration.rst
   :start-after: nrf91m1_uart_security_models_start
   :end-before: nrf91m1_uart_security_models_end
