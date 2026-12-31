#include <string.h>
#include <xcore/chanend.h>
#include <xcore/hwtimer.h>
#include <xcore/select.h>

#include "xuh.h"
#include "xuh_ep_info.h"

extern unsigned devAddr;
extern unsigned xuh_deviceSpeed;
extern const unsigned char crc5Table[];
extern unsigned xuh_scanExtraTicks;

#define PID_OUT   0xe1u
#define PID_IN    0x69u
#define PID_SETUP 0x2du
#define PID_SPLIT 0x78u
#define DATA0 0xc3u
#define DATA1 0x4bu
#define DATA2 0x87u
#define MDATA 0x0fu
#define DATA_PID_TOGGLE 0x88u

unsigned XUH_GetDeviceSpeed(void)
{
    return xuh_deviceSpeed;
}

/* Address of the default device. A token is made when a packet is
 * submitted, so this applies from the next packet on each slot. */
void XUH_SetDeviceAddress(int address)
{
    devAddr = (unsigned)address & 0x7fu;
}

/* The token for a slot's device and endpoint, as the I/O loop sends it:
 * CRC[23:19], EP[18:15], Addr[14:8], PID[7:0] */
static unsigned make_token(const XUH_ep_info *info, unsigned pid)
{
    unsigned address = info->dev_addr == XUH_SLOT_DEFAULT_DEVICE ? devAddr : info->dev_addr;
    unsigned data = (info->ep_addr << 7) | address;
    return ((unsigned)crc5Table[data] << 19) | (data << 8) | pid;
}

static int bind(XUH_ep_info *info, unsigned device, unsigned address, unsigned control)
{
    if (!info || info->state != XUH_SLOT_IDLE || (address & ~0x8fu) ||
        (!control && !(address & 0x0fu)) || (address >> 7) != info->is_in) return -1;
    info->dev_addr = device;
    info->ep_addr = address & 0x0fu;
    info->data_pid = DATA0;
    info->iso_period = 0;
    info->poll_period = 0;
    info->split_start = info->split_complete = info->split_state = info->split_partial = 0;
    return 0;
}

/* A SPLIT token, as the I/O loop sends it: CRC[31:27], ET[26:25], E[24],
 * S[23], Port[22:16], SC[15], Hub[14:8], PID[7:0]. S and E are 0: a
 * full-speed device, and not an ISO OUT. */
static unsigned split_token(unsigned hub, unsigned complete, unsigned port, unsigned type)
{
    unsigned fields = hub | (complete << 7) | (port << 8) | (type << 17);
    unsigned crc = 0x1f;
    for (unsigned bit = 0; bit < 19; bit++)
        crc = (((fields >> bit) ^ crc) & 1) ? (crc >> 1) ^ 0x14 : crc >> 1;
    return PID_SPLIT | (fields << 8) | ((crc ^ 0x1f) << 27);
}

int XUH_ConfigureSplit(XUH_Ep ep, unsigned hubAddress, unsigned hubPort)
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    if (!ep || info->state != XUH_SLOT_IDLE || info->iso_period || info->poll_period ||
        info->dev_addr == XUH_SLOT_DEFAULT_DEVICE || XUH_GetDeviceSpeed() != XUH_SPEED_HIGH ||
        hubAddress > 127 || !hubPort || hubPort > 127) return -1;
    unsigned type = info->ep_addr ? 2 : 0; /* Bulk or control */
    info->split_start = split_token(hubAddress, 0, hubPort, type);
    info->split_complete = split_token(hubAddress, 1, hubPort, type);
    info->split_state = 0;
    if (info->is_in) info->data_pid = (info->data_pid & 0xffu) | XUH_SPLIT_IN_PID_FLAG;
    return 0;
}

int XUH_SetEndpointAddress(XUH_Ep ep, unsigned address)
{
    return bind((XUH_ep_info *)ep, XUH_SLOT_DEFAULT_DEVICE, address, 0);
}

