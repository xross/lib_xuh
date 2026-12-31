
#ifndef _XUH_H_
#define _XUH_H_ 1

#include <xccompat.h>

/* USB host transport: the host controller task and single-packet transfers.
 * See xuh_host.h for device enumeration and control transfers, and xuh_msc.h
 * for mass storage. */

/* Handle to one channel slot. A tile-local pointer: use it on the tile that
 * runs XUH_Manager(). */
typedef unsigned int XUH_Ep;

/* Host controller. Runs forever on its own logical core, which needs at least
 * 85 MIPS for a high-speed device. Slot 0 in each direction is the default
 * control endpoint. Every connected slot is served. A slot uses two of the
 * tile's 32 channel ends, so at most 15 can be connected, and fewer if the
 * application uses channel ends on that tile itself. */
void XUH_Manager(chanend epChans_out[], unsigned epChanCount_out,
                 chanend epChans_in[], unsigned epChanCount_in);


/* Speed of the attached device, as returned by XUH_GetDeviceSpeed() */
#define XUH_SPEED_HIGH 0
#define XUH_SPEED_FULL 1

/* Speed of the attached device. Valid once a transfer to it has completed. */
unsigned XUH_GetDeviceSpeed(void);

/* Transfer errors and the non-blocking poll status. */
#define XUH_XFER_ERR_TIMEOUT  (-2) /* No response from the device */
#define XUH_XFER_ERR_STALL    (-3) /* The device answered STALL */
#define XUH_XFER_ERR_PROTOCOL (-4) /* An unexpected packet */
#define XUH_XFER_ERR_CRC      (-5) /* Corrupt isochronous IN packet, or corrupt data from the hub in an
                                    * interrupt split transaction: the packet is lost */
#define XUH_XFER_ERR_SIZE     (-6) /* Isochronous payload exceeds wMaxPacketSize */
#define XUH_XFER_ERR_BUSY     (-7) /* Slot has a transfer or an unread result */
#define XUH_XFER_ERR_INVALID  (-8) /* Invalid slot, buffer or operation */
#define XUH_XFER_PENDING      (-9) /* Poll again; the transfer is still active */
#define XUH_XFER_ERR_MISSED  (-10) /* ISO deadline passed; no token sent. Or the time to get the
                                    * result of an interrupt split transaction from the hub passed */
#define XUH_XFER_ERR_CANCELLED (-11) /* Ended by XUH_CancelTransfer(); no data moved */

XUH_Ep XUH_InitEp(chanend c);

/* Bind an idle, non-control channel slot to a bEndpointAddress of the
 * default device, whose address XUH_SetDeviceAddress() sets.
 * Channel slots are independent of USB endpoint numbers. The caller must use
 * an IN slot for an IN address and an OUT slot for an OUT address. Resets the
 * data toggle to DATA0 and disables ISO; call after SET_CONFIGURATION, before
 * the first transfer.
 * Returns 0, or -1 for a null or busy slot, direction mismatch, reserved
 * address or control endpoint address. */
int XUH_SetEndpointAddress(XUH_Ep ep, unsigned address);

/* Bind an idle channel slot to one endpoint of one device: the device's
 * address (0 to 127) and the endpoint's bEndpointAddress. The slot keeps
 * this address until it is bound again, so slots can serve different devices
 * on one bus, or a device that still has address 0 while another is in use.
 * With endpoint 0 the slot is a control slot: an OUT slot accepts SETUP
 * packets, and an IN slot does not check the data toggle. In other respects
 * this is XUH_SetEndpointAddress(), with the same result. */
int XUH_BindSlot(XUH_Ep ep, unsigned deviceAddress, unsigned endpointAddress);

