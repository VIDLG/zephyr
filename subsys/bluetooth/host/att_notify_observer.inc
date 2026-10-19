/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors */
/* SPDX-License-Identifier: Apache-2.0 */

BUILD_ASSERT(IS_ENABLED(CONFIG_BT_TESTING));
BUILD_ASSERT(!IS_ENABLED(CONFIG_BT_EATT));

static const struct bt_att_test_notify_observer *notify_observer;
static struct k_spinlock notify_scope_lock;
static k_tid_t notify_scope_thread;
static uint32_t notify_scope_cookie;
/* TX groups outlive host buffers. Both group and update tokens are boot-unique integers. */
static struct k_spinlock notify_group_lock;
static uint32_t notify_pdu_sequence;
static struct bt_att_test_notify_trace notify_groups[BT_ATT_TEST_NOTIFY_GROUPS];

void bt_att_test_notify_register(const struct bt_att_test_notify_observer *observer)
{
	__ASSERT_NO_MSG(notify_observer == NULL || notify_observer == observer);
	notify_observer = observer;
}

void bt_att_test_notify_scope(uint32_t cookie)
{
	k_spinlock_key_t key = k_spin_lock(&notify_scope_lock);

	notify_scope_cookie = cookie;
	notify_scope_thread = cookie != 0U ? k_current_get() : NULL;
	k_spin_unlock(&notify_scope_lock, key);
}

static void att_test_notify_event(uint32_t cookie, enum bt_att_test_notify_event event, int err)
{
	if (notify_observer != NULL) {
		notify_observer->event(cookie, event, err);
	}
}

static void att_test_notify_fanout(const struct bt_att_test_notify_trace *trace,
				 enum bt_att_test_notify_event event, int err)
{
	for (uint8_t i = 0U; i < trace->count; i++) {
		att_test_notify_event(trace->cookies[i], event, err);
	}
}

void bt_att_test_notify_append(struct net_buf *buf, uint16_t handle, const uint8_t *value,
			       uint16_t length, bool batched)
{
	struct bt_att_test_notify_trace *trace = &att_get_tx_meta_data(buf)->notify_trace;
	uint32_t cookie = 0U;
	k_spinlock_key_t key = k_spin_lock(&notify_scope_lock);

	if (notify_scope_thread == k_current_get()) {
		cookie = notify_scope_cookie;
		/* Only this append can claim the lexical update, never an earlier buffer's flush. */
		notify_scope_cookie = 0U;
	}
	k_spin_unlock(&notify_scope_lock, key);
	trace->entries++;
	if (cookie == 0U || notify_observer == NULL) {
		return;
	}
	/* The binding observes the bytes just copied by the real GATT builder. */
	notify_observer->bound(cookie, handle, value, length, trace->entries, batched);
	if (trace->count == BT_ATT_TEST_NOTIFY_COOKIES) {
		trace->partial = true;
		att_test_notify_event(cookie, BT_ATT_TEST_NOTIFY_LOST, BT_ATT_TEST_NOTIFY_VECTOR_LOSS);
		return;
	}
	trace->cookies[trace->count++] = cookie;
}

static struct bt_att_test_notify_trace att_test_notify_pdu(struct net_buf *buf)
{
	struct bt_att_test_notify_trace *trace = &att_get_tx_meta_data(buf)->notify_trace;
	k_spinlock_key_t key;

	if (trace->count == 0U) {
		return *trace;
	}
	key = k_spin_lock(&notify_group_lock);
	if (notify_pdu_sequence != UINT32_MAX) {
		trace->sequence = ++notify_pdu_sequence;
	}
	k_spin_unlock(&notify_group_lock, key);
	if (trace->sequence == 0U) {
		att_test_notify_fanout(trace, BT_ATT_TEST_NOTIFY_LOST, BT_ATT_TEST_NOTIFY_TOKEN_LOSS);
	}
	for (uint8_t i = 0U; i < trace->count; i++) {
		notify_observer->pdu(trace->cookies[i], trace, buf->data[0]);
	}
	return *trace;
}

static void att_test_notify_tx(struct bt_conn *conn, void *user_data, int err)
{
	uint32_t sequence = POINTER_TO_UINT(user_data);
	struct bt_att_test_notify_trace trace = {0};
	struct bt_att_test_notify_trace *group =
		&notify_groups[(sequence - 1U) % BT_ATT_TEST_NOTIFY_GROUPS];
	k_spinlock_key_t key = k_spin_lock(&notify_group_lock);

	ARG_UNUSED(conn);
	if (sequence != 0U && group->sequence == sequence) {
		trace = *group;
		memset(group, 0, sizeof(*group));
	}
	k_spin_unlock(&notify_group_lock, key);
	if (trace.count == 0U) {
		/* No recycled native metadata or current-owner receipt can be consulted here. */
		att_test_notify_event(0U, BT_ATT_TEST_NOTIFY_TX, err);
	} else {
		att_test_notify_fanout(&trace, BT_ATT_TEST_NOTIFY_TX, err);
	}
}

static int att_test_notify_send(struct bt_l2cap_le_chan *chan, struct net_buf *buf)
{
	/* Copy before submission: a synchronous callback/release can retire the buffer. */
	struct bt_att_test_notify_trace trace = att_get_tx_meta_data(buf)->notify_trace;
	struct bt_att_test_notify_trace evicted = {0};
	struct bt_att_test_notify_trace *group;
	k_spinlock_key_t key;
	int err;

	if (trace.count == 0U) {
		return bt_l2cap_send_pdu(chan, buf, NULL, NULL);
	}
	att_test_notify_fanout(&trace, BT_ATT_TEST_NOTIFY_SUBMIT, 0);
	if (trace.sequence == 0U) {
		/* Observation exhaustion must not reject, split or delay the BLE PDU. */
		err = bt_l2cap_send_pdu(chan, buf, NULL, NULL);
	} else {
		group = &notify_groups[(trace.sequence - 1U) % BT_ATT_TEST_NOTIFY_GROUPS];
		key = k_spin_lock(&notify_group_lock);
		evicted = *group;
		*group = trace;
		k_spin_unlock(&notify_group_lock, key);
		att_test_notify_fanout(&evicted, BT_ATT_TEST_NOTIFY_LOST,
				       BT_ATT_TEST_NOTIFY_GROUP_LOSS);
		err = bt_l2cap_send_pdu(chan, buf, att_test_notify_tx,
					UINT_TO_POINTER(trace.sequence));
		if (err != 0) {
			/* Failed submission retains the PDU; there is no TX callback to wait for. */
			key = k_spin_lock(&notify_group_lock);
			if (group->sequence == trace.sequence) {
				memset(group, 0, sizeof(*group));
			}
			k_spin_unlock(&notify_group_lock, key);
		}
	}
	att_test_notify_fanout(&trace, BT_ATT_TEST_NOTIFY_SUBMIT_RESULT, err);
	return err;
}
