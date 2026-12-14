/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors */
/* SPDX-License-Identifier: Apache-2.0 */

/* The ring contains wire bytes, not borrowed pointers. Only metadata is locked; never BLE calls. */
BUILD_ASSERT(sizeof(struct btp_notify_observation_record) == BTP_NOTIFY_OBSERVATION_RECORD_SIZE);
BUILD_ASSERT(sizeof(struct btp_notify_observation_query_rp) == BTP_NOTIFY_OBSERVATION_QUERY_SIZE);
BUILD_ASSERT(sizeof(struct btp_notify_observation_configure_cmd) ==
	     BTP_NOTIFY_OBSERVATION_CONFIGURE_SIZE);
BUILD_ASSERT(sizeof(struct btp_notify_observation_read_cmd) ==
	     BTP_NOTIFY_OBSERVATION_READ_COMMAND_SIZE);
BUILD_ASSERT(BT_ATT_TEST_NOTIFY_VECTOR_LOSS == BTP_NO_LOSS_VECTOR);
BUILD_ASSERT(BT_ATT_TEST_NOTIFY_GROUP_LOSS == BTP_NO_LOSS_GROUP);
BUILD_ASSERT(BT_ATT_TEST_NOTIFY_TOKEN_LOSS == BTP_NO_LOSS_PDU_TOKEN);
BUILD_ASSERT(sizeof(struct btp_notify_observation_record) + 2U <= BTP_DATA_MAX_SIZE);
BUILD_ASSERT(sizeof(struct btp_notify_observation_query_rp) <= BTP_DATA_MAX_SIZE);
BUILD_ASSERT(sizeof(uintptr_t) >= sizeof(uint32_t));

static struct {
	struct k_spinlock lock;
	bool enabled;
	bool owned;
	uint8_t owner[16];
	uint32_t owner_generation;
	uint16_t flags;
	uint8_t trace_loss;
	uint32_t sequence;
	uint32_t counters[BTP_NO_COUNTER_COUNT];
	struct btp_notify_observation_record records[BTP_NOTIFY_OBSERVATION_CAPACITY];
} notify_capture;

static void notify_count(uint32_t *counter)
{
	if (*counter == UINT32_MAX) {
		notify_capture.flags |= BTP_NO_COUNTER_SATURATED | BTP_NO_HISTORY_INCOMPLETE;
	} else {
		(*counter)++;
	}
}

static void notify_wire_count(uint8_t counter[4])
{
	uint32_t count = sys_get_le32(counter);

	notify_count(&count);
	sys_put_le32(count, counter);
}

static void notify_flag(struct btp_notify_observation_record *r, uint32_t flags)
{
	sys_put_le32(sys_get_le32(r->flags) | flags, r->flags);
}

static void notify_time(struct btp_notify_observation_record *r,
			enum btp_notify_observation_time time)
{
	sys_put_le64(k_uptime_get(), r->times[time]);
}

static struct btp_notify_observation_record *notify_find(uint32_t cookie)
{
	struct btp_notify_observation_record *r =
		&notify_capture.records[(cookie - 1U) % BTP_NOTIFY_OBSERVATION_CAPACITY];

	return cookie != 0U && sys_get_le32(r->sequence) == cookie ? r : NULL;
}