/* Make the transfers of an idle slot split transactions, for an endpoint of
 * a full-speed device behind a high-speed hub: the address of the hub and
 * the number of its port (`hubPort`, 1 to 127) that the device is on. Call after
 * XUH_BindSlot(), which gives the slot the address of the device: binding
 * the slot again removes the split. For control and bulk endpoints, and for
 * interrupt IN endpoints: for those, call XUH_ConfigureInterruptEndpoint()
 * after this call, which is then necessary. The buffer of such an interrupt
 * slot must hold the maximum packet size of the endpoint plus 8 bytes.
 * The host gives each packet to the hub, and gets the result from the hub
 * in a later microframe, so a packet takes two microframes or more. The
 * calls for transfers and their results do not change. A hub that does not
 * answer gives XUH_XFER_ERR_TIMEOUT.
 * XUH_CancelTransfer() ends such a transfer only when the hub has no packet
 * of it in progress.
 * Returns 0, or -1 for an invalid or busy slot, a slot bound with
 * XUH_SetEndpointAddress(), an ISO slot, a slot that has a service interval,
 * an invalid hub address or port, or a bus that is not high speed. */
int XUH_ConfigureSplit(XUH_Ep ep, unsigned hubAddress, unsigned hubPort);

/* Set the service interval of an idle, bound interrupt slot after
 * enumeration. Pass the endpoint descriptor's bInterval. A transfer is first
 * tried at once. When the device answers NAK, the slot then waits for a tick
 * whose number is a multiple of the interval, not for the next tick, and
 * the other slots are served meanwhile. If the other slots give it no turn in
 * that tick (at full speed a tick has one transaction), it has its turn in a
 * tick after that one. It does not wait for the next multiple: the host must
 * not try less often than the interval. At high speed the interval is
 * 2^(bInterval - 1) microframes (bInterval 1 to 16). At full speed it is the
 * largest power of two frames that is not more than bInterval (1 to 255).
 * Binding the slot again removes the interval.
 * For a slot with split transactions (XUH_ConfigureSplit()), the endpoint is
 * that of a full-speed device: bInterval is in frames, and the slot must be
 * an IN slot. Each transfer, also a new one, is then tried only at the start
 * of a frame whose number is a multiple of the interval, and its result
 * comes two to four microframes later. If the other slots give the slot no
 * turn in all of those microframes, the transfer ends with
 * XUH_XFER_ERR_MISSED: a packet from the device can then be lost. If data
 * from the hub has a bad CRC, the transfer ends with XUH_XFER_ERR_CRC: the
 * hub does not keep that data, so the packet is lost.
 * Returns 0, or -1 for an invalid slot or interval, an ISO slot, an OUT slot
 * with split transactions, or a device whose speed is not yet known. */
int XUH_ConfigureInterruptEndpoint(XUH_Ep ep, unsigned interval);

/* Configure an idle, bound high-speed ISO slot after enumeration. Pass the
 * endpoint descriptor's wMaxPacketSize and bInterval. Returns 0 on success,
 * -1 for an invalid slot, speed or descriptor. Use the normal IN or OUT call
 * for the data of each service interval.
 *
 * A high-bandwidth endpoint has two or three transactions in a microframe:
 * bits 12 and 11 of wMaxPacketSize have their number after the first, and
 * bits 10 to 0 the bytes of one transaction. One call then sends or receives
 * the data of all the transactions of a service interval, and the host puts
 * them in one microframe:
 *
 * - OUT: the length can be up to the bytes of all the transactions. Each
 *   transaction but the last has the bytes of one transaction, with the PID
 *   MDATA. The last one has the rest, with the PID DATA0, DATA1 or DATA2 for
 *   one, two or three transactions. If the bytes of one transaction are not
 *   a multiple of four, each transaction but the last has the largest
 *   multiple of four that is less, and the longest length is less by that
 *   difference for each of them.
 * - IN: the host sends IN tokens until the device answers with DATA0. The
 *   device starts with DATA2 for three transactions and DATA1 for two. The
 *   result is the bytes of all of them. A PID that is out of that order, or
 *   more transactions than the endpoint has, gives XUH_XFER_ERR_PROTOCOL. A
 *   transaction with more bytes than the endpoint has gives
 *   XUH_XFER_ERR_SIZE. After an error the host sends no more tokens in that
 *   microframe.
 *
 * A call that is not timed (see XUH_SubmitIsoAt()) starts an interval only
 * when the rest of the microframe has the time for all its transactions.
 * If not, the interval waits for the next microframe of the endpoint. */
int XUH_ConfigureIsoEndpoint(XUH_Ep ep, unsigned maxPacketSize, unsigned interval);

/* The receiver copies a packet before it can check its length. Provide room
 * for a full high-speed packet and the CRC even for a small feedback endpoint. */
