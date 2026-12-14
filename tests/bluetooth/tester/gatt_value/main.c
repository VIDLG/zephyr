/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <zephyr/ztest.h>
#include <zephyr/net_buf.h>
#include <zephyr/bluetooth/uuid.h>

/* Logging is disabled. Avoid linking the kernel formatter for debug strings. */
#define bt_uuid_to_str(_uuid, _str, _len) ((_str)[0] = '\0')
#undef NET_BUF_POOL_DEFINE
#define NET_BUF_POOL_DEFINE(name, ...) static struct net_buf_pool name

#ifdef GETTER_STANDALONE
#undef K_MUTEX_DEFINE
#define K_MUTEX_DEFINE(name) struct k_mutex name
static inline int getter_mutex_lock(struct k_mutex *m, k_timeout_t t)
{
	ARG_UNUSED(m);
	ARG_UNUSED(t);
	return 0;
}
static inline int getter_mutex_unlock(struct k_mutex *m)
{
	ARG_UNUSED(m);
	return 0;
}
#define k_mutex_lock getter_mutex_lock
#define k_mutex_unlock getter_mutex_unlock
#endif

#ifndef TESTER_GATT_SOURCE
#define TESTER_GATT_SOURCE "../src/btp_gatt.c"
#endif
#include TESTER_GATT_SOURCE

struct bt_conn {
	uint8_t key_size;
	uint8_t id;
	bt_addr_le_t peer;
};

static unsigned int failures;
static unsigned int responses;
static const char *test_name;

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, test_name, #condition); \
		failures++; \
	} \
} while (false)

uint8_t bt_conn_enc_key_size(const struct bt_conn *conn)
{
	return conn->key_size;
}

bool bt_conn_is_peer_addr_le(const struct bt_conn *conn, uint8_t id,
			    const bt_addr_le_t *peer)
{
	return conn->id == id && bt_addr_le_eq(&conn->peer, peer);
}

uint16_t bt_gatt_attr_value_handle(const struct bt_gatt_attr *attr)
{
	const struct bt_gatt_chrc *chrc = attr->user_data;

	return chrc->value_handle;
}

ssize_t bt_gatt_attr_write_ccc(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			     const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	abort();
}

void tester_event(uint8_t service, uint8_t opcode, const void *data, size_t len)
{
	abort();
}

void bt_gatt_foreach_attr_type(uint16_t start, uint16_t end, const struct bt_uuid *filter,
			       const void *attr_data, uint16_t num_matches,
			       bt_gatt_attr_func_t func, void *user_data)
{
	CHECK(filter == NULL && attr_data == NULL && num_matches == 0U);
	for (size_t i = 0U; i < attr_count; i++) {
		uint16_t handle = server_db[i].handle;

		if (IN_RANGE(handle, start, end) &&
		    func(&server_db[i], handle, user_data) == BT_GATT_ITER_STOP) {
			break;
		}
	}
}

static void check_get(const struct bt_gatt_attr *attr, struct bt_conn *conn,
		      uint8_t status, const uint8_t *value, uint16_t len)
{
	struct {
		uint8_t bytes[128];
		uint8_t canary[8];
	} storage;
	struct net_buf_simple buf;
	struct get_attr_data data = { .buf = &buf, .conn = conn };
	const struct btp_gatt_get_attribute_value_rp *rp;
	uint8_t result;

	memset(&storage, 0xa5, sizeof(storage));
	net_buf_simple_init_with_data(&buf, storage.bytes, sizeof(storage.bytes));
	net_buf_simple_reset(&buf);
	responses++;
	result = get_attr_val_rp(attr, attr->handle, &data);
	rp = (const void *)buf.data;
	CHECK(result == BT_GATT_ITER_STOP);
	CHECK(rp->att_response == status);
	CHECK(rp->value_length == len);
	CHECK(buf.len == sizeof(*rp) + len);
	if (len > 0U) {
		CHECK(memcmp(rp->value, value, len) == 0);
	}
	for (size_t i = 0U; i < sizeof(storage.canary); i++) {
		CHECK(storage.canary[i] == 0xa5);
	}
}

