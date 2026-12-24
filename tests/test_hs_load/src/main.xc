#include <platform.h>
#include <xs1.h>
#include "xuh.h"

/* Threads that never wait, as well as XUH_Manager(). Six leave it the 85 MIPS
 * that lib_xud requires: 600 MHz / 7. The client waits during a transfer. */
#ifndef LOAD_THREADS
#define LOAD_THREADS 6
#endif

/* Slots in each direction: 2, or 7 in the test_hs_load_14 build */
#ifndef SLOTS
#define SLOTS 2
#endif

void check_hs_load(chanend c_out[SLOTS], chanend c_in[SLOTS]);

static void busy(void)
{
    while (1) asm volatile("nop\n nop\n nop\n nop\n nop\n nop\n nop");
}

int main(void)
{
    chan c_out[SLOTS], c_in[SLOTS];
    par {
        on tile[0]: XUH_Manager(c_out, SLOTS, c_in, SLOTS);
        on tile[0]: {
#ifdef LOAD_CLIENT_FAST
            set_thread_fast_mode_on();
#endif
            check_hs_load(c_out, c_in);
        }
        on tile[0]: par (int i = 0; i < LOAD_THREADS; i++) busy();
    }
    return 0;
}
