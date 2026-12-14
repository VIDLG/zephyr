/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors */
/* SPDX-License-Identifier: Apache-2.0 */

/* Included by att.c: the test engine must use the real private ATT paths. */
BUILD_ASSERT(CONFIG_BT_MAX_CONN == 1);
BUILD_ASSERT(!IS_ENABLED(CONFIG_BT_EATT));
BUILD_ASSERT(sizeof(bt_addr_le_t) == 7U);

#define FAULT_VERSION 2U
#define FAULT_MAX BT_ATT_FAULT_VALUE_MAX
#define FAULT_STATUS_MAX BT_ATT_FAULT_STATUS_MAX
#define FAULT_ARM_MAX 10000U
#define FAULT_HOLD_MAX 40000U
#define FAULT_RESOLUTION_MAX 2000U
#define FAULT_RETIRE_MAX 5000U
BUILD_ASSERT(FAULT_STATUS_MAX <= 1019U);
#define FAULT_CAPTURED BIT(0)
#define FAULT_CALLBACK BIT(1)
#define FAULT_COMMITTED BIT(2)
#define FAULT_QUEUED BIT(3)
#define FAULT_TX_DONE BIT(4)
#define FAULT_TX_FAILED BIT(5)
#define FAULT_INFRA BIT(6)
#define FAULT_REARMABLE BIT(7)
#define FAULT_NORMAL BIT(8)
#define FAULT_ORDERED BIT(9)

enum fault_phase {
	FAULT_IDLE, FAULT_ARMED, FAULT_HELD, FAULT_RESOLUTION_QUEUED,
	FAULT_COMMITTING, FAULT_RETIRING, FAULT_RETIRED, FAULT_QUARANTINED,
};

enum fault_result {
	FAULT_OK, FAULT_BUSY, FAULT_BAD_STATE, FAULT_STALE, FAULT_MISMATCH,
	FAULT_RESOURCE, FAULT_INVALID, FAULT_NOT_READY, FAULT_PROTOCOL, FAULT_TOO_LATE,
};

struct fault_slot {
	uint8_t ticket[55];
	struct bt_conn *conn;
	struct bt_att *att;
	struct bt_att_chan *chan;
	struct net_buf *response;
	uint8_t phase;
	uint8_t winner;
	uint16_t flags;
	uint8_t opcode;
	uint8_t operation;
	uint16_t handle;
	uint8_t peer[7];
	uint8_t normal_result;
	int16_t callback_result;
	uint8_t observed_len;
	uint8_t observed[FAULT_MAX];
	uint8_t before_len;
	uint8_t before[FAULT_MAX];
	uint8_t after_len;
	uint8_t after[FAULT_MAX];
	uint8_t expected_len;
	uint8_t expected[FAULT_MAX];
	uint8_t outcome;
	uint8_t infrastructure;
	uint8_t reject_error;
	uint32_t hold_budget;
	int64_t arm_deadline;
	int64_t hold_deadline;
	int64_t resolution_deadline;
	int64_t retire_deadline;
	bool attached;
	bool disconnect_requested;
	bool tx_pending;
	bool buffer_pending;
	bool resolving;
};

