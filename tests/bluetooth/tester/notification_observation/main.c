/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdio.h>
#include <stdlib.h>
#include <zephyr/ztest.h>
#include <zephyr/net_buf.h>
#include <zephyr/spinlock.h>
#include <zephyr/bluetooth/buf.h>
#if defined(NOTIFY_STANDALONE) && defined(__LP64__) && CONFIG_BT_CONN_TX_USER_DATA_SIZE < 16
#undef CONFIG_BT_CONN_TX_USER_DATA_SIZE
#define CONFIG_BT_CONN_TX_USER_DATA_SIZE 16
#endif
#include "conn_internal.h"
#include "att_internal.h"
#include "gatt_internal.h"
#include "smp.h"
#include "l2cap_internal.h"
#include "att_notify_observer.h"
#include "btp/btp.h"
#include "production_btp.inc"

static unsigned int failures;
static unsigned int checks;
#define CHECK(c) do { checks++; if (!(c)) { \
	fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; \
} } while (false)

/* Only kernel/transport dependencies are substituted. All observer and wire logic is production. */
static int lock_depth;
static int64_t fake_uptime;
static k_tid_t current_thread = (k_tid_t)(uintptr_t)1U;
static k_spinlock_key_t test_lock(struct k_spinlock *lock)
{
	k_spinlock_key_t key = {0};

	CHECK(lock_depth == 0);
	lock_depth++;
	return key;
}
static void test_unlock(struct k_spinlock *lock, k_spinlock_key_t key)
{
	CHECK(lock_depth == 1);
	lock_depth--;
}
static int64_t test_uptime(void)
{
	return ++fake_uptime;
}
static k_tid_t test_thread(void)
{
	return current_thread;
}
#define k_spin_lock test_lock
#define k_spin_unlock test_unlock
#define k_uptime_get test_uptime
#define k_current_get test_thread

/* The single-threaded harness checks balanced recursive locks without kernel sections. */
static struct k_mutex dev_lock;
static unsigned int sched_lock_depth;

void k_sched_lock(void)
{
	sched_lock_depth++;
}

void k_sched_unlock(void)
{
	CHECK(sched_lock_depth > 0U);
	sched_lock_depth--;
}

static int test_mutex_lock(struct k_mutex *mutex, k_timeout_t timeout)
{
	ARG_UNUSED(timeout);
	mutex->lock_count++;
	return 0;
}

static int test_mutex_unlock(struct k_mutex *mutex)
{
	CHECK(mutex->lock_count > 0U);
	mutex->lock_count--;
	return 0;
}

#undef K_MUTEX_DEFINE
#define K_MUTEX_DEFINE(name) struct k_mutex name
#define k_mutex_lock test_mutex_lock
#define k_mutex_unlock test_mutex_unlock
#define bt_dev_lock() k_mutex_lock(&dev_lock, K_FOREVER)
#define bt_dev_unlock() k_mutex_unlock(&dev_lock)
#undef NET_BUF_POOL_DEFINE
#define NET_BUF_POOL_DEFINE(name, ...) static struct net_buf_pool name
#include "../src/btp_gatt.c"

#define ATT_CMD_MASK 0x40
#define FAULT_MAX BT_ATT_FAULT_VALUE_MAX
#include "production_types.h"

static struct bt_conn central;
static struct bt_att test_att;
static struct bt_att_chan test_chan;
static struct bt_att_chan *fault_live;
static bool fault_boot_ready;
static uint8_t fault_boot[16];
static uint32_t fault_connection_epoch = 11U;
static uint32_t fault_bearer_epoch = 12U;
static uint32_t fault_database_epoch = 13U;
static struct fault_slot fault;
static const struct bt_att_fault_target *fault_test_target;
static struct k_work_delayable fault_work;
static bool test_pending(const struct k_work_delayable *work)
{
	return false;
}
#define k_work_delayable_is_pending test_pending
#define fault_target fault_test_target
#include "production_fault.inc"
#undef fault_target

struct packet {
	struct bt_att_tx_meta_data meta;
	uint8_t data[64];
	struct net_buf buf;
};
static struct packet packets[128];
static struct packet *reuse_packet;
static size_t packet_count;
static struct bt_att_tx_meta_data *att_get_tx_meta_data(const struct net_buf *buf)
{
	return &CONTAINER_OF(buf, struct packet, buf)->meta;
}
#include "att_notify_observer.inc"

static struct net_buf *queued;

static bool missing_att;
static int submit_error;
static bool synchronous_tx;
static int tx_error;
static bool fail_pdu;
static bool wrong_pdu_handle;
static unsigned int subscribers = 1U;
static unsigned int conn_refs;
static uint8_t permission_error;
static bt_conn_tx_cb_t saved_tx;
static void *saved_cookie;
static uint32_t observed_gatt_callbacks;
static unsigned int null_submissions;
static uint8_t sent_bytes[256];
static uint16_t sent_length;
static unsigned int send_calls;

static void test_fifo_put(struct k_fifo *fifo, void *buf)
{
	CHECK(queued == NULL);
	queued = buf;
}
static void *test_fifo_get(struct k_fifo *fifo, k_timeout_t timeout)
{
	struct net_buf *buf = queued;

	queued = NULL;
	return buf;
}
static void test_prepend(struct k_queue *queue, void *buf)
{
	CHECK(queued == NULL);
	queued = buf;
}
#undef k_fifo_put
#undef k_fifo_get
#define k_fifo_put test_fifo_put
#define k_fifo_get test_fifo_get
#define k_queue_prepend test_prepend

static struct bt_att *att_get(struct bt_conn *conn)
{
	return missing_att ? NULL : &test_att;
}
#include "production_att.inc"

static bool peer_supports_multi;
static unsigned int schedule_calls;
static bool scheduled;
static int64_t first_schedule;
static k_timeout_t scheduled_timeout;
static bool gatt_cf_notify_multi(struct bt_conn *conn)
{
	return peer_supports_multi;
}
static int test_work_schedule(struct k_work_delayable *work, k_timeout_t delay)
{
	schedule_calls++;
	scheduled_timeout = delay;
	if (!scheduled) {
		first_schedule = fake_uptime;
		scheduled = true;
	}
	return 0;
}
#undef K_WORK_DELAYABLE_DEFINE
#define K_WORK_DELAYABLE_DEFINE(name, handler) static struct k_work_delayable name
#define bt_work_schedule test_work_schedule
#include "production_gatt.inc"

uint8_t bt_conn_index(const struct bt_conn *conn)
{
	return 0U;
}
struct bt_conn *bt_conn_lookup_index(uint8_t index)
{
	CHECK(index == 0U);
	return bt_conn_ref(&central);
}

uint8_t bt_conn_enc_key_size(const struct bt_conn *conn)
{
	return 16U;
}
bool bt_conn_is_peer_addr_le(const struct bt_conn *conn, uint8_t id, const bt_addr_le_t *peer)
{
	return id == conn->id && bt_addr_le_eq(&conn->le.dst, peer);
}
const bt_addr_le_t *bt_conn_get_dst(const struct bt_conn *conn)
{
	return &conn->le.dst;
}
int bt_conn_get_info(const struct bt_conn *conn, struct bt_conn_info *info)
{
	info->id = conn->id;
	return 0;
}
struct bt_conn *bt_conn_ref(struct bt_conn *conn)
{
	conn_refs++;
	return conn;
}
void bt_conn_unref(struct bt_conn *conn)
{
	CHECK(conn_refs > 0U);
	conn_refs--;
}
void bt_conn_foreach(enum bt_conn_type type, void (*func)(struct bt_conn *, void *), void *data)
{
	for (unsigned int i = 0U; i < subscribers; i++) {
		func(&central, data);
	}
}
struct bt_gatt_attr *bt_gatt_attr_next(const struct bt_gatt_attr *attr)
{
	return (struct bt_gatt_attr *)attr + 1;
}
uint16_t bt_gatt_attr_get_handle(const struct bt_gatt_attr *attr)
{
	return attr->handle;
}
uint16_t bt_gatt_attr_value_handle(const struct bt_gatt_attr *attr)
{
	return attr->handle + 1U;
}
ssize_t bt_gatt_attr_write_ccc(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			      const void *buf, uint16_t len, uint16_t off, uint8_t flags)
{
	abort();
}
void tester_event(uint8_t service, uint8_t opcode, const void *data, size_t len)
{
	abort();
}
uint8_t bt_gatt_check_perm(struct bt_conn *conn, const struct bt_gatt_attr *attr, uint16_t mask)
{
	return permission_error;
}
int bt_smp_sign(struct bt_conn *conn, struct net_buf *buf)
{
	abort();
}