static uint32_t notify_observation_begin(struct bt_gatt_attr *attr, struct set_value *data)
{
	struct bt_att_fault_identity identity;
	struct btp_notify_observation_record *r;
	k_spinlock_key_t key;
	uint32_t cookie;
	int i;

	/* Identity is copied on the existing RX owner, outside the metadata lock. */
	if (!bt_att_fault_identity_get(&identity)) {
		return 0U;
	}
	key = k_spin_lock(&notify_capture.lock);
	if (!notify_capture.enabled) {
		k_spin_unlock(&notify_capture.lock, key);
		return 0U;
	}
	if (notify_capture.sequence == UINT32_MAX) {
		notify_capture.flags |= BTP_NO_EXHAUSTED | BTP_NO_HISTORY_INCOMPLETE;
		notify_count(&notify_capture.counters[BTP_NO_OMITTED]);
		k_spin_unlock(&notify_capture.lock, key);
		return 0U;
	}
	cookie = ++notify_capture.sequence;
	r = &notify_capture.records[(cookie - 1U) % BTP_NOTIFY_OBSERVATION_CAPACITY];
	if (sys_get_le32(r->sequence) != 0U) {
		notify_capture.flags |= BTP_NO_EVICTED | BTP_NO_HISTORY_INCOMPLETE;
		notify_count(&notify_capture.counters[BTP_NO_EVICTIONS]);
	}
	memset(r, 0, sizeof(*r));
	memcpy(r->boot, identity.boot, sizeof(r->boot));
	memcpy(r->owner, notify_capture.owner, sizeof(r->owner));
	sys_put_le32(notify_capture.owner_generation, r->owner_generation);
	sys_put_le32(cookie, r->sequence);
	sys_put_le32(identity.connection_epoch, r->connection_epoch);
	sys_put_le32(identity.bearer_epoch, r->bearer_epoch);
	sys_put_le32(identity.database_epoch, r->database_epoch);
	r->live_local_id = identity.local_id;
	r->live_peer_present = identity.peer_present;
	memcpy(r->live_peer, identity.peer, sizeof(r->live_peer));
	sys_put_le16(attr->handle, r->value_handle);
	sys_put_le16(data->len, r->value_length);
	r->copied_length = MIN(data->len, sizeof(r->value));
	memcpy(r->value, data->value, r->copied_length);
	if (data->len > sizeof(r->value)) {
		notify_flag(r, BTP_NO_TRUNCATED | BTP_NO_INCOMPLETE);
		notify_capture.flags |= BTP_NO_HISTORY_INCOMPLETE;
	}
	r->decision = BTP_NO_STORAGE_FAILED;
	i = ccc_find_by_attr(attr->handle - 1U);
	if (i >= 0) {
		const struct bt_gatt_attr *ccc_attr = ccc_values[i].ccc;

		r->ccc_flags |= BTP_NO_ASSOCIATION;
		r->cached_ccc = ccc_values[i].value;
		if (ccc_attr != NULL && ccc_attr->write == bt_gatt_attr_write_ccc &&
		    ccc_attr->user_data != NULL) {
			const struct bt_gatt_ccc_managed_user_data *managed = ccc_attr->user_data;

			r->ccc_flags |= BTP_NO_MANAGED_VALID;
			sys_put_le16(managed->value, r->aggregate_ccc);
		}
	}
	if (attr->user_data != NULL &&
	    tester_test_bit(((struct gatt_value *)attr->user_data)->flags, GATT_VALUE_CCC_FLAG)) {
		r->ccc_flags |= BTP_NO_CCC_FLAG;
	}
	notify_time(r, BTP_NO_BEGIN_TIME);
	notify_count(&notify_capture.counters[BTP_NO_RECORDS]);
	k_spin_unlock(&notify_capture.lock, key);
	return cookie;
}

static void notify_observation_updated(uint32_t cookie)
{
	k_spinlock_key_t key = k_spin_lock(&notify_capture.lock);
	struct btp_notify_observation_record *r = notify_find(cookie);

	if (r != NULL) {
		notify_flag(r, BTP_NO_UPDATED);
		notify_time(r, BTP_NO_UPDATE_TIME);
		r->decision = (r->ccc_flags & BTP_NO_CCC_FLAG) == 0U ? BTP_NO_NO_CCC_FLAG :
			      (r->ccc_flags & BTP_NO_ASSOCIATION) == 0U ? BTP_NO_NO_ASSOCIATION :
			      r->cached_ccc == 0U ? BTP_NO_CCC_ZERO : BTP_NO_UNSUPPORTED_CCC;
		notify_count(&notify_capture.counters[BTP_NO_UPDATES]);
	}
	k_spin_unlock(&notify_capture.lock, key);
}

static void notify_observation_selected(uint32_t cookie, const struct bt_gatt_attr *attr,
					struct bt_conn *conn, size_t count, int err)
{
	struct bt_conn_info info;
	bool selected = cookie != 0U && conn != NULL && err == 0 &&
			bt_conn_get_info(conn, &info) == 0;
	k_spinlock_key_t key = k_spin_lock(&notify_capture.lock);
	struct btp_notify_observation_record *r = notify_find(cookie);

