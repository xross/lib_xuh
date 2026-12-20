
##########################
lib_xuh: USB host library
##########################

************
Introduction
************

``lib_xuh`` is a USB host library for XMOS XS2 and XS3 devices. It provides three
layers:

* the USB host transport: the host controller task and single-packet transfers
  (``xuh.h``);
* the host core, which waits for a device, enumerates it and describes its
  interfaces and endpoints to the application (``xuh_host.h``);
* class drivers: read-only mass storage (``xuh_msc.h``), with optional FatFs
  disk functions, and Bluetooth HCI (``xuh_bt.h``), with firmware loading for
  Realtek RTL8761B controllers (``xuh_bt_rtl.h``).

The library is experimental. Its limits are listed in the "Known issues" section
of ``README.rst``.

*****
Usage
*****

``lib_xuh`` is used with `XCommon CMake <https://www.xmos.com/file/xcommon-cmake-documentation/?version=latest>`_.
Include it in the application's ``APP_DEPENDENT_MODULES``:

.. code-block:: cmake

    set(APP_DEPENDENT_MODULES "lib_xuh")

Tasks
=====

The application runs the host controller, ``XUH_Manager()``, on its own logical
core on the USB tile, and a host task of its own on the same tile. They are
connected by an array of channels in each direction. Slot 0 of each array is the
default control endpoint; the others are for class drivers.

.. code-block:: xc

    #define NUM_EPS 3

    int main()
    {
        chan c_out[NUM_EPS], c_in[NUM_EPS];
        par {
            on tile[0]: XUH_Manager(c_out, NUM_EPS, c_in, NUM_EPS);
            on tile[0]: UsbHost(c_out, NUM_EPS, c_in, NUM_EPS);
        }
        return 0;
    }

The USB tile is set with ``USB_TILE`` in the application's ``xud_conf.h``. The
host core and class driver functions are C functions. Call them from the one
host task: an endpoint handle is only valid on the tile of ``XUH_Manager()``.

Enumerating a device
====================

The host task owns an ``XUH_Host`` and decides what to do with the device that
is found:

.. code-block:: c

    void UsbHost(chanend c_out[], unsigned n_out, chanend c_in[], unsigned n_in)
    {
        XUH_Host host;
        XUH_Device device;
        XUH_Msc msc;

        XUH_Host_Init(&host, c_out[0], c_in[0], &c_out[1], n_out - 1, &c_in[1], n_in - 1);
        if (XUH_Host_WaitForDevice(&host, &device) == XUH_OK) {
            if (XUH_Msc_Open(&msc, &host, &device) == XUH_OK) {
                /* Mass storage: FatFs drive 0. f_mount(), f_open() ... */
            }
        }
    }

``XUH_Host_WaitForDevice()`` blocks until a device is attached. It then reads
the device and configuration descriptors, gives the device an address, selects
its first configuration and returns its identifiers and every interface and
endpoint in an ``XUH_Device``. It does not interpret the device class.

One device is enumerated, after reset: a second call returns
``XUH_ERR_UNSUPPORTED``.

Every call returns an ``XUH_Status``, which reports timeouts
(``XUH_ERR_TIMEOUT``) and stalls (``XUH_ERR_STALL``).
``XUH_ERR_DISCONNECTED`` is reserved.

An application that handles a device class itself can find an interface with
``XUH_Device_FindInterface()``, bind channel slots to its endpoints with
``XUH_Host_ClaimEndpoint()`` and use the transfers in ``xuh.h``, and
``XUH_Host_ControlIn()``, ``XUH_Host_ControlOut()`` and
``XUH_Host_ControlNoData()`` for control requests.

Full-speed devices
==================

On XCORE.AI, a device that does not answer the bus reset with a high-speed
chirp within 7 ms is a full-speed device. The host finishes a 50 ms reset and
runs the bus at full speed. ``XUH_GetDeviceSpeed()``, and the ``speed`` of
the ``XUH_Device``, give the speed: ``XUH_SPEED_HIGH`` or ``XUH_SPEED_FULL``.
Low-speed devices are not supported, and nor are full-speed devices on
XCORE-200.

