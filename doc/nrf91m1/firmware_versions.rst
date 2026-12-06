.. _nrf91m1_firmware_versions:

Firmware versions
#################

This document lists the supported firmware versions and describes how this document tags features that only some firmware versions support.

Supported versions
******************

The following table lists the supported combinations of the Serial Modem application firmware and the modem firmware:

.. list-table::
   :header-rows: 1
   :widths: 40 30 30

   * -
     - mfw_nrf91x1_2.0.4
     - mfw_nrf9151-ntn_1.0.2
   * - serial_modem_nrf91m1_v2.0.0
     - Yes
     - Yes
   * - serial_modem_nrf91m1_v2.0.1
     - Yes
     - Yes

Version tags
************

This document describes AT commands used in all versions of the nRF91M1 Serial Modem application firmware.

A version tag in the format of :versionbadge:`>= v2.x.x` marks from which firmware version the feature is supported.
If a feature has no version tag, all firmware versions support it.
A version tag can mark a command, a parameter, a parameter value, or a paragraph of a functional description as supported by a specific version(s) of the Serial Modem application firmware.

The following list shows where the version tag is in each context:

* If an AT command or a section is not supported by all firmware versions, the version tag is after the section heading on its own line, as in the following example:

     #XCOMMANDNAME

     :versionbadge:`>= v2.0.2`

     In this example, the section heading is the #XCOMMANDNAME command, which is supported by firmware ``v2.0.2`` and later.
     The example shows the version tag on its own line after the section heading.
     In this example, the section heading is shown as plain text.

* If a parameter is not supported by all firmware versions, the version tag follows the parameter name, as in the following example:

     <parameter_name> :versionbadge:`>= v2.2.0`
        This parameter is supported by firmware versions starting from ``v2.2.0``.

* If a parameter value is not supported by all firmware versions, the version tag follows the parameter value, as in the following example:

     <parameter_name>
        This parameter has the following values:

        * ``1`` - This value is supported by all firmware versions.
        * ``2`` :versionbadge:`>= v2.1.3` - This value is supported by firmware versions starting from ``v2.1.3``.

* If a functional description is not supported by all firmware versions, the version tag is at the beginning of the affected paragraph, as in the following example:

     :versionbadge:`>= v2.0.1` This paragraph describes functionality that is supported by the firmware versions starting from ``v2.0.1``
