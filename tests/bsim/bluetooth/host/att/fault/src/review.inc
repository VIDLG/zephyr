/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors */
/* SPDX-License-Identifier: Apache-2.0 */

/* Included after the common real-peer ATT helpers in main.c. */
#include <zephyr/irq_offload.h>
static atomic_t system_heartbeat;

static void heartbeat(struct k_work *work)
{
	ARG_UNUSED(work);
	atomic_inc(&system_heartbeat);
}

static K_WORK_DEFINE(heartbeat_work, heartbeat);

static void wait_atomic_value(atomic_t *value_ptr, atomic_val_t expected)
{
	int64_t deadline = k_uptime_get() + 1000;

	while (atomic_get(value_ptr) != expected && k_uptime_get() < deadline) {
		k_sleep(K_MSEC(1));
	}
	TEST_ASSERT(atomic_get(value_ptr) == expected, "Independent work did not advance");
}

static size_t counters_offset(const uint8_t *rsp)
{
	size_t offset = 75U;

	for (size_t i = 0U; i < 3U; i++) {
		offset += 1U + rsp[offset];
	}
	return offset;
}

static void wait_quarantine(uint8_t refs, uint8_t *rsp)
{
	int64_t deadline = k_uptime_get() + 7000;

	do {
		(void)status(rsp);
		if (rsp[57] == 7U && rsp[counters_offset(rsp)] == refs) {
			TEST_ASSERT((sys_get_le16(rsp + 59U) & BIT(7)) == 0U,
				    "Quarantine became rearmable");
			return;
		}
		k_sleep(K_MSEC(1));
	} while (k_uptime_get() < deadline);
	TEST_FAIL("Quarantine/drain did not complete");
}

static void assert_no_rearm(void)
{
	uint8_t rsp[BT_ATT_FAULT_STATUS_MAX];

	TEST_ASSERT(control(last_arm_opcode, last_arm, last_arm_length, rsp) == 2U && rsp[1] == 1U,
		    "Quarantined engine accepted ARM");
}

static void abort_arm(void)
{
	uint8_t cmd[56] = {2U};
	uint8_t rsp[BT_ATT_FAULT_STATUS_MAX];

	memcpy(cmd + 1U, ticket, sizeof(ticket));
	TEST_ASSERT(control(0x14U, cmd, sizeof(cmd), rsp) == 58U && rsp[1] == 0U,
		    "Unused ARM abort failed");
}

static void review_peripheral_setup(void)
{
	TEST_START("ATT review regressions, peripheral");
	TEST_ASSERT(bk_sync_init() == 0, "Backchannel init failed");
	bt_att_fault_register(&target);
	TEST_ASSERT(bt_enable(NULL) == 0, "Enable failed");
	TEST_ASSERT(bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, NULL, 0U, NULL, 0U) == 0,
		    "Advertising failed");
	WAIT_FOR_FLAG(link_up);
}

static struct net_buf *pressure[CONFIG_BT_ATT_TX_COUNT];
static size_t pressure_count;

static uint8_t pressure_owner(const void *cmd, uint16_t len, void *rsp, uint16_t *rsp_len)
{
	ARG_UNUSED(len);
	ARG_UNUSED(rsp);
	ARG_UNUSED(rsp_len);
	if (*(const uint8_t *)cmd != 0U) {
		while (pressure_count < ARRAY_SIZE(pressure)) {
			struct net_buf *buf = bt_att_create_pdu(connection, BT_ATT_OP_NOTIFY, 1U);

			if (buf == NULL) {
				break;
			}
			pressure[pressure_count++] = buf;
		}
		TEST_ASSERT(pressure_count > 0U, "Real ATT pool was not exhausted");
	} else {
		while (pressure_count > 0U) {
			net_buf_unref(pressure[--pressure_count]);
		}
	}
	return 0U;
}

static void pool_pressure(bool fill)
{
	uint8_t cmd = fill;
	uint8_t rsp[BT_ATT_FAULT_STATUS_MAX];
	uint16_t len = 0U;

	TEST_ASSERT(bt_att_fault_call(pressure_owner, &cmd, 1U, rsp, &len) == 0U,
		    "ATT pool pressure owner failed");
}