int XUH_BindSlot(XUH_Ep ep, unsigned deviceAddress, unsigned endpointAddress)
{
    if (deviceAddress > 127) return -1;
    return bind((XUH_ep_info *)ep, deviceAddress, endpointAddress, 1);
}

int XUH_ConfigureInterruptEndpoint(XUH_Ep ep, unsigned interval)
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    unsigned speed = XUH_GetDeviceSpeed();
    unsigned ticks;

    if (!ep || info->state != XUH_SLOT_IDLE || !info->ep_addr || info->iso_period || !interval)
        return -1;
    if (info->split_start) {
        /* A full-speed endpoint behind a high-speed hub: bInterval is in
         * frames, and the split transactions become those of an interrupt
         * endpoint. Only IN has them. */
        if (!info->is_in || interval > 255) return -1;
        unsigned hub = (info->split_start >> 8) & 0x7fu, hubPort = (info->split_start >> 16) & 0x7fu;
        info->split_start = split_token(hub, 0, hubPort, 3);
        info->split_complete = split_token(hub, 1, hubPort, 3);
        ticks = 8;
        while (ticks * 2 <= interval * 8) ticks *= 2;
    } else if (speed == XUH_SPEED_HIGH) {
        /* bInterval is an exponent: 2^(bInterval - 1) microframes */
        if (interval > 16) return -1;
        ticks = 1u << (interval - 1);
    } else if (speed == XUH_SPEED_FULL) {
        /* bInterval is in frames. The scheduler needs a power of two, so
         * use the largest that is not more than it. */
        if (interval > 255) return -1;
        ticks = 8;
        while (ticks * 2 <= interval * 8) ticks *= 2;
    } else {
        return -1;
    }
    info->poll_period = ticks;
    return 0;
}

int XUH_ConfigureIsoEndpoint(XUH_Ep ep, unsigned maxPacketSize, unsigned interval)
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    /* wMaxPacketSize: the bytes of one transaction in bits 10:0, and the
     * transactions of a high-bandwidth endpoint after the first in bits
     * 12:11. The other values are reserved. */
    unsigned size = maxPacketSize & 0x7ffu;
    unsigned transactions = ((maxPacketSize >> 11) & 3u) + 1;
    if (!ep || info->state != XUH_SLOT_IDLE || !info->ep_addr || info->split_start ||
        XUH_GetDeviceSpeed() != XUH_SPEED_HIGH || (maxPacketSize >> 13) || transactions > 3 ||
        !size || size > 1024 || !interval || interval > 16)
    {
        return -1;
    }
    info->data_pid = DATA0;
    info->poll_period = 0;
    info->iso_period = 1u << (interval - 1);
    info->iso_txn_bytes = size;
    info->iso_txns = transactions;
    /* The I/O loop sends from a word boundary, so each OUT transaction but
     * the last has the whole words of the size. */
    info->iso_max_bytes = info->is_in ? transactions * size : (transactions - 1) * (size & ~3u) + size;
    info->iso_reserve = (transactions - 1) * (2 * size + XUH_HS_ISO_NEXT_TICKS);
    return 0;
}

/* The transactions of an ISO OUT interval of `length` bytes. `*first` gets
 * the bytes of the first one. Each transaction but the last has the whole
 * words of the endpoint's size: XUH_IsoOutNext in the I/O loop makes the
 * same division. */
static unsigned iso_out_transactions(const XUH_ep_info *info, unsigned length, unsigned *first)
{
    unsigned size = info->iso_txn_bytes;
    unsigned transactions = 1;
    *first = length;
    while (length > size)
    {
        if (transactions == 1)
        {
            *first = size & ~3u;
        }
        length -= size & ~3u;
        transactions++;
    }
    return transactions;
}

/* The ready word is the handoff between two cores on the same tile.
 * Publish it last. The scheduler clears it only after storing the result
 * and service tick. Neither side needs to wait for an asynchronous client. */
