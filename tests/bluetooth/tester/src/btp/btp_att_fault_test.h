/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors */
/* SPDX-License-Identifier: Apache-2.0 */

#ifndef BTTESTER_ATT_FAULT_TEST_H_
#define BTTESTER_ATT_FAULT_TEST_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION) && defined(CONFIG_BTTESTER_ATT_FAULT)
/* Replaces only physical UART I/O. Dispatch, GATT callbacks, copied TX and
 * delayed command ownership remain the production Tester implementations.
 */
void tester_fault_test_init(void (*uart_sink)(const uint8_t *data, size_t len));
int tester_fault_test_command(uint8_t service, uint8_t opcode, const void *data, uint16_t len);
uint8_t tester_fault_test_available(void);
uint8_t tester_fault_test_tx_used(void);
void tester_fault_test_tx_pause(bool pause);
bool tester_fault_test_delayed(void);
#endif

#endif /* BTTESTER_ATT_FAULT_TEST_H_ */
