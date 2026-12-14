# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.28.0)
find_package(Zephyr COMPONENTS unittest REQUIRED HINTS "$ENV{ZEPHYR_BASE}")
project(tester_notification_observation)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/run.py"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/btp.c"
  "${ZEPHYR_BASE}/subsys/bluetooth/host/att.c"
  "${ZEPHYR_BASE}/subsys/bluetooth/host/gatt.c"
  "${ZEPHYR_BASE}/subsys/bluetooth/host/att_fault.inc"
)
execute_process(
  COMMAND "${PYTHON_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run.py"
          --build-dir "${CMAKE_CURRENT_BINARY_DIR}" --extract-only
  COMMAND_ERROR_IS_FATAL ANY
)
target_compile_options(test_interface INTERFACE -include zephyr/ztest.h -O1)
target_compile_options(testbinary PRIVATE -ffunction-sections -fdata-sections)
if(NOT CMAKE_HOST_APPLE)
  target_link_options(testbinary PRIVATE -Wl,--gc-sections)
endif()
target_include_directories(testbinary PRIVATE
  "${CMAKE_CURRENT_BINARY_DIR}"
  "${ZEPHYR_BASE}/subsys/bluetooth/host"
  "${ZEPHYR_BASE}/subsys/bluetooth"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/btp"
  "${ZEPHYR_BASE}/tests/bluetooth/tester/src/audio/btp"
)
target_sources(testbinary PRIVATE
  main.c
  "${ZEPHYR_BASE}/lib/net_buf/buf_simple.c"
  "${ZEPHYR_BASE}/subsys/bluetooth/common/addr.c"
  "${ZEPHYR_BASE}/subsys/bluetooth/host/uuid.c"
)