static struct fault_slot fault;
static uint8_t fault_scratch[FAULT_MAX];
static const struct bt_att_fault_target *fault_target;
static struct bt_att_chan *fault_live;
static uint8_t fault_boot[16];
static bool fault_boot_ready;
static bool fault_quarantined;
static uint64_t fault_sequence;
static uint32_t fault_connection_epoch;
static uint32_t fault_bearer_epoch;
static uint32_t fault_database_epoch = 1U;
/* Only the release callback and completion producers run outside the RX owner. */
static struct k_spinlock fault_lifetime_lock;
static atomic_t fault_buffer_done;
static atomic_t fault_tx_result;
static atomic_t fault_evidence_error;
static bool fault_running;
static void fault_run(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(fault_work, fault_run);

static void fault_schedule(void)
{
	(void)bt_work_reschedule(&fault_work, K_NO_WAIT);
}

#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION)
static atomic_t fault_test_paused;
static atomic_t fault_test_stall_disconnect;
static atomic_t fault_test_fail_disconnect_alloc;
static atomic_t fault_test_rx_count;
static atomic_t fault_test_response_count;

void bt_att_fault_test_pause(bool pause)
{
	atomic_set(&fault_test_paused, pause);
	if (!pause) {
		fault_schedule();
	}
}

void bt_att_fault_test_stall_disconnect(bool stall)
{
	atomic_set(&fault_test_stall_disconnect, stall);
}

void bt_att_fault_test_fail_disconnect_alloc(bool fail)
{
	atomic_set(&fault_test_fail_disconnect_alloc, fail);
}

uint32_t bt_att_fault_test_rx_count(void)
{
	return atomic_get(&fault_test_rx_count);
}

uint32_t bt_att_fault_test_response_count(void)
{
	return atomic_get(&fault_test_response_count);
}

static void att_fault_test_response_attempt(uint8_t opcode)
{
	if (att_op_get_type(opcode) == ATT_RESPONSE) {
		atomic_inc(&fault_test_response_count);
	}
}
#endif

static void fault_infrastructure(uint8_t error)
{
	fault.flags |= FAULT_INFRA;
	if (fault.infrastructure == 0U) {
		fault.infrastructure = error;
	}
}

void bt_att_fault_evidence_failed(void)
{
	if (atomic_cas(&fault_evidence_error, 0, 1)) {
		fault_schedule();
	}
}

void bt_att_fault_evidence_drained(void)
{
	fault_schedule();
}

static uint8_t fault_evidence_pending(void)
{
	return fault_target != NULL ? fault_target->evidence_pending() : 0U;
}

static bool att_fault_active(void)
{
	return fault.conn != NULL;
}

bool bt_att_fault_busy(void)
{
	return fault_quarantined || fault.conn != NULL || fault_evidence_pending() != 0U;
}

void bt_att_fault_register(const struct bt_att_fault_target *target)
{
	fault_target = target;
}

void bt_att_fault_database_changed(void)
{
	if (fault_database_epoch == UINT32_MAX) {
		fault_quarantined = true;
	} else {
		fault_database_epoch++;
	}
}

static bool fault_snapshot(uint8_t *bytes, uint8_t *length)
{
	return fault_target != NULL &&
	       fault_target->snapshot(fault.conn, fault.handle, fault.operation, bytes, length) &&
	       *length <= FAULT_MAX;
}

static bool fault_precondition(void)
{
	uint8_t length = 0U;

	return fault_snapshot(fault_scratch, &length) && length == fault.before_len &&
	       memcmp(fault_scratch, fault.before, length) == 0;
}

static int fault_disconnect_nonblocking(struct bt_conn *conn)
{
	struct net_buf *buf;
	struct bt_hci_cp_disconnect *request;
	int err;

	if (conn->state == BT_CONN_DISCONNECTING) {
		return 0;
	}
	if (conn->state != BT_CONN_CONNECTED) {
		return -ENOTCONN;
	}
#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION)
	if (atomic_get(&fault_test_stall_disconnect) != 0) {
		bt_conn_set_state(conn, BT_CONN_DISCONNECTING);
		return 0;
	}
#endif
	/* bt_conn_disconnect() allocates K_FOREVER and sends a synchronous HCI
	 * command. The RX owner must instead submit once without waiting for
	 * command status. Missing/rejected HCI completion cannot release pins;
	 * the retirement deadline quarantines the still-attached owner.
	 */
#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION)
	buf = atomic_get(&fault_test_fail_disconnect_alloc) != 0 ?
		NULL : bt_hci_cmd_alloc(K_NO_WAIT);
#else
	buf = bt_hci_cmd_alloc(K_NO_WAIT);
#endif
	if (buf == NULL) {
		return -ENOBUFS;
	}
	request = net_buf_add(buf, sizeof(*request));
	request->handle = sys_cpu_to_le16(conn->handle);
	request->reason = BT_HCI_ERR_REMOTE_USER_TERM_CONN;
	err = bt_hci_cmd_send(BT_HCI_OP_DISCONNECT, buf);
	if (err == 0 && conn->state == BT_CONN_CONNECTED) {
		bt_conn_set_state(conn, BT_CONN_DISCONNECTING);
	}
	return err;
}

static void fault_disconnect(void)
{
	if (fault.conn != NULL && fault.attached && !fault.disconnect_requested) {
		fault.disconnect_requested = true;
		if (fault_disconnect_nonblocking(fault.conn) != 0) {
			fault_infrastructure(7U);
			fault_quarantined = true;
		}
	}
}

static void fault_retire(void)
{
	if (fault.phase == FAULT_RETIRING || fault.phase == FAULT_QUARANTINED) {
		return;
	}
	fault.phase = FAULT_RETIRING;
	fault.retire_deadline = k_uptime_get() + FAULT_RETIRE_MAX;
	/* Owner work handles its own next deadline. Repeated retirement must
	 * never keep the cooperative RX queue runnable ahead of TX cleanup.
	 */
	if (!fault_running) {
		fault_schedule();
	}
}

static void fault_failure(uint8_t error)
{
	fault_infrastructure(error);
	if (fault.winner == 0U) {
		fault.winner = 7U;
		fault.outcome = 9U;
	}
	fault_disconnect();
	fault_retire();
}

static void att_fault_resource_failure(struct bt_att_chan *chan)
{
	if (fault.conn != NULL && fault.chan == chan) {
		if (fault.phase == FAULT_ARMED || fault.phase == FAULT_HELD ||
		    (fault.phase == FAULT_RESOLUTION_QUEUED && fault.resolving)) {
			fault.winner = 8U;
			fault.outcome = 10U;
		}
		fault_failure(4U);
	} else if (chan->att != NULL && chan->att->conn != NULL) {
		if (fault_disconnect_nonblocking(chan->att->conn) != 0) {
			fault_quarantined = true;
		}
	}
}

static void att_fault_callback(uint16_t handle, int result, bool entering)
{
	if (fault.phase != FAULT_COMMITTING || handle != fault.handle) {
		return;
	}
	if (entering) {
		fault.flags |= FAULT_CALLBACK;
	} else if (result < INT16_MIN || result > INT16_MAX) {
		fault_infrastructure(7U);
	} else {
		fault.callback_result = result;
	}
}

static void att_fault_buffer_destroyed(void)
{
	atomic_set(&fault_buffer_done, 1);
	fault_schedule();
}

static void fault_tx_complete(struct bt_conn *conn, void *user_data, int err)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(user_data);
	/* The static slot cannot be reused until this callback and buffer destruction drain. */
	atomic_set(&fault_tx_result, err == 0 ? 1 : -1);
	fault_schedule();
}

