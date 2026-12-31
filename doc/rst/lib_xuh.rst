
##########################
lib_xuh: USB host library
##########################

************
Introduction
************

``lib_xuh`` is a USB host library for XMOS XS2 and XS3 devices. It provides these
layers:

* the USB host transport: the host controller task and single-packet transfers
  (``xuh.h``);
* the host core, which waits for a device, enumerates it and describes its
  interfaces and endpoints to the application (``xuh_host.h``);
* a hub class driver for high-speed devices behind a high-speed hub
  (``xuh_hub.h``);
* a read-only mass storage class driver (``xuh_msc.h``), with optional FatFs
  disk functions.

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
``XUH_ERR_UNSUPPORTED``. If that device is a hub, see
`Devices behind a hub`_.

Every call returns an ``XUH_Status``, which reports timeouts
(``XUH_ERR_TIMEOUT``) and stalls (``XUH_ERR_STALL``).
``XUH_ERR_DISCONNECTED`` is reserved.

An application that handles a device class itself can find an interface with
``XUH_Device_FindInterface()``, bind channel slots to its endpoints with
``XUH_Host_ClaimEndpoint()`` and use the transfers in ``xuh.h``, and
``XUH_Host_ControlIn()``, ``XUH_Host_ControlOut()`` and
``XUH_Host_ControlNoData()`` for control requests.

An application that uses one device needs only one call to work with or
without a hub. ``XUH_Host_WaitForClass()`` waits for the device on the host
port, as ``XUH_Host_WaitForDevice()`` does. If that device has an interface
of the given class, it is the result. If it is a hub, the call enumerates the
devices behind it, port by port, and the result is the first one with such an
interface. ``context`` is then the host context to use with the class driver:

.. code-block:: c

    XUH_Host host, behind_hub, *context;
    XUH_Device device;
    XUH_Msc msc;

    XUH_Host_Init(&host, c_out[0], c_in[0], &c_out[1], n_out - 1, &c_in[1], n_in - 1);
    if (XUH_Host_WaitForClass(&host, &behind_hub, &device, XUH_MSC_CLASS, XUH_MSC_SUBCLASS_SCSI,
                              XUH_MSC_PROTOCOL_BULK_ONLY, &context) == XUH_OK)
    {
        XUH_Msc_Open(&msc, context, &device);
    }

The call returns ``XUH_ERR_UNSUPPORTED`` if no device has such an interface.
If the enumeration of a device behind the hub fails, the call goes on to the
other ports. If none of them has such a device, it returns the status of that
failure, because the device that failed can be the wanted one.

An application that uses more than one device behind a hub uses the hub
driver itself: see `Hub driver`_.

Devices behind a hub
====================

``XUH_Host_EnumerateChild()`` enumerates one more device on the bus: the one
that has address 0, which is the device on the hub port that was reset last.
It gives the device the next address after ``XUH_DEVICE_ADDRESS``, and makes a
second ``XUH_Host`` its host context. Use that context as the first: for
control requests, ``XUH_Host_ClaimEndpoint()`` and the class drivers.

.. code-block:: c

    XUH_Host hub_host, stick_host;
    XUH_Device hub, stick;

    XUH_Host_Init(&hub_host, c_out[0], c_in[0], &c_out[1], n_out - 1, &c_in[1], n_in - 1);
    if (XUH_Host_WaitForDevice(&hub_host, &hub) == XUH_OK) {
        /* Give power to a port of the hub and reset it, with control
         * requests to the hub, then wait the reset recovery time */
        if (XUH_Host_EnumerateChild(&hub_host, &stick_host, &stick) == XUH_OK) {
            /* XUH_Msc_Open(&msc, &stick_host, &stick) ... */
        }
    }

The devices on a bus share the channel slots given to ``XUH_Host_Init()``:

* Their control transfers use the same two control slots, so they are made one
  at a time. A control transfer waits while another device has one in
  progress.
