
:orphan:

#######################
USB Host (XUH) Library
#######################

:maintainer: xross
:version: 0.1.0
:scope: Experimental
:description: USB host transport, enumeration, mass storage and Bluetooth HCI for XMOS devices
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
enumerates the attached device and describes it to the application, a
read-only mass storage class driver with optional FatFs disk functions, and a
Bluetooth HCI class driver with firmware loading for Realtek RTL8761B
controllers.

There are three examples for XK-EVK-XU316: ``app_xuh_msc``, a basic mass
storage example that lists a directory and prints a text file;
``app_xuh_msc_bench``, which measures mass storage read rates; and
``app_xuh_bt``, which brings up a USB Bluetooth adapter such as the ASUS
USB-BT500 and lists the Bluetooth LE devices advertising nearby. A separate
`USB media player <https://github.com/xross/sw_usb_media_player>`_ uses this library.

No XMOS library provides a USB host or a Bluetooth HCI transport, so this
library implements both. (Checked in December 2026 by searching the xmos
GitHub organisation; the xmos.com library catalogue could not be checked.)

********
Features
********

* Low-level USB host support for XMOS XS2 and XS3 based devices
* High-speed devices, and full-speed devices on XCORE.AI
* Endpoint-level USB transfer interface
* Device enumeration, reporting the interfaces and endpoints of the device
* Read-only mass storage class driver, with optional FatFs disk functions
* Bluetooth HCI class driver: commands, events and ACL data
* Firmware patch loading for Realtek RTL8761B USB Bluetooth controllers
* Basic USB mass storage example and read-rate benchmark
* USB Bluetooth example: firmware loading, controller address, ACL loopback
  and LE scan
* Separate USB mass storage media player application
* Support for mass storage devices with filesystem access (provided by FatFs)

************
Known issues
************

* USB support is experimental. A device that does not answer, or answers with
  STALL, ends the transfer with an error, but one that keeps answering NAK
  blocks it indefinitely
  (`#8 <https://github.com/xross/lib_xuh/issues/8>`__). Disconnect detection
  and recovery are incomplete
  (`#9 <https://github.com/xross/lib_xuh/issues/9>`__).
* A NYET response to an OUT transfer is taken as an ACK, and PING is not used
  (`#10 <https://github.com/xross/lib_xuh/issues/10>`__).
* Full-speed devices are supported on XCORE.AI only, and low-speed devices
  not at all (`#11 <https://github.com/xross/lib_xuh/issues/11>`__).
* At most one transaction is performed per microframe at high speed
  (`#12 <https://github.com/xross/lib_xuh/issues/12>`__), and seven per frame
  at full speed.
* One device is enumerated, after reset. A device attached later, or
  re-attached, is not detected
  (`#13 <https://github.com/xross/lib_xuh/issues/13>`__).
* Mass storage is read only
  (`#14 <https://github.com/xross/lib_xuh/issues/14>`__),
  uses logical unit 0 only
  (`#15 <https://github.com/xross/lib_xuh/issues/15>`__)
  and requires 512-byte blocks
  (`#16 <https://github.com/xross/lib_xuh/issues/16>`__).
* USB hubs are not supported
  (`#18 <https://github.com/xross/lib_xuh/issues/18>`__).
* Mass storage and Bluetooth HCI are the only class drivers; other classes
  can use the host core and transport directly
  (`#20 <https://github.com/xross/lib_xuh/issues/20>`__).
* The Bluetooth driver does not support SCO (isochronous) audio, and needs a
  full-speed controller (packets of 64 bytes or fewer). Firmware loading
  supports the Realtek RTL8761B only; its firmware files are not included.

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

The library depends on ``lib_xud`` and ``lib_logging``. ``lib_fatfs`` is needed
only by applications that set ``XUH_MSC_FATFS``, as both mass storage examples
do. Versions are pinned in ``lib_xuh/lib_build_info.cmake`` and
``examples/deps.cmake``.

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