#define XUH_ISO_IN_BUFFER_BYTES (1024 + 4)

/* The same for a high-bandwidth endpoint, from its wMaxPacketSize: room for a
 * full packet in each transaction. For an endpoint with one transaction this
 * is XUH_ISO_IN_BUFFER_BYTES. */
#define XUH_ISO_IN_BUFFER_BYTES_FOR(maxPacketSize) (((((maxPacketSize) >> 11) & 3) + 1) * 1024 + 4)

/* Submit one packet without waiting. Return 0 if accepted, otherwise a
 * negative XUH_XFER_ERR_ code. Use one client per slot. The buffer rules
 * below apply. Keep the buffer valid and untouched until completion.
 * An outstanding transfer, including an unread result, owns its slot. */
int XUH_SubmitIn(XUH_Ep ep, unsigned char buffer[]);
int XUH_SubmitOut(XUH_Ep ep, unsigned char buffer[], unsigned length);
int XUH_SubmitSetup(XUH_Ep ep, unsigned char buffer[8]);

/* Next SOF tick after the current high-speed microframe. Use after enumeration.
 * Read once to plan a sequence; the counter wraps modulo 2^32. */
unsigned XUH_GetNextTick(void);

/* Queue the data of one high-speed ISO service interval for a specific
 * service tick. offset is in
 * 10 ns reference ticks from the nominal SOF deadline (default maximum
 * 11300 minus twice the OUT length or twice the IN endpoint maximum, and
 * minus 17 for each connected slot after the eighth). For a high-bandwidth
 * endpoint the IN maximum is that of all its transactions, and the maximum
 * offset is less by 700 for each transaction after the first: for OUT, those
 * that the length needs, and for IN, those of the endpoint.
 * Keep the word-aligned buffer reserved until the result is collected.
 * Round OUT storage up to whole words, with at least one readable word
 * even for zero bytes. IN requires
 * length zero and XUH_ISO_IN_BUFFER_BYTES of storage
 * (XUH_ISO_IN_BUFFER_BYTES_FOR() for a high-bandwidth endpoint). OUT takes
 * a byte count.
 * Submit all slots before their SOF, less than 2^31 microframes ahead, with
 * space between offsets for the preceding packet and a slot scan. Ordinary
 * traffic can delay admission. A control or bulk packet that the device
 * refused in a microframe is not tried again in that microframe while a
 * timed packet of it waits. In the next microframe that packet is ordinary
 * traffic again. Poll as usual; a missed deadline is an error, never a
 * transmission in a later microframe. */
int XUH_SubmitIsoAt(XUH_Ep ep, unsigned char buffer[], unsigned length,
                    unsigned tick, unsigned offset);

/* Return XUH_XFER_PENDING without waiting, or collect the same result as
 * the blocking call and release the slot. An idle slot returns
 * XUH_XFER_ERR_INVALID. A zero-length IN packet is a completed transfer. */
int XUH_PollTransfer(XUH_Ep ep);

/* Ask the host to end the transfer on `ep`, for example one that the device
 * keeps answering with NAK. The call does not wait. The transfer then ends
 * with XUH_XFER_ERR_CANCELLED, or with its normal result if it completed
 * first: collect the result as for any transfer, with XUH_PollTransfer(),
 * XUH_InTransfer_Complete() or XUH_InTransfer_WaitFor(). A blocking call on
 * the slot in another task returns the result. The host ends the transfer
 * when it next comes to the slot: normally within one tick at high speed. At
 * full speed one slot gets a turn in each tick, and the host makes no
 * transaction while a device recovers from its reset, so it can take longer.
 * With XUH_XFER_ERR_CANCELLED no data was transferred and the data toggle is
 * unchanged, so the same packet can be submitted again. The slot can be bound
 * again after the result is collected.
 *
 * The request is for the slot, not for one transfer: the host ends the
 * transfer that is on the slot when it comes to the slot. If one task makes
 * this call while another task collects the result of the transfer and
 * submits a new one, the new transfer can be the one that ends. So when the
 * call is made from a second task, the task that owns the slot must not
 * submit a new transfer on it until that call has returned and it has
 * collected XUH_XFER_ERR_CANCELLED or the result of the transfer. The tasks
 * make that agreement: the library has no lock for it.
 * Returns 0, or XUH_XFER_ERR_INVALID if the slot has no transfer. */