* ``XUH_Host_ClaimEndpoint()`` takes a slot for each device from the same
  pool, so ``XUH_MAX_DATA_EPS`` is the number for all the devices together.
  ``XUH_Host_ReleaseEndpoint()`` gives a slot back. A slot that is claimed
  starts with the data toggle DATA0. For an endpoint that had a slot before,
  the claim first sends ``ClearFeature(ENDPOINT_HALT)`` to the device, so that
  the endpoint of the device starts with DATA0 too. An endpoint can have one
  slot at a time.

After the first call, the contexts of different devices can be used from
different tasks on the tile. The first call takes one lock resource.

The hub driver makes the hub requests and this call: see `Hub driver`_. Only
one device can have address 0, so reset one port at a time.

A device that ``XUH_Host_EnumerateChild()`` enumerates must have the speed of
the first device. A full-speed device behind a high-speed hub needs
`Split transactions`_: enumerate it with ``XUH_Host_EnumerateSplitChild()``,
which also takes the address of the hub and the number of the hub port. The
control transfers of that device, and the transfers on each slot that
``XUH_Host_ClaimEndpoint()`` gives for it, are then split transactions.

For an interrupt IN endpoint of such a device, call
``XUH_ConfigureInterruptEndpoint()`` on the slot after the claim, with the
``bInterval`` of the endpoint. That call is necessary: it gives the slot the
split transactions of an interrupt endpoint. Interrupt OUT and ISO endpoints
of such a device are not supported, and a low-speed device is not supported.

Hub driver
==========

``xuh_hub.h`` has a driver for the hub class. ``XUH_Hub_Open()`` reads the hub
descriptor, gives power to every port and waits for the devices to connect.
``XUH_Hub_EnumeratePort()`` resets one port, waits for the device to recover
and enumerates it with ``XUH_Host_EnumerateChild()``:

.. code-block:: c

    XUH_Host host, child[XUH_HUB_MAX_PORTS];
    XUH_Device hub_device, device;
    XUH_Hub hub;

    XUH_Host_Init(&host, c_out[0], c_in[0], &c_out[1], n_out - 1, &c_in[1], n_in - 1);
    if (XUH_Host_WaitForDevice(&host, &hub_device) == XUH_OK &&
        XUH_Hub_Open(&hub, &host, &hub_device) == XUH_OK) {
        for (unsigned port = 1; port <= hub.portCount; port++) {
            XUH_Status status = XUH_Hub_EnumeratePort(&hub, port, &child[port - 1], &device);
            if (status == XUH_OK) {
                /* Offer `device` to a class driver, with child[port - 1] */
            }
        }
    }

``XUH_Hub_EnumeratePort()`` enumerates a full-speed device behind a high-speed
hub with ``XUH_Host_EnumerateSplitChild()``. It returns
``XUH_ERR_DISCONNECTED`` for a port with no device, and
``XUH_ERR_UNSUPPORTED`` for a low-speed device. It disables the port again if the device cannot be
enumerated, so that the device does not answer at address 0 when the next
port is reset.

Some devices give no answer after a port reset, for example one that was in
use when the host started again. ``XUH_Hub_EnumeratePort()`` then resets the
port and tries again, three times in all (``XUH_HUB_ENUMERATE_ATTEMPTS``).

``XUH_Hub_WaitForChange()`` waits, with a timeout, for the hub to report a
change on a port, such as a device that is connected or removed after
``XUH_Hub_Open()``. ``XUH_Hub_EnumeratePort()`` gives a newly connected
device 100 ms to become stable before it resets the port. If the connection
changes again in that time, it returns ``XUH_ERR_DISCONNECTED`` and the hub
reports the port again. The first call claims one IN channel slot for the status change
endpoint of the hub, with the service interval of that endpoint. Read what
changed with ``XUH_Hub_GetPortStatus()``. A change is reported again until it
is cleared: ``XUH_Hub_EnumeratePort()`` clears the changes of its port, and
``XUH_Hub_ClearPortChanges()`` clears them without a reset.

Limits of the driver:

* A full-speed device behind a high-speed hub can use its control, bulk and
  interrupt IN endpoints. A low-speed device is not supported.
* A hub behind a hub is not supported.
* The removal of a device is reported, but its host context, its address and
  its channel slots are not released.
* The driver does not check the bus current that the devices take.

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
125 µs ticks. At high speed each tick is a microframe and can carry several
transactions, including successive packets on the same bulk endpoint. At full
speed eight ticks make a 1 ms frame, and each of the first seven carries at
most one transaction. At both speeds:

* Only start-of-frame packets are sent for 20 ms after the reset.
* The channel slots are served in turn, so that an endpoint that keeps
  answering NAK does not hold up the others. Every slot that the application
  connects to ``XUH_Manager()`` is served. A slot uses two of the tile's 32
  channel ends, so at most 15 slots can be connected, and fewer if the
  application uses channel ends on the USB tile itself. At high speed, each
  slot after the eighth adds 170 ns to the time that the host keeps free
  before the next start of frame, for the longer scan of the slots.
* A control or bulk packet that the device refuses with NAK stays active, and
  the other slots get their turn first. At high speed the host tries it again
  in the same microframe, but not sooner than 10 µs after it was refused
  (``XUH_HS_RETRY_TICKS``), because a device is often ready a few microseconds
  late. When more than one control or bulk slot is refused, the host tries
  them again together, 10 µs after the last of those refusals. The time is
  kept only in a microframe, and a try in the same microframe needs the time
  for one more transaction before the last 32 µs of it, in which the host
  starts no control, bulk or interrupt transaction (a timed ISO packet can be
  later). Each microframe starts with no slot refused, so a slot that was
  refused near the end of a microframe is tried again at the start of the
  next one: about 20 µs later or more, because the refused transaction can be
  a long OUT packet. In the microframe of its refusal, the host tries a
  refused packet again only when no other slot is ready and no timed ISO
  packet of the microframe waits (``XUH_SubmitIsoAt()``): the retry could
  take the time of that packet. In the next microframe the packet is ordinary
  traffic again, which can delay a timed packet. At full speed it tries again
  in the next tick.
* The host checks the CRC16 of each received data packet. For control and
  bulk transfers it retries a packet with a bad CRC. For isochronous (ISO)
  transfers it reports the error to the client.
* The host checks the data toggle on bulk IN slots. It acknowledges and
  drops a repeated packet.
* For control and bulk transfers, a device that does not answer within 5 µs at
  high speed or 20 µs at full speed, or answers with STALL or an unexpected
  packet, ends the transfer with
  a negative result:
  ``XUH_XFER_ERR_TIMEOUT``, ``XUH_XFER_ERR_STALL`` or ``XUH_XFER_ERR_PROTOCOL``.
  ``XUH_Host_TransferStatus()`` converts a result to an ``XUH_Status``.

At high speed the logical core that runs ``XUH_Manager()`` needs at least 85
MIPS, as with ``lib_xud``: with a 600 MHz system clock, no more than seven
logical cores may be running on its tile. It uses fast mode during each
transaction.

The host calculates CRC16 as it streams OUT data, with no separate pass
over the transmit buffer. For payloads of one or two bytes, it prepares
the CRC in registers before sending the packet.

Control and bulk receive buffers must hold the endpoint's maximum packet
size plus 4 bytes. The transport stores whole received words, including
the CRC. For ISO IN use the buffer size below.

Device addresses
================

Each channel slot sends its tokens to one device address. Slot 0 in each
direction, and a slot bound with ``XUH_SetEndpointAddress()``, use the address
of the default device. That is 0 after the reset, and then the address given
to ``XUH_SetDeviceAddress()``, which ``XUH_Host_WaitForDevice()`` calls.

``XUH_BindSlot()`` binds a slot to an endpoint of a device with any address,
and the slot keeps that address. Slots can then serve different devices on one
bus, each slot with its own data toggle. With endpoint 0 the slot is a control
slot. Each device can thus have its own control slots, and a device that still
has address 0 can be addressed while transfers to others continue:

.. code-block:: c

    XUH_BindSlot(control_out, 0, 0x00);     /* A new device, at address 0 */
    XUH_BindSlot(control_in, 0, 0x80);
    /* SET_ADDRESS, with address 9 */
    XUH_BindSlot(control_out, 9, 0x00);
    XUH_BindSlot(control_in, 9, 0x80);
    XUH_BindSlot(bulk_in, 9, 0x81);

The host core (``xuh_host.h``) uses this for `Devices behind a hub`_. It
keeps one pair of control slots and binds it to a device for each control
transfer.

Non-blocking transfers
----------------------

One client can keep a packet active on each of several slots. For example,
an audio client can submit playback and capture packets while it waits for
the next feedback interval. Use one owner per slot and a separate buffer
for each outstanding packet.

* ``XUH_SubmitIn()``, ``XUH_SubmitOut()`` and ``XUH_SubmitSetup()`` take the
  same arguments as the blocking calls. Zero means the host accepted the
  packet. A negative result means submission failed.
* Keep the buffer on the USB tile and do not access it until you collect
  the result. The alignment and size requirements are the same as for the
  blocking calls. Submitting a SETUP packet does not submit its data or
  status stages. Submit each stage after the previous one succeeds.
* Call ``XUH_PollTransfer()`` from the client loop. ``XUH_XFER_PENDING``
  means the packet is still active. Check this value before handling negative
  results as errors. Otherwise the call consumes the result: an IN byte count
  (possibly zero), zero for OUT or SETUP, or a transfer error. A second poll
  without a new submission returns ``XUH_XFER_ERR_INVALID``.
* A pending transfer or an unread result prevents reuse of the slot.
  A new transfer returns ``XUH_XFER_ERR_BUSY``. Rebinding or configuring
  the slot returns -1. A device that always answers NAK can keep a bulk
  or control packet pending indefinitely.
* ``XUH_CancelTransfer()`` asks the host to end such a transfer. The call does
  not wait. The transfer ends with ``XUH_XFER_ERR_CANCELLED``, or with its
  normal result if it completed first, so collect the result in the usual way.
  The host ends the transfer when it next comes to the slot: normally within
  one tick at high speed. With ``XUH_XFER_ERR_CANCELLED`` no data was
  transferred and the data toggle is unchanged. The request also ends a
  transfer started with ``XUH_InTransfer_Start()``, and a blocking call that
  another task made on the slot. The request is for the slot, not for one
  transfer: when a second task makes the call, the task that owns the slot
  must not submit a new transfer on it until the call has returned and it has
  collected the result. If it does, the new transfer can be the one that
  ends.

For example, call this function once per pass through the client loop for
one configured ISO IN slot. The application supplies ``handle_packet()``
and ``handle_error()``:

.. code-block:: c

    void service_capture(XUH_Ep in)
    {
        static uint32_t packet[XUH_ISO_IN_BUFFER_BYTES / sizeof(uint32_t)];
        static int pending;
        if (pending) {
            int result = XUH_PollTransfer(in);
            if (result == XUH_XFER_PENDING) return;
            if (result < 0) handle_error(result);
            else handle_packet(packet, result, XUH_GetTransferTick(in));
        }
        int status = XUH_SubmitIn(in, (unsigned char *)packet);
        pending = (status == 0);
        if (!pending) handle_error(status);
    }

``XUH_GetTransferTick()`` reports when the final transaction ran, even if
it failed. Read it after a blocking call completes or after collecting an
asynchronous result, before reusing the slot. Tick zero is the first SOF
after reset. The counter advances every 125 µs at both speeds. Subtract
successive unsigned tick values to detect gaps across counter wrap. For
example, a difference of two on a continuously armed interval-1 ISO slot
indicates a missed microframe. The poll time does not affect the timestamp.

Waiting with a timeout
----------------------