static struct bt_gatt_indicate_params *pending_indication;

int bt_gatt_indicate(struct bt_conn *conn, struct bt_gatt_indicate_params *params)
{
	CHECK(conn == &central && pending_indication == NULL);
	CHECK(params->data != NULL);
	if (fail_pdu) {
		return -ENOMEM;
	}
	pending_indication = params;
	return 0;
}
int bt_gatt_notify_cb(struct bt_conn *conn, struct bt_gatt_notify_params *params)
{
	/* The existing wrapper's callback/user_data must remain untouched. */
	CHECK(params->func == NULL && params->user_data == NULL);
	observed_gatt_callbacks += params->func != NULL;
	return gatt_notify(conn, params->attr->handle + (wrong_pdu_handle ? 1U : 0U), params);
}
uint16_t bt_att_get_mtu(struct bt_conn *conn)
{
	CHECK(conn == &central);
	return sizeof(packets[0].data);
}
int bt_att_get_max_notify_size(struct bt_conn *conn, enum bt_att_chan_opt chan_opt)
{
	ARG_UNUSED(chan_opt);
	return (int)bt_att_get_mtu(conn) -
	       (int)(sizeof(struct bt_att_hdr) + sizeof(struct bt_att_notify));
}

struct net_buf *bt_att_create_pdu(struct bt_conn *conn, uint8_t op, size_t len)
{
	struct packet *p;

	if (fail_pdu) {
		return NULL;
	}
	CHECK(packet_count < ARRAY_SIZE(packets));
	p = reuse_packet != NULL ? reuse_packet : &packets[packet_count++];
	reuse_packet = NULL;
	memset(p, 0, sizeof(*p));
	net_buf_simple_init_with_data(&p->buf.b, p->data, sizeof(p->data));
	net_buf_simple_reset(&p->buf.b);
	net_buf_add_u8(&p->buf, op);
	p->meta.att_chan = &test_chan;
	return &p->buf;
}
void net_buf_unref(struct net_buf *buf)
{
	/* Execute the same private release hook as the real deferred ATT destroy path. */
	struct bt_att_tx_meta_data meta = *att_get_tx_meta_data(buf);

	att_test_notify_fanout(&meta.notify_trace, BT_ATT_TEST_NOTIFY_RELEASE, meta.err);
}
int bt_l2cap_send_pdu(struct bt_l2cap_le_chan *chan, struct net_buf *buf,
		      bt_conn_tx_cb_t cb, void *user_data)
{
	CHECK(lock_depth == 0);
	send_calls++;
	sent_length = buf->len;
	CHECK(sent_length <= sizeof(sent_bytes));
	memcpy(sent_bytes, buf->data, sent_length);
	if (cb == NULL) {
		CHECK(user_data == NULL);
		null_submissions++;
	}
	if (submit_error != 0) {
		return submit_error;
	}
	saved_tx = cb;
	saved_cookie = user_data;
	if (synchronous_tx && cb != NULL) {
		uint32_t index = (POINTER_TO_UINT(user_data) - 1U) % BT_ATT_TEST_NOTIFY_GROUPS;
		struct bt_att_test_notify_trace *group = &notify_groups[index];
		struct btp_notify_observation_record *r = notify_find(group->cookies[0]);

		CHECK((sys_get_le32(r->flags) & BTP_NO_API_RETURNED) == 0U);
		CHECK(sys_get_le32(r->submit_admitted) == 0U);
		cb(&central, user_data, tx_error);
	}
	net_buf_unref(buf);
	return 0;
}

static uint8_t advertising_policy;
static unsigned int policy_writes;

int tester_gap_set_advertising_policy(uint8_t policy)
{
	advertising_policy = policy;
	policy_writes++;
	return 0;
}

void tester_gap_advertising_state(struct tester_gap_advertising_state *state)
{
	*state = (struct tester_gap_advertising_state){
		.policy = advertising_policy,
		.armed = 1U,
		.restarts = 0x1234U,
		.restart_failures = 0x5678U,
		.last_resume_error = -5,
	};
}
static bool host_ready = true;

bool bt_is_ready(void)
{
	return host_ready;
}

static bool handoff_failed;
uint8_t bt_att_fault_call(bt_att_fault_control_t control, const void *cmd, uint16_t len,
			 void *rsp, uint16_t *rsp_len)
{
	return handoff_failed ? BTP_STATUS_FAILED : control(cmd, len, rsp, rsp_len);
}
uint8_t bt_att_fault_command(uint8_t opcode, const void *cmd, uint16_t len,
			    void *rsp, uint16_t *rsp_len)
{
	abort();
}
#define handlers vendor_handlers
#ifdef __APPLE__
/* Adapt only the ELF section name to the Mach-O host harness. */
#define section(name) section("__DATA,__bt_attest")
#endif
#include "../src/btp_fixture_attestation.c"
#ifdef __APPLE__
#undef section
#endif
#undef handlers

static uint8_t response[BTP_DATA_MAX_SIZE + 1U];
static uint16_t response_len;
static uint8_t owner[16] = {0x51};
static void check_vendor_commands(void)
{
	/* 0x01, 0x10..0x16, 0x20..0x23. A bitmap alone cannot detect duplicate opcodes. */
	const uint8_t expected[] = {0x02U, 0x00U, 0x7fU, 0x00U, 0x0fU};
	uint8_t supported[UINT8_MAX / 8U + 1U] = {0};

	CHECK(BTP_SERVICE_ID_FIXTURE == 0xffU && BTP_INDEX_NONE == 0xffU);
	CHECK(tester_supported_commands(BTP_SERVICE_ID_FIXTURE, supported) == sizeof(expected));
	CHECK(memcmp(supported, expected, sizeof(expected)) == 0);
	for (size_t i = 0U; i < vendor_handler.num; i++) {
		const struct btp_handler *h = &vendor_handler.handlers[i];

		CHECK(find_btp_handler(BTP_SERVICE_ID_FIXTURE, h->opcode) == h);
		CHECK(h->index == BTP_INDEX_NONE);
		if (h->opcode == 0x01U) {
			CHECK(h->expect_len == 0);
		} else if (h->opcode == 0x20U) {
			CHECK(h->expect_len == 1);
		} else if (h->opcode >= 0x21U) {
			CHECK(h->expect_len == BTP_HANDLER_LENGTH_VARIABLE);
		}
	}
}

static void vendor_command(uint8_t opcode, const void *cmd, uint16_t len)
{
	const struct btp_handler *h = find_btp_handler(BTP_SERVICE_ID_FIXTURE, opcode);

	memset(response, 0xa5, sizeof(response));
	response_len = 0U;
	CHECK(h != NULL);
	if (h == NULL) {
		return;
	}
	CHECK(h->func(cmd, len, response, &response_len) == BTP_STATUS_SUCCESS);
	CHECK(response[BTP_DATA_MAX_SIZE] == 0xa5U);
	CHECK(response_len <= BTP_DATA_MAX_SIZE && response[0] == 1U);
}