static void assert_connected_isolation(uint32_t responses, uint8_t *rsp)
{
	struct bt_conn_info info;
	uint16_t len = status(rsp);
	uint16_t flags = sys_get_le16(rsp + 59U);

	TEST_ASSERT(bt_conn_get_info(connection, &info) == 0 &&
		    info.state == BT_CONN_STATE_CONNECTED && !IS_FLAG_SET(link_down),
		    "Allocation failure changed the native connection state");
	TEST_ASSERT(rsp[58] == 7U && rsp[len - 2U] == 9U && rsp[len - 1U] == 2U &&
		    (flags & (BIT(0) | BIT(1) | BIT(2) | BIT(3) | BIT(9))) == 0U &&
		    (flags & BIT(6)) != 0U, "Mismatch lost its uncaptured failure receipt");
	TEST_ASSERT(atomic_get(&write_calls) == 0 && atomic_get(&read_calls) == 0 &&
		    value == 0x11U, "Isolated Request/Command executed a target callback");
	TEST_ASSERT(bt_att_fault_test_response_count() == responses,
		    "Isolated traffic attempted an ATT response");
	TEST_ASSERT(rsp[counters_offset(rsp)] == 1U &&
		    rsp[counters_offset(rsp) + 1U] == 1U, "Still-connected owner lost its pins");
}

static void wait_rx_count(uint32_t expected)
{
	int64_t deadline = k_uptime_get() + 1000;

	while (bt_att_fault_test_rx_count() < expected && k_uptime_get() < deadline) {
		k_sleep(K_MSEC(1));
	}
	TEST_ASSERT(bt_att_fault_test_rx_count() == expected,
		    "Expected peer packets did not reach the real ATT receive path");
}

static void mismatch_alloc_peripheral_check(void)
{
	uint8_t rsp[BT_ATT_FAULT_STATUS_MAX];
	uint32_t responses;
	uint32_t received;
	int64_t deadline;

	/* Discovery must finish before taking the response-attempt baseline. */
	bk_sync_wait();
	responses = bt_att_fault_test_response_count();
	received = bt_att_fault_test_rx_count();
	bt_att_fault_test_fail_disconnect_alloc(true);
	arm(1U, 0x22U);
	bk_sync_send();
	wait_rx_count(received + 1U);
	deadline = k_uptime_get() + 1000;
	do {
		(void)status(rsp);
		if (rsp[58] == 7U) {
			break;
		}
		k_sleep(K_MSEC(1));
	} while (k_uptime_get() < deadline);
	/* First Request mismatched before capture; HCI allocation failed, so
	 * neither BT_CONN_DISCONNECTING nor CAPTURED can hide an open RX gate.
	 */
	assert_connected_isolation(responses, rsp);
	bk_sync_send();
	wait_rx_count(received + 4U);
	assert_connected_isolation(responses, rsp);
	bk_sync_send();
	wait_quarantine(1U, rsp);
	assert_connected_isolation(responses, rsp);
	bk_sync_send();
	wait_rx_count(received + 7U);
	assert_connected_isolation(responses, rsp);
	assert_no_rearm();
	bk_sync_send();
	/* Only the peer explicitly disconnects after both isolated batches.
	 * There is no automatic retry of the failed firmware disconnect.
	 */
	WAIT_FOR_FLAG(link_down);
	wait_quarantine(0U, rsp);
	TEST_ASSERT(bt_att_fault_test_response_count() == responses &&
		    atomic_get(&write_calls) == 0 && atomic_get(&read_calls) == 0,
		    "Disconnect cleanup concealed a late callback/response");
	bt_att_fault_test_fail_disconnect_alloc(false);
	bk_sync_send();
	TEST_PASS("Uncaptured mismatch stays isolated after HCI allocation failure");
}