Mass storage needs high speed: ``XUH_Msc_Open()`` returns
``XUH_ERR_UNSUPPORTED`` for a full-speed device.

Transport
=========

One I/O loop, in ``XUH_Manager()``, serves both speeds. It divides time into
125 µs ticks. At high speed each tick is a microframe and carries at most one
transaction. At full speed eight ticks make a 1 ms frame, and each of the first
seven carries at most one. At both speeds:

* Only start-of-frame packets are sent for 20 ms after the reset.
* The channel slots are served in turn, so that an endpoint that keeps
  answering NAK does not hold up the others.
* The CRC16 of each received data packet is checked. A packet that fails is not
  acknowledged, so the device sends it again.
* The data toggle is checked on IN slots bound to an endpoint other than 0: a
  repeated packet is acknowledged and dropped.
* A device that does not answer within 5 µs at high speed, or 20 µs at full
  speed, or answers with STALL or an unexpected packet, ends the transfer with
  a negative result:
  ``XUH_XFER_ERR_TIMEOUT``, ``XUH_XFER_ERR_STALL`` or ``XUH_XFER_ERR_PROTOCOL``.
  ``XUH_Host_TransferStatus()`` converts a result to an ``XUH_Status``.

At high speed the logical core that runs ``XUH_Manager()`` needs at least 85
MIPS, as with ``lib_xud``: with a 600 MHz system clock, no more than seven
logical cores may be running on its tile. It uses fast mode during each
transaction.

A receive buffer must hold the endpoint's maximum packet size plus 4 bytes. The
transport stores whole received words, including the CRC, and a packet that is
dropped is received into the same buffer.

Waiting with a timeout
======================

``XUH_InTransfer()`` waits until the device sends a packet, which for an
interrupt endpoint may be never. ``XUH_InTransfer_Start()`` starts the same
transfer without waiting; ``XUH_InTransfer_Complete()`` then waits for it, or
``XUH_InTransfer_WaitFor()`` waits for a given number of reference clock
ticks and reports whether it completed. A transfer that has not completed
stays armed: complete it before starting another on the same slot.
``XUH_InTransfer_WaitForEither()`` waits in the same way for whichever of two
started transfers completes first, and leaves the other armed.

Mass storage
============

``XUH_Msc_Open()`` returns ``XUH_ERR_UNSUPPORTED`` for a device that is not mass
storage, so it is also the test for one. On success ``blockCount`` and
``blockSize`` of the ``XUH_Msc`` give the capacity, and ``XUH_Msc_Read()`` reads
blocks.

The driver is read only, uses logical unit 0 and requires 512-byte blocks.

FatFs
=====

To use FatFs, set ``XUH_MSC_FATFS`` to 1 in an application ``xuh_conf.h`` and add
``lib_fatfs`` to the application's dependencies:

.. code-block:: c

    #define XUH_MSC_FATFS 1

``lib_xuh`` then provides the FatFs disk functions, and ``get_fattime()``, for
the device most recently opened with ``XUH_Msc_Open()``, which is physical drive
0. ``lib_xuh`` does not depend on, or call, FatFs: the application mounts and
uses the volume.

.. code-block:: c

    static FATFS fs;

    if (XUH_Msc_Open(&msc, &host, &device) == XUH_OK) {
        f_mount(&fs, "", 1);
        /* f_open(), f_read() ... */
    }

Bluetooth
=========

``XUH_Bt_Open()`` opens the HCI interface of a USB Bluetooth controller
(interface class ``0xe0``, subclass ``0x01``, protocol ``0x01``) and binds its
interrupt IN endpoint, for events, and its bulk endpoints, for ACL data. It
needs two IN channel slots and one OUT besides the control endpoint, so the
application connects at least three channels in each direction to
``XUH_Manager()``. Like ``XUH_Msc_Open()``, it returns ``XUH_ERR_UNSUPPORTED``
for any other device.

The driver moves whole HCI packets:

* ``XUH_Bt_Command()`` sends a command and waits, for up to
  ``XUH_BT_COMMAND_TIMEOUT_TICKS``, for its Command Complete or Command
  Status event, returning its return parameters. Other events that arrive
  meanwhile are counted in ``eventsDropped`` and discarded.