static uint8_t wire(uint8_t opcode, const void *cmd, uint16_t len)
{
	vendor_command(opcode, cmd, len);
	if (response[1] != BTP_NO_OK) {
		CHECK(response_len == 2U);
	}
	return response[1];
}
static uint8_t configure(bool enabled)
{
	struct btp_notify_observation_configure_cmd cmd = { .version = 1U, .enable = enabled };

	memcpy(cmd.boot, fault_boot, 16U);
	memcpy(cmd.expected_owner, notify_capture.owner, sizeof(cmd.expected_owner));
	sys_put_le32(notify_capture.owner_generation, cmd.expected_owner_generation);
	memcpy(cmd.owner, owner, 16U);
	return wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &cmd, sizeof(cmd));
}
static struct btp_notify_observation_record read_record_owner(uint32_t cookie,
							   const uint8_t record_owner[16])
{
	struct btp_notify_observation_read_cmd cmd = { .version = 1U };
	struct btp_notify_observation_record r;

	memcpy(cmd.boot, fault_boot, 16U);
	memcpy(cmd.owner, record_owner, 16U);
	sys_put_le32(cookie, cmd.sequence);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_READ, &cmd, sizeof(cmd)) == BTP_NO_OK);
	CHECK(response_len == sizeof(r) + 2U);
	memcpy(&r, response + 2U, sizeof(r));
	return r;
}
static struct btp_notify_observation_record read_record(uint32_t cookie)
{
	return read_record_owner(cookie, owner);
}

static struct btp_notify_observation_configure_cmd config_for(const uint8_t next[16], bool enabled)
{
	struct btp_notify_observation_configure_cmd cmd = { .version = 1U, .enable = enabled };

	memcpy(cmd.boot, fault_boot, sizeof(cmd.boot));
	memcpy(cmd.expected_owner, notify_capture.owner, sizeof(cmd.expected_owner));
	sys_put_le32(notify_capture.owner_generation, cmd.expected_owner_generation);
	memcpy(cmd.owner, next, sizeof(cmd.owner));
	return cmd;
}

static void flush_batch(void)
{
	k_tid_t original = current_thread;

	CHECK(notify_scope_cookie == 0U);
	current_thread = (k_tid_t)(uintptr_t)2U;
	notify_mult_process(&nfy_mult_work.work);
	current_thread = original;
	scheduled = false;
}

static const struct bt_uuid_16 declaration_uuid = BT_UUID_INIT_16(0x2803);
static const struct bt_uuid_16 updates_uuid = BT_UUID_INIT_16(0xfff2);
static const struct bt_uuid_16 ccc_uuid = BT_UUID_INIT_16(0x2902);
static struct bt_gatt_ccc_managed_user_data managed;
static uint8_t stored[32];
static struct gatt_value value;
static uint8_t update(uint8_t byte)
{
	struct btp_gatt_set_value_cmd *cmd;
	uint8_t bytes[5] = {41U, 0U, 1U, 0U, byte};
	uint16_t unused;

	cmd = (void *)bytes;
	return set_value(cmd, sizeof(bytes), response, &unused);
}
static void setup(void)
{
	uint16_t length = 0U;
	bool found = false;

	central.id = 1U;
	central.state = BT_CONN_CONNECTED;
	central.le.dst = (bt_addr_le_t){ .type = BT_ADDR_LE_RANDOM,
		.a.val = {1, 2, 3, 4, 5, 0xc6} };
	test_att.conn = &central;
	sys_slist_init(&test_att.chans);
	sys_slist_append(&test_att.chans, &test_chan.node);
	test_chan.att = &test_att;
	test_chan.chan.chan.conn = &central;
	test_chan.chan.tx.cid = BT_L2CAP_CID_ATT;
	atomic_set_bit(test_chan.flags, ATT_CONNECTED);
	fault_live = &test_chan;
	memset(fault_boot, 0x42, sizeof(fault_boot));
	value = (struct gatt_value){ .len = 1U, .capacity = sizeof(stored), .data = stored };
	tester_set_bit(value.flags, GATT_VALUE_CCC_FLAG);
	server_db[0] = (struct bt_gatt_attr)BT_GATT_ATTRIBUTE(
		&declaration_uuid.uuid, BT_GATT_PERM_READ, NULL, NULL, NULL);
	server_db[0].handle = 40U;
	server_db[1] = (struct bt_gatt_attr)BT_GATT_ATTRIBUTE(
		&updates_uuid.uuid, BT_GATT_PERM_READ, read_value, write_value, &value);
	server_db[1].handle = 41U;
	server_db[2] = (struct bt_gatt_attr)BT_GATT_CCC_MANAGED(&managed,
		BT_GATT_PERM_READ | BT_GATT_PERM_WRITE);
	server_db[2].handle = 42U;
	server_db[2].uuid = &ccc_uuid.uuid;
	attr_count = 3U;
	ccc_values[0] = (struct ccc_value){
		.attr = &server_db[0], .ccc = &server_db[2], .value = 1U,
	};
	managed.value = 1U;
	managed.cfg[0].peer = central.le.dst;
	managed.cfg[0].id = central.id;
	managed.cfg[0].value = 1U;
	bt_att_test_notify_register(&tester_notify_observer);
	CHECK(tester_init_fixture_attestation() == BTP_STATUS_SUCCESS);
	check_vendor_commands();
	vendor_command(0x01U, NULL, 0U);
	length = response_len;
	CHECK(length <= BTP_DATA_MAX_SIZE);
	/* Typed wire helpers and actual attestation declare exactly the compiled capability. */
	CHECK(strlen(BTP_NOTIFY_OBSERVATION_CAPABILITY) <= 32U);
	for (size_t offset = 2U; offset < length;) {
		uint16_t size = sys_get_le16(response + offset + 1U);

		if (response[offset] == 8U) {
			CHECK(response[offset + 3U] == 1U);
			CHECK(response[offset + 4U] == strlen(BTP_NOTIFY_OBSERVATION_CAPABILITY));
			CHECK(memcmp(response + offset + 5U, BTP_NOTIFY_OBSERVATION_CAPABILITY,
				     strlen(BTP_NOTIFY_OBSERVATION_CAPABILITY)) == 0);
			found = true;
		}
		offset += 3U + size;
	}
	CHECK(found);
}
static void test_wire_and_default_off(void)
{
	struct btp_notify_observation_configure_cmd cmd = { .version = 1U, .enable = 1U };
	const uint8_t one_shot = 0U;
	const uint8_t trailing[] = {1U, 0U};
	const uint8_t persistent[] = {1U, 1U, 1U, 0U, 0x34U, 0x12U, 0x78U, 0x56U, 0xfbU};
	uint8_t query = 1U;

	CHECK(BTP_NOTIFY_OBSERVATION_QUERY == 0x23U);
	CHECK(BTP_NOTIFY_OBSERVATION_CONFIGURE == 0x21U);
	CHECK(BTP_NOTIFY_OBSERVATION_READ == 0x22U);
	CHECK(set_advertising_policy(NULL, 0U, response, &response_len) == BTP_STATUS_FAILED);
	CHECK(set_advertising_policy(trailing, sizeof(trailing), response, &response_len) ==
	      BTP_STATUS_FAILED);
	CHECK(policy_writes == 0U);
	vendor_command(0x20U, &one_shot, sizeof(one_shot));
	CHECK(response_len == 9U && response[1] == one_shot);
	CHECK(policy_writes == 1U && advertising_policy == one_shot);
	host_ready = false;
	CHECK(wire(BTP_NOTIFY_OBSERVATION_QUERY, &query, 1U) == BTP_NO_NOT_READY);
	fault_boot_ready = true;
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &cmd, sizeof(cmd)) == BTP_NO_NOT_READY);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_QUERY, &query, 1U) == BTP_NO_OK);
	host_ready = true;
	CHECK(policy_writes == 1U && advertising_policy == one_shot);
	CHECK(response_len == sizeof(struct btp_notify_observation_query_rp));
	CHECK(((struct btp_notify_observation_query_rp *)response)->enabled == 0U);
	CHECK(update(0xef) == BTP_STATUS_SUCCESS);
	CHECK(notify_capture.sequence == 0U && null_submissions == 1U && saved_tx == NULL);
	CHECK(tester_notify_observation_command(0x20U, &query, 1U, response, &response_len) ==
	      BTP_STATUS_SUCCESS);
	CHECK(response_len == 2U && response[1] == BTP_NO_INVALID);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_QUERY, &query, 0U) == BTP_NO_VERSION);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_QUERY, trailing, sizeof(trailing)) == BTP_NO_INVALID);
	vendor_command(0x20U, &query, 1U);
	CHECK(response_len == sizeof(persistent));
	CHECK(memcmp(response, persistent, sizeof(persistent)) == 0);
	query = 2U;
	CHECK(set_advertising_policy(&query, 1U, response, &response_len) == BTP_STATUS_FAILED);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_QUERY, &query, 1U) == BTP_NO_VERSION);
	CHECK(policy_writes == 2U && advertising_policy == 1U);
	memcpy(cmd.owner, owner, 16U);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &cmd, sizeof(cmd)) == BTP_NO_BOOT_MISMATCH);
	memcpy(cmd.boot, fault_boot, 16U);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &cmd, sizeof(cmd) - 1U) == BTP_NO_INVALID);
	CHECK(configure(true) == BTP_NO_OK);
	cmd.enable = 2U;
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &cmd, sizeof(cmd)) == BTP_NO_INVALID);
	cmd.enable = 1U;
	cmd.owner[0]++;
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &cmd, sizeof(cmd)) == BTP_NO_OWNER_MISMATCH);
	handoff_failed = true;
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &cmd, sizeof(cmd)) == BTP_NO_NOT_READY);
	query = 1U;
	CHECK(wire(BTP_NOTIFY_OBSERVATION_QUERY, &query, 1U) == BTP_NO_NOT_READY);
	handoff_failed = false;
	CHECK(wire(BTP_NOTIFY_OBSERVATION_QUERY, &query, 1U) == BTP_NO_OK);
	CHECK(response_len == 156U && notify_capture.enabled && notify_capture.sequence == 0U);
	CHECK(policy_writes == 2U && advertising_policy == 1U);
}
static void test_gates_and_submission(void)
{
	struct btp_notify_observation_record r;
	uint32_t sequence;

	/* Actual per-peer CCC stays 1, but the separate cached gate is zero. */
	ccc_values[0].value = 0U;
	CHECK(update(0xe1) == BTP_STATUS_SUCCESS);
	r = read_record(1U);
	CHECK(r.decision == BTP_NO_CCC_ZERO && stored[0] == 0xe1);
	CHECK(r.cached_ccc == 0U && sys_get_le16(r.aggregate_ccc) == 1U);
	CHECK((r.ccc_flags & BTP_NO_PER_PEER_VALID) == 0U);
	CHECK(sys_get_le32(r.flags) == BTP_NO_UPDATED);
	ccc_values[0].value = 1U;
	synchronous_tx = true;
	CHECK(update(0xe1) == BTP_STATUS_SUCCESS);
	sequence = notify_capture.sequence;
	r = read_record(sequence);
	CHECK(r.decision == BTP_NO_NOTIFY_SELECTED && r.subscriber_count == 1U);
	CHECK(sys_get_le16(r.per_peer_ccc) == 1U && sys_get_le16(r.value_handle) == 41U);
	CHECK(r.selected_local_id == central.id &&
	      memcmp(r.selected_peer, &central.le.dst, 7U) == 0);
	CHECK(r.value[0] == 0xe1 && r.copied_length == 1U);
	CHECK(sys_get_le32(r.connection_epoch) == 11U && sys_get_le32(r.bearer_epoch) == 12U);
	CHECK(sys_get_le32(r.database_epoch) == 13U);
	CHECK(sys_get_le32(r.submit_attempts) == 1U && sys_get_le32(r.submit_admitted) == 1U);
	CHECK(sys_get_le32(r.tx_callbacks) == 1U && sys_get_le32(r.tx_errno) == 0U);
	CHECK(sys_get_le64(r.times[BTP_NO_TX_TIME]) < sys_get_le64(r.times[BTP_NO_RETURN_TIME]));
	CHECK((sys_get_le32(r.flags) & (BTP_NO_ATT_QUEUED | BTP_NO_BUFFER_RELEASED |
		BTP_NO_TX_CALLBACK | BTP_NO_API_RETURNED)) == (BTP_NO_ATT_QUEUED |
		BTP_NO_BUFFER_RELEASED | BTP_NO_TX_CALLBACK | BTP_NO_API_RETURNED));
	CHECK(observed_gatt_callbacks == 0U && conn_refs == 0U);
	synchronous_tx = false;
	permission_error = BT_ATT_ERR_AUTHENTICATION;
	CHECK(update(0x22) == BTP_STATUS_FAILED);
	r = read_record(notify_capture.sequence);
	CHECK((int32_t)sys_get_le32(r.api_errno) == -EPERM);
	CHECK((sys_get_le32(r.flags) & BTP_NO_PDU_SEEN) == 0U);
	permission_error = 0U;
	fail_pdu = true;
	CHECK(update(0x22) == BTP_STATUS_FAILED);
	r = read_record(notify_capture.sequence);
	CHECK((int32_t)sys_get_le32(r.api_errno) == -ENOMEM);
	CHECK((sys_get_le32(r.flags) & BTP_NO_PDU_SEEN) == 0U);
	fail_pdu = false;
	missing_att = true;
	CHECK(update(0x23) == BTP_STATUS_FAILED);
	r = read_record(notify_capture.sequence);
	CHECK((sys_get_le32(r.flags) & BTP_NO_ATT_REJECTED) != 0U);
	CHECK((int32_t)sys_get_le32(r.att_errno) == -ENOTCONN);
	missing_att = false;
	for (subscribers = 0U; subscribers <= 2U; subscribers += 2U) {
		CHECK(update(0x24) == BTP_STATUS_FAILED);
		r = read_record(notify_capture.sequence);
		CHECK(r.decision == BTP_NO_SELECTION_FAILED && r.subscriber_count == subscribers);
		CHECK((sys_get_le32(r.flags) & BTP_NO_API_CALLED) == 0U);
	}
	subscribers = 1U;
	CHECK(conn_refs == 0U);
}

