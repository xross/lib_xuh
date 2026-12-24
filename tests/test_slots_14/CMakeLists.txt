cmake_minimum_required(VERSION 3.21)
project(test_slots_14)
set(XMOS_SANDBOX_DIR ${CMAKE_CURRENT_LIST_DIR}/../../..)
# test_slots with seven slots in each direction. A tile has 32 channel ends
# and each slot uses two, so 15 slots is the most that can be connected.
set(APP_HW_TARGET test_xs3_600.xn)
set(APP_C_SRCS ../test_slots/src/check.c)
set(APP_XC_SRCS ../test_slots/src/main.xc)
set(APP_DEPENDENT_MODULES lib_xuh)
# The host's assembly entry points use the single-issue calling convention.
# Simulator-only timing: short connection debounce, chirp wait and reset, and a
# recovery period of 1 ms, which test_slots.py checks, so that the run stays
# short. The chirp wait must span the high-speed peer's 1.2 ms from its first
# chirp to its second, 1 ms of which the host spends in idle.
set(APP_COMPILER_FLAGS -O3 -g -mno-dual-issue -DUSB_TILE=tile[0] -DXUD_CORE_CLOCK=600
    -DXUD_SIM_XSIM=1 -DXUH_SIM_CONNECT_DEBOUNCE_US=100
    -DXUH_CHIRP_WAIT_TICKS=40000 -DXUH_FS_RESET_TICKS=4000 -DXUH_RESET_RECOVERY_TICKS=8
    -DSLOTS=7)
set(APP_PCA_ENABLE ON)
XMOS_REGISTER_APP()
set_target_properties(${APP_BUILD_TARGETS} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
