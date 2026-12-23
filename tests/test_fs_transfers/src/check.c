/* Full-speed transfers against the Python device peer in
 * tests/support/usb_fs_device.py, whose script must match the order here. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <print.h>
#include <xccompat.h>

#include "xuh.h"

#define GUARD 0xa7

static void fail(const char *what, int value)
{
    printstr("FAIL: ");
    printstr(what);
    printstr(" ");
    printintln(value);
    _Exit(1);
}

static void pattern(uint8_t *p, unsigned n, unsigned seed)
{
    for (unsigned i = 0; i < n; i++) p[i] = (uint8_t)(seed + i * 7);
}

/* Receive into a buffer surrounded by guards; check length, data and that
 * nothing is written outside the largest packet received for the transfer
 * (`largest` bytes, including any the host dropped) and its CRC, rounded to
 * a word. */
static void check_in(XUH_Ep ep, unsigned length, unsigned largest, unsigned seed)
{
    union { uint32_t words[24]; uint8_t bytes[96]; } storage;
    uint8_t expected[64];
    memset(storage.bytes, GUARD, sizeof(storage.bytes));
    pattern(expected, length, seed);

    int result = XUH_InTransfer(ep, storage.bytes + 4);
    if (result != (int)length) {
        for (unsigned i = 0; i < 32; i++) {
            printhex(storage.bytes[i]);
            printstr(" ");
        }
        printstrln("");
        fail("IN length", result);
    }
    if (memcmp(storage.bytes + 4, expected, length)) fail("IN data, length", (int)length);
    for (unsigned i = 0; i < 4; i++)
        if (storage.bytes[i] != GUARD) fail("IN guard before, length", (int)length);
    for (unsigned i = 4 + ((largest + 2 + 3) & ~3u); i < sizeof(storage.bytes); i++)
        if (storage.bytes[i] != GUARD) fail("IN guard after, length", (int)length);
}

static void check_out(XUH_Ep ep, unsigned length, unsigned seed)
{
    uint8_t data[16] __attribute__((aligned(4)));
    pattern(data, length, seed);
    int result = XUH_OutTransfer(ep, data, length);
    if (result != 0) fail("OUT result, length", result);
}

void check_fs_transfers(chanend c_out[2], chanend c_in[2])
{
    /* Initialise every peer in the order the manager publishes its handles. */
    XUH_InitEp(c_out[0]);
    XUH_Ep out = XUH_InitEp(c_out[1]);
    XUH_InitEp(c_in[0]);
    XUH_Ep in = XUH_InitEp(c_in[1]);
    if (XUH_SetEndpointAddress(in, 0x84) || XUH_SetEndpointAddress(out, 0x02))
        fail("bind", 0);
    XUH_SetDeviceAddress(5);

    /* Payloads 7, 18, 5 and 64 bytes leave 1, 0, 3 and 2 bytes after the
     * last whole word of payload and CRC. The device NAKs the first token
     * and repeats the 18-byte packet, which must be dropped: it is received
     * into the buffer of the 5-byte transfer. The 5-byte packet first
     * arrives with a bad CRC, so the host must not acknowledge it. */
    check_in(in, 7, 7, 0x10);
    check_in(in, 18, 18, 0x20);
    check_in(in, 5, 18, 0x30);
    check_in(in, 64, 64, 0x40);
    /* 13, 0 and 6 bytes: tails of 1, 0 and 2 bytes */
    check_out(out, 13, 0x50);
    check_out(out, 0, 0x60);
    check_out(out, 6, 0x70);

    uint8_t buffer[68] __attribute__((aligned(4)));
    int result = XUH_InTransfer(in, buffer);
    if (result != XUH_XFER_ERR_STALL) fail("STALL result", result);
    result = XUH_InTransfer(in, buffer);
    if (result != XUH_XFER_ERR_TIMEOUT) fail("timeout result", result);

    if (XUH_GetDeviceSpeed() != XUH_SPEED_FULL) fail("speed", (int)XUH_GetDeviceSpeed());
    if (XUH_ConfigureIsoEndpoint(in, 64, 1) == 0) fail("accepted full-speed ISO", 0);
    printstrln("PASS: full-speed IN tails, NAK, repeat, OUT tails, STALL and timeout");
    _Exit(0);
}