static void complete_indication(uint8_t err)
{
	struct bt_gatt_indicate_params *params = pending_indication;
	bool valid = params != NULL && params->func != NULL && params->destroy != NULL;

	CHECK(valid);
	if (!valid) {
		return;
	}

	params->func(&central, params, err);
	/* The host still owns the parameters between the result and destroy callbacks. */
	CHECK(update(0x55) == BTP_STATUS_FAILED);
	params->destroy(params);
	pending_indication = NULL;
}

static void test_indication_lifetime(void)
{
	struct btp_gatt_set_value_cmd empty = { .attr_id = sys_cpu_to_le16(41U) };
	struct btp_notify_observation_record record;
	uint16_t len = 0U;
	uint32_t updates;

	ccc_values[0].value = BT_GATT_CCC_INDICATE;
	managed.value = BT_GATT_CCC_INDICATE;
	managed.cfg[0].value = BT_GATT_CCC_INDICATE;
	/* Each failure before submission must leave the next attempt free to proceed. */
	value.capacity = 0U;
	CHECK(update(0x51) == BTP_STATUS_FAILED);
	value.capacity = sizeof(stored);
	subscribers = 0U;
	CHECK(update(0x52) == BTP_STATUS_FAILED && stored[0] == 0x52);
	subscribers = 1U;
	fail_pdu = true;
	CHECK(update(0x53) == BTP_STATUS_FAILED && stored[0] == 0x53);
	fail_pdu = false;
	CHECK(update(0x54) == BTP_STATUS_SUCCESS);
	record = read_record(notify_capture.sequence);
	CHECK(record.decision == BTP_NO_OTHER_MODE && sys_get_le32(record.flags) == BTP_NO_UPDATED);
	updates = notify_capture.counters[BTP_NO_UPDATES];
	CHECK(set_value(&empty, sizeof(empty), response, &len) == BTP_STATUS_FAILED);
	complete_indication(0U);
	CHECK(value.len == 1U && stored[0] == 0x54);
	CHECK(notify_capture.counters[BTP_NO_UPDATES] == updates);
	record = read_record(notify_capture.sequence);
	CHECK(record.decision == BTP_NO_STORAGE_FAILED && sys_get_le32(record.flags) == 0U);
	CHECK(record.copied_length == 1U && record.value[0] == 0x55);

	value.data = NULL;
	value.len = 0U;
	value.capacity = 0U;
	CHECK(set_value(&empty, sizeof(empty), response, &len) == BTP_STATUS_SUCCESS);
	CHECK(pending_indication != NULL && pending_indication->len == 0U);
	complete_indication(BT_ATT_ERR_UNLIKELY);
	CHECK(conn_refs == 0U && atomic_get(&indicate_in_flight) == 0);
	value.data = stored;
	value.capacity = sizeof(stored);
	ccc_values[0].value = BT_GATT_CCC_NOTIFY;
	managed.value = BT_GATT_CCC_NOTIFY;
	managed.cfg[0].value = BT_GATT_CCC_NOTIFY;
}