static void fault_error_response(uint8_t error)
{
	struct net_buf *buf = fault.response;

	net_buf_reset(buf);
	net_buf_reserve(buf, BT_L2CAP_BUF_SIZE(0));
	net_buf_add_u8(buf, BT_ATT_OP_ERROR_RSP);
	net_buf_add_u8(buf, fault.opcode);
	net_buf_add_le16(buf, fault.handle);
	net_buf_add_u8(buf, error);
}

static void fault_send_response(void)
{
	struct net_buf *buf = fault.response;
	struct bt_att_tx_meta_data *meta = att_get_tx_meta_data(buf);
	int err;

	meta->att_chan = fault.chan;
	meta->opcode = buf->data[0];
	meta->fault_response = true;
	fault.buffer_pending = true;
	fault.tx_pending = true;
	/* Fixed bearer only. The L2CAP FIFO is the response ordering point.
	 * RX dispatch cannot interleave this call and the ORDERED publication.
	 * The completion callback is separate from net_buf destruction.
	 */
#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION)
	att_fault_test_response_attempt(buf->data[0]);
#endif
	err = bt_l2cap_send_pdu(&fault.chan->chan, buf, fault_tx_complete, NULL);
	if (err == 0) {
		fault.response = NULL;
		fault.flags |= FAULT_QUEUED | FAULT_ORDERED;
		fault_retire();
		return;
	}
	fault.tx_pending = false;
	/* Only documented transient pressure is retryable, with the same reserved buffer. */
	if ((err == -ENOBUFS || err == -EAGAIN) &&
	    k_uptime_get() < fault.resolution_deadline) {
		fault.buffer_pending = false;
		(void)bt_work_reschedule(&fault_work, K_MSEC(1));
		return;
	}
	fault.flags |= FAULT_TX_FAILED;
	fault_failure(k_uptime_get() >= fault.resolution_deadline ? 3U : 4U);
}

static void fault_normal_read(void)
{
	struct read_data data = {
		.chan = fault.chan,
		.buf = fault.response,
		.err = BT_ATT_ERR_INVALID_HANDLE,
	};

	net_buf_add_u8(fault.response, BT_ATT_OP_READ_RSP);
	/* The same change-awareness, permission, authorization and callback path as READ_REQ. */
	if (!bt_gatt_change_aware(fault.conn, true)) {
		if (!atomic_test_and_set_bit(fault.chan->flags, ATT_OUT_OF_SYNC_SENT)) {
			fault.normal_result = BT_ATT_ERR_DB_OUT_OF_SYNC;
		}
		return;
	}
	bt_gatt_foreach_attr(fault.handle, fault.handle, read_cb, &data);
	fault.normal_result = data.err;
}

static void fault_resolve(void)
{
	bool commit = fault.winner == 1U;

	if (!fault.attached || fault.conn->state != BT_CONN_CONNECTED) {
		fault.disconnect_requested = true;
		fault.winner = 6U;
		fault.outcome = 5U;
		fault_retire();
		return;
	}
	if (k_uptime_get() >= fault.resolution_deadline) {
		fault_failure(3U);
		return;
	}
	if (k_uptime_get() >= fault.hold_deadline) {
		fault.winner = 5U;
		fault.outcome = 4U;
		commit = false;
	}
	if (!fault_precondition()) {
		fault_failure(2U);
		return;
	}
	if (commit) {
		fault.phase = FAULT_COMMITTING;
		fault.flags |= FAULT_NORMAL;
		if (fault.operation == 3U) {
			fault_normal_read();
		} else {
			fault.normal_result = perform_write(fault.chan, BT_ATT_OP_WRITE_REQ,
							    fault.handle, 0U, fault.observed,
							    fault.observed_len);
			net_buf_add_u8(fault.response, BT_ATT_OP_WRITE_RSP);
		}
		if (!fault_snapshot(fault.after, &fault.after_len)) {
			fault_failure(7U);
			return;
		}
		/* A successful callback is not by itself a commit receipt. Snapshot
		 * the managed target, and preserve a no-callback normal return.
		 */
		if (fault.operation != 3U && (fault.flags & FAULT_CALLBACK) != 0U &&
		    fault.callback_result == fault.observed_len &&
		    fault.after_len == fault.observed_len &&
		    memcmp(fault.after, fault.observed, fault.after_len) == 0) {
			fault.flags |= FAULT_COMMITTED;
		}
		if (fault.operation == 3U && fault.normal_result == 0U &&
		    (fault.flags & FAULT_CALLBACK) == 0U) {
			/* The normal change-awareness branch deliberately emits no reply. */
			fault.outcome = 8U;
			fault_disconnect();
			fault_retire();
			return;
		}
		if (fault.normal_result != 0U) {
			fault.outcome = 6U;
			fault_error_response(fault.normal_result);
		} else {
			fault.outcome = (fault.flags & FAULT_COMMITTED) != 0U ? 7U : 8U;
		}
	} else {
		uint8_t err_code = (fault.winner == 2U && fault.reject_error != 0U) ?
				   fault.reject_error : BT_ATT_ERR_UNLIKELY;

		fault_error_response(err_code);
	}
	fault.phase = FAULT_RESOLUTION_QUEUED;
	fault.resolving = false;
	fault_send_response();
}

