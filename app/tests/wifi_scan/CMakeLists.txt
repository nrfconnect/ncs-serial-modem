# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
#
# Copyright (c) 2026 Nordic Semiconductor ASA

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(wifi_scan)

target_sources(app PRIVATE src/main.c ../../src/sm_wifi_scan.c ../../src/sm_at_wifi.c)
# sm_defines.h bases its AT return sentinels on __ELASTERROR. The firmware's picolibc errno.h
# defines it as 2000, but the native_sim C library does not.
target_compile_options(app PRIVATE -D__ELASTERROR=2000)
target_include_directories(app BEFORE PRIVATE
  include
  ../at_commands/include
  ../../src
  ${ZEPHYR_NRFXLIB_MODULE_DIR}/nrf_modem/include
)