static void test_channel_and_metadata_errors(void)
{
	struct btp_notify_observation_record r;
	uint32_t sequence;

	atomic_clear_bit(test_chan.flags, ATT_CONNECTED);
	CHECK(update(0x25) == BTP_STATUS_SUCCESS);
	sequence = notify_capture.sequence;
	r = read_record(sequence);
	CHECK(sys_get_le32(r.queue_retries) == 1U);
	CHECK((int32_t)sys_get_le32(r.queue_errno) == -EINVAL);
	CHECK(sys_get_le32(r.submit_attempts) == 0U && queued != NULL);
	atomic_set_bit(test_chan.flags, ATT_CONNECTED);
	att_send_process(&test_att);
	r = read_record(sequence);
	CHECK(sys_get_le32(r.submit_admitted) == 1U);
	saved_tx(&central, saved_cookie, -EIO);
	r = read_record(sequence);
	CHECK(sys_get_le32(r.tx_callbacks) == 1U && (int32_t)sys_get_le32(r.tx_errno) == -EIO);
	CHECK((sys_get_le32(r.flags) & BTP_NO_INCOMPLETE) == 0U);
	saved_tx(&central, saved_cookie, 0);
	r = read_record(sequence);
	CHECK(sys_get_le32(r.tx_callbacks) == 1U);
	CHECK((int32_t)sys_get_le32(r.tx_errno) == -EIO);
	wrong_pdu_handle = true;
	CHECK(update(0x26) == BTP_STATUS_SUCCESS);
	r = read_record(notify_capture.sequence);
	CHECK((sys_get_le32(r.flags) & (BTP_NO_PDU_MISMATCH | BTP_NO_INCOMPLETE)) ==
	      (BTP_NO_PDU_MISMATCH | BTP_NO_INCOMPLETE));
	wrong_pdu_handle = false;
	/* A channel rejection followed by buffer retirement is still not a TX callback. */
	submit_error = -EAGAIN;
	CHECK(update(0x27) == BTP_STATUS_SUCCESS);
	net_buf_unref(queued);
	queued = NULL;
	r = read_record(notify_capture.sequence);
	CHECK((sys_get_le32(r.flags) & BTP_NO_BUFFER_RELEASED) != 0U);
	CHECK((int32_t)sys_get_le32(r.buffer_errno) == -EAGAIN);
	CHECK((sys_get_le32(r.flags) & BTP_NO_TX_CALLBACK) == 0U);
	submit_error = 0;
}

static void test_deferred_batches(void)
{
	const uint8_t pair[] = {0x23, 41, 0, 1, 0, 0x50, 41, 0, 1, 0, 0x50};
	const uint8_t single[] = {0x1b, 41, 0, 0x50};
	struct btp_notify_observation_record a, b;
	uint32_t first, second, previous;
	unsigned int calls, schedules;
	int64_t deadline;
	bt_conn_tx_cb_t callback;
	void *token;

	peer_supports_multi = true;
	previous = notify_capture.sequence;
	CHECK(configure(false) == BTP_NO_OK);
	calls = send_calls;
	schedules = schedule_calls;
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	CHECK(send_calls == calls && nfy_mult[0] != NULL);
	deadline = first_schedule;
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	CHECK(first_schedule == deadline && schedule_calls == schedules + 2U);
	CHECK(scheduled_timeout.ticks == K_MSEC(1).ticks);
	CHECK(notify_capture.sequence == previous);
	CHECK(att_get_tx_meta_data(nfy_mult[0])->func == NULL);
	CHECK(att_get_tx_meta_data(nfy_mult[0])->user_data == NULL);
	CHECK(att_get_tx_meta_data(nfy_mult[0])->attr_count == 2U);
	flush_batch();
	CHECK(send_calls == calls + 1U && saved_tx == NULL);
	CHECK(sent_length == sizeof(pair) && memcmp(sent_bytes, pair, sizeof(pair)) == 0);

	CHECK(configure(true) == BTP_NO_OK);
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	first = notify_capture.sequence;
	a = read_record(first);
	CHECK((sys_get_le32(a.flags) & (BTP_NO_BOUND | BTP_NO_BATCH_APPEND)) ==
	      (BTP_NO_BOUND | BTP_NO_BATCH_APPEND));
	CHECK((sys_get_le32(a.flags) & BTP_NO_PDU_SEEN) == 0U);
	CHECK(sys_get_le16(a.entry_index) == 1U);
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	second = notify_capture.sequence;
	CHECK(send_calls == calls + 1U);
	CHECK(att_get_tx_meta_data(nfy_mult[0])->func == NULL &&
	      att_get_tx_meta_data(nfy_mult[0])->user_data == NULL);
	flush_batch();
	CHECK(send_calls == calls + 2U);
	/* Capture changes sideband only: exact original bytes and one original work flush. */
	CHECK(sent_length == sizeof(pair) && memcmp(sent_bytes, pair, sizeof(pair)) == 0);
	a = read_record(first);
	b = read_record(second);
	CHECK(a.pdu_opcode == 0x23 && b.pdu_opcode == 0x23);
	CHECK(sys_get_le32(a.pdu_sequence) == sys_get_le32(b.pdu_sequence));
	CHECK(sys_get_le16(a.pdu_entries) == 2U && a.pdu_tracked == 2U);
	CHECK(sys_get_le16(b.entry_index) == 2U);
	CHECK((sys_get_le32(a.flags) & BTP_NO_BUFFER_RELEASED) != 0U);
	CHECK((sys_get_le32(a.flags) & BTP_NO_TX_CALLBACK) == 0U);
	saved_tx(&central, saved_cookie, 0);
	a = read_record(first);
	b = read_record(second);
	CHECK(sys_get_le32(a.tx_callbacks) == 1U && sys_get_le32(b.tx_callbacks) == 1U);

	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	first = notify_capture.sequence;
	calls = send_calls;
	CHECK(gatt_notify_flush(&central) == 0);
	flush_batch();
	CHECK(send_calls == calls + 1U);
	CHECK(sent_length == sizeof(single) && memcmp(sent_bytes, single, sizeof(single)) == 0);
	a = read_record(first);
	CHECK(a.pdu_opcode == 0x1b && sys_get_le16(a.pdu_entries) == 1U);
	CHECK((sys_get_le32(a.flags) & BTP_NO_BATCH_APPEND) != 0U);
	callback = saved_tx;
	token = saved_cookie;
	/* Reuse the host buffer while its connection/HCI callback is still outstanding. */
	reuse_packet = &packets[packet_count - 1U];
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	second = notify_capture.sequence;
	flush_batch();
	callback(&central, token, 0);
	a = read_record(first);
	b = read_record(second);
	CHECK(sys_get_le32(a.tx_callbacks) == 1U && sys_get_le32(b.tx_callbacks) == 0U);
	saved_tx(&central, saved_cookie, 0);

	CHECK(update(0x51) == BTP_STATUS_SUCCESS);
	first = notify_capture.sequence;
	CHECK(update(0x52) == BTP_STATUS_SUCCESS);
	second = notify_capture.sequence;
	flush_batch();
	a = read_record(first);
	b = read_record(second);
	CHECK(a.value[0] == 0x51 && b.value[0] == 0x52 && stored[0] == 0x52);
	CHECK(sent_length == 11U && sent_bytes[5] == 0x51 && sent_bytes[10] == 0x52);
	saved_tx(&central, saved_cookie, 0);

	/* Observed/unobserved entries share the original NULL callback metadata. */
	CHECK(configure(false) == BTP_NO_OK);
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	CHECK(configure(true) == BTP_NO_OK);
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	first = notify_capture.sequence;
	CHECK(configure(false) == BTP_NO_OK);
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	CHECK(configure(true) == BTP_NO_OK);
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	second = notify_capture.sequence;
	calls = send_calls;
	flush_batch();
	CHECK(send_calls == calls + 1U && sent_length == 21U && sent_bytes[0] == 0x23);
	a = read_record(first);
	b = read_record(second);
	CHECK(sys_get_le16(a.entry_index) == 2U && sys_get_le16(b.entry_index) == 4U);
	CHECK(sys_get_le16(a.pdu_entries) == 4U && a.pdu_tracked == 2U);
	CHECK(a.trace_loss == 0U && b.trace_loss == 0U);
	saved_tx(&central, saved_cookie, 0);

	/* A buffer-full flush during the next call must keep the previous update's token. */
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	first = notify_capture.sequence;
	nfy_mult[0]->b.size = nfy_mult[0]->len;
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	second = notify_capture.sequence;
	a = read_record(first);
	b = read_record(second);
	CHECK((sys_get_le32(a.flags) & BTP_NO_PDU_SEEN) != 0U);
	CHECK((sys_get_le32(b.flags) & BTP_NO_PDU_SEEN) == 0U);
	saved_tx(&central, saved_cookie, 0);
	flush_batch();
	saved_tx(&central, saved_cookie, 0);

	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	first = notify_capture.sequence;
	submit_error = -ENOBUFS;
	flush_batch();
	a = read_record(first);
	CHECK((int32_t)sys_get_le32(a.api_errno) == 0);
	CHECK(sys_get_le32(a.queue_retries) == 1U && sys_get_le32(a.submit_admitted) == 0U);
	CHECK(queued != NULL && nfy_mult[0] == NULL);
	submit_error = 0;
	att_send_process(&test_att);
	saved_tx(&central, saved_cookie, -ESHUTDOWN);
	a = read_record(first);
	CHECK(sys_get_le32(a.submit_attempts) == 2U);
	CHECK((int32_t)sys_get_le32(a.tx_errno) == -ESHUTDOWN);
	fail_pdu = true;
	CHECK(update(0x50) == BTP_STATUS_FAILED);
	a = read_record(notify_capture.sequence);
	CHECK((int32_t)sys_get_le32(a.api_errno) == -ENOMEM);
	CHECK((sys_get_le32(a.flags) & BTP_NO_BOUND) == 0U);
	fail_pdu = false;

	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	first = notify_capture.sequence;
	notify_observer->disconnected();
	calls = send_calls;
	cleanup_notify(&central);
	scheduled = false;
	a = read_record(first);
	CHECK(send_calls == calls && nfy_mult[0] == NULL);
	CHECK((sys_get_le32(a.flags) & (BTP_NO_DISCONNECTED | BTP_NO_BUFFER_RELEASED)) ==
	      (BTP_NO_DISCONNECTED | BTP_NO_BUFFER_RELEASED));
	CHECK((sys_get_le32(a.flags) & (BTP_NO_PDU_SEEN | BTP_NO_TX_CALLBACK)) == 0U);
	peer_supports_multi = false;
}