int XUH_CancelTransfer(XUH_Ep ep);

/* Tick of the final transaction, including a failed one. Read after
 * collecting the result and before resubmission. One tick is 125 us at
 * either speed. Use unsigned subtraction across the 32-bit wrap. */
unsigned XUH_GetTransferTick(XUH_Ep ep);

/* Receive one packet into `buffer` and return its length in bytes, or a
 * negative XUH_XFER_ERR_ code. `buffer` must be word aligned and hold
 * XUH_ISO_IN_BUFFER_BYTES for ISO (XUH_ISO_IN_BUFFER_BYTES_FOR() for a
 * high-bandwidth endpoint), otherwise the endpoint's maximum packet
 * size plus 4 bytes. An interrupt slot with split transactions needs the
 * maximum packet size plus 8 bytes: the hub can give the data in two parts
 * (see XUH_ConfigureInterruptEndpoint()). This is the same for each call
 * that takes a buffer for an IN transfer. ISO packets are never acknowledged
 * or retried. */
int XUH_InTransfer(XUH_Ep ep, unsigned char buffer[]);

/* XUH_InTransfer() in two parts, for a task that must stop waiting after a
 * time, such as one that reads an interrupt endpoint. Unlike
 * XUH_PollTransfer(), the waits below suspend the thread.
 * Start one transfer on a slot: the result is that of XUH_SubmitIn(). Then
 * complete it exactly once, with XUH_InTransfer_Complete() or with a
 * XUH_InTransfer_WaitFor() that returns 1, before starting another on that
 * slot. A transfer that is not complete stays active until then: use
 * XUH_CancelTransfer() to end it sooner.
 * Do not use XUH_PollTransfer() on a transfer started this way. */
int XUH_InTransfer_Start(XUH_Ep ep, unsigned char buffer[]);

/* Wait for the transfer started on `ep`: the result of XUH_InTransfer(), or
 * XUH_XFER_ERR_INVALID if none was started. */
int XUH_InTransfer_Complete(XUH_Ep ep);

/* Wait up to `ticks` reference clock ticks (any 32-bit value) for the
 * transfer started on `ep`. With 0 ticks this does not wait, and still finds
 * a transfer that has completed. The wait needs one free hardware timer on
 * the tile, and traps if there is none. Returns 1, with the result of XUH_InTransfer_Complete() in `*result`, if
 * it completed, or 0 if it is still active. */
int XUH_InTransfer_WaitFor(XUH_Ep ep, unsigned ticks, REFERENCE_PARAM(int, result));

/* Wait up to `ticks` reference clock ticks for whichever of the transfers
 * started on `a` and `b` completes first. Returns 1, with 0 (for `a`) or 1
 * (for `b`) in `*which` and the result of XUH_InTransfer_Complete() in
 * `*result`, or 0 if both are still active. The other transfer stays
 * active. If a slot has no transfer started, returns 1 at once with that
 * slot in `*which` and XUH_XFER_ERR_INVALID. */
int XUH_InTransfer_WaitForEither(XUH_Ep a, XUH_Ep b, unsigned ticks,
                                 REFERENCE_PARAM(unsigned, which), REFERENCE_PARAM(int, result));

/* Send one packet. `buffer` must be word aligned and readable in whole
 * words (at least one word, even for a zero-length packet). Return 0, or a
 * negative XUH_XFER_ERR_ code. For ISO, success means transmission has
 * finished; the device does not send a handshake. */
int XUH_OutTransfer(XUH_Ep ep, unsigned char buffer[], unsigned length);
int XUH_SetupTransfer(XUH_Ep ep, unsigned char buffer[8]);

/* Set the address of the default device, 0 after reset. Slot 0 in each
 * direction and slots bound with XUH_SetEndpointAddress() use it, from the
 * next packet submitted. Slots bound with XUH_BindSlot() do not. */
void XUH_SetDeviceAddress(int address);
/*****/

int XUH_TxTransfer(XUH_Ep ep, unsigned char buffer[], unsigned length, unsigned isSetup);


#endif
