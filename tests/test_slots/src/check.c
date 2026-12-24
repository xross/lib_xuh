/* Transfers on the last slot in each direction, while an earlier slot has one
 * that the device peer in tests/test_slots.py always refuses. */
#include <stdint.h>
#include <stdlib.h>
#include <print.h>
#include <xccompat.h>

#include "xuh.h"

/* In each direction: 4, or 7 in the test_slots_14 build */
#ifndef SLOTS
#define SLOTS 4
#endif
#define TRANSFERS 3

static void fail(const char *what, int value)
{
    printstr("FAIL: ");
    printstr(what);
    printstr(" ");
    printintln(value);
    _Exit(1);
}

void init(chanend c_out[SLOTS], chanend c_in[SLOTS], unsigned *refused, unsigned *out, unsigned *in)
{
    XUH_Ep slots[2 * SLOTS];
    /* Initialise every peer in the order the manager publishes its handles. */
    for (int i = 0; i < SLOTS; i++) slots[i] = XUH_InitEp(c_out[i]);
    for (int i = 0; i < SLOTS; i++) slots[SLOTS + i] = XUH_InitEp(c_in[i]);
    *refused = slots[1];
    *out = slots[SLOTS - 1];
    *in = slots[2 * SLOTS - 1];
    if (XUH_SetEndpointAddress(*refused, 0x01) || XUH_SetEndpointAddress(*out, 0x03) ||
        XUH_SetEndpointAddress(*in, 0x84))
        fail("bind", 0);
    XUH_SetDeviceAddress(5);
}

void refused_client(unsigned refused)
{
    static uint8_t data[4] __attribute__((aligned(4))) = {1, 2, 3, 4};
    fail("refused transfer returned", XUH_OutTransfer(refused, data, sizeof(data)));
}

void check_slots(unsigned out, unsigned in)
{
    static uint8_t data[12] __attribute__((aligned(4)));

    for (int n = 0; n < TRANSFERS; n++) {
        for (int i = 0; i < 8; i++) data[i] = (uint8_t)(n * 16 + i);
        int result = XUH_OutTransfer(out, data, 8);
        if (result != 0) fail("OUT result", result);
        result = XUH_InTransfer(in, data);
        if (result != 8) fail("IN result", result);
        for (int i = 0; i < 8; i++)
            if (data[i] != (uint8_t)(0x80 + n * 16 + i)) fail("IN data at", i);
    }
    printstrln("PASS: the last slots are served while another is refused");
    _Exit(0);
}
