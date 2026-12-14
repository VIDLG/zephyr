/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>
#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include "att_fault.h"
#include "att_internal.h"
#include "babblekit/flags.h"
#if defined(CONFIG_ARCH_POSIX)
#include "babblekit/sync.h"
#include "babblekit/testcase.h"
#else
#include "arm_compile.h"
#endif
#include "btp/btp.h"
#include "btp/btp_att_fault_test.h"

static struct bt_conn *connection;
DEFINE_FLAG_STATIC(link_up);
DEFINE_FLAG_STATIC(link_down);
DEFINE_FLAG_STATIC(io_done);
DEFINE_FLAG_STATIC(discovered);
static uint8_t value = 0x11U;
static atomic_t read_calls;
static atomic_t write_calls;
static atomic_t ccc_write_calls;
static atomic_t ccc_changed_calls;
static uint16_t ccc_requested;
static uint16_t remote_handle;
static uint8_t io_error;
static uint8_t read_back;
static uint8_t ticket[55];
static bool protocol_mode;
static uint32_t arm_budget = 10000U;
static uint8_t last_arm[104];
static uint16_t last_arm_length;
static uint8_t last_arm_opcode;
enum review_case {
	REVIEW_NONE, REVIEW_EVIDENCE, REVIEW_STALL, REVIEW_ABORT, REVIEW_EXPIRE,
	REVIEW_RESOURCE, REVIEW_LATE, REVIEW_UART, REVIEW_MISMATCH_ALLOC,
};
static enum review_case review_case;

static ssize_t read_value(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			  void *buf, uint16_t len, uint16_t offset)
{
	atomic_inc(&read_calls);
	return bt_gatt_attr_read(conn, attr, buf, len, offset, &value, sizeof(value));
}

static ssize_t write_value(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			   const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(flags);
	atomic_inc(&write_calls);
	if (review_case == REVIEW_LATE) {
		bt_att_fault_test_pause(true);
	}
	if (len != 1U || offset != 0U) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	}
	value = *(const uint8_t *)buf;
	return len;
}

static ssize_t ccc_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			 uint16_t requested)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	atomic_inc(&ccc_write_calls);
	ccc_requested = requested;
	if (requested == 0x8002U) {
		return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
	}
	return sizeof(requested);
}

static void ccc_changed(const struct bt_gatt_attr *attr, uint16_t changed)
{
	ARG_UNUSED(attr);
	ARG_UNUSED(changed);
	atomic_inc(&ccc_changed_calls);
}

BT_GATT_SERVICE_DEFINE(service,
	BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_16(0xfdf0)),
	BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_16(0xfdf1),
		BT_GATT_CHRC_READ | BT_GATT_CHRC_WRITE | BT_GATT_CHRC_NOTIFY,
		BT_GATT_PERM_READ | BT_GATT_PERM_WRITE, read_value, write_value, NULL),
	BT_GATT_CCC_WITH_WRITE_CB(ccc_changed, ccc_write,
				  BT_GATT_PERM_READ | BT_GATT_PERM_WRITE));

static bool snapshot(struct bt_conn *conn, uint16_t handle, uint8_t operation,
		     uint8_t *bytes, uint8_t *length)
{
	ARG_UNUSED(conn);
	if (operation == 2U && handle == service.attrs[3].handle) {
		const struct bt_gatt_ccc_managed_user_data *ccc = service.attrs[3].user_data;

		*length = 2U;
		sys_put_le16(ccc->value, bytes);
		return true;
	}
	if (operation != 2U && handle == service.attrs[2].handle) {
		*length = 1U;
		bytes[0] = value;
		return true;
	}
	return false;
}

static uint8_t copied_evidence_pending(void)
{
	return tester_fault_evidence_pending();
}

static const struct bt_att_fault_target target = {
	.snapshot = snapshot,
	.evidence_pending = copied_evidence_pending,
};

