#include <platform.h>
#include "xuh.h"

void check_iso(chanend c_out[2], chanend c_in[2]);

static void busy(void)
{
    while (1) asm volatile("nop");
}

int main(void)
{
    chan c_out[2], c_in[2];
    par
    {
        on tile[0]: XUH_Manager(c_out, 2, c_in, 2);
        on tile[0]: check_iso(c_out, c_in);
        on tile[0]: par (int i = 0; i < 6; i++) busy();
    }
    return 0;
}
