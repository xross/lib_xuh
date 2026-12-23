/* Packet lengths, each sent and then received; also read by test_hs_load.py.
 * With seven threads issuing, the time from a tick to the thread's turn repeats
 * every seven ticks, so there are at least seven of each kind. */
#define LOAD_LENGTHS 512, 512, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77