static void connected(struct bt_conn *conn, uint8_t error)
{
	TEST_ASSERT(error == 0U, "Connection failed %u", error);
	if (connection == NULL) {
		connection = bt_conn_ref(conn);
	}
	SET_FLAG(link_up);
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(reason);
	SET_FLAG(link_down);
}

BT_CONN_CB_DEFINE(connection_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
};

/* Every control enters the same RX owner as real ACL receive and detach. */
static uint8_t control_owner(const void *cmd, uint16_t len, void *rsp, uint16_t *rsp_len)
{
	const uint8_t *bytes = cmd;

	return bt_att_fault_command(bytes[0], bytes + 1U, len - 1U, rsp, rsp_len);
}

static uint16_t control(uint8_t opcode, const uint8_t *body, uint16_t len, uint8_t *rsp)
{
	uint8_t cmd[106];
	uint16_t rsp_len = 0U;

	cmd[0] = opcode;
	memcpy(cmd + 1U, body, len);
	TEST_ASSERT(bt_att_fault_call(control_owner, cmd, len + 1U, rsp, &rsp_len) == 0U,
		    "Owner handoff failed");
	TEST_ASSERT(rsp[0] == 2U, "Wrong protocol version");
	return rsp_len;
}

static uint16_t status(uint8_t *rsp)
{
	uint8_t cmd[56] = {2U};
	uint16_t len;

	memcpy(cmd + 1U, ticket, sizeof(ticket));
	len = control(0x15U, cmd, sizeof(cmd), rsp);
	TEST_ASSERT(rsp[1] == 0U && len >= 102U && len <= BT_ATT_FAULT_STATUS_MAX,
		    "Invalid STATUS");
	return len;
}

static void wait_phase(uint8_t phase, uint8_t *rsp)
{
	int64_t deadline = k_uptime_get() + 7000;

	do {
		(void)status(rsp);
		if (rsp[57] == phase) {
			return;
		}
		k_sleep(K_MSEC(1));
	} while (k_uptime_get() < deadline);
	TEST_FAIL("Phase %u not reached, got %u", phase, rsp[57]);
}

static void arm(uint8_t operation, uint16_t requested)
{
	uint8_t version = 2U;
	uint8_t limits[BT_ATT_FAULT_STATUS_MAX];
	uint8_t cmd[104] = {2U};
	uint8_t rsp[BT_ATT_FAULT_STATUS_MAX];
	uint16_t len = 62U;

	TEST_ASSERT(control(0x10U, &version, 1U, limits) == 61U && limits[1] == 0U,
		    "Invalid limits");
	TEST_ASSERT(limits[18] == 7U && (sys_get_le16(limits + 23U) & 2U) == 0U,
		    "Unexpected operation/legacy bits");
	memcpy(cmd + 1U, limits + 2U, 16U);
	memset(cmd + 17U, 0x71, 16U);
	memcpy(cmd + 33U, limits + 49U, 12U);
	memcpy(cmd + 45U, limits + 42U, 7U);
	sys_put_le16(service.attrs[operation == 2U ? 3 : 2].handle, cmd + 52U);
	sys_put_le32(arm_budget, cmd + 54U);
	sys_put_le32(20000U, cmd + 58U);
	if (operation == 2U) {
		uint8_t before[2];
		uint8_t length;

		TEST_ASSERT(snapshot(connection, service.attrs[3].handle, 2U, before, &length),
			    "CCC snapshot failed");
		memcpy(cmd + len, before, 2U);
		sys_put_le16(requested, cmd + len + 2U);
		len += 4U;
		TEST_ASSERT(control(0x12U, cmd, len - 1U, rsp) == 2U && rsp[1] == 6U,
			    "Short CCC ARM accepted");
		TEST_ASSERT(control(0x12U, cmd, len + 1U, rsp) == 2U && rsp[1] == 6U,
			    "Oversized CCC ARM accepted");
	} else {
		cmd[len++] = 1U;
		cmd[len++] = value;
		if (operation == 1U) {
			cmd[len++] = 1U;
			cmd[len++] = requested;
		}
	}
	TEST_ASSERT(control(operation == 3U ? 0x16U : operation + 0x10U,
			    cmd, len, rsp) == 58U && rsp[1] == 0U, "ARM failed");
	memcpy(ticket, rsp + 2U, sizeof(ticket));
	memcpy(last_arm, cmd, len);
	last_arm_length = len;
	last_arm_opcode = operation == 3U ? 0x16U : operation + 0x10U;
}