static void fault_drop_response(void)
{
	if (fault.response != NULL) {
		struct bt_att_tx_meta_data *meta = att_get_tx_meta_data(fault.response);

		meta->fault_response = true;
		/* Destruction must acknowledge even a never-submitted reservation. */
		meta->opcode = BT_ATT_OP_ERROR_RSP;
		fault.buffer_pending = true;
		net_buf_unref(fault.response);
		fault.response = NULL;
	}
}

static void fault_cleanup(void)
{
	struct bt_att_chan *chan = fault.chan;
	struct bt_att *att = fault.att;
	struct bt_conn *conn = fault.conn;
	k_spinlock_key_t key;

	/* No callback, metadata observer, response or evidence can still use these pins. */
	(void)k_work_cancel_delayable(&fault_work);
	key = k_spin_lock(&fault_lifetime_lock);
	chan->fault_pinned = false;
	if (chan->fault_released) {
		k_mem_slab_free(&chan_slab, chan);
	}
	k_spin_unlock(&fault_lifetime_lock, key);
	att->fault_pinned = false;
	if (att->fault_reset) {
		k_mem_slab_free(&att_slab, att);
	}
	fault.chan = NULL;
	fault.att = NULL;
	fault.conn = NULL;
	bt_conn_unref(conn);
	fault.phase = fault_quarantined ? FAULT_QUARANTINED : FAULT_RETIRED;
	if (!fault_quarantined) {
		fault.flags |= FAULT_REARMABLE;
	}
}

static void fault_run(struct k_work *work)
{
	int64_t now = k_uptime_get();
	atomic_val_t tx_result;

	ARG_UNUSED(work);
#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION)
	if (atomic_get(&fault_test_paused) != 0) {
		return;
	}
#endif
	fault_running = true;
	if (atomic_cas(&fault_evidence_error, 1, 2)) {
		fault_infrastructure(6U);
		fault_quarantined = true;
		if (fault.conn != NULL) {
			if (fault.phase == FAULT_ARMED || fault.phase == FAULT_HELD ||
			    (fault.phase == FAULT_RESOLUTION_QUEUED && fault.resolving)) {
				fault.winner = 8U;
				fault.outcome = 10U;
			}
			fault_disconnect();
			fault_retire();
		}
	}
	if (fault_quarantined) {
		fault.flags &= ~FAULT_REARMABLE;
	}
	if (fault.conn == NULL) {
		goto out;
	}
	if (atomic_set(&fault_buffer_done, 0) != 0) {
		fault.buffer_pending = false;
	}
	tx_result = atomic_set(&fault_tx_result, 0);
	if (tx_result != 0) {
		fault.tx_pending = false;
		fault.flags |= tx_result > 0 ? FAULT_TX_DONE : FAULT_TX_FAILED;
		if (tx_result < 0) {
			fault_infrastructure(4U);
			fault_disconnect();
		}
	}
	if (fault.attached && fault.conn->state != BT_CONN_CONNECTED) {
		fault.disconnect_requested = true;
		if (fault.phase == FAULT_ARMED || fault.phase == FAULT_HELD ||
		    (fault.phase == FAULT_RESOLUTION_QUEUED && fault.resolving)) {
			fault.winner = 6U;
			fault.outcome = 5U;
		}
		fault_retire();
	}
	if (fault.phase == FAULT_ARMED && now >= fault.arm_deadline) {
		fault.winner = 4U;
		fault.outcome = 2U;
		fault_retire();
	} else if (fault.phase == FAULT_HELD && now >= fault.hold_deadline) {
		fault.winner = 5U;
		fault.outcome = 4U;
		fault.resolving = true;
		fault.phase = FAULT_RESOLUTION_QUEUED;
		fault.resolution_deadline = now + FAULT_RESOLUTION_MAX;
	}
	if (fault.phase == FAULT_RESOLUTION_QUEUED) {
		if (fault.resolving) {
			fault_resolve();
		} else if (fault.response != NULL && fault.attached) {
			fault_send_response();
		}
	}
#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION)
	if (atomic_get(&fault_test_paused) != 0) {
		goto out;
	}
#endif
	if (fault.phase == FAULT_RETIRING || fault.phase == FAULT_QUARANTINED) {
		/* Deadline wins even when drain notifications were published while
		 * this owner was delayed. Late cleanup cannot restore rearmability.
		 */
		if (k_uptime_get() >= fault.retire_deadline) {
			fault_infrastructure(5U);
			fault_quarantined = true;
			fault.flags &= ~FAULT_REARMABLE;
			fault.phase = FAULT_QUARANTINED;
			fault_disconnect();
		}
		fault_drop_response();
		if (!fault.buffer_pending && !fault.tx_pending && fault_evidence_pending() == 0U &&
		    (!fault.attached || (!fault.disconnect_requested &&
		     ((fault.flags & FAULT_CAPTURED) == 0U ||
		      (fault.flags & FAULT_ORDERED) != 0U)))) {
			fault_cleanup();
			goto out;
		}
	}
	if (fault.phase != FAULT_QUARANTINED) {
		int64_t deadline = fault.phase == FAULT_ARMED ? fault.arm_deadline :
				   fault.phase == FAULT_HELD ? fault.hold_deadline :
				   fault.phase == FAULT_RETIRING ? fault.retire_deadline : now + 1;

		(void)bt_work_reschedule(&fault_work, K_MSEC(MAX(1, deadline - k_uptime_get())));
	}
out:
	fault_running = false;
}

