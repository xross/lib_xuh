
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

/* Negative results of XUH_InTransfer(), XUH_OutTransfer() and
 * XUH_SetupTransfer() */
#define XUH_XFER_ERR_TIMEOUT  (-2) /* No response from the device */
#define XUH_XFER_ERR_STALL    (-3) /* The device answered STALL */
#define XUH_XFER_ERR_PROTOCOL (-4) /* An unexpected packet */

XUH_Ep XUH_InitEp(chanend c);

/* Bind an idle, non-control channel slot to a device bEndpointAddress.
 * Channel slots are independent of USB endpoint numbers. The caller must use
 * an IN slot for an IN address and an OUT slot for an OUT address. Resets the
 * data toggle to DATA0; call after SET_CONFIGURATION, before the first transfer.
 * Returns 0, or -1 for a null handle/reserved or control endpoint address. */
int XUH_SetEndpointAddress(XUH_Ep ep, unsigned address);


/* Receive one packet into `buffer` and return its length in bytes, or a
 * negative XUH_XFER_ERR_ code. `buffer` must be word aligned and hold the
 * endpoint's maximum packet size plus 4 bytes: whole received words,
 * including the CRC, are stored. */
int XUH_InTransfer(XUH_Ep ep, unsigned char buffer[]);

/* XUH_InTransfer() in two halves, so that a task can do other work, or give
 * up waiting, while the device NAKs. Start one transfer on a slot, then
 * complete it exactly once, with XUH_InTransfer_Complete() or with a
 * successful XUH_InTransfer_WaitFor(), before starting another on that slot.
 * An unfinished transfer stays armed: there is no cancel. */
void XUH_InTransfer_Start(XUH_Ep ep, unsigned char buffer[]);

/* Wait for the transfer started on `ep`: the result of XUH_InTransfer(). */
int XUH_InTransfer_Complete(XUH_Ep ep);

/* Wait up to `ticks` reference clock ticks for the transfer started on `ep`.
 * Returns 1, with the result of XUH_InTransfer() in `*result`, if it
 * completed, or 0 if it is still pending. */
int XUH_InTransfer_WaitFor(XUH_Ep ep, unsigned ticks, REFERENCE_PARAM(int, result));

/* Wait up to `ticks` reference clock ticks for whichever of the transfers
 * started on `a` and `b` completes first. Returns 1, with 0 (for `a`) or 1
 * (for `b`) in `*which` and the result of XUH_InTransfer() in `*result`, or
 * 0 if both are still pending. The other transfer stays armed. Both slots
 * must have a transfer started. */
int XUH_InTransfer_WaitForEither(XUH_Ep a, XUH_Ep b, unsigned ticks,
                                 REFERENCE_PARAM(unsigned, which), REFERENCE_PARAM(int, result));

/* Send one packet. `buffer` must be word aligned. Return 0, or a negative
 * XUH_XFER_ERR_ code. */
int XUH_OutTransfer(XUH_Ep ep, unsigned char buffer[], unsigned length);
int XUH_SetupTransfer(XUH_Ep ep, unsigned char buffer[8]);

void XUH_SetDeviceAddress(int address);
/*****/

int XUH_TxTransfer(XUH_Ep ep, unsigned char buffer[], unsigned length, unsigned isSetup);


#endif