static void review_peripheral(void)
{
	uint8_t rsp[BT_ATT_FAULT_STATUS_MAX];
	uint16_t len;

	review_peripheral_setup();
	if (review_case == REVIEW_MISMATCH_ALLOC) {
		mismatch_alloc_peripheral_check();
		return;
	}
	if (review_case == REVIEW_ABORT || review_case == REVIEW_EXPIRE) {
		bt_att_fault_test_pause(true);
		arm_budget = review_case == REVIEW_EXPIRE ? 100U : 10000U;
		arm(1U, 0x22U);
		if (review_case == REVIEW_ABORT) {
			abort_arm();
		} else {
			k_sleep(K_MSEC(150));
		}
		/* The real Write Command must pass while the unused reservation drains,
		 * including when the RX path itself has to arbitrate ARM expiry.
		 */
		bk_sync_send();
		bk_sync_wait();
		len = status(rsp);
		TEST_ASSERT(value == 0x33U && atomic_get(&write_calls) == 1 &&
			    (sys_get_le16(rsp + 59U) & BIT(0)) == 0U,
			    "Unused ARM intercepted normal Write Command");
		TEST_ASSERT(rsp[58] == (review_case == REVIEW_ABORT ? 3U : 4U) &&
			    rsp[len - 2U] == (review_case == REVIEW_ABORT ? 1U : 2U),
			    "Unused ARM terminal winner changed");
		bt_att_fault_test_pause(false);
		wait_phase(6U, rsp);
		bk_sync_send();
		TEST_PASS("Unused abort/expiry does not own later commands");
		return;
	}
	arm(1U, 0x22U);
	bk_sync_send();
	wait_phase(2U, rsp);
	if (review_case == REVIEW_EVIDENCE || review_case == REVIEW_STALL) {
		bt_att_fault_test_stall_disconnect(review_case == REVIEW_STALL);
		bt_att_fault_evidence_failed();
		TEST_ASSERT(k_work_submit(&heartbeat_work) >= 0, "Heartbeat submit failed");
		wait_atomic_value(&system_heartbeat, 1);
		wait_quarantine(review_case == REVIEW_STALL ? 1U : 0U, rsp);
		k_sleep(K_MSEC(20));
		(void)status(rsp);
		TEST_ASSERT(rsp[57] == 7U && rsp[58] == 8U,
			    "Sticky failure restarted retirement or lost its winner");
		assert_no_rearm();
		bk_sync_send();
		bk_sync_wait();
		TEST_PASS("Sticky failure/missing disconnect completion yields to cleanup");
		return;
	}
	if (review_case == REVIEW_RESOURCE) {
		TEST_ASSERT(k_work_submit(&observer_block) >= 0, "Observer submit failed");
		TEST_ASSERT(k_sem_take(&observer_entered, K_SECONDS(1)) == 0,
			    "Observer did not enter");
	}
	if (review_case == REVIEW_UART) {
		/* The peer now has an older delayed BTP write and can ARM its own target. */
		bk_sync_wait();
	}
	resolve(1U);
	bk_sync_wait();
	if (review_case == REVIEW_RESOURCE) {
		pool_pressure(true);
		bk_sync_send();
		WAIT_FOR_FLAG(link_down);
		pool_pressure(false);
		k_sem_give(&observer_release);
		wait_phase(6U, rsp);
		len = status(rsp);
		TEST_ASSERT(rsp[58] == 1U && rsp[len - 2U] == 7U &&
			    (sys_get_le16(rsp + 59U) & (BIT(2) | BIT(6) | BIT(9))) ==
			    (BIT(2) | BIT(6) | BIT(9)),
			    "Later normal READ allocation failure rewrote committed receipt");
	} else if (review_case == REVIEW_LATE) {
		/* The real callback paused only resolver work. TX/buffer producers
		 * can finish, but owner cleanup is intentionally delayed past 5 s.
		 */
		k_sleep(K_MSEC(5100));
		bt_att_fault_test_pause(false);
		wait_quarantine(0U, rsp);
		len = status(rsp);
		TEST_ASSERT(rsp[58] == 1U && rsp[len - 2U] == 7U && rsp[len - 1U] == 5U,
			    "Late drain hid retirement timeout or commit facts");
		assert_no_rearm();
	} else {
		wait_phase(6U, rsp);
	}
	bk_sync_send();
	if (review_case == REVIEW_UART) {
		WAIT_FOR_FLAG(link_down);
		bk_sync_wait();
	}
	TEST_PASS("Real ATT review regression completed");
}

struct captured_uart_frame {
	struct btp_hdr hdr;
	uint8_t data[BTP_DATA_MAX_SIZE];
};

static struct captured_uart_frame uart_frames[32];
static atomic_t uart_frame_count;
static uint16_t uart_remaining;
extern struct k_mutex uart_mutex;
extern struct k_msgq fault_tx_frames;