static void att_fault_connected(struct bt_att_chan *chan)
{
	if (!fault_boot_ready) {
		fault_boot_ready = bt_rand(fault_boot, sizeof(fault_boot)) == 0;
	}
	if (fault_connection_epoch == UINT32_MAX || fault_bearer_epoch == UINT32_MAX) {
		fault_quarantined = true;
	} else {
		fault_connection_epoch++;
		fault_bearer_epoch++;
	}
	fault_live = chan;
}

static void att_fault_detach(struct bt_att_chan *chan)
{
	if (fault_live == chan) {
		fault_live = NULL;
	}
	if (fault.conn == NULL || fault.chan != chan) {
		return;
	}
	fault.attached = false;
	if (fault.phase == FAULT_ARMED || fault.phase == FAULT_HELD ||
	    (fault.phase == FAULT_RESOLUTION_QUEUED && fault.resolving)) {
		fault.winner = 6U;
		fault.outcome = 5U;
	}
	fault_retire();
	/* Detach is a new external drain notification even if already retiring. */
	fault_schedule();
}

static bool att_fault_release(struct bt_att_chan *chan)
{
	k_spinlock_key_t key = k_spin_lock(&fault_lifetime_lock);
	bool pinned = chan->fault_pinned;

	if (pinned) {
		chan->fault_released = true;
	}
	k_spin_unlock(&fault_lifetime_lock, key);
	if (pinned) {
		fault_schedule();
	}
	return pinned;
}

static bool att_fault_recv(struct bt_att_chan *chan, uint8_t opcode, struct net_buf *buf)
{
	att_type_t type = att_op_get_type(opcode);
	bool request = type == ATT_REQUEST ||
		       (type == ATT_UNKNOWN && (opcode & ATT_CMD_MASK) == 0U);
	uint16_t handle;
	bool target_command;

	if (fault.conn == NULL || fault.chan != chan) {
		return false;
	}
	target_command = type == ATT_COMMAND && buf->len >= sizeof(uint16_t) &&
			 sys_get_le16(buf->data) == fault.handle;
#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION)
	if (request || target_command) {
		atomic_inc(&fault_test_rx_count);
	}
#endif
	/* A failed request may have been consumed before capture. If HCI
	 * allocation fails, the native connection can still be CONNECTED;
	 * no later response may complete that unrecorded outstanding request.
	 */
	if (fault.disconnect_requested || fault_quarantined || (fault.flags & FAULT_INFRA) != 0U) {
		return request || target_command;
	}
	/* An unused expired/cancelled arm owns no protocol transaction, even
	 * while its reservation is still draining. Arbitrate expiry before
	 * classifying target commands as conflicting traffic.
	 */
	if (fault.phase == FAULT_ARMED && k_uptime_get() >= fault.arm_deadline) {
		fault.winner = 4U;
		fault.outcome = 2U;
		fault_retire();
	}
	if (fault.phase != FAULT_ARMED && (fault.flags & FAULT_CAPTURED) == 0U) {
		bool unused = (fault.winner == 3U && fault.outcome == 1U) ||
			      (fault.winner == 4U && fault.outcome == 2U);

		/* Only genuine unused ABORT/EXPIRE relinquishes this traffic gate. */
		return !unused && (request || target_command);
	}
	if ((fault.flags & FAULT_CAPTURED) != 0U && (fault.flags & FAULT_ORDERED) == 0U &&
	    request) {
		fault_failure(1U);
		return true;
	}
	if ((fault.flags & FAULT_ORDERED) != 0U || buf->len < 2U) {
		return false;
	}
	handle = sys_get_le16(buf->data);
	if (handle != fault.handle) {
		return false;
	}
	if (fault.operation != 3U && opcode == BT_ATT_OP_READ_REQ) {
		return false;
	}
	if (opcode != BT_ATT_OP_WRITE_REQ && opcode != BT_ATT_OP_READ_REQ) {
		if (opcode == BT_ATT_OP_WRITE_CMD || opcode == BT_ATT_OP_PREPARE_WRITE_REQ) {
			fault_failure(1U);
			return true;
		}
		return false;
	}
	if (fault.phase != FAULT_ARMED) {
		return false;
	}

	if (opcode != (fault.operation == 3U ? BT_ATT_OP_READ_REQ : BT_ATT_OP_WRITE_REQ) ||
	    buf->len != (fault.operation == 3U ? 2U : fault.expected_len + 2U) ||
	    (fault.operation != 3U && memcmp(buf->data + 2U, fault.expected,
					    fault.expected_len) != 0) || !fault_precondition()) {
		fault_failure(2U);
		return true;
	}
	fault.flags |= FAULT_CAPTURED;
	fault.opcode = opcode;
	fault.observed_len = fault.operation == 3U ? 0U : buf->len - 2U;
	memcpy(fault.observed, buf->data + 2U, fault.observed_len);
	fault.phase = FAULT_HELD;
	fault.hold_deadline = k_uptime_get() + fault.hold_budget;
	fault_schedule();
	return true;
}

static uint32_t fault_remaining(int64_t deadline)
{
	int64_t now = k_uptime_get();

	return deadline > now ? deadline - now : 0U;
}

