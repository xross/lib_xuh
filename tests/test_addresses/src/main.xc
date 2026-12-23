#include <platform.h>
#include "xuh.h"

void check_addresses(chanend c_out[4], chanend c_in[4]);

int main(void)
{
    chan c_out[4], c_in[4];
    par {
        on tile[0]: XUH_Manager(c_out, 4, c_in, 4);
        on tile[0]: check_addresses(c_out, c_in);
    }
    return 0;
}