static void wait_tx_state(uint8_t pending, uint8_t queued, uint8_t used)
{
	int64_t deadline = k_uptime_get() + 1000;

	while ((tester_fault_evidence_pending() != pending ||
		k_msgq_num_used_get(&fault_tx_frames) != queued ||
		tester_fault_test_tx_used() != used) && k_uptime_get() < deadline) {
		k_sleep(K_MSEC(1));
	}
	TEST_ASSERT(tester_fault_evidence_pending() == pending &&
		    k_msgq_num_used_get(&fault_tx_frames) == queued &&
		    tester_fault_test_tx_used() == used, "TX ownership did not settle");
}

static void uart_sink(const uint8_t *data, size_t len)
{
	struct captured_uart_frame *frame = &uart_frames[atomic_get(&uart_frame_count)];

	TEST_ASSERT(atomic_get(&uart_frame_count) < ARRAY_SIZE(uart_frames), "Too many frames");
	if (uart_remaining == 0U) {
		TEST_ASSERT(len == sizeof(struct btp_hdr), "UART header size changed");
		memcpy(&frame->hdr, data, len);
		uart_remaining = sys_le16_to_cpu(frame->hdr.len);
		TEST_ASSERT(uart_remaining <= sizeof(frame->data), "Unexpected UART payload");
	} else {
		TEST_ASSERT(len == uart_remaining, "UART payload length changed");
		memcpy(frame->data, data, len);
		uart_remaining = 0U;
	}
	if (uart_remaining == 0U) {
		atomic_inc(&uart_frame_count);
	}
}

static uint8_t inline_response(const void *cmd, uint16_t len, void *rsp, uint16_t *rsp_len)
{
	const uint8_t bytes[] = {0xa5U, 0x5aU};

	ARG_UNUSED(cmd);
	ARG_UNUSED(len);
	ARG_UNUSED(rsp);
	ARG_UNUSED(rsp_len);
	tester_rsp_full(BTP_SERVICE_ID_FIXTURE, 0x40U, bytes, sizeof(bytes));
	return BTP_STATUS_DELAY_REPLY;
}

static const struct btp_handler inline_handler[] = {
	{.opcode = 0x40U, .index = BTP_INDEX_NONE, .expect_len = 0, .func = inline_response},
};

static void wait_btp_completion(void)
{
	int64_t deadline = k_uptime_get() + 1000;

	while (tester_fault_test_delayed() && k_uptime_get() < deadline) {
		k_sleep(K_MSEC(1));
	}
	TEST_ASSERT(!tester_fault_test_delayed() && tester_fault_test_available() == 2U,
		    "Delayed command storage was not recycled exactly once");
}

static K_THREAD_STACK_DEFINE(tester_init_stack, 1024);
static struct k_thread tester_init_thread;

static void tester_init_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	tester_fault_test_init(uart_sink);
}

static void check_tester_init(void)
{
	TEST_ASSERT(k_mutex_lock(&uart_mutex, K_FOREVER) == 0, "UART lock failed");
	k_thread_create(&tester_init_thread, tester_init_stack,
			K_THREAD_STACK_SIZEOF(tester_init_stack), tester_init_entry,
			NULL, NULL, NULL, 7, 0, K_NO_WAIT);
	TEST_ASSERT(k_thread_join(&tester_init_thread, K_SECONDS(1)) == 0,
		    "Tester init blocked on UART or overflowed its 1 KiB stack");
	wait_tx_state(1U, 0U, 1U);
	TEST_ASSERT(atomic_get(&uart_frame_count) == 0, "Init waited for UART");
	TEST_ASSERT(k_mutex_unlock(&uart_mutex) == 0, "UART unlock failed");
	wait_atomic_value(&uart_frame_count, 1);
	wait_tx_state(0U, 0U, 0U);
	TEST_ASSERT(uart_frames[0].hdr.service == BTP_SERVICE_ID_CORE &&
		    uart_frames[0].hdr.opcode == BTP_CORE_EV_IUT_READY &&
		    uart_frames[0].hdr.index == BTP_INDEX_NONE && uart_frames[0].hdr.len == 0U,
		    "Tester init did not emit exactly one ready frame");
	atomic_set(&uart_frame_count, 0);
}