static int submit(XUH_ep_info *info, unsigned char buffer[], unsigned length,
                  unsigned in, unsigned setup, unsigned state)
{
    if (!info) return XUH_XFER_ERR_INVALID;
    if (info->state != XUH_SLOT_IDLE) return XUH_XFER_ERR_BUSY;
    if (in != info->is_in || !buffer || ((unsigned)buffer & 3u))
        return XUH_XFER_ERR_INVALID;

    if (in) {
        info->token = make_token(info, PID_IN);
        info->buffer_addr = (unsigned)buffer;
        if (info->iso_period)
        {
            /* The first transaction of the interval: any PID that the number
             * of transactions permits, at the start of the buffer */
            info->data_pid = 0;
            info->iso_left = 0;
            info->iso_parts = 0;
        }
    } else {
        if (setup && (info->ep_addr || length != 8)) return XUH_XFER_ERR_INVALID;
        if (info->iso_period && length > info->iso_max_bytes) return XUH_XFER_ERR_SIZE;
        if (setup) info->data_pid = DATA0;
        if (info->iso_period)
        {
            /* The I/O loop sends the first transaction from these words,
             * and sets them for each one after it. The PID of the last
             * transaction gives their number. */
            static const unsigned char last_pid[] = {DATA0, DATA1, DATA2};
            unsigned first;
            unsigned transactions = iso_out_transactions(info, length, &first);
            info->iso_parts = last_pid[transactions - 1];
            info->iso_left = length - first;
            info->data_pid = transactions > 1 ? MDATA : DATA0;
            length = first;
        }
        info->token = make_token(info, setup ? PID_SETUP : PID_OUT);
        info->buffer_addr = (unsigned)buffer + (length & ~3u);
        info->word_length = 0u - (length >> 2);
        info->tail_length_bytes = (length & 3u) << 5;
    }
    info->cancel = 0; /* A request for the transfer before does not end this one */
    info->split_state = info->split_partial = 0;
    info->state = state;
    __asm__ volatile("" ::: "memory");
    *(volatile unsigned *)info->chan_array_ptr = (unsigned)info;
    return 0;
}

static int collect(XUH_ep_info *info)
{
    __asm__ volatile("" ::: "memory");
    int result = info->result;
    if (!result && !info->is_in && !info->iso_period) info->data_pid ^= DATA_PID_TOGGLE;
    /* Data that the hub gave in two parts: the second part is at the next
     * word boundary after the first. Close the gap. */
    unsigned first = info->split_partial;
    if (result > 0 && (first & 3u)) {
        unsigned char *buffer = (unsigned char *)info->buffer_addr;
        memmove(buffer + first, buffer + ((first + 3u) & ~3u), (unsigned)result - first);
    }
    /* An ISO interval of more than one transaction: each transaction is at
     * the next word boundary after the one before. Close the gaps, if a
     * length is not a whole number of words. With two transactions the
     * second length is 0, and the rest is moved as the third. */
    unsigned parts = info->iso_period && info->is_in ? info->iso_parts : 0;
    if (result > 0 && (parts & 0x00030003u))
    {
        unsigned char *buffer = (unsigned char *)info->buffer_addr;
        unsigned one = parts & 0xffffu, two = parts >> 16;
        unsigned char *from = buffer + ((one + 3u) & ~3u);
        memmove(buffer + one, from, two);
        memmove(buffer + one + two, from + ((two + 3u) & ~3u), (unsigned)result - one - two);
    }
    info->state = XUH_SLOT_IDLE;
    return result;
}

int XUH_SubmitIn(XUH_Ep ep, unsigned char buffer[])
{
    return submit((XUH_ep_info *)ep, buffer, 0, 1, 0, XUH_SLOT_ASYNC);
}

int XUH_SubmitOut(XUH_Ep ep, unsigned char buffer[], unsigned length)
{
    return submit((XUH_ep_info *)ep, buffer, length, 0, 0, XUH_SLOT_ASYNC);
}

