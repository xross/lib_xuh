#include "xuh.h"
#include "xuh_ep_info.h"

extern unsigned devAddr;
extern unsigned xuh_deviceSpeed;
extern void GenerateTokens();
extern unsigned Token_In[], Token_Out[], Token_Setup[];

#define DATA0 0xc3u
#define DATA_PID_TOGGLE 0x88u

unsigned XUH_GetDeviceSpeed(void)
{
    return xuh_deviceSpeed;
}

/* Set device address in host */
void XUH_SetDeviceAddress(int address)
{
    devAddr = (unsigned)address;
    GenerateTokens();
}

int XUH_SetEndpointAddress(XUH_Ep ep, unsigned address)
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    if (!ep || info->state != XUH_SLOT_IDLE || (address & ~0x8fu) ||
        !(address & 0x0fu) || (address >> 7) != info->is_in) return -1;
    info->ep_addr = address & 0x0fu;
    info->data_pid = DATA0;
    info->iso_period = 0;
    return 0;
}

int XUH_ConfigureIsoEndpoint(XUH_Ep ep, unsigned maxPacketSize, unsigned interval)
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    /* Check the raw wMaxPacketSize so high-bandwidth encodings are rejected. */
    if (!ep || info->state != XUH_SLOT_IDLE || !info->ep_addr ||
        XUH_GetDeviceSpeed() != XUH_SPEED_HIGH ||
        !maxPacketSize || maxPacketSize > 1024 || !interval || interval > 16) return -1;
    info->data_pid = DATA0;
    info->iso_period = 1u << (interval - 1);
    info->iso_max_bytes = maxPacketSize;
    return 0;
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
        info->token = Token_In[info->ep_addr];
        info->buffer_addr = (unsigned)buffer;
    } else {
        if (setup && (info->ep_addr || length != 8)) return XUH_XFER_ERR_INVALID;
        if (info->iso_period && length > info->iso_max_bytes) return XUH_XFER_ERR_SIZE;
        if (setup) info->data_pid = DATA0;
        info->token = setup ? Token_Setup[info->ep_addr] : Token_Out[info->ep_addr];
        info->buffer_addr = (unsigned)buffer + (length & ~3u);
        info->word_length = 0u - (length >> 2);
        info->tail_length_bytes = (length & 3u) << 5;
    }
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
     * overhead and timeout margins as the ordinary high-speed scan. */
    unsigned bytes = info->is_in ? info->iso_max_bytes : length;
    unsigned reserve = 2 * bytes + XUH_HS_RESPONSE_TIMEOUT_TICKS + 700;
    if (reserve >= XUH_TICK || offset > XUH_TICK - reserve) return XUH_XFER_ERR_INVALID;
    info->tick = tick;
    info->offset = offset;
    return submit(info, buffer, length, info->is_in, 0, XUH_SLOT_TIMED);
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

int XUH_TxTransfer(XUH_Ep ep, unsigned char buffer[], unsigned length, unsigned isSetup)
{
    XUH_ep_info *info = (XUH_ep_info *)ep;
    int status = submit(info, buffer, length, 0, isSetup, XUH_SLOT_BLOCKING);
    return status ? status : wait_for_result(info);
}