static void review_central_setup(void)
{
	static struct bt_gatt_discover_params discover;

	TEST_START("ATT review regressions, central");
	TEST_ASSERT(bk_sync_init() == 0, "Backchannel init failed");
	TEST_ASSERT(bt_enable(NULL) == 0, "Enable failed");
	if (review_case == REVIEW_UART) {
		check_tester_init();
		tester_register_vendor_command_handlers(inline_handler, ARRAY_SIZE(inline_handler));
	}
	bt_att_fault_register(&target);
	TEST_ASSERT(bt_le_scan_start(BT_LE_SCAN_PASSIVE, scan_cb) == 0, "Scan failed");
	WAIT_FOR_FLAG(link_up);
	discover.uuid = BT_UUID_DECLARE_16(0xfdf1);
	discover.func = discover_cb;
	discover.start_handle = 1U;
	discover.end_handle = 0xffffU;
	discover.type = BT_GATT_DISCOVER_CHARACTERISTIC;
	TEST_ASSERT(bt_gatt_discover(connection, &discover) == 0, "Discover failed");
	WAIT_FOR_FLAG(discovered);
}

static void uart_event_isr(const void *param)
{
	TEST_ASSERT(k_is_in_isr(), "Producer did not run in interrupt context");
	tester_event(BTP_SERVICE_ID_GATT, 0x80U, param, BTP_DATA_MAX_SIZE);
}

static void fill_uart_queue(void)
{
	static uint8_t payload[BTP_DATA_MAX_SIZE];

	memset(payload, 0xa5, sizeof(payload));
	irq_offload(uart_event_isr, payload);
	/* The worker owns one frame while blocked on the real UART mutex. */
	wait_tx_state(1U, 0U, 1U);
	for (uint8_t i = 0U; i < 8U; i++) {
		payload[0] = i;
		tester_event(BTP_SERVICE_ID_GATT, 0x81U, payload, 1U);
	}
	memset(payload, 0x5a, sizeof(payload));
	wait_tx_state(9U, 8U, 9U);
}

static void check_uart_batch(size_t first)
{
	TEST_ASSERT(uart_frames[first].hdr.opcode == 0x80U &&
		    sys_le16_to_cpu(uart_frames[first].hdr.len) == BTP_DATA_MAX_SIZE,
		    "Maximum-size ISR frame was lost");
	for (size_t i = 0U; i < BTP_DATA_MAX_SIZE; i++) {
		TEST_ASSERT(uart_frames[first].data[i] == 0xa5U, "ISR payload was not copied");
	}
	for (uint8_t i = 0U; i < 8U; i++) {
		TEST_ASSERT(uart_frames[first + 1U + i].hdr.opcode == 0x81U &&
			    sys_le16_to_cpu(uart_frames[first + 1U + i].hdr.len) == 1U &&
			    uart_frames[first + 1U + i].data[0] == i,
			    "Queued payload was lost, aliased or reordered");
	}
}

