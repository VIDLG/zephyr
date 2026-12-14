# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.28.0)
if(BOARD STREQUAL "unit_testing")
  if(NOT DEFINED CONF_FILE)
    set(CONF_FILE "unit.conf")
  endif()
  find_package(Zephyr COMPONENTS unittest REQUIRED HINTS "$ENV{ZEPHYR_BASE}")
  target_compile_options(test_interface INTERFACE -include zephyr/ztest.h)
  set(attestation_target testbinary)
else()
  find_package(Zephyr REQUIRED HINTS "$ENV{ZEPHYR_BASE}")
  set(attestation_target app)
endif()
project(tester_attestation)

target_include_directories(${attestation_target} PRIVATE
  "${ZEPHYR_BASE}/subsys/bluetooth/host"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/btp"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/audio/btp"
)
target_sources(${attestation_target} PRIVATE
  src/main.c
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/btp_fixture_attestation.c"
)
