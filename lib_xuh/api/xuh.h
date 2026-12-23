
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
 * control endpoint. */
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
#define XUH_XFER_ERR_CRC      (-5) /* Corrupt isochronous IN packet */
#define XUH_XFER_ERR_SIZE     (-6) /* Isochronous payload exceeds wMaxPacketSize */
#define XUH_XFER_ERR_BUSY     (-7) /* Slot has a transfer or an unread result */
#define XUH_XFER_ERR_INVALID  (-8) /* Invalid slot, buffer or operation */
#define XUH_XFER_PENDING      (-9) /* Poll again; the transfer is still active */
#define XUH_XFER_ERR_MISSED  (-10) /* ISO deadline passed; no token sent */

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

/* Configure an idle, bound high-speed ISO slot after enumeration. Pass the
 * endpoint descriptor's wMaxPacketSize and bInterval. Only one DATA0 packet
 * per service interval is supported. Returns 0 on success, -1 for an invalid
 * slot, speed or descriptor. Use the normal IN or OUT call for each packet. */
int XUH_ConfigureIsoEndpoint(XUH_Ep ep, unsigned maxPacketSize, unsigned interval);

/* The receiver copies a packet before it can check its length. Provide room
 * for a full high-speed packet and the CRC even for a small feedback endpoint. */
#define XUH_ISO_IN_BUFFER_BYTES (1024 + 4)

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

/* Queue one high-speed ISO packet for a specific service tick. offset is in
 * 10 ns reference ticks from the nominal SOF deadline (default maximum
 * 11300 minus twice the OUT length or twice the IN endpoint maximum).
 * Keep the word-aligned buffer reserved until the result is collected.
 * Round OUT storage up to whole words, with at least one readable word
 * even for zero bytes. IN requires
 * length zero and XUH_ISO_IN_BUFFER_BYTES of storage. OUT takes a byte count.
 * Submit all slots before their SOF, less than 2^31 microframes ahead, with
 * space between offsets for the preceding packet and a slot scan. Ordinary
 * traffic can delay admission. Poll as usual; a missed deadline is an error,
 * never a transmission in a later microframe. */
int XUH_SubmitIsoAt(XUH_Ep ep, unsigned char buffer[], unsigned length,
                    unsigned tick, unsigned offset);

/* Return XUH_XFER_PENDING without waiting, or collect the same result as
 * the blocking call and release the slot. An idle slot returns
 * XUH_XFER_ERR_INVALID. A zero-length IN packet is a completed transfer. */
int XUH_PollTransfer(XUH_Ep ep);

/* Tick of the final transaction, including a failed one. Read after
 * collecting the result and before resubmission. One tick is 125 us at
 * either speed. Use unsigned subtraction across the 32-bit wrap. */
unsigned XUH_GetTransferTick(XUH_Ep ep);

/* Receive one packet into `buffer` and return its length in bytes, or a
 * negative XUH_XFER_ERR_ code. `buffer` must be word aligned and hold
 * XUH_ISO_IN_BUFFER_BYTES for ISO, otherwise the endpoint's maximum packet
 * size plus 4 bytes. ISO packets are never acknowledged or retried. */
int XUH_InTransfer(XUH_Ep ep, unsigned char buffer[]);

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
