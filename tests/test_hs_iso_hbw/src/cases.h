#ifndef CASES_H_
#define CASES_H_

/* test_hs_iso_hbw.py reads these definitions. */

/* Bytes in one transaction of each endpoint: with three transactions, with
 * two, and with two of a size that is not a whole number of words */
#define SIZE_THREE 1024
#define SIZE_TWO 832
#define SIZE_ODD 514

/* Bytes in each OUT interval */
#define OUT_THREE 0, 1, 1024, 1025, 2047, 2048, 2049, 3071, 3072
#define OUT_TWO 832, 833, 1663, 1664
#define OUT_ODD 514, 515, 1026

/* The latest offsets from the start of frame, in 10 ns, of a timed OUT
 * interval of 2 * SIZE_TWO bytes and of a timed IN interval of three
 * transactions of SIZE_THREE bytes: see XUH_SubmitIsoAt() */
#define TIMED_OUT_LATEST 7272
#define TIMED_IN_LATEST 3756

/* IN intervals that are not timed: their number, and the wait before each
 * in 10 ns, which grows by the step */
#define SWEEP 14
#define SWEEP_FIRST_TICKS 2000
#define SWEEP_STEP_TICKS 900

#endif
