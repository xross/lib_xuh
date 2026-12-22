#include <platform.h>
#include "xuh.h"

void check_in_transfer_wait(chanend c_out[1], chanend c_in[3]);

int main(void)
{
    chan c_out[1], c_in[3];
    par {
        on tile[0]: XUH_Manager(c_out, 1, c_in, 3);
        on tile[0]: check_in_transfer_wait(c_out, c_in);
    }
    return 0;
}