static void test_declarations(void)
{
	struct bt_uuid_128 service_uuid = BT_UUID_INIT_128(
		0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
	struct bt_uuid_16 uuid16 = BT_UUID_INIT_16(0x180f);
	struct bt_gatt_chrc chrc = BT_GATT_CHRC_INIT(&service_uuid.uuid, 0x1234, BT_GATT_CHRC_READ);
	struct bt_gatt_cep cep = { .properties = BT_GATT_CEP_RELIABLE_WRITE };
	const uint8_t chrc_bytes[] = {
		BT_GATT_CHRC_READ, 0x34, 0x12, 0, 1, 2, 3, 4, 5, 6, 7,
		8, 9, 10, 11, 12, 13, 14, 15
	};
	const uint8_t service16[] = { 0x0f, 0x18 };
	const uint8_t cep_bytes[] = { 1, 0 };

	test_name = "service and characteristic declarations";
	server_db[0] = (struct bt_gatt_attr)BT_GATT_PRIMARY_SERVICE(&service_uuid.uuid);
	check_get(&server_db[0], NULL, BT_ATT_ERR_SUCCESS, service_uuid.val,
			  sizeof(service_uuid.val));
	server_db[0] = (struct bt_gatt_attr)BT_GATT_SECONDARY_SERVICE(&uuid16.uuid);
	check_get(&server_db[0], NULL, BT_ATT_ERR_SUCCESS, service16, sizeof(service16));
	server_db[1] = (struct bt_gatt_attr)BT_GATT_ATTRIBUTE(
		BT_UUID_GATT_CHRC, BT_GATT_PERM_READ, bt_gatt_attr_read_chrc, NULL, &chrc);
	check_get(&server_db[1], NULL, BT_ATT_ERR_SUCCESS, chrc_bytes, sizeof(chrc_bytes));
	server_db[2] = (struct bt_gatt_attr)BT_GATT_CEP(&cep);
	check_get(&server_db[2], NULL, BT_ATT_ERR_SUCCESS, cep_bytes, sizeof(cep_bytes));
}

static void test_ccc(void)
{
	struct bt_gatt_ccc_managed_user_data managed = { 0 };
	uint8_t saved[sizeof(managed)];
	struct btp_gatt_set_enc_key_size_cmd cmd = { .key_size = 7U };
	struct bt_conn conn = { .peer = { .type = BT_ADDR_LE_RANDOM,
		.a.val = { 1, 2, 3, 4, 5, 0xc6 } } };
	struct bt_conn other = { .peer = { .type = BT_ADDR_LE_RANDOM,
		.a.val = { 6, 5, 4, 3, 2, 0xc1 } } };
	const uint8_t disabled[] = { 0, 0 };
	const uint8_t notify[] = { 1, 0 };
	const uint8_t indicate[] = { 2, 0 };

	test_name = "managed CCC and inherited encrypted permissions";
	server_db[3] = (struct bt_gatt_attr)BT_GATT_CCC_MANAGED(&managed,
		BT_GATT_PERM_READ | BT_GATT_PERM_WRITE);
	check_get(&server_db[3], NULL, BT_ATT_ERR_SUCCESS, disabled, sizeof(disabled));
	check_get(&server_db[3], &conn, BT_ATT_ERR_SUCCESS, disabled, sizeof(disabled));
	/* Occupied peer bytes overlap the old, invalid gatt_value key-size access. */
	managed.cfg[1].peer = conn.peer;
	managed.cfg[1].id = conn.id;
	managed.cfg[1].value = BT_GATT_CCC_NOTIFY;
	managed.value = BT_GATT_CCC_NOTIFY;
	check_get(&server_db[3], NULL, BT_ATT_ERR_SUCCESS, disabled, sizeof(disabled));
	check_get(&server_db[3], &conn, BT_ATT_ERR_SUCCESS, notify, sizeof(notify));
	check_get(&server_db[3], &other, BT_ATT_ERR_SUCCESS, disabled, sizeof(disabled));
	server_db[3].perm |= GATT_PERM_ENC_READ_MASK | GATT_PERM_ENC_WRITE_MASK;
	attr_count = 4U;
	memcpy(saved, &managed, sizeof(saved));
	CHECK(set_enc_key_size(&cmd, sizeof(cmd), NULL, NULL) == BTP_STATUS_FAILED);
	CHECK(memcmp(saved, &managed, sizeof(saved)) == 0);
	check_get(&server_db[3], &conn, BT_ATT_ERR_SUCCESS, notify, sizeof(notify));
	managed.cfg[1].value = BT_GATT_CCC_INDICATE;
	check_get(&server_db[3], &conn, BT_ATT_ERR_SUCCESS, indicate, sizeof(indicate));
	managed.cfg[1].value = 0U;
	check_get(&server_db[3], &conn, BT_ATT_ERR_SUCCESS, disabled, sizeof(disabled));
}

static void test_values(void)
{
	uint8_t bytes[] = { 0x12, 0x34, 0x56 };
	struct gatt_value value = { .len = sizeof(bytes), .data = bytes };
	struct bt_conn conn = { 0 };
	const uint16_t permissions[] = {
		BT_GATT_PERM_READ,
		BT_GATT_PERM_READ_ENCRYPT,
		BT_GATT_PERM_READ_AUTHEN,
		BT_GATT_PERM_READ | BT_GATT_PERM_WRITE_ENCRYPT,
	};
	const uint8_t keys[] = { 0, 7, 16 };
	const size_t indices[] = { 0, ARRAY_SIZE(server_db) - 1U };

	test_name = "ordinary characteristic and descriptor minimum key sizes";
	for (size_t i = 0U; i < ARRAY_SIZE(permissions); i++) {
		for (size_t j = 0U; j < ARRAY_SIZE(keys); j++) {
			value.enc_key_size = keys[j];
			/* Exercise both ends of the tester array with ordinary value storage. */
			for (size_t k = 0U; k < ARRAY_SIZE(indices); k++) {
				struct bt_gatt_attr *attr = &server_db[indices[k]];

				*attr = (struct bt_gatt_attr)BT_GATT_DESCRIPTOR(
					k == 0U ? BT_UUID_DECLARE_16(0x2a19) : BT_UUID_GATT_CUD,
					permissions[i], read_value, write_value,
					&value);
				check_get(attr, NULL, keys[j] == 0U ? BT_ATT_ERR_SUCCESS :
					  BT_ATT_ERR_ENCRYPTION_KEY_SIZE, bytes, sizeof(bytes));
				for (uint8_t key = 0U; key <= 16U; key++) {
					bool small = key < keys[j];
					bool early = small &&
						(permissions[i] & GATT_PERM_ENC_READ_MASK) != 0U;

					uint8_t status = small ? BT_ATT_ERR_ENCRYPTION_KEY_SIZE :
								BT_ATT_ERR_SUCCESS;

					conn.key_size = key;
					check_get(attr, &conn, status, bytes,
						  early ? 0U : sizeof(bytes));
				}
			}
		}
	}
}

static int read_failure = -0x100;

static ssize_t read_error(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			  void *buf, uint16_t len, uint16_t offset)
{
	return read_failure;
}

static const struct bt_uuid_16 static_uuid = BT_UUID_INIT_16(0x180f);
static const struct bt_gatt_attr static_service = BT_GATT_PRIMARY_SERVICE(&static_uuid);

static void test_foreign_and_errors(void)
{
	uint8_t byte = 0x5a;
	struct gatt_value value = { .len = 1, .data = &byte, .enc_key_size = 16 };
	struct bt_gatt_attr foreign = BT_GATT_DESCRIPTOR(
		BT_UUID_GATT_CUD, BT_GATT_PERM_READ, read_value, NULL, &value);
	struct bt_conn conn = { 0 };
	const uint8_t service_bytes[] = { 0x0f, 0x18 };
	struct btp_gatt_set_enc_key_size_cmd cmd = {
		.attr_id = sys_cpu_to_le16(42U), .key_size = 7U,
	};

	test_name = "foreign ownership and read errors";
	check_get(&static_service, NULL, BT_ATT_ERR_SUCCESS, service_bytes, sizeof(service_bytes));
	/* A matching read callback alone must not grant tester ownership. */
	check_get(&foreign, NULL, BT_ATT_ERR_SUCCESS, &byte, 1);
	check_get(&foreign, &conn, BT_ATT_ERR_SUCCESS, &byte, 1);
	server_db[4] = foreign;
	server_db[4].read = NULL;
	server_db[4].user_data = NULL;
	check_get(&server_db[4], NULL, BT_ATT_ERR_READ_NOT_PERMITTED, NULL, 0);
	server_db[4].read = read_error;
	check_get(&server_db[4], NULL, BT_ATT_ERR_UNLIKELY, NULL, 0);
	read_failure = BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	check_get(&server_db[4], NULL, BT_ATT_ERR_INVALID_ATTRIBUTE_LEN, NULL, 0);
	server_db[4] = foreign;
	tester_set_bit(value.flags, GATT_VALUE_READ_AUTHOR_FLAG);
	check_get(&server_db[4], NULL, BT_ATT_ERR_AUTHORIZATION, NULL, 0);
	/* The production reader rejects inconsistent nonempty storage. */
	value.flags[0] = 0U;
	value.data = NULL;
	check_get(&server_db[4], NULL, BT_ATT_ERR_UNLIKELY, NULL, 0);
	value.enc_key_size = 0U;
	value.len = 0U;
	check_get(&server_db[4], NULL, BT_ATT_ERR_SUCCESS, NULL, 0);

	foreign.perm |= BT_GATT_PERM_WRITE_ENCRYPT;
	foreign.write = write_value;
	CHECK(set_attr_enc_key_size(&foreign, cmd.key_size) == -EINVAL && value.enc_key_size == 0U);
	server_db[4] = foreign;
	server_db[4].handle = 42U;
	attr_count = 5U;
	CHECK(set_enc_key_size(&cmd, sizeof(cmd), NULL, NULL) == BTP_STATUS_SUCCESS);
	CHECK(value.enc_key_size == cmd.key_size);
}

static void test_get_attributes(void)
{
	struct btp_gatt_get_attributes_cmd cmd = {
		.start_handle = sys_cpu_to_le16(1U),
		.end_handle = sys_cpu_to_le16(53U),
	};
	const uint8_t filtered[] = { 1U, 0U, 0xff, 0xff, 2U, 0x0f, 0x18 };
	uint8_t rsp[BTP_DATA_MAX_SIZE];
	uint16_t len = 0U;

	test_name = "get attributes range and response capacity";
	/* Fifty 128-bit and three 16-bit entries fill the response exactly. */
	attr_count = 54U;
	for (size_t i = 0U; i < attr_count; i++) {
		server_db[i] = (struct bt_gatt_attr){
			.handle = i + 1U,
			.uuid = i < 50U ? &test_uuid.uuid : &static_uuid.uuid,
			.perm = BT_GATT_PERM_READ,
		};
	}
	CHECK(get_attrs(&cmd, sizeof(cmd), rsp, &len) == BTP_STATUS_SUCCESS);
	CHECK(len == sizeof(rsp) && rsp[0] == 53U);
	CHECK(sys_get_le16(&rsp[1]) == 1U && rsp[4] == BT_UUID_SIZE_128);
	CHECK(memcmp(&rsp[5], test_uuid.val, sizeof(test_uuid.val)) == 0);
	cmd.end_handle = sys_cpu_to_le16(BT_ATT_LAST_ATTRIBUTE_HANDLE);
	CHECK(get_attrs(&cmd, sizeof(cmd), rsp, &len) == BTP_STATUS_FAILED && len == 0U);
	CHECK(get_attrs(filtered, sizeof(filtered), rsp, &len) == BTP_STATUS_SUCCESS);
	CHECK(rsp[0] == 4U && sys_get_le16(&rsp[1]) == 51U);

	cmd.start_handle = sys_cpu_to_le16(54U);
	cmd.end_handle = cmd.start_handle;
	CHECK(get_attrs(&cmd, sizeof(cmd), rsp, &len) == BTP_STATUS_SUCCESS);
	CHECK(len == 7U && rsp[0] == 1U && sys_get_le16(&rsp[1]) == 54U);
	cmd.start_handle = sys_cpu_to_le16(55U);
	CHECK(get_attrs(&cmd, sizeof(cmd), rsp, &len) == BTP_STATUS_FAILED);
	cmd.start_handle = sys_cpu_to_le16(BT_ATT_LAST_ATTRIBUTE_HANDLE);
	cmd.end_handle = cmd.start_handle;
	CHECK(get_attrs(&cmd, sizeof(cmd), rsp, &len) == BTP_STATUS_SUCCESS);
	CHECK(len == 1U && rsp[0] == 0U);
	cmd.start_handle = 0U;
	CHECK(get_attrs(&cmd, sizeof(cmd), rsp, &len) == BTP_STATUS_FAILED);
}

static void run_tests(void)
{
	test_declarations();
	test_ccc();
	test_values();
	test_foreign_and_errors();
	test_get_attributes();
}

#ifdef GETTER_STANDALONE
int main(void)
{
	run_tests();
	printf("getter regression: %u responses, %u failures\n", responses, failures);
	return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
#else
ZTEST(tester_gatt_value, test_getter)
{
	run_tests();
	zassert_equal(failures, 0U);
}

ZTEST_SUITE(tester_gatt_value, NULL, NULL, NULL, NULL, NULL);
#endif