	if (r != NULL) {
		int i = ccc_find_by_attr(attr->handle - 1U);

		r->ccc_flags |= BTP_NO_COUNT_VALID;
		r->subscriber_count = MIN(count, UINT8_MAX);
		sys_put_le32((uint32_t)err, r->selection_errno);
		r->decision = err == 0 ? BTP_NO_NOTIFY_SELECTED : BTP_NO_SELECTION_FAILED;
		if (selected) {
			r->ccc_flags |= BTP_NO_SELECTED_PEER;
			r->selected_local_id = info.id;
			memcpy(r->selected_peer, bt_conn_get_dst(conn), sizeof(r->selected_peer));
			if (!r->live_peer_present || r->live_local_id != info.id ||
			    memcmp(r->live_peer, r->selected_peer, sizeof(r->live_peer)) != 0) {
				notify_flag(r, BTP_NO_INCOMPLETE);
				notify_capture.flags |= BTP_NO_HISTORY_INCOMPLETE;
			}
			if (i >= 0 && (r->ccc_flags & BTP_NO_MANAGED_VALID) != 0U) {
				const struct bt_gatt_ccc_managed_user_data *managed =
					ccc_values[i].ccc->user_data;
				uint16_t value = 0U;

				for (size_t j = 0U; j < ARRAY_SIZE(managed->cfg); j++) {
					if (managed->cfg[j].id == info.id &&
					    bt_addr_le_eq(&managed->cfg[j].peer,
							  bt_conn_get_dst(conn))) {
						value = managed->cfg[j].value;
					}
				}
				r->ccc_flags |= BTP_NO_PER_PEER_VALID;
				sys_put_le16(value, r->per_peer_ccc);
			}
		} else if (err == 0) {
			notify_flag(r, BTP_NO_INCOMPLETE);
			notify_capture.flags |= BTP_NO_HISTORY_INCOMPLETE;
		}
	}
	k_spin_unlock(&notify_capture.lock, key);
}

static void notify_observation_call(uint32_t cookie, bool returning, int err)
{
	k_spinlock_key_t key = k_spin_lock(&notify_capture.lock);
	struct btp_notify_observation_record *r = notify_find(cookie);

	if (r != NULL) {
		if (returning) {
			notify_flag(r, BTP_NO_API_RETURNED);
			notify_time(r, BTP_NO_RETURN_TIME);
			sys_put_le32((uint32_t)err, r->api_errno);
			notify_count(&notify_capture.counters[err == 0 ? BTP_NO_API_OK :
								      BTP_NO_API_ERRORS]);
		} else {
			notify_flag(r, BTP_NO_API_CALLED);
			notify_time(r, BTP_NO_CALL_TIME);
			notify_count(&notify_capture.counters[BTP_NO_CALLS]);
		}
	}
	k_spin_unlock(&notify_capture.lock, key);
}

static void notify_observation_finish(uint32_t cookie, bool other_mode)
{
	k_spinlock_key_t key = k_spin_lock(&notify_capture.lock);
	struct btp_notify_observation_record *r = notify_find(cookie);

	if (r != NULL) {
		if (other_mode) {
			r->decision = BTP_NO_OTHER_MODE;
		}
		if ((sys_get_le32(r->flags) & BTP_NO_API_CALLED) == 0U) {
			notify_count(&notify_capture.counters[BTP_NO_UPDATE_ONLY]);
		}
	}
	k_spin_unlock(&notify_capture.lock, key);
}

static void notify_observation_loss_state(uint8_t reason)
{
	notify_capture.trace_loss |= reason;
	notify_capture.flags |= BTP_NO_TRACE_LOSS | BTP_NO_HISTORY_INCOMPLETE;
	if ((reason & BT_ATT_TEST_NOTIFY_TOKEN_LOSS) != 0U) {
		notify_capture.flags |= BTP_NO_PDU_EXHAUSTED;
	}
	notify_count(&notify_capture.counters[BTP_NO_TRACE_LOSSES]);
}

static void notify_observation_loss(struct btp_notify_observation_record *r, uint8_t reason)
{
	notify_flag(r, BTP_NO_TRACE_LOST | BTP_NO_INCOMPLETE);
	r->trace_loss |= reason;
	notify_observation_loss_state(reason);
}

static void notify_observation_bound(uint32_t cookie, uint16_t handle, const uint8_t *value,
				      uint16_t length, uint16_t entry, bool batched)
{
	k_spinlock_key_t key = k_spin_lock(&notify_capture.lock);
	struct btp_notify_observation_record *r = notify_find(cookie);

	if (r == NULL) {
		notify_count(&notify_capture.counters[BTP_NO_UNMATCHED]);
		notify_capture.flags |= BTP_NO_HISTORY_INCOMPLETE;
	} else {
		notify_flag(r, BTP_NO_BOUND | (batched ? BTP_NO_BATCH_APPEND : 0U));
		notify_time(r, BTP_NO_BIND_TIME);
		sys_put_le16(entry, r->entry_index);
		notify_count(&notify_capture.counters[BTP_NO_BINDINGS]);
		if (handle != sys_get_le16(r->value_handle) ||
		    length != sys_get_le16(r->value_length) ||
		    memcmp(value, r->value, r->copied_length) != 0) {
			notify_flag(r, BTP_NO_PDU_MISMATCH | BTP_NO_INCOMPLETE);
			notify_capture.flags |= BTP_NO_HISTORY_INCOMPLETE;
		}
	}
	k_spin_unlock(&notify_capture.lock, key);
}