* ``XUH_Bt_SendCommand()`` sends a command without waiting.
* ``XUH_Bt_ReadEvent()`` and ``XUH_Bt_ReadAcl()`` receive an event or an ACL
  packet, reassembled from USB packets, waiting for a given number of
  reference clock ticks or, with ``XUH_BT_WAIT_FOREVER``, without limit. A
  wait that times out keeps any part of a packet already received.
* ``XUH_Bt_SendAcl()`` sends an ACL packet.
* ``XUH_Bt_Receive()`` receives whichever packet arrives first, an event or
  ACL data, and reports its type. It keeps both IN endpoints armed, so one
  direction never waits on the other: this is the receive side of a
  transport for a Bluetooth host stack. Sends are synchronous, so a stack can
  always send.

.. code-block:: c

    XUH_Bt bt;
    uint8_t ret[16];
    unsigned retLength;

    if (XUH_Bt_Open(&bt, &host, &device) == XUH_OK) {
        XUH_Bt_Command(&bt, XUH_BT_OP_RESET, NULL, 0, ret, sizeof(ret), &retLength);
        /* ret[0] is the HCI status */
    }

The driver does not support SCO (isochronous) audio, and its packet buffers
limit it to full-speed controllers. Its diagnostics use ``lib_logging`` debug
unit ``XUH_BT``: build with ``DEBUG_PRINT_ENABLE_XUH_BT=1`` to see them.

Realtek firmware
================

Realtek RTL8761B controllers, such as the RTL8761BU in the ASUS USB-BT500,
start from ROM firmware and are given a firmware patch over HCI after every
power-up. ``XUH_BtRtl_Setup()`` identifies the controller, reads its ROM
version, selects the matching patch from a Realtek version 1 ("Realtech")
firmware file, appends the configuration file and uploads them, then
describes what it did in an ``XUH_BtRtl_Info``. Reset the controller (HCI
Reset) afterwards. If the controller is still running a patch, it is told to
drop the patch first.

The firmware files are not part of ``lib_xuh``. The application supplies
them, for example ``rtl_bt/rtl8761bu_fw.bin`` and
``rtl_bt/rtl8761bu_config.bin`` from the `linux-firmware
<https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git>`_
repository, usually embedded in its executable as ``app_xuh_bt`` does.

Activity callback
=================

The library reports what it is doing on the bus to a callback registered with
``XUH_Host_SetActivityCallback()``, for example to drive an activity LED. Each
activity (``XUH_ACTIVITY_ENUMERATE``, ``XUH_ACTIVITY_MSC_OPEN``,
``XUH_ACTIVITY_MSC_READ``) is followed by ``XUH_ACTIVITY_IDLE`` or
``XUH_ACTIVITY_ERROR`` when it ends.

.. code-block:: c

    XUH_ACTIVITY_CALLBACK static void usb_activity(XUH_Activity activity)
    {
        /* ... */
    }

    XUH_Host_SetActivityCallback(&host, usb_activity);

The callback runs in the host task and must not call back into the library.
``XUH_ACTIVITY_CALLBACK`` lets the tools account for its stack. The Bluetooth
driver does not report activities.

Configuration
=============

Options and their defaults are in ``xuh_config.h``. Override them in an optional
application ``xuh_conf.h``.

.. list-table::
   :header-rows: 1
   :widths: 40 10 50

   * - Option
     - Default
     - Purpose
   * - ``XUH_MAX_INTERFACES``
     - 4
     - Interface descriptors recorded for a device
   * - ``XUH_MAX_ENDPOINTS_PER_INTERFACE``
     - 4
     - Endpoint descriptors recorded for an interface
   * - ``XUH_MAX_DATA_EPS``
     - 3
     - Non-control channel slots in each direction
   * - ``XUH_CONFIG_DESC_MAX``
     - 512
     - Largest configuration descriptor, in bytes
   * - ``XUH_DEVICE_ADDRESS``
     - 3
     - Address given to the device
   * - ``XUH_MSC_FATFS``
     - 0
     - Provide the FatFs disk functions
   * - ``XUH_MSC_TRACE``
     - 0
     - Print each mass storage command
   * - ``XUH_BT_COMMAND_TIMEOUT_TICKS``
     - 100000000
     - Reference clock ticks ``XUH_Bt_Command()`` waits for a completion (1 s)

