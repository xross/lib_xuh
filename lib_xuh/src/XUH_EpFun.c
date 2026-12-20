#include <xcore/channel.h>
#include <xcore/hwtimer.h>
#include <xcore/select.h>

#include "xuh.h"

extern unsigned devAddr;
extern unsigned xuh_deviceSpeed;
extern unsigned Token_In[];
extern void GenerateTokens();

/* XUH_Ep is a tile-local pointer to the manager's nine-word endpoint
 * structure, also used by XUH_EpFunc.S and the I/O loops:
 *   0 ready flag address, 1 manager channel end, 2 client channel end,
 *   3 token, 4 data PID, 5 buffer, 6-7 OUT lengths, 8 endpoint number. */
enum {
    EP_READY_FLAG = 0,
    EP_CLIENT_CHANEND = 2,
    EP_TOKEN = 3,
    EP_DATA_PID = 4,
    EP_BUFFER = 5,
    EP_NUMBER = 8
};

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
    if (!ep || (address & ~0x8fu) || !(address & 0x0fu)) return -1;
    /* Keep the scheduler slot/chanends unchanged. */
    unsigned *info = (unsigned *)ep;
    info[EP_NUMBER] = address & 0x0fu;
    info[EP_DATA_PID] = 0xc3; /* USB PID DATA0 after configuration. */
    __asm__ volatile("" ::: "memory");
    return 0;
}

void XUH_InTransfer_Start(XUH_Ep ep, unsigned char buffer[])
{
    volatile unsigned *info = (volatile unsigned *)ep;
    info[EP_BUFFER] = (unsigned)buffer;
    info[EP_TOKEN] = Token_In[info[EP_NUMBER]];
    /* The manager reads the structure once it sees the ready flag set to
     * the structure's own address, so set the flag last. */
    __asm__ volatile("" ::: "memory");
    *(volatile unsigned *)info[EP_READY_FLAG] = ep;
}

int XUH_InTransfer_Complete(XUH_Ep ep)
{
    chanend_t c = (chanend_t)((unsigned *)ep)[EP_CLIENT_CHANEND];
    int words = (int)chanend_in_word(c);
    unsigned tailBits = chanend_in_word(c);
    if (words < 0 && words >= -16) return words; /* A transfer error */
    /* Whole words and tail bits include the two CRC bytes */
    return words * 4 + (int)(tailBits >> 3) - 2;
}

int XUH_InTransfer_WaitFor(XUH_Ep ep, unsigned ticks, int *result)
{
    chanend_t c = (chanend_t)((unsigned *)ep)[EP_CLIENT_CHANEND];
    hwtimer_t timer = hwtimer_alloc();
    int completed = 0;

    hwtimer_set_trigger_time(timer, hwtimer_get_time(timer) + ticks);
    SELECT_RES(CASE_THEN(c, transfer_completed), CASE_THEN(timer, timed_out))
    {
    transfer_completed:
        *result = XUH_InTransfer_Complete(ep);
        completed = 1;
        break;
    timed_out:
        break;
    }
    hwtimer_clear_trigger_time(timer);
    hwtimer_free(timer);
    return completed;
}

int XUH_InTransfer_WaitForEither(XUH_Ep a, XUH_Ep b, unsigned ticks, unsigned *which,
                                 int *result)
{
    chanend_t ca = (chanend_t)((unsigned *)a)[EP_CLIENT_CHANEND];
    chanend_t cb = (chanend_t)((unsigned *)b)[EP_CLIENT_CHANEND];
    hwtimer_t timer = hwtimer_alloc();
    int completed = 0;

    hwtimer_set_trigger_time(timer, hwtimer_get_time(timer) + ticks);
    SELECT_RES(CASE_THEN(ca, a_completed), CASE_THEN(cb, b_completed),
               CASE_THEN(timer, timed_out))
    {
    a_completed:
        *which = 0;
        *result = XUH_InTransfer_Complete(a);
        completed = 1;
        break;
    b_completed:
        *which = 1;
        *result = XUH_InTransfer_Complete(b);
        completed = 1;
        break;
    timed_out:
        break;
    }
    hwtimer_clear_trigger_time(timer);
    hwtimer_free(timer);
    return completed;
}