``XUH_InTransfer()`` waits until the device sends a packet, which for an
interrupt endpoint may be never. A client that polls does not wait, but it
keeps its thread running. ``XUH_InTransfer_Start()`` starts the same
transfer without waiting. ``XUH_InTransfer_Complete()`` then waits for it, or
``XUH_InTransfer_WaitFor()`` waits for a given number of reference clock
ticks and reports whether it completed. Both suspend the thread. A
transfer that has not completed stays active: complete it before starting
another on the same slot. ``XUH_InTransfer_WaitForEither()`` waits in the same
way for whichever of two started transfers completes first, and leaves the
other active. Do not use ``XUH_PollTransfer()`` on these transfers.

Interrupt endpoints
-------------------

By default a transfer that the device answers with NAK is tried again as soon
as the transport permits: see `Transport`_. That is correct for control and
bulk endpoints. An interrupt
endpoint has a service interval, ``bInterval`` in its descriptor, and its
device usually answers NAK until it has something to send.
``XUH_ConfigureInterruptEndpoint()`` gives a bound slot that interval. A
transfer on the slot is first tried at once. After a NAK the slot waits for a
tick whose number is a multiple of the interval, and the other slots are
served meanwhile. If the other slots give it no turn in that tick, it has its
turn in a tick after that one, and does not wait for the next multiple. For
example, at full speed a tick has one transaction, so the second of two slots
that wait for the same tick is tried one tick later. The host must not try
less often than the interval, and it can try more often.

At high speed the interval is 2^(``bInterval`` - 1) microframes. At full speed
``bInterval`` is in frames, and the host uses the largest power of two frames
that is not more than it, so it does not try less often than the device asks.

High-speed isochronous endpoints
--------------------------------

After enumeration, select the streaming alternate setting on the device.
Claim a slot for each ISO endpoint and configure it with the descriptor's
``wMaxPacketSize`` and ``bInterval``. For example, given a high-speed ISO IN
descriptor ``desc`` of type ``XUH_EndpointInfo``:

.. code-block:: c

    XUH_Ep in;
    static uint32_t packet[XUH_ISO_IN_BUFFER_BYTES / sizeof(uint32_t)];
    if (XUH_Host_ClaimEndpoint(&host, desc.address, &in) == XUH_OK &&
        XUH_ConfigureIsoEndpoint(in, desc.maxPacketSize, desc.interval) == 0) {
        int bytes = XUH_InTransfer(in, (unsigned char *)packet);
        /* A zero-length packet is valid. A negative result is an error. */
    }

``XUH_ConfigureIsoEndpoint()`` accepts payloads of 1 to 1024 bytes in a
transaction and ``bInterval`` from 1 to 16. It returns -1 for invalid
settings, endpoint 0 or full speed. Calling ``XUH_SetEndpointAddress()``
on an idle slot restores non-ISO transfers.

Submit one packet per call. The host can serve a ready ISO slot once every
``2^(bInterval - 1)`` microframes, starting at microframe zero. For example,
interval 1 allows one audio packet every 125 µs and interval 4 allows one
feedback packet every 1 ms. Slots share the round-robin scheduler. It does
not reserve bandwidth or queue a packet for a missed interval. Use the
non-blocking calls to service multiple endpoints from one client task.

* ``XUH_OutTransfer()`` sends DATA0 and returns 0 after transmission. The
  device does not acknowledge the data. The host rejects an oversized packet
  before it sends the token.
* ``XUH_InTransfer()`` accepts DATA0 without sending an ACK. Provide a
  word-aligned buffer of ``XUH_ISO_IN_BUFFER_BYTES`` (1028 bytes), even for
  feedback. The receiver checks the endpoint limit after reception. If the
  packet exceeds the buffer size, it discards the excess bytes.
* The host never retries ISO packets. The transfer returns
  ``XUH_XFER_ERR_CRC`` for a bad CRC, ``XUH_XFER_ERR_SIZE`` for a payload
  above the configured limit, ``XUH_XFER_ERR_PROTOCOL`` for a wrong data
  PID or handshake, or ``XUH_XFER_ERR_TIMEOUT`` for no reply to IN.
  ``XUH_Host_TransferStatus()`` maps CRC and size errors to ``XUH_ERR_IO``.