static void resolve(uint8_t decision)
{
	uint8_t cmd[57] = {2U};
	uint8_t rsp[BT_ATT_FAULT_STATUS_MAX];

	memcpy(cmd + 1U, ticket, sizeof(ticket));
	cmd[56] = decision;
	TEST_ASSERT(control(0x13U, cmd, sizeof(cmd), rsp) == 58U && rsp[1] == 0U,
		    "RESOLVE failed");
}

static K_SEM_DEFINE(observer_entered, 0, 1);
static K_SEM_DEFINE(observer_release, 0, 1);

static void delay_observers(struct k_work *work)
{
	ARG_UNUSED(work);
	k_sem_give(&observer_entered);
	(void)k_sem_take(&observer_release, K_FOREVER);
}

static K_WORK_DEFINE(observer_block, delay_observers);

static const struct {
	uint8_t operation;
	uint16_t requested;
	uint8_t decision;
	uint8_t normal_error;
} cases[] = {
	{1U, 0x22U, 2U, 0U},
	{1U, 0x22U, 1U, 0U},
	{2U, 0U, 1U, 0U},
	{2U, 1U, 2U, 0U},
	{2U, 1U, 1U, 0U},
	{2U, 1U, 1U, 0U},
	{2U, 2U, 2U, 0U},
	{2U, 2U, 1U, 0U},
	{2U, 2U, 1U, 0U},
	{2U, 1U, 1U, 0U},
	{2U, 0U, 2U, 0U},
	{2U, 0U, 1U, 0U},
	{2U, 0U, 2U, 0U},
	{2U, 0x8001U, 1U, 0U},
	{2U, 0x8001U, 1U, 0U},
	{2U, 0xffffU, 1U, 0U},
	{2U, 0xffffU, 1U, 0U},
	{2U, 0x8002U, 1U, BT_ATT_ERR_VALUE_NOT_ALLOWED},
	{2U, 0U, 1U, 0U},
	{3U, 0U, 1U, 0U},
	{3U, 0U, 0U, 0U},
};