static void fault_encode_status(struct net_buf_simple *rsp)
{
	uint8_t counters[6] = {
		fault.conn != NULL, fault.chan != NULL,
		fault.response != NULL || fault.buffer_pending,
		fault.conn != NULL && k_work_delayable_is_pending(&fault_work),
		fault.tx_pending, fault_evidence_pending(),
	};

	net_buf_simple_add_mem(rsp, fault.ticket, sizeof(fault.ticket));
	net_buf_simple_add_u8(rsp, fault.phase);
	net_buf_simple_add_u8(rsp, fault.winner);
	net_buf_simple_add_le16(rsp, fault.flags);
	net_buf_simple_add_u8(rsp, fault.opcode);
	net_buf_simple_add_u8(rsp, 0U);
	net_buf_simple_add_le16(rsp, 0U);
	net_buf_simple_add_mem(rsp, fault.peer, sizeof(fault.peer));
	net_buf_simple_add_u8(rsp, fault.normal_result);
	net_buf_simple_add_le16(rsp, (uint16_t)fault.callback_result);
	net_buf_simple_add_u8(rsp, fault.observed_len);
	net_buf_simple_add_mem(rsp, fault.observed, fault.observed_len);
	net_buf_simple_add_u8(rsp, fault.before_len);
	net_buf_simple_add_mem(rsp, fault.before, fault.before_len);
	net_buf_simple_add_u8(rsp, fault.after_len);
	net_buf_simple_add_mem(rsp, fault.after, fault.after_len);
	net_buf_simple_add_mem(rsp, counters, sizeof(counters));
	net_buf_simple_add_le32(rsp, fault.phase == FAULT_ARMED ?
					fault_remaining(fault.arm_deadline) : 0U);
	net_buf_simple_add_le32(rsp, fault.phase == FAULT_HELD ?
					fault_remaining(fault.hold_deadline) : 0U);
	net_buf_simple_add_le32(rsp, fault.phase == FAULT_RESOLUTION_QUEUED ?
					fault_remaining(fault.resolution_deadline) : 0U);
	net_buf_simple_add_le32(rsp, fault.phase == FAULT_RETIRING ?
					fault_remaining(fault.retire_deadline) : 0U);
	net_buf_simple_add_u8(rsp, fault.outcome);
	net_buf_simple_add_u8(rsp, fault.infrastructure);
}

static uint8_t fault_arm(uint8_t operation, const uint8_t *cmd, uint16_t len)
{
	struct bt_conn *conn;
	struct net_buf *response;
	uint32_t arm_budget;
	uint32_t hold_budget;
	uint8_t before_len;
	uint8_t expected_len = 0U;
	const uint8_t *before;
	const uint8_t *expected = NULL;
	uint16_t handle;
	uint8_t snapshot_len = 0U;

	if (len < 63U) {
		return FAULT_INVALID;
	}
	if (bt_att_fault_busy()) {
		return FAULT_BUSY;
	}
	if (!fault_boot_ready || fault_live == NULL || fault_target == NULL) {
		return FAULT_NOT_READY;
	}
	conn = fault_live->att->conn;
	if (conn == NULL || conn->state != BT_CONN_CONNECTED) {
		return FAULT_NOT_READY;
	}
	if (memcmp(cmd + 1U, fault_boot, 16U) != 0 ||
	    sys_get_le32(cmd + 33U) != fault_connection_epoch ||
	    sys_get_le32(cmd + 37U) != fault_bearer_epoch ||
	    sys_get_le32(cmd + 41U) != fault_database_epoch ||
	    memcmp(cmd + 45U, bt_conn_get_dst(conn), 7U) != 0) {
		return FAULT_MISMATCH;
	}
	handle = sys_get_le16(cmd + 52U);
	arm_budget = sys_get_le32(cmd + 54U);
	hold_budget = sys_get_le32(cmd + 58U);
	if (handle == 0U || arm_budget < 100U || arm_budget > FAULT_ARM_MAX ||
	    hold_budget < 100U || hold_budget > FAULT_HOLD_MAX) {
		return FAULT_INVALID;
	}
	if (operation == 2U) {
		if (len != 66U) {
			return FAULT_INVALID;
		}
		before_len = 2U;
		expected_len = 2U;
		before = cmd + 62U;
		expected = cmd + 64U;
	} else {
		before_len = cmd[62];
		if (before_len > FAULT_MAX || len < 63U + before_len) {
			return FAULT_INVALID;
		}
		before = cmd + 63U;
		if (operation == 3U) {
			if (len != 63U + before_len) {
				return FAULT_INVALID;
			}
		} else {
			if (len < 64U + before_len) {
				return FAULT_INVALID;
			}
			expected_len = cmd[63U + before_len];
			if (expected_len > FAULT_MAX ||
			    len != 64U + before_len + expected_len) {
				return FAULT_INVALID;
			}
			expected = cmd + 64U + before_len;
		}
	}
	if (!fault_target->snapshot(conn, handle, operation, fault_scratch, &snapshot_len) ||
	    snapshot_len != before_len || memcmp(fault_scratch, before, before_len) != 0) {
		return FAULT_MISMATCH;
	}
	if (fault_sequence == UINT64_MAX) {
		return FAULT_RESOURCE;
	}
#if CONFIG_BT_ATT_PREPARE_COUNT > 0
	if (!sys_slist_is_empty(&fault_live->att->prep_queue)) {
		return FAULT_BUSY;
	}
#endif
	response = bt_l2cap_create_pdu_timeout(&att_pool, 0U, K_NO_WAIT);
	if (response == NULL) {
		return FAULT_RESOURCE;
	}
	memset(&fault, 0, sizeof(fault));
	fault.conn = bt_conn_ref(conn);
	fault.chan = fault_live;
	fault.att = fault_live->att;
	fault.chan->fault_pinned = true;
	fault.att->fault_pinned = true;
	fault.attached = true;
	fault.response = response;
	fault.operation = operation;
	fault.handle = handle;
	fault.before_len = before_len;
	memcpy(fault.before, before, before_len);
	fault.after_len = before_len;
	memcpy(fault.after, before, before_len);
	fault.expected_len = expected_len;
	if (expected_len != 0U) {
		memcpy(fault.expected, expected, expected_len);
	}
	memcpy(fault.peer, bt_conn_get_dst(conn), sizeof(fault.peer));
	memcpy(fault.ticket, fault_boot, 16U);
	memcpy(fault.ticket + 16U, cmd + 17U, 16U);
	sys_put_le64(++fault_sequence, fault.ticket + 32U);
	sys_put_le32(fault_connection_epoch, fault.ticket + 40U);
	sys_put_le32(fault_bearer_epoch, fault.ticket + 44U);
	sys_put_le32(fault_database_epoch, fault.ticket + 48U);
	fault.ticket[52] = operation;
	sys_put_le16(handle, fault.ticket + 53U);
	fault.arm_deadline = k_uptime_get() + arm_budget;
	fault.hold_budget = hold_budget;
	fault.phase = FAULT_ARMED;
	fault_schedule();
	return FAULT_OK;
}