int XUH_SubmitSetup(XUH_Ep ep, unsigned char buffer[8])
{
    return submit((XUH_ep_info *)ep, buffer, 8, 0, 1, XUH_SLOT_ASYNC);
}

unsigned XUH_GetNextTick(void)
{
    unsigned tick;
    __asm__ volatile("ldw %0, dp[sofCounter]" : "=r"(tick) :: "memory");
    return tick;
}

int XUH_SubmitIsoAt(XUH_Ep ep, unsigned char buffer[], unsigned length,
                    unsigned tick, unsigned offset)
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    if (!info || !info->iso_period || (tick & (info->iso_period - 1)) ||
        !offset || (info->is_in && length))
        return XUH_XFER_ERR_INVALID;
    if (info->state != XUH_SLOT_IDLE) return XUH_XFER_ERR_BUSY;
    if (!buffer || ((unsigned)buffer & 3u)) return XUH_XFER_ERR_INVALID;
    if (length > info->iso_max_bytes) return XUH_XFER_ERR_SIZE;
    /* A stuffed byte takes at most 19.45 ns on average. Keep the same
     * overhead and timeout margins as the ordinary high-speed scan. All the
     * transactions of the interval must come before the next start of
     * frame. */
    unsigned bytes = info->iso_max_bytes;
    unsigned transactions = info->iso_txns;
    if (!info->is_in)
    {
        unsigned first;
        bytes = length;
        transactions = iso_out_transactions(info, length, &first);
    }
    unsigned reserve = 2 * bytes + XUH_HS_RESPONSE_TIMEOUT_TICKS + XUH_HS_OVERHEAD_TICKS +
                       (transactions - 1) * XUH_HS_ISO_NEXT_TICKS + xuh_scanExtraTicks;
    if (reserve >= XUH_TICK || offset > XUH_TICK - reserve) return XUH_XFER_ERR_INVALID;
    info->tick = tick;
    info->offset = offset;
    return submit(info, buffer, length, info->is_in, 0, XUH_SLOT_TIMED);
}

int XUH_CancelTransfer(XUH_Ep ep)
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    if (!info || info->state == XUH_SLOT_IDLE) return XUH_XFER_ERR_INVALID;
    /* The scheduler reads this when it next comes to the slot. It posts the
     * result as for any transfer, so there is nothing more to do here. The
     * check above and this write are not one step: if another task collects
     * the result and submits a new transfer between them, the request is for
     * that new transfer. The header tells the tasks how to prevent that. */
    info->cancel = 1;
    __asm__ volatile("" ::: "memory");
    return 0;
}

int XUH_PollTransfer(XUH_Ep ep)
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    if (!info || (info->state != XUH_SLOT_ASYNC && info->state != XUH_SLOT_TIMED))
        return XUH_XFER_ERR_INVALID;
    if (*(volatile unsigned *)info->chan_array_ptr) return XUH_XFER_PENDING;
    return collect(info);
}

unsigned XUH_GetTransferTick(XUH_Ep ep)
{
    return ((XUH_ep_info *)ep)->tick;
}

static int wait_for_result(XUH_ep_info *info)
{
    /* Suspend the client core during the transfer, as before. */
    unsigned signal;
    __asm__ volatile("in %0, res[%1]" : "=r"(signal) : "r"(info->ep_client_chanend) : "memory");
    return collect(info);
}

int XUH_InTransfer(XUH_Ep ep, unsigned char buffer[])
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    int status = submit(info, buffer, 0, 1, 0, XUH_SLOT_BLOCKING);
    return status ? status : wait_for_result(info);
}

/* A timer waits correctly for a time less than 2^31 ticks ahead, so a longer
 * wait is made in parts of this length. */
#ifndef XUH_WAIT_PART_TICKS
#define XUH_WAIT_PART_TICKS 0x40000000u
#endif

/* The time at which the next part of a wait of `*ticks` from `time` ends.
 * Takes that part from `*ticks`. */