static void peripheral(void)
{
	uint8_t rsp[BT_ATT_FAULT_STATUS_MAX];

	TEST_START("Real ATT fault paths");
	TEST_ASSERT(bk_sync_init() == 0, "Backchannel init failed");
	bt_att_fault_register(&target);
	TEST_ASSERT(bt_enable(NULL) == 0, "Enable failed");
	TEST_ASSERT(bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, NULL, 0U, NULL, 0U) == 0,
		    "Advertising failed");
	WAIT_FOR_FLAG(link_up);
	for (size_t i = 0U; i < ARRAY_SIZE(cases); i++) {
		atomic_val_t reads = atomic_get(&read_calls);
		atomic_val_t writes = atomic_get(&write_calls);
		atomic_val_t ccc_writes = atomic_get(&ccc_write_calls);
		atomic_val_t ccc_changes = atomic_get(&ccc_changed_calls);
		const struct bt_gatt_ccc_managed_user_data *ccc = service.attrs[3].user_data;
		uint16_t ccc_before = ccc->value;
		uint8_t previous = value;
		uint16_t length;

		arm(cases[i].operation, cases[i].requested);
		bk_sync_send();
		wait_phase(2U, rsp);
		TEST_ASSERT(atomic_get(&read_calls) == reads &&
			    atomic_get(&write_calls) == writes && value == previous &&
			    atomic_get(&ccc_write_calls) == ccc_writes &&
			    atomic_get(&ccc_changed_calls) == ccc_changes &&
			    ccc->value == ccc_before,
			    "Callback/commit occurred before resolution");
		TEST_ASSERT((sys_get_le16(rsp + 59U) & 7U) == 1U,
			    "HELD callback/commit flags are false evidence");
		if (protocol_mode) {
			bk_sync_send();
			WAIT_FOR_FLAG(link_down);
			wait_phase(6U, rsp);
			length = status(rsp);
			TEST_ASSERT(rsp[58] == 7U && rsp[length - 2U] == 9U &&
				    rsp[length - 1U] == 1U,
				    "Second Request did not retain protocol failure");
			TEST_ASSERT((sys_get_le16(rsp + 59U) & 6U) == 0U,
				    "Second Request executed a callback");
			bk_sync_send();
			TEST_PASS("Second outstanding Request failed closed");
			return;
		}
		if (cases[i].decision == 0U) {
			TEST_ASSERT(bt_conn_disconnect(connection,
				BT_HCI_ERR_REMOTE_USER_TERM_CONN) == 0, "Disconnect failed");
			WAIT_FOR_FLAG(link_down);
		} else {
			if (i == 0U) {
				TEST_ASSERT(k_work_submit(&observer_block) >= 0,
					    "Block submit failed");
				TEST_ASSERT(k_sem_take(&observer_entered, K_SECONDS(1)) == 0,
					    "Observer did not enter");
			}
			resolve(cases[i].decision);
			bk_sync_wait();
			if (i == 0U) {
				(void)status(rsp);
				TEST_ASSERT((sys_get_le16(rsp + 59U) & BIT(9)) != 0U &&
					    rsp[57] != 6U, "Response gate conflated with drain");
				k_sem_give(&observer_release);
			}
		}
		wait_phase(6U, rsp);
		length = status(rsp);
		TEST_ASSERT(rsp[length - 1U] == 0U, "Infrastructure failed");
		{
			size_t offset = 75U;

			for (size_t j = 0U; j < 3U; j++) {
				TEST_ASSERT(rsp[offset] <= BT_ATT_FAULT_VALUE_MAX,
					    "Unbounded value receipt");
				offset += 1U + rsp[offset];
			}
			TEST_ASSERT(offset + 24U == length, "Trailing STATUS bytes");
			for (size_t j = 0U; j < 6U; j++) {
				TEST_ASSERT(rsp[offset + j] == 0U, "Retired resource still owned");
			}
		}
		if (cases[i].decision == 2U || cases[i].decision == 0U) {
			TEST_ASSERT((sys_get_le16(rsp + 59U) & 6U) == 0U,
				    "Rejected/disconnected callback invoked");
		} else if (cases[i].normal_error != 0U) {
			TEST_ASSERT((sys_get_le16(rsp + 59U) & (BIT(1) | BIT(2) | BIT(8))) ==
				    (BIT(1) | BIT(8)) && rsp[72] == cases[i].normal_error &&
				    (int16_t)sys_get_le16(rsp + 73U) ==
				    BT_GATT_ERR(cases[i].normal_error) && rsp[length - 2U] == 6U,
				    "Normal managed CCC rejection was replaced by a commit");
		} else if (cases[i].operation != 3U) {
			TEST_ASSERT((sys_get_le16(rsp + 59U) & 6U) == 6U,
				    "Real write/CCC commit not observed");
		}
		if (cases[i].operation == 2U) {
			bool commit = cases[i].decision == 1U;
			uint16_t after = ccc_before;
			bool cfg_write = commit && (ccc_before != 0U || cases[i].requested != 0U);

			if (commit && cases[i].normal_error == 0U) {
				after = cases[i].requested;
				TEST_ASSERT((sys_get_le16(rsp + 59U) & BIT(8)) != 0U &&
					    rsp[72] == 0U && sys_get_le16(rsp + 73U) == 2U &&
					    rsp[length - 2U] == 7U,
					    "CCC success did not preserve the normal callback result");
			}
			TEST_ASSERT(rsp[75] == 2U && rsp[78] == 2U && rsp[81] == 2U &&
				    sys_get_le16(rsp + 76U) == cases[i].requested &&
				    sys_get_le16(rsp + 79U) == ccc_before &&
				    sys_get_le16(rsp + 82U) == after && ccc->value == after,
				    "CCC u16 request/prestate/after receipt changed");
			TEST_ASSERT(atomic_get(&ccc_write_calls) == ccc_writes + cfg_write &&
				    (!cfg_write || ccc_requested == cases[i].requested) &&
				    atomic_get(&ccc_changed_calls) ==
				    ccc_changes + (after != ccc_before),
				    "Managed CCC callback execution did not match normal semantics");
		}
		if (cases[i].decision == 0U) {
			uint8_t stale[57] = {2U};

			TEST_ASSERT(rsp[58] == 6U && rsp[length - 2U] == 5U,
				    "Disconnect receipt lost");
			memcpy(stale + 1U, ticket, sizeof(ticket));
			stale[56] = 1U;
			TEST_ASSERT(control(0x13U, stale, sizeof(stale), rsp) == 2U &&
				    rsp[1] == 3U, "Retired ticket mutation accepted");
		}
		bk_sync_send();
	}
	TEST_PASS("Real held requests, managed CCC, ordered recovery and disconnect");
}