static void test_owner_rotation(void)
{
	uint8_t previous_owner[16], next[16] = {0x62};
	struct btp_notify_observation_configure_cmd rotate, stale;
	struct btp_notify_observation_read_cmd read = { .version = 1U };
	struct btp_notify_observation_record a, b;
	uint32_t first, second, generation;
	bt_conn_tx_cb_t late;
	void *late_token;
	uint8_t query = 1U;

	memcpy(previous_owner, owner, sizeof(owner));
	peer_supports_multi = true;
	generation = notify_capture.owner_generation;
	CHECK(update(0x60) == BTP_STATUS_SUCCESS);
	first = notify_capture.sequence;
	rotate = config_for(next, false);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &rotate, sizeof(rotate)) == BTP_NO_BUSY);
	stale = config_for(owner, false);
	CHECK(configure(false) == BTP_NO_OK);
	rotate = config_for(next, true);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &rotate, sizeof(rotate)) == BTP_NO_BUSY);
	rotate.enable = 0U;
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &rotate, sizeof(rotate)) == BTP_NO_OK);
	memcpy(owner, next, sizeof(owner));
	CHECK(notify_capture.sequence == first &&
	      notify_capture.owner_generation == generation + 1U);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &stale, sizeof(stale)) ==
	      BTP_NO_OWNER_MISMATCH);
	CHECK(configure(true) == BTP_NO_OK);
	CHECK(update(0x60) == BTP_STATUS_SUCCESS);
	second = notify_capture.sequence;
	/* Same bytes in one PDU, distinct lexical cookies and immutable record owners. */
	flush_batch();
	a = read_record_owner(first, previous_owner);
	b = read_record(second);
	CHECK(sys_get_le32(a.pdu_sequence) == sys_get_le32(b.pdu_sequence));
	CHECK(sys_get_le32(a.owner_generation) == generation);
	CHECK(sys_get_le32(b.owner_generation) == generation + 1U);
	saved_tx(&central, saved_cookie, 0);
	a = read_record_owner(first, previous_owner);
	b = read_record(second);
	CHECK(sys_get_le32(a.tx_callbacks) == 1U && sys_get_le32(b.tx_callbacks) == 1U);
	memcpy(read.boot, fault_boot, sizeof(read.boot));
	memcpy(read.owner, owner, sizeof(read.owner));
	sys_put_le32(first, read.sequence);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_READ, &read, sizeof(read)) == BTP_NO_OWNER_MISMATCH);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_QUERY, &query, 1U) == BTP_NO_OK);
	CHECK(((struct btp_notify_observation_query_rp *)response)->profile == 2U);
	CHECK(((struct btp_notify_observation_query_rp *)response)->batch_flags ==
	      (BTP_NO_BATCH_COMPILED | BTP_NO_AUTO_BATCHING | BTP_NO_LIVE_PEER |
	       BTP_NO_PEER_BATCHING));
	CHECK(sys_get_le16(((struct btp_notify_observation_query_rp *)response)->flush_ms) == 1U);
	CHECK(configure(false) == BTP_NO_OK);
	rotate = config_for(previous_owner, false);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &rotate, sizeof(rotate)) == BTP_NO_OK);
	memcpy(owner, previous_owner, sizeof(owner));
	CHECK(configure(true) == BTP_NO_OK);
	/* Even reuse of a nonce cannot revive the stale generation's disable command. */
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &stale, sizeof(stale)) ==
	      BTP_NO_STALE_OWNER);
	CHECK(notify_capture.enabled && notify_capture.sequence == second);
	/* Rotate again with an already-submitted, buffer-released PDU awaiting HCI completion. */
	CHECK(update(0x64) == BTP_STATUS_SUCCESS);
	first = notify_capture.sequence;
	flush_batch();
	late = saved_tx;
	late_token = saved_cookie;
	CHECK(configure(false) == BTP_NO_OK);
	rotate = config_for(next, false);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &rotate, sizeof(rotate)) == BTP_NO_OK);
	memcpy(owner, next, sizeof(owner));
	CHECK(configure(true) == BTP_NO_OK);
	CHECK(update(0x64) == BTP_STATUS_SUCCESS);
	second = notify_capture.sequence;
	flush_batch();
	late(&central, late_token, 0);
	a = read_record_owner(first, previous_owner);
	b = read_record(second);
	CHECK(sys_get_le32(a.tx_callbacks) == 1U && sys_get_le32(b.tx_callbacks) == 0U);
	saved_tx(&central, saved_cookie, 0);
	CHECK(configure(false) == BTP_NO_OK);
	rotate = config_for(previous_owner, false);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &rotate, sizeof(rotate)) == BTP_NO_OK);
	memcpy(owner, previous_owner, sizeof(owner));
	CHECK(configure(true) == BTP_NO_OK);
	b = read_record_owner(second, next);
	CHECK(sys_get_le32(b.tx_callbacks) == 1U);
	peer_supports_multi = false;
}