static unsigned next_deadline(unsigned time, unsigned *ticks)
{
    unsigned part = *ticks < XUH_WAIT_PART_TICKS ? *ticks : XUH_WAIT_PART_TICKS;
    *ticks -= part;
    return time + part;
}

/* A timer for one wait. A tile with none left cannot time the wait: stop
 * here, as the I/O loop does for its own timer, with the transfer intact. */
static hwtimer_t wait_timer(void)
{
    hwtimer_t timer = hwtimer_alloc();
    if (!timer) __builtin_trap();
    return timer;
}

/* A started IN transfer is a blocking one whose client has not yet waited:
 * the scheduler signals the slot's channel when it posts the result. */
static int started(const XUH_ep_info *info)
{
    return info && info->is_in && info->state == XUH_SLOT_BLOCKING;
}

int XUH_InTransfer_Start(XUH_Ep ep, unsigned char buffer[])
{
    return submit((XUH_ep_info *)ep, buffer, 0, 1, 0, XUH_SLOT_BLOCKING);
}

int XUH_InTransfer_Complete(XUH_Ep ep)
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    return started(info) ? wait_for_result(info) : XUH_XFER_ERR_INVALID;
}

/* The expansion of SELECT_RES_ORDERED() in XTC Tools 15.3.1 compares an int
 * with an unsigned. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wsign-compare"

int XUH_InTransfer_WaitFor(XUH_Ep ep, unsigned ticks, int *result)
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    if (!started(info)) {
        *result = XUH_XFER_ERR_INVALID;
        return 1;
    }
    chanend_t c = (chanend_t)info->ep_client_chanend;
    hwtimer_t timer = wait_timer();
    unsigned deadline = hwtimer_get_time(timer);
    int completed = 0;

    do {
        deadline = next_deadline(deadline, &ticks);
        hwtimer_set_trigger_time(timer, deadline);
        /* In order, so that a result that is there is taken before the timeout */
        SELECT_RES_ORDERED(CASE_THEN(c, transfer_completed), CASE_THEN(timer, timed_out))
        {
        transfer_completed:
            *result = wait_for_result(info);
            completed = 1;
            break;
        timed_out:
            break;
        }
    } while (!completed && ticks);
    hwtimer_clear_trigger_time(timer);
    hwtimer_free(timer);
    return completed;
}

int XUH_InTransfer_WaitForEither(XUH_Ep a, XUH_Ep b, unsigned ticks, unsigned *which,
                                 int *result)
{
    XUH_ep_info *info_a = (XUH_ep_info *)a;
    XUH_ep_info *info_b = (XUH_ep_info *)b;
    if (!started(info_a) || !started(info_b)) {
        *which = started(info_a) ? 1 : 0;
        *result = XUH_XFER_ERR_INVALID;
        return 1;
    }
    chanend_t ca = (chanend_t)info_a->ep_client_chanend;
    chanend_t cb = (chanend_t)info_b->ep_client_chanend;
    hwtimer_t timer = wait_timer();
    unsigned deadline = hwtimer_get_time(timer);
    int completed = 0;

    do {
        deadline = next_deadline(deadline, &ticks);
        hwtimer_set_trigger_time(timer, deadline);
        SELECT_RES_ORDERED(CASE_THEN(ca, a_completed), CASE_THEN(cb, b_completed),
                           CASE_THEN(timer, timed_out))
        {
        a_completed:
            *which = 0;
            *result = wait_for_result(info_a);
            completed = 1;
            break;
        b_completed:
            *which = 1;
            *result = wait_for_result(info_b);
            completed = 1;
            break;
        timed_out:
            break;
        }
    } while (!completed && ticks);
    hwtimer_clear_trigger_time(timer);
    hwtimer_free(timer);
    return completed;
}

#pragma clang diagnostic pop

int XUH_TxTransfer(XUH_Ep ep, unsigned char buffer[], unsigned length, unsigned isSetup)
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    int status = submit(info, buffer, length, 0, isSetup, XUH_SLOT_BLOCKING);
    return status ? status : wait_for_result(info);
}