static uint8_t discover_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			   struct bt_gatt_discover_params *params)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(params);
	TEST_ASSERT(attr != NULL, "Characteristic missing");
	remote_handle = ((struct bt_gatt_chrc *)attr->user_data)->value_handle;
	SET_FLAG(discovered);
	return BT_GATT_ITER_STOP;
}

static void scan_cb(const bt_addr_le_t *address, int8_t rssi, uint8_t type,
		    struct net_buf_simple *ad)
{
	ARG_UNUSED(rssi);
	ARG_UNUSED(ad);
	if (type != BT_GAP_ADV_TYPE_ADV_IND) {
		return;
	}
	TEST_ASSERT(bt_le_scan_stop() == 0, "Scan stop failed");
	TEST_ASSERT(bt_conn_le_create(address, BT_CONN_LE_CREATE_CONN,
		BT_LE_CONN_PARAM_DEFAULT, &connection) == 0, "Create failed");
}

static void written(struct bt_conn *conn, uint8_t error, struct bt_gatt_write_params *params)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(params);
	io_error = error;
	SET_FLAG(io_done);
}

static uint8_t read_cb(struct bt_conn *conn, uint8_t error, struct bt_gatt_read_params *params,
		      const void *data, uint16_t length)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(params);
	io_error = error;
	if (data != NULL && length == 1U) {
		read_back = *(const uint8_t *)data;
	}
	SET_FLAG(io_done);
	return BT_GATT_ITER_STOP;
}

static void read_remote(void)
{
	static struct bt_gatt_read_params params;

	UNSET_FLAG(io_done);
	params.func = read_cb;
	params.handle_count = 1U;
	params.single.handle = remote_handle;
	params.single.offset = 0U;
	TEST_ASSERT(bt_gatt_read(connection, &params) == 0, "Read dispatch failed");
}

