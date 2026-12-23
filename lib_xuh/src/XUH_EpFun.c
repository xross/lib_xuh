#include "xuh.h"

extern unsigned devAddr;
extern unsigned xuh_deviceSpeed;
extern void GenerateTokens();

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
    /* XUH_Ep is a tile-local pointer to the manager's endpoint structure,
     * also used by XUH_EpFunc.S. Keep the scheduler slot/chanends unchanged. */
    unsigned *info = (unsigned *)ep;
    info[8] = address & 0x0fu;
    info[4] = 0xc3; /* USB PID DATA0 after configuration. */
    info[9] = 0;
    __asm__ volatile("" ::: "memory");
    return 0;
}

int XUH_ConfigureIsoEndpoint(XUH_Ep ep, unsigned maxPacketSize, unsigned interval)
{
    unsigned *info = (unsigned *)ep;
    /* Check the raw wMaxPacketSize so high-bandwidth encodings are rejected. */
    if (!ep || !info[8] || XUH_GetDeviceSpeed() != XUH_SPEED_HIGH ||
        !maxPacketSize || maxPacketSize > 1024 || !interval || interval > 16) return -1;
    info[4] = 0xc3; /* Single-transaction ISO always uses DATA0. */
    info[9] = 1u << (interval - 1);
    info[10] = maxPacketSize;
    __asm__ volatile("" ::: "memory");
    return 0;
}
