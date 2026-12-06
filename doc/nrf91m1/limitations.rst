.. _nrf91m1_limitations:

Limitations
###########

The |SM| has some limitations compared to the nRF9151 SiP.
If any of the following limitations blocks your implementation, use the nRF9151 SiP instead:

* You cannot recover or erase the |SM|, and you cannot program firmware to it through the SWD interface as Access port protection (``APPROTECT``) and erase protection (``ERASEPROTECT``) are enabled in the UICR.
  You can change the firmware on the |SM| only to firmware provided by Nordic Semiconductor, using the update methods described in :ref:`nrf91m1_update_procedures`.
* The ``AT%IMEIWRITE`` command is not available.
* You cannot run ``AT%XPRODDONE`` in your own production, as Nordic Semiconductor executes ``AT%XPRODDONE=1`` command in production.
  This enables downgrade prevention for the modem firmware, so you can only update the modem firmware to a newer version.
* The ``AT%XOPCONF`` command is not available.
* ``AT%HWVERSION`` shows the SiP version as ``nRF9151`` followed by additional identification characters.
  The ``nRF91M1`` name is not visible programmatically.