static void notify_observation_pdu(uint32_t cookie, const struct bt_att_test_notify_trace *trace,
				    uint8_t opcode)
{
	k_spinlock_key_t key = k_spin_lock(&notify_capture.lock);
	struct btp_notify_observation_record *r = notify_find(cookie);

	if (r == NULL) {
		notify_count(&notify_capture.counters[BTP_NO_UNMATCHED]);
		notify_capture.flags |= BTP_NO_HISTORY_INCOMPLETE;
	} else {
		if ((sys_get_le32(r->flags) & BTP_NO_PDU_SEEN) != 0U) {
			notify_flag(r, BTP_NO_INCOMPLETE);
			notify_capture.flags |= BTP_NO_HISTORY_INCOMPLETE;
		}
		notify_flag(r, BTP_NO_PDU_SEEN);
		notify_time(r, BTP_NO_PDU_TIME);
		sys_put_le32(trace->sequence, r->pdu_sequence);
		sys_put_le16(trace->entries, r->pdu_entries);
		r->pdu_tracked = trace->count;
		r->pdu_opcode = opcode;
		notify_count(&notify_capture.counters[BTP_NO_PDUS]);
		if (trace->partial) {
			notify_observation_loss(r, BT_ATT_TEST_NOTIFY_VECTOR_LOSS);
		}
	}
	k_spin_unlock(&notify_capture.lock, key);
}

static void notify_observation_event(uint32_t cookie, enum bt_att_test_notify_event event, int err)
{
	k_spinlock_key_t key = k_spin_lock(&notify_capture.lock);
	struct btp_notify_observation_record *r = notify_find(cookie);

	if (r == NULL) {
		if (event == BT_ATT_TEST_NOTIFY_LOST) {
			notify_observation_loss_state((uint8_t)err);
		}
		notify_count(&notify_capture.counters[BTP_NO_UNMATCHED]);
		notify_capture.flags |= BTP_NO_HISTORY_INCOMPLETE;
		goto out;
	}
	switch (event) {
	case BT_ATT_TEST_NOTIFY_LOST:
		notify_observation_loss(r, (uint8_t)err);
		break;
	case BT_ATT_TEST_NOTIFY_QUEUED:
		notify_flag(r, BTP_NO_ATT_QUEUED);
		notify_time(r, BTP_NO_QUEUE_TIME);
		notify_count(&notify_capture.counters[BTP_NO_QUEUED]);
		break;
	case BT_ATT_TEST_NOTIFY_REJECTED:
		notify_flag(r, BTP_NO_ATT_REJECTED);
		sys_put_le32((uint32_t)err, r->att_errno);
		notify_count(&notify_capture.counters[BTP_NO_ATT_ERRORS]);
		break;
	case BT_ATT_TEST_NOTIFY_SUBMIT:
		notify_time(r, BTP_NO_SUBMIT_TIME);
		notify_wire_count(r->submit_attempts);
		notify_count(&notify_capture.counters[BTP_NO_SUBMIT_ATTEMPTS]);
		break;
	case BT_ATT_TEST_NOTIFY_RETRY:
		notify_wire_count(r->queue_retries);
		notify_time(r, BTP_NO_RETRY_TIME);
		sys_put_le32((uint32_t)err, r->queue_errno);
		notify_count(&notify_capture.counters[BTP_NO_QUEUE_RETRIES]);
		break;
	case BT_ATT_TEST_NOTIFY_SUBMIT_RESULT:
		notify_flag(r, BTP_NO_SUBMIT_RETURNED);
		sys_put_le32((uint32_t)err, r->submit_errno);
		if (err == 0) {
			notify_wire_count(r->submit_admitted);
		}
		notify_count(&notify_capture.counters[err == 0 ? BTP_NO_SUBMIT_OK :
							      BTP_NO_SUBMIT_ERRORS]);
		break;
	case BT_ATT_TEST_NOTIFY_TX:
		if (sys_get_le32(r->tx_callbacks) != 0U) {
			notify_flag(r, BTP_NO_INCOMPLETE);
			notify_capture.flags |= BTP_NO_HISTORY_INCOMPLETE;
		}
		notify_flag(r, BTP_NO_TX_CALLBACK);
		notify_time(r, BTP_NO_TX_TIME);
		sys_put_le32((uint32_t)err, r->tx_errno);
		notify_wire_count(r->tx_callbacks);
		notify_count(&notify_capture.counters[err == 0 ? BTP_NO_TX_OK : BTP_NO_TX_ERRORS]);
		break;
	case BT_ATT_TEST_NOTIFY_RELEASE:
		notify_flag(r, BTP_NO_BUFFER_RELEASED);
		notify_time(r, BTP_NO_RELEASE_TIME);
		sys_put_le32((uint32_t)err, r->buffer_errno);
		notify_count(&notify_capture.counters[BTP_NO_RELEASES]);
		break;
	}
 out:
	k_spin_unlock(&notify_capture.lock, key);
}

