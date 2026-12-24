#include <platform.h>
#include "xuh.h"

void check_cancel(chanend c_out[3], chanend c_in[4]);

int main(void)
{
    chan c_out[3], c_in[4];
    par {
        on tile[0]: XUH_Manager(c_out, 3, c_in, 4);
        on tile[0]: check_cancel(c_out, c_in);
    }
    return 0;
}