static void review_uart_client(void)
{
	uint8_t bytes[sizeof(struct btp_gatt_write_cmd) + 1U];
	struct btp_gatt_write_cmd *write_cmd = (void *)bytes;
	struct btp_gatt_read_cmd read_cmd;
	uint8_t rsp[BT_ATT_FAULT_STATUS_MAX];

	/* Lock the real UART mutex, not the RX owner or a parallel state model. */
	TEST_ASSERT(k_mutex_lock(&uart_mutex, K_FOREVER) == 0, "UART lock failed");
	write_cmd->address = *bt_conn_get_dst(connection);
	write_cmd->handle = sys_cpu_to_le16(remote_handle);
	write_cmd->data_length = sys_cpu_to_le16(1U);
	write_cmd->data[0] = 0x22U;
	TEST_ASSERT(tester_fault_test_command(BTP_SERVICE_ID_GATT, BTP_GATT_WRITE,
		bytes, sizeof(bytes)) == 0 && tester_fault_test_delayed(), "BTP write not pending");
	/* ARM while the older real GATT client request still owns delayed_cmd. */
	arm(3U, 0U);
	TEST_ASSERT(tester_fault_test_command(BTP_SERVICE_ID_FIXTURE, 0x40U, NULL, 0U) == 0 &&
		    tester_fault_test_delayed() && tester_fault_test_available() == 1U,
		    "Inline response consumed the older delayed command");
	bk_sync_send();
	wait_btp_completion();
	read_cmd.address = *bt_conn_get_dst(connection);
	read_cmd.handle = sys_cpu_to_le16(remote_handle);
	TEST_ASSERT(tester_fault_test_command(BTP_SERVICE_ID_GATT, BTP_GATT_READ,
		&read_cmd, sizeof(read_cmd)) == 0, "BTP read dispatch failed");
	wait_btp_completion();
	TEST_ASSERT(atomic_get(&uart_frame_count) == 0, "UART unexpectedly unlocked");
	abort_arm();
	TEST_ASSERT(k_mutex_unlock(&uart_mutex) == 0, "UART unlock failed");
	wait_atomic_value(&uart_frame_count, 3);
	wait_phase(6U, rsp);
	TEST_ASSERT(uart_frames[0].hdr.opcode == 0x40U &&
		    uart_frames[0].data[0] == 0xa5U && uart_frames[0].data[1] == 0x5aU &&
		    uart_frames[1].hdr.opcode == BTP_GATT_WRITE && uart_frames[1].data[0] == 0U &&
		    uart_frames[2].hdr.opcode == BTP_GATT_READ && uart_frames[2].data[0] == 0U &&
		    sys_get_le16(uart_frames[2].data + 1U) == 1U &&
		    uart_frames[2].data[3] == 0x22U,
		    "Copied async replies were corrupted, duplicated or reordered");
	bk_sync_send();
	bk_sync_wait();
	arm(3U, 0U);
	TEST_ASSERT(k_mutex_lock(&uart_mutex, K_FOREVER) == 0, "UART lock failed");
	fill_uart_queue();
	for (size_t i = 0U; i < 3U; i++) {
		tester_event(BTP_SERVICE_ID_GATT, 0x82U, NULL, 0U);
	}
	/* Oversized input must be rejected without reading it or acquiring a block. */
	tester_event(BTP_SERVICE_ID_GATT, 0x83U, NULL, BTP_DATA_MAX_SIZE + 1U);
	wait_tx_state(9U, 8U, 9U);
	TEST_ASSERT(k_work_submit(&heartbeat_work) >= 0, "Heartbeat submit failed");
	wait_atomic_value(&system_heartbeat, 1);
	wait_quarantine(1U, rsp);
	k_sleep(K_MSEC(20));
	(void)status(rsp);
	TEST_ASSERT(rsp[57] == 7U, "Overflow reset quarantine to RETIRING");
	TEST_ASSERT(k_mutex_unlock(&uart_mutex) == 0, "UART unlock failed");
	wait_atomic_value(&uart_frame_count, 12);
	wait_tx_state(0U, 0U, 0U);
	check_uart_batch(3U);
	wait_quarantine(0U, rsp);
	assert_no_rearm();
	/* Every block must be reusable, without making the failed engine rearmable. */
	TEST_ASSERT(k_mutex_lock(&uart_mutex, K_FOREVER) == 0, "UART lock failed");
	fill_uart_queue();
	tester_fault_test_tx_pause(true);
	TEST_ASSERT(k_mutex_unlock(&uart_mutex) == 0, "UART unlock failed");
	/* Let one frame drain, leaving a full queue and one free slab block. */
	wait_tx_state(8U, 8U, 8U);
	for (size_t i = 0U; i < 3U; i++) {
		tester_event(BTP_SERVICE_ID_GATT, 0x82U, NULL, 0U);
		wait_tx_state(8U, 8U, 8U);
	}
	tester_event(BTP_SERVICE_ID_GATT, 0x83U, NULL, BTP_DATA_MAX_SIZE + 1U);
	wait_tx_state(8U, 8U, 8U);
	tester_fault_test_tx_pause(false);
	wait_atomic_value(&uart_frame_count, 21);
	wait_tx_state(0U, 0U, 0U);
	check_uart_batch(12U);
	assert_no_rearm();
	bk_sync_send();
}

static void send_isolated_batch(void)
{
	const uint8_t opcodes[] = {
		BT_ATT_OP_WRITE_REQ, BT_ATT_OP_READ_REQ, BT_ATT_OP_WRITE_CMD,
	};

	/* Deliberately bypass the client's Request serialization. These are
	 * real peer PDUs, not direct calls to the server hook or a state model.
	 */
	for (size_t i = 0U; i < ARRAY_SIZE(opcodes); i++) {
		bool read = opcodes[i] == BT_ATT_OP_READ_REQ;
		struct net_buf *pdu = bt_att_create_pdu(connection, opcodes[i], read ? 2U : 3U);

		TEST_ASSERT(pdu != NULL, "Isolated packet allocation failed");
		net_buf_add_le16(pdu, remote_handle);
		if (!read) {
			net_buf_add_u8(pdu, 0x22U);
		}
		TEST_ASSERT(bt_att_send(connection, pdu) == 0, "Isolated packet send failed");
	}
}