High-bandwidth endpoints
^^^^^^^^^^^^^^^^^^^^^^^^

A high-bandwidth endpoint has two or three transactions in a microframe.
Bits 12 and 11 of its ``wMaxPacketSize`` give the number of transactions
after the first, and bits 10 to 0 give the bytes of one transaction.
``XUH_ConfigureIsoEndpoint()`` reads both from the descriptor value. One
call then sends or receives the data of a complete service interval, and
the host puts all its transactions in one microframe:

.. code-block:: c

    static uint32_t data[XUH_ISO_IN_BUFFER_BYTES_FOR(desc.maxPacketSize) / sizeof(uint32_t)];
    if (XUH_ConfigureIsoEndpoint(in, desc.maxPacketSize, desc.interval) == 0) {
        int bytes = XUH_InTransfer(in, (unsigned char *)data);
    }

* ``XUH_OutTransfer()`` accepts a length up to the bytes of all the
  transactions. Each transaction but the last has the bytes of one
  transaction and the PID MDATA. The last transaction has the remaining
  bytes, and its PID is DATA0, DATA1 or DATA2 for one, two or three
  transactions. The I/O loop sends each transaction from a word boundary. If
  the bytes of one transaction are not a multiple of four, each transaction
  but the last has the largest multiple of four that is less. The longest
  length is then less by that difference for each of these transactions.
* ``XUH_InTransfer()`` sends IN tokens until the device answers with DATA0.
  The device starts with DATA2 when it has three transactions and with DATA1
  when it has two. The result is the number of bytes of all the
  transactions, in one piece at the start of the buffer. Provide a buffer of
  ``XUH_ISO_IN_BUFFER_BYTES_FOR(wMaxPacketSize)`` bytes.
* A data PID that is out of this order, or more transactions than the
  endpoint has, gives ``XUH_XFER_ERR_PROTOCOL``. A transaction with more
  bytes than the endpoint permits gives ``XUH_XFER_ERR_SIZE``. After an error
  in a transaction, the host sends no more tokens to the endpoint in that
  microframe.
* The host starts an interval only when the remaining time in the microframe
  is sufficient for all its transactions. If the time is not sufficient, the
  interval waits for the next microframe of the endpoint. For
  ``XUH_SubmitIsoAt()`` the latest offset is earlier for the same reason.

Host scheduling and transaction execution
-----------------------------------------

The scheduler and the packet code run on the same logical core. The assembly
file ``XUH_Manager_IoLoop.S`` includes ``XUH_HostScheduler.inc`` directly.
There is no channel or task switch between them.

1. The I/O loop schedules each tick from the previous deadline. It sends
   SOF when due. It skips scheduling during reset recovery and in the last
   tick of each full-speed frame.
2. At ``XUH_Schedule``, the host scheduler looks for a ready channel slot.
   It starts after the last slot served, even if that transaction failed.
3. At ``XUH_StartTransaction``, the packet code takes the selected endpoint
   and direction. It sends the token, transfers the data and handles the
   handshake or timeout. It does not scan the slot table.
4. On completion, the scheduler stores the result and the service tick before
   it clears the ready flag. It sends a channel notification only to a blocking
   client. An asynchronous client can collect the result later without delaying
   other slots. For a control or bulk retry, it leaves the slot ready and
   sends no result. It skips that slot for the rest of the tick. It also
   skips any ISO slot that has already had its turn.

At full speed the host then waits for the next tick. At high speed it
checks the time left before the next SOF and scans again. If no slot can
run, the host waits 4 µs before checking again. Thus a client that prepares
another packet after the scan can still use the same microframe.

