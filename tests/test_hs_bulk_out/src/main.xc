#include <platform.h>
#include <print.h>
#include <stdlib.h>
#include "xuh.h"
#include "lengths.h"

static const unsigned lengths[] = {OUT_LENGTHS};

/* Payload matching pattern() in test_hs_bulk_out.py */
static void pattern(unsigned char data[], unsigned length)
{
    for (unsigned i = 0; i < length; i++) data[i] = (unsigned char)(length * 16 + i * 7);
}

static void check_bulk_out(chanend c_out[2], chanend c_in[1])
{
    /* Initialise every peer in the order the manager publishes its handles. */
    XUH_InitEp(c_out[0]);
    XUH_Ep ep = XUH_InitEp(c_out[1]);
    XUH_InitEp(c_in[0]);
    if (XUH_SetEndpointAddress(ep, 0x02)) _Exit(1);
    XUH_SetDeviceAddress(5);

    union { unsigned words[8]; unsigned char bytes[32]; } data;
    for (unsigned i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
        pattern(data.bytes, lengths[i]);
        int result = XUH_OutTransfer(ep, data.bytes, lengths[i]);
        if (result != 0) {
            printstr("FAIL: OUT ");
            printint((int)lengths[i]);
            printstr(" bytes returned ");
            printintln(result);
            _Exit(1);
        }
    }
    /* Let the device peer report first */
    timer t;
    unsigned time;
    t :> time;
    t when timerafter(time + 20000) :> void; // 200 us
    printstr("PASS: bulk OUT slot=1 endpoint=2 address=5, every tail length\n");
    _Exit(0);
}

int main(void)
{
    chan c_out[2], c_in[1];
    par {
        on tile[0]: XUH_Manager(c_out, 2, c_in, 1);
        on tile[0]: check_bulk_out(c_out, c_in);
    }
    return 0;
}