#if defined(CONFIG_BT_TESTING_ATT_NOTIFY_OBSERVER)
bool bt_att_fault_identity_get(struct bt_att_fault_identity *identity)
{
	memset(identity, 0, sizeof(*identity));
	if (!fault_boot_ready) {
		return false;
	}
	memcpy(identity->boot, fault_boot, sizeof(identity->boot));
	identity->database_epoch = fault_database_epoch;
	if (fault_live != NULL && fault_live->att != NULL && fault_live->att->conn != NULL) {
		struct bt_conn *conn = fault_live->att->conn;

		identity->peer_present = true;
		identity->notify_batching = bt_gatt_test_notify_batching(conn);
		identity->local_id = conn->id;
		memcpy(identity->peer, bt_conn_get_dst(conn), sizeof(identity->peer));
		identity->connection_epoch = fault_connection_epoch;
		identity->bearer_epoch = fault_bearer_epoch;
	}
	return true;
}
#endif

static void fault_limits(struct net_buf_simple *rsp)
{
	uint8_t peer[7] = {0};
	bool present = fault_live != NULL;

	if (!fault_boot_ready) {
		fault_boot_ready = bt_rand(fault_boot, sizeof(fault_boot)) == 0;
	}
	if (present) {
		memcpy(peer, bt_conn_get_dst(fault_live->att->conn), sizeof(peer));
	}
	net_buf_simple_add_mem(rsp, fault_boot, sizeof(fault_boot));
	net_buf_simple_add_u8(rsp, 7U);
	net_buf_simple_add_u8(rsp, 0U);
	net_buf_simple_add_u8(rsp, 1U);
	net_buf_simple_add_u8(rsp, 1U);
	net_buf_simple_add_u8(rsp, FAULT_MAX);
	net_buf_simple_add_le16(rsp, (fault_quarantined ? BIT(0) : 0U) |
					(bt_att_fault_busy() ? BIT(2) : 0U));
	net_buf_simple_add_le32(rsp, FAULT_ARM_MAX);
	net_buf_simple_add_le32(rsp, FAULT_HOLD_MAX);
	net_buf_simple_add_le32(rsp, FAULT_RESOLUTION_MAX);
	net_buf_simple_add_le32(rsp, FAULT_RETIRE_MAX);
	net_buf_simple_add_u8(rsp, present);
	net_buf_simple_add_mem(rsp, peer, sizeof(peer));
	net_buf_simple_add_le32(rsp, present ? fault_connection_epoch : 0U);
	net_buf_simple_add_le32(rsp, present ? fault_bearer_epoch : 0U);
	net_buf_simple_add_le32(rsp, present ? fault_database_epoch : 0U);
}

static bool fault_valid_att_error(uint8_t code)
{
	return (code >= 0x01U && code <= 0x13U) ||
	       (code >= 0x80U && code <= 0x9FU) ||
	       (code >= 0xE0U);
}

