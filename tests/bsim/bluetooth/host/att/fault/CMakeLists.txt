# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.28.0)
find_package(Zephyr REQUIRED HINTS "$ENV{ZEPHYR_BASE}")
project(att_fault)

if(CONFIG_ARCH_POSIX)
  add_subdirectory("${ZEPHYR_BASE}/tests/bsim/babblekit" babblekit)
  target_link_libraries(app PRIVATE babblekit)
else()
  message(STATUS "ATT fault ARM compile/link check only; no BabbleSim execution")
endif()

target_include_directories(app PRIVATE
  "${ZEPHYR_BASE}/subsys/bluetooth/host"
  "${ZEPHYR_BASE}/subsys/bluetooth/mesh"
  "${ZEPHYR_BASE}/samples/bluetooth"
  "${ZEPHYR_BASE}/tests/bsim/babblekit/include"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/btp"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/audio/btp"
)
target_sources(app PRIVATE
  src/main.c
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/btp.c"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/btp_core.c"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/btp_gap.c"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/btp_fixture_attestation.c"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/btp_gatt.c"
)
