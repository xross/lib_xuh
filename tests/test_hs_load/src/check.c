/* High-speed packets, full size and every tail length, while other threads take their share of the
 * tile, against the device peer in tests/test_hs_load.py. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <print.h>
#include <xccompat.h>

#include "xuh.h"
#include "lengths.h"

#define PACKET_BYTES 512
#ifndef SLOTS
#define SLOTS 2
#endif
#define GUARD 0xa7

static const unsigned lengths[] = {LOAD_LENGTHS};
#define PACKETS (sizeof(lengths) / sizeof(lengths[0]))

static void fail(const char *what, unsigned packet, int value)
{
    printstr("FAIL: ");
    printstr(what);
    printstr(", packet ");
    printuint(packet);
    printstr(": ");
    printintln(value);
    _Exit(1);
}

static uint8_t expected(unsigned packet, unsigned i)
{
    return (uint8_t)(packet * 16 + i * 7 + (i >> 8));
}

void check_hs_load(chanend c_out[SLOTS], chanend c_in[SLOTS])
{
    static uint8_t data[2 * PACKET_BYTES + 8] __attribute__((aligned(4)));

    /* Initialise every peer in the order the manager publishes its handles. */
    XUH_Ep out = 0, in = 0;
    for (unsigned i = 0; i < SLOTS; i++) {
        XUH_Ep ep = XUH_InitEp(c_out[i]);
        if (i == 1) out = ep;
    }
    for (unsigned i = 0; i < SLOTS; i++) {
        XUH_Ep ep = XUH_InitEp(c_in[i]);
        if (i == 1) in = ep;
    }
    if (XUH_SetEndpointAddress(in, 0x84) || XUH_SetEndpointAddress(out, 0x02)) fail("bind", 0, 0);
    XUH_SetDeviceAddress(5);

    /* Queue the next full packet as soon as each ACK arrives. Preparing the
     * pattern between transfers would measure the client instead of the bus. */
    memset(data, 0xff, PACKET_BYTES);
    for (unsigned p = 0; p < LOAD_BURST; p++) {
        int result = XUH_OutTransfer(out, data, PACKET_BYTES);
        if (result != 0) fail("burst OUT result", p, result);
    }

    for (unsigned p = 0; p < PACKETS; p++) {
        for (unsigned i = 0; i < lengths[p]; i++) data[i] = expected(p, i);
        int result = XUH_OutTransfer(out, data, lengths[p]);
        if (result != 0) fail("OUT result", p, result);
    }

    for (unsigned p = 0; p < PACKETS; p++) {
        /* The first two are consecutive full packets into one buffer, as mass
         * storage reads them: nothing may be written past a full packet. */
        uint8_t *buffer = data + (p == 1 ? PACKET_BYTES : 0);
        if (p != 1) memset(data, GUARD, sizeof(data));
        int result = XUH_InTransfer(in, buffer);
        if (result != (int)lengths[p]) fail("IN result", p, result);
        for (unsigned i = 0; i < lengths[p]; i++)
            if (buffer[i] != expected(p, i)) fail("IN data at", p, (int)i);
        unsigned end = lengths[p] == PACKET_BYTES ? PACKET_BYTES : (lengths[p] + 2 + 3) & ~3u;
        for (unsigned i = end; buffer + i < data + sizeof(data); i++)
            if (buffer[i] != GUARD) fail("written past the end, at", p, (int)i);
        if (p == 1)
            for (unsigned i = 0; i < PACKET_BYTES; i++)
                if (data[i] != expected(0, i)) fail("IN data at", 0, (int)i);
    }

    printstrln("PASS: high-speed packets with other threads busy");
    _Exit(0);
}
