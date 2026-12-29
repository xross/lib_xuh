cmake_minimum_required(VERSION 3.21)
project(test_hub_find)
set(XMOS_SANDBOX_DIR ${CMAKE_CURRENT_LIST_DIR}/../../..)
set(APP_HW_TARGET test_xs3_600.xn)
set(APP_DEPENDENT_MODULES lib_xuh)
# The host's assembly entry points use the single-issue calling convention.
# Simulator-only timing: short connection debounce, chirp wait and reset, and
# no SOF-only recovery period, so that the run stays short and the first SOF
# is tick 0. The chirp wait must span the high-speed peer's 1.2 ms from its
# first chirp to its second.
set(APP_COMPILER_FLAGS -O3 -g -mno-dual-issue -DUSB_TILE=tile[0] -DXUD_CORE_CLOCK=600
    -DXUD_SIM_XSIM=1 -DXUH_SIM_CONNECT_DEBOUNCE_US=100
    -DXUH_CHIRP_WAIT_TICKS=40000 -DXUH_FS_RESET_TICKS=4000 -DXUH_RESET_RECOVERY_TICKS=0 -DXUH_ATTACH_SETTLE_TICKS=10000
    -DXUH_HUB_CONNECT_TICKS=2000 -DXUH_HUB_RESET_POLL_TICKS=5000 -DXUH_HUB_RESET_RECOVERY_TICKS=2000)
set(APP_PCA_ENABLE ON)
XMOS_REGISTER_APP()
set_target_properties(${APP_BUILD_TARGETS} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