uint8_t bt_att_fault_command(uint8_t opcode, const void *command, uint16_t len,
			    void *response, uint16_t *response_len)
{
	const uint8_t *cmd = command;
	struct net_buf_simple rsp;
	uint8_t result = FAULT_OK;

	net_buf_simple_init_with_data(&rsp, response, FAULT_STATUS_MAX);
	net_buf_simple_reset(&rsp);
	net_buf_simple_add_u8(&rsp, FAULT_VERSION);
	net_buf_simple_add_u8(&rsp, FAULT_OK);
	if (len == 0U || cmd[0] != FAULT_VERSION) {
		result = FAULT_PROTOCOL;
	} else if (opcode == 0x10U) {
		if (len != 1U) {
			result = FAULT_INVALID;
		} else {
			fault_limits(&rsp);
			if (!fault_boot_ready) {
				result = FAULT_NOT_READY;
			}
		}
	} else if (opcode == 0x11U || opcode == 0x12U || opcode == 0x16U) {
		result = fault_arm(opcode == 0x16U ? 3U : opcode - 0x10U, cmd, len);
		if (result == FAULT_OK) {
			net_buf_simple_add_mem(&rsp, fault.ticket, sizeof(fault.ticket));
			net_buf_simple_add_u8(&rsp, fault.phase);
		}
	} else if (opcode < 0x13U || opcode > 0x15U ||
		   (opcode == 0x13U ? (len != 57U && len != 58U) : len != 56U)) {
		result = FAULT_INVALID;
	} else if (fault_sequence == 0U || memcmp(cmd + 1U, fault.ticket, 55U) != 0) {
		result = FAULT_STALE;
	} else if (opcode == 0x15U) {
		fault_encode_status(&rsp);
	} else if (fault.conn == NULL || !fault.attached || fault_quarantined ||
			   fault.conn->state != BT_CONN_CONNECTED) {
		result = FAULT_STALE;
	} else if (opcode == 0x13U &&
		   ((cmd[56] != 1U && cmd[56] != 2U) ||
		    (len == 58U && (cmd[56] != 2U || !fault_valid_att_error(cmd[57]))))) {
		result = FAULT_INVALID;
	} else if (fault.phase != FAULT_HELD &&
		   !(opcode == 0x14U && fault.phase == FAULT_ARMED)) {
		result = FAULT_BAD_STATE;
	} else if (k_uptime_get() >= (fault.phase == FAULT_ARMED ?
					  fault.arm_deadline : fault.hold_deadline)) {
		result = FAULT_TOO_LATE;
		fault_schedule();
	} else {
		fault.winner = opcode == 0x14U ? 3U : cmd[56];
		fault.reject_error = (opcode == 0x13U && cmd[56] == 2U && len == 58U) ?
				     cmd[57] : BT_ATT_ERR_UNLIKELY;
		if (fault.phase == FAULT_ARMED) {
			fault.outcome = 1U;
			fault_retire();
		} else {
			fault.outcome = fault.winner == 1U ? 0U : 3U;
			fault.resolution_deadline = k_uptime_get() + FAULT_RESOLUTION_MAX;
			fault.resolving = true;
			fault.phase = FAULT_RESOLUTION_QUEUED;
			fault_schedule();
		}
		net_buf_simple_add_mem(&rsp, fault.ticket, sizeof(fault.ticket));
		net_buf_simple_add_u8(&rsp, fault.phase);
	}
	if (result != FAULT_OK) {
		rsp.len = 2U;
		rsp.data[1] = result;
	}
	*response_len = rsp.len;
	return 0U;
}

/* One bounded copied mailbox: the BTP thread never owns ATT pointers. */
static struct {
	bt_att_fault_control_t control;
	uint8_t cmd[1019];
	uint8_t rsp[1019];
	uint16_t cmd_len;
	uint16_t rsp_len;
	uint8_t result;
	atomic_t state;
} fault_call;
static K_MUTEX_DEFINE(fault_call_mutex);
static K_SEM_DEFINE(fault_call_done, 0, 1);

static void fault_call_run(struct k_work *work)
{
	ARG_UNUSED(work);
	if (!atomic_cas(&fault_call.state, 1, 2)) {
		return;
	}
	fault_call.result = fault_call.control(fault_call.cmd, fault_call.cmd_len,
					    fault_call.rsp, &fault_call.rsp_len);
	atomic_set(&fault_call.state, 3);
	k_sem_give(&fault_call_done);
}

static K_WORK_DEFINE(fault_call_work, fault_call_run);

uint8_t bt_att_fault_call(bt_att_fault_control_t control, const void *cmd,
			 uint16_t cmd_len, void *rsp, uint16_t *rsp_len)
{
	uint8_t result = 1U;

	if (cmd_len > sizeof(fault_call.cmd) ||
	    k_mutex_lock(&fault_call_mutex, K_NO_WAIT) != 0) {
		return result;
	}
	if (k_work_busy_get(&fault_call_work) != 0) {
		goto out;
	}
	k_sem_reset(&fault_call_done);
	fault_call.control = control;
	fault_call.cmd_len = cmd_len;
	fault_call.rsp_len = 0U;
	memcpy(fault_call.cmd, cmd, cmd_len);
	atomic_set(&fault_call.state, 1);
	if (bt_work_submit(&fault_call_work) < 0) {
		atomic_set(&fault_call.state, 0);
		goto out;
	}
	if (k_sem_take(&fault_call_done, K_MSEC(FAULT_RESOLUTION_MAX)) != 0) {
		/* Cancel only a command that has not acquired the owner yet. */
		if (!atomic_cas(&fault_call.state, 1, 0)) {
			bt_att_fault_evidence_failed();
		}
		goto out;
	}
	result = fault_call.result;
	*rsp_len = fault_call.rsp_len;
	memcpy(rsp, fault_call.rsp, *rsp_len);
 out:
	k_mutex_unlock(&fault_call_mutex);
	return result;
}