With the default settings, the high-speed host starts a scan only if at
least 32 µs remain. The host uses one budget for all slots. It allows
20 µs for up to 1024 bytes with bit stuffing, 5 µs for
the response timeout and 7 µs for the scan, protocol overhead and completion.
This conservative budget applies even to short transfers. The next SOF
uses its original deadline, independent of the number of transactions.

The generic host is the only scheduler available. Non-blocking submission
lets an exerciser prepare packets independently and check the actual service
ticks. It does not set token order or offsets within a microframe. Those
controls require a programmable scheduler.

Split transactions
------------------

A full-speed device behind a high-speed hub does not see the high-speed bus.
The host gives each of its transactions to the hub (a start-split), the hub
makes the transaction on its full-speed port, and the host gets the result
from the hub in a later microframe (a complete-split).

``XUH_ConfigureSplit()`` makes the transfers of a slot split transactions. It
takes the address of the hub and the number of the hub port that the device
is on. Call it after ``XUH_BindSlot()``, which gives the slot the address of
the device:

.. code-block:: c

    XUH_BindSlot(bulk_in, 9, 0x82);         /* Endpoint 0x82 of device 9 */
    XUH_ConfigureSplit(bulk_in, 3, 2);      /* On port 2 of the hub at address 3 */

The calls for transfers and their results do not change. The differences are:

* A packet takes two microframes or more: the complete-split is made in the
  microframe after the start-split, and again in the next one while the hub
  answers that it has no result yet.
* When the device answers NAK, the host makes a new start-split after
  10 µs, as for a refused packet without a split.
* ``XUH_CancelTransfer()`` ends the transfer only when the hub has no packet
  of it in progress, so that no result stays in the hub.
* A hub that does not answer gives ``XUH_XFER_ERR_TIMEOUT``. The host does
  not try a complete-split again after a timeout.

An interrupt IN endpoint has other split transactions. Call
``XUH_ConfigureInterruptEndpoint()`` after ``XUH_ConfigureSplit()``, with the
``bInterval`` of the endpoint, which is in frames:

.. code-block:: c

    XUH_BindSlot(event_in, 9, 0x81);
    XUH_ConfigureSplit(event_in, 3, 2);
    XUH_ConfigureInterruptEndpoint(event_in, 1);    /* Each frame */

* The host makes the start-split only in the first microframe of a frame
  whose number is a multiple of the interval, also for a new transfer. The
  hub gives no handshake to it.
* The host makes up to three complete-splits, two to four microframes after
  the start-split. When the device had no data, the host starts again at the
  next interval.
* The microframe counter decides when the complete-splits are made, not the
  number of turns that the slot had. If the other slots fill the bus so that
  the slot gets no turn in all three of those microframes, the transfer ends
  with ``XUH_XFER_ERR_MISSED``. The hub does not keep the result, so a packet
  from the device can be lost, and the data toggles of the host and the
  device can be different. Bind the slot again and clear the halt condition
  of the endpoint to recover.
* If data from the hub has a bad CRC, the transfer ends with
  ``XUH_XFER_ERR_CRC``. The hub does not keep the data of an interrupt
  endpoint for a second try, so the packet is lost. Recover in the same way.
* The hub can give the data in two parts. The transfer then completes with
  the whole packet. For this, the buffer must hold the maximum packet size of
  the endpoint plus 8 bytes.