static void central(void)
{
	static struct bt_gatt_discover_params discover;

	TEST_START("Central fault requests");
	TEST_ASSERT(bk_sync_init() == 0 && bt_enable(NULL) == 0, "Init failed");
	TEST_ASSERT(bt_le_scan_start(BT_LE_SCAN_PASSIVE, scan_cb) == 0, "Scan failed");
	WAIT_FOR_FLAG(link_up);
	discover.uuid = BT_UUID_DECLARE_16(0xfdf1);
	discover.func = discover_cb;
	discover.start_handle = 1U;
	discover.end_handle = 0xffffU;
	discover.type = BT_GATT_DISCOVER_CHARACTERISTIC;
	TEST_ASSERT(bt_gatt_discover(connection, &discover) == 0, "Discover failed");
	WAIT_FOR_FLAG(discovered);
	for (size_t i = 0U; i < ARRAY_SIZE(cases); i++) {
		static struct bt_gatt_write_params params;
		uint8_t bytes[2];
		uint8_t operation = cases[i].operation;
		uint8_t decision = cases[i].decision;

		bk_sync_wait();
		UNSET_FLAG(io_done);
		sys_put_le16(cases[i].requested, bytes);
		if (cases[i].operation == 3U) {
			read_remote();
		} else {
			params.func = written;
			params.handle = remote_handle + (operation == 2U ? 1U : 0U);
			params.offset = 0U;
			params.data = bytes;
			params.length = operation == 2U ? 2U : 1U;
			TEST_ASSERT(bt_gatt_write(connection, &params) == 0,
				    "Write dispatch failed");
		}
		if (protocol_mode) {
			struct net_buf *pdu;

			bk_sync_wait();
			pdu = bt_att_create_pdu(connection, BT_ATT_OP_READ_REQ, 2U);
			TEST_ASSERT(pdu != NULL, "Second Request allocation failed");
			net_buf_add_le16(pdu, remote_handle);
			TEST_ASSERT(bt_att_send(connection, pdu) == 0,
							    "Second Request send failed");
			WAIT_FOR_FLAG(link_down);
			bk_sync_wait();
			TEST_PASS("Illegal pipelined Request disconnected");
			return;
		}
		if (decision == 0U) {
			WAIT_FOR_FLAG(link_down);
		} else {
			WAIT_FOR_FLAG(io_done);
			TEST_ASSERT(io_error == (decision == 2U ? BT_ATT_ERR_UNLIKELY :
								cases[i].normal_error),
				    "Wrong ATT result %u", io_error);
			/* A legal next Request must not wait for the old TX observer to drain. */
			read_remote();
			WAIT_FOR_FLAG(io_done);
			TEST_ASSERT(io_error == 0U && read_back == (i == 0U ? 0x11U : 0x22U),
				    "Ordered same-connection read failed");
			bk_sync_send();
		}
		bk_sync_wait();
	}
	TEST_PASS("Central ATT completions verified");
}

static void protocol_peripheral(void)
{
	protocol_mode = true;
	peripheral();
}

static void protocol_central(void)
{
	protocol_mode = true;
	central();
}

#include "review.inc"

#if defined(CONFIG_ARCH_POSIX)
#define REVIEW_INSTANCE(name, kind) \
	{.test_id = #name "_peripheral", .test_main_f = name##_peripheral}, \
	{.test_id = #name "_central", .test_main_f = name##_central},

static const struct bst_test_instance instances[] = {
	{.test_id = "peripheral", .test_main_f = peripheral},
	{.test_id = "central", .test_main_f = central},
	{.test_id = "protocol_peripheral", .test_main_f = protocol_peripheral},
	{.test_id = "protocol_central", .test_main_f = protocol_central},
	REVIEW_CASES(REVIEW_INSTANCE)
	BSTEST_END_MARKER,
};

static struct bst_test_list *install(struct bst_test_list *tests)
{
	return bst_add_tests(tests, instances);
}

bst_test_install_t test_installers[] = {install, NULL};

int main(void)
{
	bst_main();
	return 0;
}
#else
/* Retain every role so ARM compilation also links real host/Tester paths.
 * This entry never executes a role and is not a substitute for BabbleSim.
 */
#define ARM_ROLE(name, kind) name##_peripheral, name##_central,
static void (*volatile arm_roles[])(void) = {
	peripheral, central, protocol_peripheral, protocol_central,
	REVIEW_CASES(ARM_ROLE)
};

int main(void)
{
	return arm_roles[0] != NULL ? -ENOTSUP : -EINVAL;
}
#endif