static void notify_observation_disconnected(void)
{
	struct bt_att_fault_identity identity;
	k_spinlock_key_t key;

	if (!bt_att_fault_identity_get(&identity) || !identity.peer_present) {
		return;
	}
	key = k_spin_lock(&notify_capture.lock);
	for (size_t i = 0U; i < ARRAY_SIZE(notify_capture.records); i++) {
		struct btp_notify_observation_record *r = &notify_capture.records[i];

		if (sys_get_le32(r->sequence) != 0U &&
		    sys_get_le32(r->connection_epoch) == identity.connection_epoch &&
		    sys_get_le32(r->bearer_epoch) == identity.bearer_epoch) {
			notify_flag(r, BTP_NO_DISCONNECTED);
			notify_time(r, BTP_NO_DISCONNECT_TIME);
		}
	}
	notify_count(&notify_capture.counters[BTP_NO_DISCONNECTS]);
	k_spin_unlock(&notify_capture.lock, key);
}

static const struct bt_att_test_notify_observer tester_notify_observer = {
	.event = notify_observation_event,
	.bound = notify_observation_bound,
	.pdu = notify_observation_pdu,
	.disconnected = notify_observation_disconnected,
};

static bool notify_command_valid(uint8_t opcode, uint16_t len)
{
	switch (opcode) {
	case BTP_NOTIFY_OBSERVATION_QUERY:
		return len == 1U;
	case BTP_NOTIFY_OBSERVATION_CONFIGURE:
		return len == sizeof(struct btp_notify_observation_configure_cmd);
	case BTP_NOTIFY_OBSERVATION_READ:
		return len == sizeof(struct btp_notify_observation_read_cmd);
	default:
		return false;
	}
}

