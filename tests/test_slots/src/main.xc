#include <platform.h>
#include "xuh.h"

#ifndef SLOTS
#define SLOTS 4
#endif

void init(chanend c_out[SLOTS], chanend c_in[SLOTS], unsigned &refused, unsigned &last_out, unsigned &last_in);
void refused_client(unsigned refused);
void check_slots(unsigned last_out, unsigned last_in);

int main(void)
{
    chan c_out[SLOTS], c_in[SLOTS];
    par {
        on tile[0]: XUH_Manager(c_out, SLOTS, c_in, SLOTS);
        on tile[0]: {
            unsigned refused, last_out, last_in;
            init(c_out, c_in, refused, last_out, last_in);
            par {
                refused_client(refused);
                check_slots(last_out, last_in);
            }
        }
    }
    return 0;
}
