/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors */
/* SPDX-License-Identifier: Apache-2.0 */

#ifndef ZEPHYR_SUBSYS_BLUETOOTH_HOST_ATT_NOTIFY_OBSERVER_H_
#define ZEPHYR_SUBSYS_BLUETOOTH_HOST_ATT_NOTIFY_OBSERVER_H_

#include <zephyr/types.h>

#if defined(CONFIG_BT_TESTING_ATT_NOTIFY_OBSERVER)
#define BT_ATT_TEST_NOTIFY_COOKIES 8U
#define BT_ATT_TEST_NOTIFY_GROUPS 8U
#define BT_ATT_TEST_NOTIFY_VECTOR_LOSS 1U
#define BT_ATT_TEST_NOTIFY_GROUP_LOSS 2U
#define BT_ATT_TEST_NOTIFY_TOKEN_LOSS 4U
struct net_buf;
struct bt_conn;

/* Sideband only: no native pointers, GATT callback changes, or PDU bytes. */
struct bt_att_test_notify_trace {
	uint32_t cookies[BT_ATT_TEST_NOTIFY_COOKIES];
	uint32_t sequence;
	uint16_t entries;
	uint8_t count;
	bool partial;
};

enum bt_att_test_notify_event {
	BT_ATT_TEST_NOTIFY_QUEUED, BT_ATT_TEST_NOTIFY_REJECTED,
	BT_ATT_TEST_NOTIFY_SUBMIT, BT_ATT_TEST_NOTIFY_SUBMIT_RESULT,
	BT_ATT_TEST_NOTIFY_TX, BT_ATT_TEST_NOTIFY_RELEASE, BT_ATT_TEST_NOTIFY_RETRY,
	BT_ATT_TEST_NOTIFY_LOST,
};

/* Registered once for the boot. All data arguments are borrowed for the call only. */
struct bt_att_test_notify_observer {
	void (*event)(uint32_t cookie, enum bt_att_test_notify_event event, int err);
	void (*bound)(uint32_t cookie, uint16_t handle, const uint8_t *value, uint16_t length,
		      uint16_t entry, bool batched);
	void (*pdu)(uint32_t cookie, const struct bt_att_test_notify_trace *trace, uint8_t opcode);
	void (*disconnected)(void);
};

void bt_att_test_notify_register(const struct bt_att_test_notify_observer *observer);
/* RX-owner-only lexical scope around the unchanged bt_gatt_notify call. */
void bt_att_test_notify_scope(uint32_t cookie);
void bt_att_test_notify_append(struct net_buf *buf, uint16_t handle, const uint8_t *value,
			       uint16_t length, bool batched);
bool bt_gatt_test_notify_batching(struct bt_conn *conn);
#endif

#endif /* ZEPHYR_SUBSYS_BLUETOOTH_HOST_ATT_NOTIFY_OBSERVER_H_ */