uint8_t tester_notify_observation_command(uint8_t opcode, const void *command, uint16_t len,
					 void *response, uint16_t *rsp_len)
{
	const uint8_t *cmd = command;
	uint8_t *rsp = response;
	struct bt_att_fault_identity identity;
	struct btp_notify_observation_record *r;
	k_spinlock_key_t key;
	uint8_t result = BTP_NO_OK;
	bool ready = bt_att_fault_identity_get(&identity);

	*rsp_len = 2U;
	rsp[0] = BTP_NOTIFY_OBSERVATION_VERSION;
	key = k_spin_lock(&notify_capture.lock);
	if (len == 0U || cmd[0] != BTP_NOTIFY_OBSERVATION_VERSION) {
		result = BTP_NO_VERSION;
	} else if (!notify_command_valid(opcode, len)) {
		result = BTP_NO_INVALID;
	} else if (!ready) {
		result = BTP_NO_NOT_READY;
	} else if (opcode != BTP_NOTIFY_OBSERVATION_QUERY && memcmp(cmd + 1U, identity.boot,
								 sizeof(identity.boot)) != 0) {
		result = BTP_NO_BOOT_MISMATCH;
	} else if (opcode == BTP_NOTIFY_OBSERVATION_CONFIGURE) {
		const struct btp_notify_observation_configure_cmd *c = command;
		uint8_t nonzero = 0U;
		bool rotating = memcmp(c->owner, notify_capture.owner, sizeof(c->owner)) != 0;

		for (size_t i = 0U; i < sizeof(c->owner); i++) {
			nonzero |= c->owner[i];
		}
		if (c->enable > 1U || nonzero == 0U) {
			result = BTP_NO_INVALID;
		} else if (memcmp(c->expected_owner, notify_capture.owner,
				  sizeof(c->expected_owner)) != 0) {
			result = BTP_NO_OWNER_MISMATCH;
		} else if (sys_get_le32(c->expected_owner_generation) !=
			   notify_capture.owner_generation) {
			result = BTP_NO_STALE_OWNER;
		} else if (rotating && notify_capture.owned &&
			   (notify_capture.enabled || c->enable != 0U)) {
			result = BTP_NO_BUSY;
		} else if (rotating && notify_capture.owner_generation == UINT32_MAX) {
			result = BTP_NO_OWNER_EXHAUSTED;
		} else {
			if (rotating) {
				notify_capture.owner_generation++;
				if (notify_capture.owned) {
					notify_count(&notify_capture.counters[BTP_NO_OWNER_ROTATIONS]);
				}
			}
			memcpy(notify_capture.owner, c->owner, sizeof(notify_capture.owner));
			notify_capture.owned = true;
			notify_capture.enabled = c->enable != 0U;
		}
	} else if (opcode == BTP_NOTIFY_OBSERVATION_READ) {
		r = notify_find(sys_get_le32(cmd + 33U));
		if (r == NULL) {
			result = BTP_NO_NOT_FOUND;
		} else if (memcmp(cmd + 17U, r->owner, sizeof(r->owner)) != 0) {
			result = BTP_NO_OWNER_MISMATCH;
		} else {
			memcpy(rsp + 2U, r, sizeof(*r));
			*rsp_len += sizeof(*r);
		}
	}
	if (result == BTP_NO_OK && opcode != BTP_NOTIFY_OBSERVATION_READ) {
		struct btp_notify_observation_query_rp *q = response;
		uint32_t newest = notify_capture.sequence;
		uint32_t oldest = newest == 0U ? 0U : newest > BTP_NOTIFY_OBSERVATION_CAPACITY ?
				  newest - BTP_NOTIFY_OBSERVATION_CAPACITY + 1U : 1U;

		memset(q, 0, sizeof(*q));
		q->version = BTP_NOTIFY_OBSERVATION_VERSION;
		memcpy(q->boot, identity.boot, sizeof(q->boot));
		memcpy(q->owner, notify_capture.owner, sizeof(q->owner));
		sys_put_le32(notify_capture.owner_generation, q->owner_generation);
		q->enabled = notify_capture.enabled;
		q->capacity = BTP_NOTIFY_OBSERVATION_CAPACITY;
		q->value_max = BTP_NOTIFY_OBSERVATION_VALUE_MAX;
		q->profile = 1U;
#if defined(CONFIG_BT_GATT_NOTIFY_MULTIPLE)
		q->batch_flags |= BTP_NO_BATCH_COMPILED;
		sys_put_le16(CONFIG_BT_GATT_NOTIFY_MULTIPLE_FLUSH_MS, q->flush_ms);
		if (CONFIG_BT_GATT_NOTIFY_MULTIPLE_FLUSH_MS != 0) {
			q->batch_flags |= BTP_NO_AUTO_BATCHING;
			q->profile = 2U;
		}
#endif
		q->batch_flags |= identity.peer_present ? BTP_NO_LIVE_PEER : 0U;
		q->batch_flags |= identity.notify_batching ? BTP_NO_PEER_BATCHING : 0U;
		q->trace_capacity = BT_ATT_TEST_NOTIFY_COOKIES;
		q->tx_group_capacity = BT_ATT_TEST_NOTIFY_GROUPS;
		q->trace_loss = notify_capture.trace_loss;
		sys_put_le16(notify_capture.flags, q->state_flags);
		sys_put_le32(newest, q->last_sequence);
		sys_put_le32(oldest, q->oldest_sequence);
		sys_put_le32(newest, q->newest_sequence);
		q->count = MIN(newest, BTP_NOTIFY_OBSERVATION_CAPACITY);
		q->counter_count = BTP_NO_COUNTER_COUNT;
		for (size_t i = 0U; i < BTP_NO_COUNTER_COUNT; i++) {
			sys_put_le32(notify_capture.counters[i], q->counters[i]);
		}
		*rsp_len = sizeof(*q);
	}
	rsp[1] = result;
	k_spin_unlock(&notify_capture.lock, key);
	return BTP_STATUS_SUCCESS;
}