static void test_trace_bounds(void)
{
	struct btp_notify_observation_record before, after;
	bt_conn_tx_cb_t late, callbacks[BT_ATT_TEST_NOTIFY_GROUPS + 1U];
	void *token, *tokens[BT_ATT_TEST_NOTIFY_GROUPS + 1U];
	uint32_t first, unmatched;
	unsigned int calls;

	ccc_values[0].value = 1U;
	peer_supports_multi = true;
	calls = send_calls;
	for (uint8_t i = 0U; i <= BT_ATT_TEST_NOTIFY_COOKIES; i++) {
		CHECK(update(0x61) == BTP_STATUS_SUCCESS);
	}
	first = notify_capture.sequence - BT_ATT_TEST_NOTIFY_COOKIES;
	before = read_record(notify_capture.sequence);
	CHECK(before.trace_loss == BT_ATT_TEST_NOTIFY_VECTOR_LOSS);
	CHECK(sys_get_le16(before.entry_index) == 9U);
	CHECK((sys_get_le32(before.flags) & BTP_NO_BOUND) != 0U);
	flush_batch();
	CHECK(send_calls == calls + 1U && sent_length == 46U && sent_bytes[0] == 0x23);
	before = read_record(first + 1U);
	CHECK(sys_get_le16(before.pdu_entries) == 9U && before.pdu_tracked == 8U);
	CHECK((before.trace_loss & BT_ATT_TEST_NOTIFY_VECTOR_LOSS) != 0U);
	saved_tx(&central, saved_cookie, 0);
	after = read_record(notify_capture.sequence);
	CHECK((sys_get_le32(after.flags) & BTP_NO_TX_CALLBACK) == 0U);
	CHECK((notify_capture.trace_loss & BT_ATT_TEST_NOTIFY_VECTOR_LOSS) != 0U);
	peer_supports_multi = false;
	for (uint8_t i = 0U; i <= BT_ATT_TEST_NOTIFY_GROUPS; i++) {
		CHECK(update(0x62) == BTP_STATUS_SUCCESS);
		callbacks[i] = saved_tx;
		tokens[i] = saved_cookie;
	}
	late = callbacks[0];
	token = tokens[0];
	before = read_record(notify_capture.sequence);
	unmatched = notify_capture.counters[BTP_NO_UNMATCHED];
	late(&central, token, 0);
	after = read_record(notify_capture.sequence);
	CHECK(memcmp(&before, &after, sizeof(before)) == 0);
	CHECK(notify_capture.counters[BTP_NO_UNMATCHED] == unmatched + 1U);
	CHECK((notify_capture.trace_loss & BT_ATT_TEST_NOTIFY_GROUP_LOSS) != 0U);
	for (uint8_t i = 1U; i <= BT_ATT_TEST_NOTIFY_GROUPS; i++) {
		callbacks[i](&central, tokens[i], 0);
	}
	/* Exhaustion of the separate PDU token never suppresses the ordinary BLE PDU. */
	notify_pdu_sequence = UINT32_MAX;
	CHECK(update(0x63) == BTP_STATUS_SUCCESS);
	after = read_record(notify_capture.sequence);
	CHECK(saved_tx == NULL && (after.trace_loss & BT_ATT_TEST_NOTIFY_TOKEN_LOSS) != 0U);
	CHECK(sys_get_le32(after.submit_admitted) == 1U);
}

static void test_retry_late_and_bounds(void)
{
	struct btp_notify_observation_configure_cmd foreign = { .version = 1U };
	struct btp_notify_observation_read_cmd evicted = { .version = 1U };
	uint8_t payload[21];
	struct set_value exact = { .value = payload, .len = 20U };
	struct set_value data = { .value = payload, .len = 21U };
	struct btp_notify_observation_record before, after;
	bt_conn_tx_cb_t late;
	void *late_cookie;
	uint32_t sequence;
	uint32_t unmatched;

	for (size_t i = 0U; i < sizeof(payload); i++) {
		payload[i] = (uint8_t)i;
	}
	submit_error = -ENOBUFS;
	CHECK(update(0x30) == BTP_STATUS_SUCCESS);
	sequence = notify_capture.sequence;
	before = read_record(sequence);
	CHECK(queued != NULL && sys_get_le32(before.submit_attempts) == 1U);
	CHECK(sys_get_le32(before.queue_retries) == 1U);
	CHECK((int32_t)sys_get_le32(before.queue_errno) == -ENOBUFS);
	CHECK(sys_get_le32(before.submit_admitted) == 0U);
	CHECK((int32_t)sys_get_le32(before.submit_errno) == -ENOBUFS);
	CHECK((sys_get_le32(before.flags) & BTP_NO_TX_CALLBACK) == 0U);
	submit_error = 0;
	att_send_process(&test_att);
	after = read_record(sequence);
	CHECK(sys_get_le32(after.submit_attempts) == 2U &&
	      sys_get_le32(after.submit_admitted) == 1U);
	late = saved_tx;
	late_cookie = saved_cookie;
	CHECK(configure(false) == BTP_NO_OK);
	late(&central, late_cookie, -ESHUTDOWN);
	after = read_record(sequence);
	CHECK((int32_t)sys_get_le32(after.tx_errno) == -ESHUTDOWN);
	CHECK(update(0x31) == BTP_STATUS_SUCCESS && notify_capture.sequence == sequence);
	CHECK(saved_tx == NULL);
	memcpy(foreign.boot, fault_boot, sizeof(foreign.boot));
	memcpy(foreign.owner, owner, sizeof(foreign.owner));
	foreign.owner[0]++;
	CHECK(wire(BTP_NOTIFY_OBSERVATION_CONFIGURE, &foreign, sizeof(foreign)) ==
	      BTP_NO_OWNER_MISMATCH);
	CHECK(configure(true) == BTP_NO_OK);
	ccc_values[0].value = 0U;
	for (unsigned int i = 0U; i < BTP_NOTIFY_OBSERVATION_CAPACITY; i++) {
		CHECK(update(0x32) == BTP_STATUS_SUCCESS);
	}
	before = read_record(notify_capture.sequence);
	unmatched = notify_capture.counters[BTP_NO_UNMATCHED];
	late(&central, late_cookie, 0);
	after = read_record(notify_capture.sequence);
	CHECK(memcmp(&before, &after, sizeof(before)) == 0);
	CHECK(notify_capture.counters[BTP_NO_UNMATCHED] == unmatched + 1U);
	memcpy(evicted.boot, fault_boot, sizeof(evicted.boot));
	memcpy(evicted.owner, owner, sizeof(evicted.owner));
	sys_put_le32(sequence, evicted.sequence);
	CHECK(wire(BTP_NOTIFY_OBSERVATION_READ, &evicted, sizeof(evicted)) == BTP_NO_NOT_FOUND);
	CHECK((notify_capture.flags & (BTP_NO_EVICTED | BTP_NO_HISTORY_INCOMPLETE)) != 0U);
	notify_observer->disconnected();
	after = read_record(notify_capture.sequence);
	CHECK((sys_get_le32(after.flags) & BTP_NO_DISCONNECTED) != 0U);
	CHECK((sys_get_le32(after.flags) & BTP_NO_TX_CALLBACK) == 0U);
	/* CCC metadata, update-only gates and validation errors do not submit a PDU. */
	value.flags[0] = 0U;
	CHECK(update(0x33) == BTP_STATUS_SUCCESS);
	after = read_record(notify_capture.sequence);
	CHECK(after.decision == BTP_NO_NO_CCC_FLAG);
	tester_set_bit(value.flags, GATT_VALUE_CCC_FLAG);
	ccc_values[0].attr = NULL;
	CHECK(update(0x34) == BTP_STATUS_SUCCESS);
	after = read_record(notify_capture.sequence);
	CHECK(after.decision == BTP_NO_NO_ASSOCIATION);
	ccc_values[0].attr = &server_db[0];
	ccc_values[0].value = 4U;
	CHECK(update(0x35) == BTP_STATUS_FAILED);
	after = read_record(notify_capture.sequence);
	CHECK(after.decision == BTP_NO_UNSUPPORTED_CCC);
	ccc_values[0].value = 0U;
	/* No backing server pool is available to grow the value. */
	value.capacity = 0U;
	CHECK(update(0x36) == BTP_STATUS_FAILED);
	value.capacity = sizeof(stored);
	after = read_record(notify_capture.sequence);
	CHECK(after.decision == BTP_NO_STORAGE_FAILED && sys_get_le32(after.flags) == 0U);
	/* Exact boundary and explicit truncation are independent of submission. */
	value.len = 20U;
	CHECK(alloc_value(&server_db[1], &exact) == BTP_STATUS_SUCCESS);
	after = read_record(notify_capture.sequence);
	CHECK(after.copied_length == 20U && (sys_get_le32(after.flags) & BTP_NO_TRUNCATED) == 0U);
	value.len = 21U;
	CHECK(alloc_value(&server_db[1], &data) == BTP_STATUS_SUCCESS);
	after = read_record(notify_capture.sequence);
	CHECK(after.copied_length == 20U && sys_get_le16(after.value_length) == 21U);
	CHECK(memcmp(after.value, payload, sizeof(after.value)) == 0);
	CHECK((sys_get_le32(after.flags) & (BTP_NO_TRUNCATED | BTP_NO_INCOMPLETE)) != 0U);
	value.len = 1U;
}