static void mismatch_alloc_central_check(void)
{
	static uint8_t mismatched = 0x23U;
	static struct bt_gatt_write_params params = {
		.func = written,
		.data = &mismatched,
		.length = 1U,
	};

	bk_sync_send();
	bk_sync_wait();
	params.handle = remote_handle;
	TEST_ASSERT(bt_gatt_write(connection, &params) == 0, "Mismatch dispatch failed");
	bk_sync_wait();
	TEST_ASSERT(!IS_FLAG_SET(io_done), "Mismatch unexpectedly received a response");
	send_isolated_batch();
	bk_sync_wait();
	TEST_ASSERT(!IS_FLAG_SET(io_done), "Second Request completed the first write");
	bk_sync_wait();
	TEST_ASSERT(!IS_FLAG_SET(link_down) && !IS_FLAG_SET(io_done),
		    "Connection/request completed before peer teardown");
	send_isolated_batch();
	bk_sync_wait();
	TEST_ASSERT(!IS_FLAG_SET(io_done), "Quarantined Request completed the first write");
	TEST_ASSERT(bt_conn_disconnect(connection, BT_HCI_ERR_REMOTE_USER_TERM_CONN) == 0,
		    "Explicit peer cleanup failed");
	WAIT_FOR_FLAG(link_down);
	bk_sync_wait();
	TEST_PASS("No callback/response leaked from uncaptured failed request");
}

static void review_central(void)
{
	static struct bt_gatt_write_params params;
	static uint8_t requested = 0x22U;

	review_central_setup();
	if (review_case == REVIEW_MISMATCH_ALLOC) {
		mismatch_alloc_central_check();
		return;
	}
	bk_sync_wait();
	if (review_case == REVIEW_ABORT || review_case == REVIEW_EXPIRE) {
		uint8_t command = 0x33U;

		TEST_ASSERT(bt_gatt_write_without_response(connection, remote_handle,
			&command, 1U, false) == 0, "Write Command dispatch failed");
		read_remote();
		WAIT_FOR_FLAG(io_done);
		TEST_ASSERT(io_error == 0U && read_back == 0x33U, "Normal command/read failed");
		bk_sync_send();
		bk_sync_wait();
	} else if (review_case == REVIEW_UART) {
		review_uart_client();
	} else {
		params.func = written;
		params.handle = remote_handle;
		params.data = &requested;
		params.length = 1U;
		TEST_ASSERT(bt_gatt_write(connection, &params) == 0, "Write dispatch failed");
		if (review_case == REVIEW_EVIDENCE || review_case == REVIEW_STALL) {
			bk_sync_wait();
			if (review_case == REVIEW_EVIDENCE) {
				WAIT_FOR_FLAG(link_down);
			}
			bk_sync_send();
		} else {
			WAIT_FOR_FLAG(io_done);
			TEST_ASSERT(io_error == 0U, "Commit did not reach peer");
			bk_sync_send();
			if (review_case == REVIEW_RESOURCE) {
				bk_sync_wait();
				read_remote();
				WAIT_FOR_FLAG(link_down);
			}
			bk_sync_wait();
		}
	}
	TEST_PASS("Real ATT client review regression completed");
}

#define REVIEW_CASES(X) \
	X(evidence, REVIEW_EVIDENCE) \
	X(stall, REVIEW_STALL) \
	X(abort, REVIEW_ABORT) \
	X(expire, REVIEW_EXPIRE) \
	X(resource, REVIEW_RESOURCE) \
	X(late, REVIEW_LATE) \
	X(uart, REVIEW_UART) \
	X(mismatch_alloc, REVIEW_MISMATCH_ALLOC)

#define REVIEW_ROLES(name, kind) \
	static void name##_peripheral(void) \
	{ \
		review_case = kind; \
		review_peripheral(); \
	} \
	static void name##_central(void) \
	{ \
		review_case = kind; \
		review_central(); \
	}

REVIEW_CASES(REVIEW_ROLES)
