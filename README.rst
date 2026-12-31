
:orphan:

#######################
USB Host (XUH) Library
#######################

:maintainer: xross
:version: 0.1.0
:scope: Experimental
:description: USB host transport, enumeration and mass storage for XMOS devices
:category: General purpose
:keywords:
:devices: xcore-200, xcore.ai

*******
Summary
*******

.. warning::

    Use at your own risk. We do not accept responsibility for damage to hardware
    while using this code. This project is not officially endorsed by XMOS.

This library provides a low-level USB host interface for XMOS XS2 and XS3 based devices.
It is intended for applications that need direct access to USB host endpoints and
transfer control.

The ``lib_xuh`` module provides the USB host transport, a host core that
enumerates the attached device and describes it to the application, a hub
class driver, and a read-only mass storage class driver with optional FatFs
disk functions.

There are three examples for XK-EVK-XU316: ``app_xuh_msc``, a basic mass
storage example that lists a directory and prints a text file,
``app_xuh_msc_bench``, which measures mass storage read rates, and
``app_xuh_hub_msc``, which reads the mass storage devices behind a hub. The
first two work with the device on the host port or behind a hub. A separate
`USB media player <https://github.com/xross/sw_usb_media_player>`_ uses this library.

********
Features
********

* Low-level USB host support for XMOS XS2 and XS3 based devices
* High-speed devices, and full-speed devices on XCORE.AI
* Blocking and non-blocking packet transfers with a service tick per result
* Multiple control or bulk transactions per high-speed microframe
* High-speed isochronous IN and OUT, with the two or three transactions per
  microframe of a high-bandwidth endpoint
* Timed high-speed ISO packets at specified microframes and offsets from SOF
* A device address for each channel slot
* Device enumeration, reporting the interfaces and endpoints of the device
* Read-only mass storage class driver, with optional FatFs disk functions
* Basic USB mass storage example and read-rate benchmark
* Separate USB mass storage media player application
* Support for mass storage devices with filesystem access (provided by FatFs)

Timed ISO packets
=================

After enumeration, use ``XUH_GetNextTick()`` to choose a future microframe.
Queue each packet with ``XUH_SubmitIsoAt()`` before that SOF. The tick must
be a multiple of the endpoint service period. The offset is in 10 ns units
from the nominal SOF deadline. For example, offsets of 2000 and 6000 request
transactions at 20 and 60 µs. The manager selects the earliest timed slot
first, independent of submission order. It uses the same packet paths as
ordinary transfers. The wire timing includes the dispatch and PHY delay.

Allow time for the preceding packet and the slot scan. Use distinct offsets
greater than zero. The maximum offset with the default response timeout
is 11300 minus twice the OUT byte count or twice the IN endpoint maximum.
This allows 20 ns per payload byte including bit stuffing, 5 µs for the
response and 7 µs for overhead. For example, a four-byte feedback poll can
start at 112 µs, but an 800-byte IN endpoint must start by 97 µs.
The manager needs at least 1 µs after the scan to arm the timer.
A request too close to SOF can miss its deadline.
Ordinary ready slots take precedence during a scan. For predictable timing,
use only timed packets during the sequence. Collect each result with
``XUH_PollTransfer()`` before reusing the slot. ``XUH_XFER_ERR_MISSED``
means that the manager could not arm the timer in time. It sends no token
for that request. To omit a service interval, submit the next packet with
the next desired tick.

************
Known issues
************

* USB support is experimental. A device that does not answer, or answers with
  STALL, ends the transfer with an error. Repeated NAKs can keep a control
  or bulk transfer pending indefinitely. A client can end it with
  ``XUH_CancelTransfer()``, but the host core and the mass storage driver do
  not yet do so (`#8 <https://github.com/xross/lib_xuh/issues/8>`__). Disconnect detection
  and recovery are incomplete
  (`#9 <https://github.com/xross/lib_xuh/issues/9>`__).
* A NYET response to an OUT transfer is taken as an ACK, and PING is not used
  (`#10 <https://github.com/xross/lib_xuh/issues/10>`__).
* Full-speed devices are supported on XCORE.AI only, and low-speed devices
  not at all (`#11 <https://github.com/xross/lib_xuh/issues/11>`__).
* The full-speed scheduler performs at most seven transactions per frame.
  Isochronous transfers require high speed. Bandwidth reservation is not
  supported.
* One device is enumerated, after reset. A device attached later, or
  re-attached, is not detected
  (`#13 <https://github.com/xross/lib_xuh/issues/13>`__).
* Mass storage is read only
  (`#14 <https://github.com/xross/lib_xuh/issues/14>`__),
  uses logical unit 0 only
  (`#15 <https://github.com/xross/lib_xuh/issues/15>`__)
  and requires 512-byte blocks
  (`#16 <https://github.com/xross/lib_xuh/issues/16>`__).
* A full-speed device behind a high-speed hub can use its control, bulk and
  interrupt IN endpoints only. The hub driver does not support a low-speed device, a hub
  behind a hub, or the release of a device that is removed
  (`#18 <https://github.com/xross/lib_xuh/issues/18>`__).
* Mass storage is the only class driver; other classes can use the host core
  and transport directly
  (`#20 <https://github.com/xross/lib_xuh/issues/20>`__).

****************
Development repo
****************

* `lib_xuh <https://www.github.com/xross/lib_xuh>`_ (https://www.github.com/xross/lib_xuh)

**************
Required tools
**************

* XMOS XTC Tools: 15.3.1

*********************************
Required libraries (dependencies)
*********************************

The library depends on ``lib_xud``. ``lib_fatfs`` is needed only by applications
that set ``XUH_MSC_FATFS``, as both examples do. Versions are pinned in
``lib_xuh/lib_build_info.cmake`` and ``examples/deps.cmake``.

*************************
Related application notes
*************************

* None

*******
Support
*******

This is an experimental community project, not an officially supported XMOS
package. Report issues through GitHub
`issues <https://github.com/xross/lib_xuh/issues>`_.
