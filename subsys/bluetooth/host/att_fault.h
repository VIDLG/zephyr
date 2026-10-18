/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors */
/* SPDX-License-Identifier: Apache-2.0 */

#ifndef ZEPHYR_SUBSYS_BLUETOOTH_HOST_ATT_FAULT_H_
#define ZEPHYR_SUBSYS_BLUETOOTH_HOST_ATT_FAULT_H_

#include <zephyr/bluetooth/conn.h>
#include <zephyr/types.h>

#if defined(CONFIG_BT_TESTING_ATT_FAULT)
#define BT_ATT_FAULT_VALUE_MAX 20U
#define BT_ATT_FAULT_TICKET_SIZE 55U

/* All callbacks execute on the Bluetooth RX owner; none may wait for UART. */
struct bt_att_fault_target {
	bool (*snapshot)(struct bt_conn *conn, uint16_t handle, uint8_t operation,
			 uint8_t *value, uint8_t *length);
	uint8_t (*evidence_pending)(void);
};

typedef uint8_t (*bt_att_fault_control_t)(const void *cmd, uint16_t cmd_len,
					void *rsp, uint16_t *rsp_len);

/* Bounded, copied command handoff. A timed-out command cannot execute later. */
uint8_t bt_att_fault_call(bt_att_fault_control_t control, const void *cmd,
			 uint16_t cmd_len, void *rsp, uint16_t *rsp_len);
void bt_att_fault_register(const struct bt_att_fault_target *target);
bool bt_att_fault_busy(void);
void bt_att_fault_database_changed(void);
void bt_att_fault_evidence_failed(void);
void bt_att_fault_evidence_drained(void);
uint8_t bt_att_fault_command(uint8_t opcode, const void *cmd, uint16_t cmd_len,
			    void *rsp, uint16_t *rsp_len);

#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION)
void bt_att_fault_test_pause(bool pause);
void bt_att_fault_test_stall_disconnect(bool stall);
void bt_att_fault_test_fail_disconnect_alloc(bool fail);
uint32_t bt_att_fault_test_rx_count(void);
uint32_t bt_att_fault_test_response_count(void);
#endif

/* Internal ATT integration, not available in a hook-disabled host. */
struct bt_att_chan;
struct bt_att;

#endif

#endif /* ZEPHYR_SUBSYS_BLUETOOTH_HOST_ATT_FAULT_H_ */
