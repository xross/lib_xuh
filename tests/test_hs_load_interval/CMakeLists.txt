cmake_minimum_required(VERSION 3.21)
project(test_hs_load_interval)
set(XMOS_SANDBOX_DIR ${CMAKE_CURRENT_LIST_DIR}/../../..)
# test_hs_load with seven slots in each direction, of which five IN slots are
# interrupt endpoints with a service interval. The peer refuses their packets,
# so the slots sleep and the scheduler wakes them while the load runs.
set(APP_HW_TARGET test_xs3_600.xn)
set(APP_INCLUDES ../test_hs_load/src)
set(APP_C_SRCS ../test_hs_load/src/check.c)
set(APP_XC_SRCS ../test_hs_load/src/main.xc)
set(APP_DEPENDENT_MODULES lib_xuh)
# The host's assembly entry points use the single-issue calling convention.
set(APP_COMPILER_FLAGS -O3 -g -mno-dual-issue -DUSB_TILE=tile[0] -DXUD_CORE_CLOCK=600
    -DXUD_SIM_XSIM=1 -DXUH_SIM_CONNECT_DEBOUNCE_US=100 -DXUH_RESET_RECOVERY_TICKS=0
    -DSLOTS=7 -DINTERVAL_SLOTS=5)
if(DEFINED LOAD_THREADS)
    list(APPEND APP_COMPILER_FLAGS -DLOAD_THREADS=${LOAD_THREADS})
endif()
if(LOAD_CLIENT_FAST)
    list(APPEND APP_COMPILER_FLAGS -DLOAD_CLIENT_FAST=1)
endif()
set(APP_PCA_ENABLE ON)
XMOS_REGISTER_APP()
set_target_properties(${APP_BUILD_TARGETS} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