********
Examples
********

The examples are for XK-EVK-XU316 with VBUS hardwired. The mass storage
examples expect a high-speed USB mass storage device with a FAT volume, and
``app_xuh_bt`` a USB Bluetooth adapter. They use the XU316-only transport; the
library's XS2 transport support is separate.

app_xuh_msc
===========

``examples/app_xuh_msc`` is a complete, minimal application of the calls above.
It prints the description of the attached device, mounts a mass storage volume
with FatFs, lists the root directory and prints the first ``.TXT`` file in it.

In a terminal with the XMOS XTC tools available, from the repository root::

    cmake -G "Unix Makefiles" -S examples/app_xuh_msc -B build-msc
    xmake -C build-msc
    xrun --xscope examples/app_xuh_msc/bin/app_xuh_msc.xe

The output has this form::

    Waiting for a USB device
    USB device abcd:1234, class 0x00, 1 interface(s)
      Interface 0: class 0x08 subclass 0x06 protocol 0x50
        Endpoint 0x01: attributes 0x02, max packet 512
        Endpoint 0x81: attributes 0x02, max packet 512
    Mass storage: 247808 blocks of 512 bytes
    Root directory:
      TEST.TXT      27 bytes
      VIDEO.M1V     13570971 bytes
    TEST.TXT:
    ...
    Done

app_xuh_msc_bench
=================

``examples/app_xuh_msc_bench`` measures how fast the attached mass storage
device can be read. It reads 4 MiB from the start of the device with
``XUH_Msc_Read()``, 1, 8 and 64 blocks per command, then the first 4 MiB of the
largest file in the root directory with FatFs ``f_read()``, 512 bytes, 4 KiB and
32 KiB at a time, and prints the rate of each in KiB/s. Nothing is written to
the device. Build and run it as ``app_xuh_msc``, with ``app_xuh_msc_bench`` in
the paths.

The rates are those of one device on this transport, which performs at most one
transaction per microframe; they are not a property of the device alone.

app_xuh_bt
==========

``examples/app_xuh_bt`` brings up a USB Bluetooth adapter. It loads the
Realtek firmware patch if the firmware files were given when the build was
configured, resets the controller and prints its version and address. It then
puts the controller in local loopback mode and sends a 100-byte ACL packet,
which travels as two USB packets each way, and checks that the same data
comes back. Last, it scans for Bluetooth LE devices for 10 s and lists each
one once, with its name if it advertises one. Without the firmware files it uses the controller's ROM
firmware, which for an RTL8761BU is enough for this example.

The firmware files are not in this repository. Give their paths when
configuring; they are embedded in the executable::

    cmake -G "Unix Makefiles" -S examples/app_xuh_bt -B build-bt \
          -DXUH_BT_FIRMWARE=/path/to/rtl8761bu_fw.bin \
          -DXUH_BT_CONFIG=/path/to/rtl8761bu_config.bin
    xmake -C build-bt
    xrun --xscope examples/app_xuh_bt/bin/app_xuh_bt.xe

With an ASUS USB-BT500 the output has this form (addresses shortened)::

    Waiting for a USB device
    USB device 0b05:190e, full speed, 4 interface(s)
    Realtek RTL8761B: ROM version 1, 30210 bytes of firmware 0xdfc6d922 loaded in 120 commands
    HCI version 0x0a revision 0xdfc6, LMP version 0x0a subversion 0xd922, manufacturer 0x005d
    BD_ADDR b0:82:...
    ACL loopback: 100 bytes sent and received back on handle 0x001
    LE scan for 10 s:
      LE 4d:ab:... (random) RSSI -48 dBm
      LE 28:6b:... (public) RSSI -92 dBm "Fridge"
      ...
    LE scan: 18 device(s), 29 report(s)
    Done

The host also prints its own attach messages and, from the driver's
``XUH_BT`` debug unit, which the example enables, the endpoints it binds and
the size of the upload.

USB media player
================

The separate `sw_usb_media_player <https://github.com/xross/sw_usb_media_player>`_
repository contains the USB mass-storage media player, its documentation and tests.