Split transactions are for control, bulk and interrupt IN endpoints of
full-speed devices. Interrupt OUT and ISO endpoints, and low-speed devices,
are not supported. The host core uses these functions for a device that
``XUH_Host_EnumerateSplitChild()`` enumerates: see `Devices behind a hub`_.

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
``XUH_ACTIVITY_CALLBACK`` lets the tools account for its stack.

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
     - Address given to the device. A device behind a hub gets the next free
       address after it
   * - ``XUH_ATTACH_SETTLE_TICKS``
     - 30000000
     - Time for an attached device to settle before the first transfer, in
       10 ns ticks
   * - ``XUH_HUB_MAX_PORTS``
     - 7
     - Most ports of a hub that the hub driver accepts
   * - ``XUH_HUB_CONNECT_TICKS``
     - 10000000
     - Time for devices to connect after a hub gives power to its ports, in
       10 ns ticks
   * - ``XUH_HUB_RESET_POLL_TICKS``
     - 1000000
     - Time between two reads of the port status during a port reset, in
       10 ns ticks
   * - ``XUH_HUB_RESET_RECOVERY_TICKS``
     - 2000000
     - Time for a device to recover after its port reset, in 10 ns ticks
   * - ``XUH_HUB_ENUMERATE_ATTEMPTS``
     - 3
     - Port resets and enumerations of a device before the hub driver gives up
   * - ``XUH_MSC_FATFS``
     - 0
     - Provide the FatFs disk functions
   * - ``XUH_MSC_TRACE``
     - 0
     - Print each mass storage command

********
Examples
********

The examples are for XK-EVK-XU316 with VBUS hardwired. ``app_xuh_msc`` and
``app_xuh_msc_bench`` expect a high-speed USB mass storage device with a FAT
volume, on the host port or behind a high-speed hub: they use the first one
that they find. ``app_xuh_hub_msc`` expects a high-speed hub with high-speed
USB mass storage devices behind it. It reads blocks and not files, so those
devices need no FAT volume. The examples use the XU316-only transport; the
library's XS2 transport
support is separate.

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

The measured rates depend on the device, the time the client takes to submit
each packet and the number of transactions that fit in each microframe.

app_xuh_hub_msc
===============

``examples/app_xuh_hub_msc`` enumerates a high-speed hub and the devices
behind it, of which up to four can be mass storage devices. It reads the first 4 MiB of each device with
``XUH_Msc_Read()``, 64 blocks per command: first one device at a time, then
all devices at the same time, each from its own task. It prints the rate of
each read and a checksum of the data, and checks that each device gave the
same data both times. Nothing is written to a device. Build and run it as
``app_xuh_msc``, with ``app_xuh_hub_msc`` in the paths.

The control endpoint slots are shared by the hub and the devices, so the
application connects five channel slots in each direction: one for control
and one bulk slot for each of four devices.

The output has this form, here for a four-port hub with a full-speed
Bluetooth adapter and three memory sticks::

    Waiting for a USB device
    USB hub 1a40:0101, high speed, 4 ports, reports its own power
    Port 1: 0b05:190e, full speed, address 4, up to 500 mA, no mass storage that the library supports
    Port 2: abcd:1234, high speed, address 5, up to 100 mA, mass storage: 245760 blocks of 512 bytes
    Port 3: 8644:8005, high speed, address 6, up to 100 mA, mass storage: 15702088 blocks of 512 bytes
    Port 4: 0951:1666, high speed, address 7, up to 498 mA, mass storage: 15364416 blocks of 512 bytes
    The hub and the devices that were enumerated can take up to 1298 mA
    Reads of 4096 KiB, 32768 bytes at a time, one device at a time:
      Port 2:   325 ms = 12603 KiB/s, checksum 0x64c2d1fb
      Port 3:   258 ms = 15875 KiB/s, checksum 0x4cf0005d
      Port 4:   162 ms = 25283 KiB/s, checksum 0x4c1a0590
    The same reads from all devices at the same time:
      Port 2:   310 ms = 13212 KiB/s, checksum 0x64c2d1fb: same data
      Port 3:   363 ms = 11283 KiB/s, checksum 0x4cf0005d: same data
      Port 4:   304 ms = 13473 KiB/s, checksum 0x4c1a0590: same data
      Total: 12288 KiB in 424 ms = 28981 KiB/s
    PASS: every device gave the same data both times
    Done

The current is what the hub and the devices that the example enumerated
report that they can take. A device on a port that the example did not use
also has power, and is not in that sum. The library does not check the
current against what the host port can supply.

USB media player
================

The separate `sw_usb_media_player <https://github.com/xross/sw_usb_media_player>`_
repository contains the USB mass-storage media player, its documentation and tests.
