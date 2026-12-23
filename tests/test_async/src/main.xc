#include <platform.h>
#include "xuh.h"

void check_async(chanend c_out[3], chanend c_in[3]);

static void busy(void)
{
    while (1) asm volatile("nop");
}

int main(void)
{
    chan c_out[3], c_in[3];
    par {
        on tile[0]: XUH_Manager(c_out, 3, c_in, 3);
        on tile[0]: check_async(c_out, c_in);
        // The polling client stays runnable, so five more cores give 600/7 MIPS.
        on tile[0]: par (int i = 0; i < 5; i++) busy();
    }
    return 0;
}
