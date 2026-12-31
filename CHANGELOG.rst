lib_xuh change log
==================

UNRELEASED
----------

  * ADDED:     Check of the CRC16 and data toggle of received packets
  * ADDED:     Configuration option XUH_ATTACH_SETTLE_TICKS
  * ADDED:     Example app_xuh_hub_msc, which reads the mass storage devices
    behind a hub, one at a time and all at the same time
  * ADDED:     Full-speed devices on XCORE.AI: a device that does not answer
    the reset with a high-speed chirp is run at full speed
  * ADDED:     High-bandwidth ISO endpoints: XUH_ConfigureIsoEndpoint() takes
    the transactions of the endpoint from wMaxPacketSize, and one call sends
    or receives the data of the two or three transactions of a microframe.
    XUH_ISO_IN_BUFFER_BYTES_FOR() gives the size of the IN buffer
  * ADDED:     Hub class driver (xuh_hub.h): port power, port reset, port
    status, status change reports and the enumeration of the high-speed
    devices behind a high-speed hub, with a new port reset and a new try
    for a device that does not answer
  * ADDED:     Multiple transactions per high-speed microframe. A slot that
    needs a retry waits until the next microframe without blocking other slots
  * ADDED:     Simulator tests of full-speed transfers, of every answer a device
    can give, of every channel slot getting its turn, and of high-speed timing
    with other logical cores busy
  * ADDED:     Split transactions for the interrupt IN endpoints of a
    full-speed device behind a high-speed hub: XUH_ConfigureInterruptEndpoint()
    on a slot with split transactions
  * ADDED:     Transfer error codes (XUH_XFER_ERR_TIMEOUT, XUH_XFER_ERR_STALL,
    XUH_XFER_ERR_PROTOCOL), mapped to XUH_Status by XUH_Host_TransferStatus().
    A device that does not answer no longer blocks the transfer, and a STALL no
    longer traps
  * ADDED:     XUH_BindSlot(): a device address for each channel slot, and
    control slots other than slot 0, so that slots can serve different devices
    on one bus. XUH_SetDeviceAddress() sets the address of the default device
  * ADDED:     XUH_CancelTransfer() ends a transfer that is still active, for
    example one that the device keeps answering with NAK. The transfer ends
    with the new result XUH_XFER_ERR_CANCELLED
  * ADDED:     XUH_ConfigureInterruptEndpoint(): a transfer that is answered
    NAK is tried again at the endpoint's service interval, not in each tick
  * ADDED:     XUH_ConfigureIsoEndpoint() for single-transaction high-speed
    isochronous IN and OUT, with descriptor-based service intervals
  * ADDED:     XUH_ConfigureSplit(): split transactions for the control and
    bulk endpoints of a full-speed device behind a high-speed hub
  * ADDED:     XUH_Device has the bmAttributes and bMaxPower of the
    configuration
  * ADDED:     XUH_GetDeviceSpeed(), and the speed in XUH_Device
  * ADDED:     XUH_GetNextTick() and XUH_SubmitIsoAt() for high-speed ISO
    packets at specified microframes and offsets from SOF. The latest
    offset depends on the payload size
  * ADDED:     XUH_Host_ControlOut(): control transfers with an OUT data stage
  * ADDED:     XUH_Host_EnumerateChild() enumerates one more device on the
    bus, as behind a hub. The devices share the control slots and the data
    slots of the first device
  * ADDED:     XUH_Host_EnumerateSplitChild(), and its use in the hub driver:
    the control and bulk endpoints of a full-speed device behind a high-speed
    hub
  * ADDED:     XUH_Host_ReleaseEndpoint() gives a claimed channel slot back.
    A claim of an endpoint that had a slot before sets the data toggle of the
    device endpoint to DATA0, with ClearFeature(ENDPOINT_HALT)
  * ADDED:     XUH_Host_WaitForClass() gives the device with an interface of
    a class, on the host port or behind a hub. The examples app_xuh_msc and
    app_xuh_msc_bench use it
  * ADDED:     XUH_InTransfer_Start(), XUH_InTransfer_Complete(),
    XUH_InTransfer_WaitFor() and XUH_InTransfer_WaitForEither(): an IN
    transfer, or the first of two, waited for with a timeout while the
    thread is suspended
  * ADDED:     XUH_SubmitIn(), XUH_SubmitOut(), XUH_SubmitSetup() and
    XUH_PollTransfer() for one outstanding packet per slot. XUH_GetTransferTick()
    reports the tick of the final transaction
  * CHANGED:   At high speed, a control or bulk packet that the device refused
    is tried again in the same microframe after 10 us (XUH_HS_RETRY_TICKS),
    not in the next microframe
  * CHANGED:   Blocking and non-blocking calls share the same packet submission
    and result handling. Blocking calls still suspend the client core
  * CHANGED:   Channel slots are served round robin, and OUT slot 3 is served
  * CHANGED:   Every connected channel slot is served, not only the first
    four in each direction. A tile's channel ends allow 15 slots
  * CHANGED:   On XCORE.AI, the reset waits up to 7 ms for a high-speed chirp
    instead of indefinitely
  * CHANGED:   Only start-of-frame packets are sent for 20 ms after the reset
  * CHANGED:   Separated round-robin host scheduling and client notification
    from USB packet handling in the common I/O loop
  * CHANGED:   XUH_Manager() uses fast mode during each transaction
  * CHANGED:   XUH_Msc_Open() gives its channel slots back if it fails
  * FIXED:     A high-speed IN packet whose length is 2 more than a multiple of
    4 could be returned 4 bytes too long
  * FIXED:     A K shorter than 2.5 us during the bus reset was taken as a
    high-speed chirp, after which the device answered nothing
  * FIXED:     A three-byte high-speed OUT packet could end before its CRC
    when six other logical cores were busy
  * FIXED:     High-speed OUT packets could be cut short with six or more
    logical cores running at 600 MHz
  * FIXED:     High-speed start-of-frame packets drifted, by 200 ns in each
    microframe in simulation
  * FIXED:     The ACK for a control IN packet with the other data PID could
    exceed 400 ns at 85.7 MIPS
  * FIXED:     The high-speed transport cleared the ready flag of IN slot 0
    after any IN transfer, so the slot actually served was polled again
  * FIXED:     The high-speed transport faulted after sending a 1-byte OUT
    packet
  * FIXED:     The high-speed transport faulted sending an OUT packet of 4
    bytes or more whose length is 1 or 2 more than a multiple of 4

0.1.0
-----

  * Initial release
