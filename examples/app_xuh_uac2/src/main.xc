#include <platform.h>
#include "xuh.h"

void exercise(chanend c_out[2], chanend c_in[3]);

int main(void)
{
    chan c_out[2], c_in[3];
    par {
        on tile[1]: XUH_Manager(c_out, 2, c_in, 3);
        on tile[1]: exercise(c_out, c_in);
    }
    return 0;
}
