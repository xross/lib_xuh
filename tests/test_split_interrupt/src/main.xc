#include <platform.h>
#include "xuh.h"

void check_split_interrupt(chanend c_out[2], chanend c_in[3]);

int main(void)
{
    chan c_out[2], c_in[3];
    par {
        on tile[0]: XUH_Manager(c_out, 2, c_in, 3);
        on tile[0]: check_split_interrupt(c_out, c_in);
    }
    return 0;
}