static void test_update_exhaustion(void)
{
	/* Exhaustion never wraps a cookie or prevents the ordinary storage update. */
	notify_capture.counters[BTP_NO_UPDATES] = UINT32_MAX;
	CHECK(update(0x39) == BTP_STATUS_SUCCESS);
	CHECK(notify_capture.counters[BTP_NO_UPDATES] == UINT32_MAX);
	CHECK((notify_capture.flags & BTP_NO_COUNTER_SATURATED) != 0U);
	notify_capture.sequence = UINT32_MAX - 1U;
	CHECK(update(0x3f) == BTP_STATUS_SUCCESS && notify_capture.sequence == UINT32_MAX);
	CHECK(update(0x40) == BTP_STATUS_SUCCESS && stored[0] == 0x40);
	CHECK(notify_capture.sequence == UINT32_MAX);
	CHECK((notify_capture.flags & BTP_NO_EXHAUSTED) != 0U);
	CHECK(notify_capture.counters[BTP_NO_OMITTED] == 1U);
}
static void run_tests(void)
{
	struct fault_slot saved;
	uint8_t status_before[102U + (3U * FAULT_MAX)];
	uint8_t status_after[102U + (3U * FAULT_MAX)];
	struct net_buf_simple status;
	uint16_t status_length;

	setup();
	memset(fault.ticket, 0x5a, sizeof(fault.ticket));
	fault.phase = FAULT_RETIRED;
	fault.flags = 0x0299U;
	fault.observed_len = fault.before_len = fault.after_len = 2U;
	fault.before[0] = fault.after[0] = 1U;
	saved = fault;
	net_buf_simple_init_with_data(&status, status_before, sizeof(status_before));
	net_buf_simple_reset(&status);
	fault_encode_status(&status);
	status_length = status.len;
	test_wire_and_default_off();
	test_gates_and_submission();
	test_indication_lifetime();
	test_channel_and_metadata_errors();
	test_deferred_batches();
	test_owner_rotation();
	test_retry_late_and_bounds();
	test_trace_bounds();
	test_update_exhaustion();
	net_buf_simple_init_with_data(&status, status_after, sizeof(status_after));
	net_buf_simple_reset(&status);
	fault_encode_status(&status);
	CHECK(status.len == status_length && memcmp(status_before, status_after, status.len) == 0);
	CHECK(memcmp(&saved, &fault, sizeof(fault)) == 0);
	CHECK(fault_connection_epoch == 11U && fault_bearer_epoch == 12U &&
	      fault_database_epoch == 13U);
	CHECK(lock_depth == 0 && queued == NULL && conn_refs == 0U);
	CHECK(dev_lock.lock_count == 0U && gatt_value_lock.lock_count == 0U);
	CHECK(sched_lock_depth == 0U);
}
#ifdef NOTIFY_STANDALONE
static void sample_wire(const char *name, uint8_t opcode, const void *cmd, uint16_t len)
{
	const uint8_t *bytes = cmd;

	CHECK(wire(opcode, cmd, len) == BTP_NO_OK);
	printf("{\"name\":\"%s\",\"opcode\":%u,\"request_hex\":\"", name, opcode);
	for (size_t i = 0U; i < len; i++) {
		printf("%02x", bytes[i]);
	}
	printf("\",\"response_hex\":\"");
	for (size_t i = 0U; i < response_len; i++) {
		printf("%02x", response[i]);
	}
	puts("\"}");
}

static void sample_read(const char *name, uint32_t sequence)
{
	struct btp_notify_observation_read_cmd cmd = { .version = 1U };

	memcpy(cmd.boot, fault_boot, sizeof(cmd.boot));
	memcpy(cmd.owner, owner, sizeof(cmd.owner));
	sys_put_le32(sequence, cmd.sequence);
	sample_wire(name, BTP_NOTIFY_OBSERVATION_READ, &cmd, sizeof(cmd));
}

static void crossing_samples(void)
{
	const uint8_t query = 1U;
	const uint8_t next_owner[16] = {0x61};
	struct btp_notify_observation_configure_cmd cmd;
	uint32_t first, second;

	setup();
	fault_boot_ready = true;
	sample_wire("default-off", BTP_NOTIFY_OBSERVATION_QUERY, &query, sizeof(query));
	cmd = config_for(owner, true);
	sample_wire("enabled", BTP_NOTIFY_OBSERVATION_CONFIGURE, &cmd, sizeof(cmd));

	ccc_values[0].value = 0U;
	CHECK(update(0xe1) == BTP_STATUS_SUCCESS);
	sample_read("ccc-zero", notify_capture.sequence);
	ccc_values[0].value = 1U;
	synchronous_tx = true;
	CHECK(update(0xe1) == BTP_STATUS_SUCCESS);
	sample_read("direct-completed", notify_capture.sequence);
	synchronous_tx = false;
	permission_error = BT_ATT_ERR_AUTHENTICATION;
	CHECK(update(0x22) == BTP_STATUS_FAILED);
	sample_read("api-rejected", notify_capture.sequence);
	permission_error = 0U;

	peer_supports_multi = true;
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	first = notify_capture.sequence;
	sample_read("batch-pending", first);
	CHECK(update(0x50) == BTP_STATUS_SUCCESS);
	second = notify_capture.sequence;
	flush_batch();
	sample_read("batch-released-before-tx", first);
	CHECK(saved_tx != NULL);
	saved_tx(&central, saved_cookie, -EIO);
	sample_read("batch-tx-error-first", first);
	sample_read("batch-tx-error-second", second);

	cmd = config_for(owner, false);
	sample_wire("disabled", BTP_NOTIFY_OBSERVATION_CONFIGURE, &cmd, sizeof(cmd));
	cmd = config_for(next_owner, false);
	sample_wire("rotated-off", BTP_NOTIFY_OBSERVATION_CONFIGURE, &cmd, sizeof(cmd));
	sample_read("old-owner-after-rotation", first);
	sample_wire("final-query", BTP_NOTIFY_OBSERVATION_QUERY, &query, sizeof(query));
	CHECK(lock_depth == 0 && queued == NULL && conn_refs == 0U);
}

int main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "--wire-fixture") == 0) {
		crossing_samples();
		return failures == 0U && ferror(stdout) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
	}
	if (argc != 1) {
		fprintf(stderr, "usage: %s [--wire-fixture]\n", argv[0]);
		return EXIT_FAILURE;
	}
	run_tests();
	printf("notification observation: %u checks, %u failures; query=%zu record=%zu\n",
	       checks, failures, sizeof(struct btp_notify_observation_query_rp),
	       sizeof(struct btp_notify_observation_record));
	return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
#else
ZTEST(tester_notification_observation, test_mechanism)
{
	run_tests();
	zassert_equal(failures, 0U);
}
ZTEST_SUITE(tester_notification_observation, NULL, NULL, NULL, NULL, NULL);
#endif
