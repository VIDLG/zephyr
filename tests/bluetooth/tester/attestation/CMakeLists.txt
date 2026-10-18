# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.28.0)
find_package(Zephyr REQUIRED HINTS "$ENV{ZEPHYR_BASE}")
project(tester_attestation)

target_include_directories(app PRIVATE
  "${ZEPHYR_BASE}/subsys/bluetooth/host"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/btp"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/audio/btp"
)
target_sources(app PRIVATE
  src/main.c
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/btp_blehub_attestation.c"
)
