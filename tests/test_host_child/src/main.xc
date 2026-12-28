#include <platform.h>
#include "xuh.h"

void check_host_child(chanend c_out[3], chanend c_in[3]);

int main(void)
{
    chan c_out[3], c_in[3];
    par {
        on tile[0]: XUH_Manager(c_out, 3, c_in, 3);
        on tile[0]: check_host_child(c_out, c_in);
    }
    return 0;
}
