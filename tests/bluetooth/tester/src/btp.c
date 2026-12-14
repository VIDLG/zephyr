/* bttester.c - Bluetooth Tester */

/*
 * Copyright (c) 2015-2016 Intel Corporation
 * Copyright (c) 2022 Codecoup
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/autoconf.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/uart_pipe.h>
#include <zephyr/kernel.h>
#include <zephyr/kernel/thread_stack.h>
#include <zephyr/logging/log.h>
#include <zephyr/net_buf.h>
#include <zephyr/sys/__assert.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/sys/clock.h>
#include <zephyr/toolchain.h>
#include <zephyr/types.h>

#define LOG_MODULE_NAME bttester
LOG_MODULE_REGISTER(LOG_MODULE_NAME, CONFIG_BTTESTER_LOG_LEVEL);

#include "btp/btp.h"
#include "btp/btp_fixture_attestation.h"
#include "att_fault.h"
#include "btp/btp_att_fault_test.h"

#define STACKSIZE CONFIG_BTTESTER_BTP_CMD_THREAD_STACK_SIZE
static K_THREAD_STACK_DEFINE(stack, STACKSIZE);
static struct k_thread cmd_thread;

#if defined(CONFIG_BTTESTER_ATT_FAULT)
#define CMD_QUEUED 3
#else
#define CMD_QUEUED 2
#endif
struct btp_buf {
	intptr_t _reserved;
	uint8_t data[BTP_MTU]; /* includes btp header */
	uint8_t rsp[BTP_DATA_MAX_SIZE];
#if defined(CONFIG_BTTESTER_ATT_FAULT)
	bool dispatching;
	bool completion_claimed;
	bool completed;
#endif
};

static struct btp_buf cmd_buf[CMD_QUEUED];

static K_FIFO_DEFINE(cmds_queue);
static K_FIFO_DEFINE(avail_queue);

static struct btp_buf *delayed_cmd;

static struct {
	const struct btp_handler *handlers;
	size_t num;
} service_handler[BTP_SERVICE_ID_COUNT];

static struct {
	const struct btp_handler *handlers;
	size_t num;
} vendor_handler;

static struct net_buf_simple *rsp_buf = NET_BUF_SIMPLE(BTP_MTU);
static K_MUTEX_DEFINE(rsp_buf_mutex);

static void tester_send_with_index(uint8_t service, uint8_t opcode, uint8_t index,
				   const uint8_t *data, size_t len);
static void tester_rsp_with_index(uint8_t service, uint8_t opcode, uint8_t index,
				  uint8_t status);

void tester_register_command_handlers(uint8_t service,
				      const struct btp_handler *handlers,
				      size_t num)
{
	__ASSERT_NO_MSG(service <= BTP_SERVICE_ID_MAX);
	__ASSERT_NO_MSG(service_handler[service].handlers == NULL);

	service_handler[service].handlers = handlers;
	service_handler[service].num = num;
}

void tester_register_vendor_command_handlers(const struct btp_handler *handlers,
					     size_t num)
{
	__ASSERT_NO_MSG(vendor_handler.handlers == NULL);

	vendor_handler.handlers = handlers;
	vendor_handler.num = num;
}

static const struct btp_handler *find_handler(const struct btp_handler *handlers,
					       size_t num, uint8_t opcode)
{
	for (size_t i = 0U; i < num; i++) {
		if (handlers[i].opcode == opcode) {
			return &handlers[i];
		}
	}

	return NULL;
}

static const struct btp_handler *find_btp_handler(uint8_t service, uint8_t opcode)
{
	if (service == BTP_SERVICE_ID_FIXTURE) {
		return find_handler(vendor_handler.handlers, vendor_handler.num, opcode);
	}

	if ((service > BTP_SERVICE_ID_MAX) ||
	    (service_handler[service].handlers == NULL)) {
		return NULL;
	}

	return find_handler(service_handler[service].handlers,
			   service_handler[service].num, opcode);
}

#if defined(CONFIG_BTTESTER_ATT_FAULT)
static bool fault_local_control(uint8_t service, uint8_t opcode)
{
	return (service == BTP_SERVICE_ID_GATT &&
		((opcode >= BTP_GATT_ADD_SERVICE && opcode <= BTP_GATT_SET_ENC_KEY_SIZE) ||
		 opcode == BTP_GATT_GET_ATTRIBUTES || opcode == BTP_GATT_GET_ATTRIBUTE_VALUE ||
		 opcode == BTP_GATT_CHANGE_DB || opcode == BTP_GATT_REMOVE_HANDLE_FROM_DB ||
		 opcode == BTP_GATT_GET_HANDLE_FROM_UUID));
}

static uint8_t fault_control_guard(const void *cmd, uint16_t len,
				   void *rsp, uint16_t *rsp_len)
{
	ARG_UNUSED(cmd);
	ARG_UNUSED(len);
	ARG_UNUSED(rsp);
	ARG_UNUSED(rsp_len);
	return bt_att_fault_busy() ? BTP_STATUS_FAILED : BTP_STATUS_SUCCESS;
}

static uint8_t fault_local_dispatch(const void *command, uint16_t len,
				    void *rsp, uint16_t *rsp_len)
{
	const uint8_t *cmd = command;
	const struct btp_handler *handler;
	bool mutation;
	uint8_t result;

	if (len < 2U) {
		return BTP_STATUS_FAILED;
	}
	handler = find_btp_handler(cmd[0], cmd[1]);
	mutation = cmd[0] == BTP_SERVICE_ID_CORE ||
		   (cmd[1] >= BTP_GATT_ADD_SERVICE && cmd[1] <= BTP_GATT_SET_ENC_KEY_SIZE) ||
		   cmd[1] == BTP_GATT_CHANGE_DB || cmd[1] == BTP_GATT_REMOVE_HANDLE_FROM_DB;
	if (handler == NULL || (mutation && bt_att_fault_busy())) {
		return BTP_STATUS_FAILED;
	}
	result = handler->func(cmd + 2U, len - 2U, rsp, rsp_len);
	if (mutation && result == BTP_STATUS_SUCCESS) {
		bt_att_fault_database_changed();
	}
	return result;
}
#endif

#if defined(CONFIG_BTTESTER_ATT_FAULT)
static uint8_t fault_dispatch(const struct btp_handler *handler, const struct btp_hdr *hdr,
			      uint16_t len, void *rsp, uint16_t *rsp_len)
{
	bool guarded = (hdr->service == BTP_SERVICE_ID_CORE &&
			hdr->opcode == BTP_CORE_UNREGISTER_SERVICE) ||
		       (hdr->service == BTP_SERVICE_ID_GAP &&
			hdr->opcode != BTP_GAP_DISCONNECT &&
			hdr->opcode != BTP_GAP_READ_SUPPORTED_COMMANDS &&
			hdr->opcode != BTP_GAP_READ_CONTROLLER_INFO);

	if (fault_local_control(hdr->service, hdr->opcode)) {
		uint8_t copied[BTP_DATA_MAX_SIZE];

		if (len > sizeof(copied) - 2U) {
			return BTP_STATUS_FAILED;
		}
		copied[0] = hdr->service;
		copied[1] = hdr->opcode;
		memcpy(copied + 2U, hdr->data, len);
		return bt_att_fault_call(fault_local_dispatch, copied, len + 2U, rsp, rsp_len);
	}
	if (guarded && bt_att_fault_call(fault_control_guard, hdr->data, len,
					rsp, rsp_len) != BTP_STATUS_SUCCESS) {
		return BTP_STATUS_FAILED;
	}
	return handler->func(hdr->data, len, rsp, rsp_len);
}
#endif

#if defined(CONFIG_BTTESTER_ATT_FAULT)
static struct k_spinlock fault_command_lock;
static struct btp_buf *dispatch_cmd;

enum fault_command_finish {
	FAULT_COMMAND_WAITING, FAULT_COMMAND_SYNC, FAULT_COMMAND_COMPLETED,
};

static bool fault_command_matches(const struct btp_buf *cmd, uint8_t service, uint8_t opcode)
{
	const struct btp_hdr *hdr;

	if (cmd == NULL) {
		return false;
	}
	hdr = (const void *)cmd->data;
	return hdr->service == service && hdr->opcode == opcode;
}

static bool fault_command_begin(struct btp_buf *cmd)
{
	const struct btp_hdr *hdr = (const void *)cmd->data;
	k_spinlock_key_t key = k_spin_lock(&fault_command_lock);
	bool synchronous = hdr->service == BTP_SERVICE_ID_FIXTURE ||
		fault_local_control(hdr->service, hdr->opcode) ||
		(hdr->service == BTP_SERVICE_ID_GAP && hdr->opcode == BTP_GAP_DISCONNECT);

	/* One delayed client command, plus synchronous fault/local controls.
	 * Publish before invoking a handler: a native callback can run before
	 * that handler returns BTP_STATUS_DELAY_REPLY.
	 */
	if (delayed_cmd != NULL && !synchronous) {
		k_spin_unlock(&fault_command_lock, key);
		return false;
	}
	cmd->dispatching = true;
	dispatch_cmd = cmd;
	k_spin_unlock(&fault_command_lock, key);
	return true;
}

static enum fault_command_finish fault_command_finish(struct btp_buf *cmd, uint8_t status)
{
	k_spinlock_key_t key = k_spin_lock(&fault_command_lock);
	enum fault_command_finish result;

	cmd->dispatching = false;
	dispatch_cmd = NULL;
	if (!cmd->completed && (cmd->completion_claimed || status == BTP_STATUS_DELAY_REPLY)) {
		delayed_cmd = cmd;
		result = FAULT_COMMAND_WAITING;
	} else {
		result = cmd->completed ? FAULT_COMMAND_COMPLETED : FAULT_COMMAND_SYNC;
	}
	k_spin_unlock(&fault_command_lock, key);
	return result;
}

static struct btp_buf *fault_response_begin(uint8_t service, uint8_t opcode)
{
	k_spinlock_key_t key = k_spin_lock(&fault_command_lock);
	struct btp_buf *cmd = fault_command_matches(delayed_cmd, service, opcode) ?
		delayed_cmd : dispatch_cmd;

	if (!fault_command_matches(cmd, service, opcode) || cmd->completion_claimed ||
	    cmd->completed) {
		k_spin_unlock(&fault_command_lock, key);
		bt_att_fault_evidence_failed();
		return NULL;
	}
	cmd->completion_claimed = true;
	k_spin_unlock(&fault_command_lock, key);
	return cmd;
}

static void fault_response_finish(struct btp_buf *cmd)
{
	k_spinlock_key_t key = k_spin_lock(&fault_command_lock);
	bool recycle;

	/* The reply is already copied (or a sticky handoff failure recorded).
	 * Never recycle storage while its dispatcher or reply copier uses it.
	 */
	cmd->completed = true;
	if (delayed_cmd == cmd) {
		delayed_cmd = NULL;
	}
	recycle = !cmd->dispatching;
	k_spin_unlock(&fault_command_lock, key);
	if (recycle) {
		memset(cmd, 0, sizeof(*cmd));
		k_fifo_put(&avail_queue, cmd);
	}
}
#endif

static void process_cmd(struct btp_buf *cmd)
{
	const struct btp_handler *btp;
	struct btp_hdr *hdr;
	uint8_t status;
	uint16_t rsp_len = 0;

	hdr = (struct btp_hdr *)cmd->data;
#if defined(CONFIG_BTTESTER_ATT_FAULT)
	if (!fault_command_begin(cmd)) {
		tester_rsp_with_index(hdr->service, hdr->opcode, hdr->index,
				      BTP_STATUS_FAILED);
		memset(cmd, 0, sizeof(*cmd));
		k_fifo_put(&avail_queue, cmd);
		return;
	}
#endif

	LOG_DBG("cmd service 0x%02x opcode 0x%02x index 0x%02x",
		hdr->service, hdr->opcode, hdr->index);

	btp = find_btp_handler(hdr->service, hdr->opcode);
	if (btp) {
		uint16_t len = sys_le16_to_cpu(hdr->len);

		if (len > BTP_DATA_MAX_SIZE) {
			status = BTP_STATUS_FAILED;
			LOG_ERR("Data len exceeds BTP MTU %u > %zu", len, BTP_DATA_MAX_SIZE);
		} else if (btp->index != hdr->index) {
			status = BTP_STATUS_FAILED;
			LOG_ERR("Index mismatch %u != %u", btp->index, hdr->index);
		} else if ((btp->expect_len >= 0) && (btp->expect_len != len)) {
			status = BTP_STATUS_FAILED;
			LOG_ERR("len mismatch %zd != %u", btp->expect_len, len);
		} else {
#if defined(CONFIG_BTTESTER_ATT_FAULT)
			status = fault_dispatch(btp, hdr, len, cmd->rsp, &rsp_len);
#else
			status = btp->func(hdr->data, len, cmd->rsp, &rsp_len);
#endif
			LOG_DBG("Command returns status %u", status);
		}

		/* This means that caller likely overwrote rsp buffer */
		__ASSERT_NO_MSG(rsp_len <= BTP_DATA_MAX_SIZE);
	} else {
		status = BTP_STATUS_UNKNOWN_CMD;
	}
#if defined(CONFIG_BTTESTER_ATT_FAULT)
	enum fault_command_finish finished = fault_command_finish(cmd, status);

	if (finished == FAULT_COMMAND_WAITING) {
		return;
	}
	if (finished == FAULT_COMMAND_SYNC) {
		if (status == BTP_STATUS_SUCCESS && rsp_len > 0U) {
			tester_send_with_index(hdr->service, hdr->opcode, hdr->index,
					       cmd->rsp, rsp_len);
		} else {
			tester_rsp_with_index(hdr->service, hdr->opcode, hdr->index, status);
		}
	}
#else
	/* Allow to delay only 1 command. This is for convenience only
	 * of using cmd data without need of copying those in async
	 * functions. Should be not needed eventually.
	 */
	if (status == BTP_STATUS_DELAY_REPLY) {
		__ASSERT_NO_MSG(delayed_cmd == NULL);
		delayed_cmd = cmd;
		return;
	}

	if ((status == BTP_STATUS_SUCCESS) && rsp_len > 0) {
		tester_send_with_index(hdr->service, hdr->opcode,
				       hdr->index, cmd->rsp, rsp_len);
	} else {
		tester_rsp_with_index(hdr->service, hdr->opcode,
				      hdr->index, status);
	}

#endif
	(void)memset(cmd, 0, sizeof(*cmd));
	k_fifo_put(&avail_queue, cmd);
}

static void cmd_handler(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	while (true) {
		process_cmd(k_fifo_get(&cmds_queue, K_FOREVER));
	}
}

#if !defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION) || !defined(CONFIG_BTTESTER_ATT_FAULT)
static uint8_t *recv_cb(uint8_t *buf, size_t *off)
{
	struct btp_hdr *cmd = (void *) buf;
	struct btp_buf *new_buf;
	uint16_t len;

	if (*off < sizeof(*cmd)) {
		return buf;
	}

	len = sys_le16_to_cpu(cmd->len);
	if (len > BTP_MTU - sizeof(*cmd)) {
		LOG_ERR("BT tester: invalid packet length");
		*off = 0;
		return buf;
	}

	if (*off < sizeof(*cmd) + len) {
		return buf;
	}

	new_buf =  k_fifo_get(&avail_queue, K_NO_WAIT);
	if (!new_buf) {
		LOG_ERR("BT tester: RX overflow");
		*off = 0;
		return buf;
	}

	k_fifo_put(&cmds_queue, CONTAINER_OF(buf, struct btp_buf, data[0]));

	*off = 0;
	return new_buf->data;
}

#endif

#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION) && defined(CONFIG_BTTESTER_ATT_FAULT)
static void (*fault_test_uart_sink)(const uint8_t *data, size_t len);

static void uart_init(uint8_t *data)
{
	ARG_UNUSED(data);
}

static void uart_send(const uint8_t *data, size_t len)
{
	__ASSERT_NO_MSG(fault_test_uart_sink != NULL);
	fault_test_uart_sink(data, len);
}
#elif defined(CONFIG_UART_PIPE)
/* Uart Pipe */
static void uart_init(uint8_t *data)
{
	uart_pipe_register(data, BTP_MTU, recv_cb);
}

static void uart_send(const uint8_t *data, size_t len)
{
	uart_pipe_send(data, len);
}
#else /* !CONFIG_UART_PIPE */
static uint8_t *recv_buf;
static size_t recv_off;
static const struct device *const dev =
	DEVICE_DT_GET(DT_CHOSEN(zephyr_console));

static void timer_expiry_cb(struct k_timer *timer)
{
	uint8_t c;

	while (uart_poll_in(dev, &c) == 0) {
		recv_buf[recv_off++] = c;
		recv_buf = recv_cb(recv_buf, &recv_off);
	}
}

K_TIMER_DEFINE(timer, timer_expiry_cb, NULL);

/* Uart Poll */
static void uart_init(uint8_t *data)
{
	__ASSERT_NO_MSG(device_is_ready(dev));

	recv_buf = data;

	k_timer_start(&timer, K_MSEC(10), K_MSEC(10));
}

static void uart_send(const uint8_t *data, size_t len)
{
	int i;

	for (i = 0; i < len; i++) {
		uart_poll_out(dev, data[i]);
	}
}
#endif /* CONFIG_UART_PIPE */

#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION) && defined(CONFIG_BTTESTER_ATT_FAULT)
void tester_fault_test_init(void (*uart_sink)(const uint8_t *data, size_t len))
{
	uint8_t result;

	fault_test_uart_sink = uart_sink;
	tester_init();
	result = tester_init_gatt();
	__ASSERT_NO_MSG(result == BTP_STATUS_SUCCESS);
}

int tester_fault_test_command(uint8_t service, uint8_t opcode, const void *data, uint16_t len)
{
	struct btp_buf *cmd;
	struct btp_hdr *hdr;

	if (len > BTP_DATA_MAX_SIZE) {
		return -EMSGSIZE;
	}
	cmd = k_fifo_get(&avail_queue, K_NO_WAIT);
	if (cmd == NULL) {
		return -ENOMEM;
	}
	hdr = (void *)cmd->data;
	hdr->service = service;
	hdr->opcode = opcode;
	hdr->index = service == BTP_SERVICE_ID_FIXTURE ? BTP_INDEX_NONE : BTP_INDEX;
	hdr->len = sys_cpu_to_le16(len);
	if (len > 0U) {
		memcpy(hdr->data, data, len);
	}
	process_cmd(cmd);
	return 0;
}

uint8_t tester_fault_test_available(void)
{
	struct btp_buf *available[CMD_QUEUED];
	uint8_t count = 0U;

	while (count < CMD_QUEUED) {
		available[count] = k_fifo_get(&avail_queue, K_NO_WAIT);
		if (available[count] == NULL) {
			break;
		}
		count++;
	}
	for (size_t i = 0U; i < count; i++) {
		k_fifo_put(&avail_queue, available[i]);
	}
	return count;
}

bool tester_fault_test_delayed(void)
{
	k_spinlock_key_t key = k_spin_lock(&fault_command_lock);
	bool pending = delayed_cmd != NULL;

	k_spin_unlock(&fault_command_lock, key);
	return pending;
}
#endif

void tester_init(void)
{
	int i;
	struct btp_buf *buf;

	LOG_DBG("Initializing tester");

	for (i = 0; i < CMD_QUEUED; i++) {
		k_fifo_put(&avail_queue, &cmd_buf[i]);
	}

	k_thread_create(&cmd_thread, stack, STACKSIZE, cmd_handler,
			NULL, NULL, NULL, K_PRIO_COOP(7), 0, K_NO_WAIT);

	buf = k_fifo_get(&avail_queue, K_NO_WAIT);

	uart_init(buf->data);

	/* core service is always available */
	tester_init_core();
	tester_init_fixture_attestation();

	tester_send_with_index(BTP_SERVICE_ID_CORE, BTP_CORE_EV_IUT_READY,
			      BTP_INDEX_NONE, NULL, 0);
}

int tester_rsp_buffer_lock(void)
{
	if (k_mutex_lock(&rsp_buf_mutex, Z_FOREVER) != 0) {
		LOG_ERR("Cannot lock rsp_ring_buf");

		return -EACCES;
	}

	return 0;
}

void tester_rsp_buffer_unlock(void)
{
	k_mutex_unlock(&rsp_buf_mutex);
}

void tester_rsp_buffer_free(void)
{
	net_buf_simple_init(rsp_buf, 0);
}

void tester_rsp_buffer_allocate(size_t len, uint8_t **data)
{
	tester_rsp_buffer_free();

	*data = net_buf_simple_add(rsp_buf, len);
}

K_MUTEX_DEFINE(uart_mutex);
static void tester_uart_send(uint8_t service, uint8_t opcode, uint8_t index,
			     const uint8_t *data, size_t len)
{
	struct btp_hdr msg;

	msg.service = service;
	msg.opcode = opcode;
	msg.index = index;
	msg.len = sys_cpu_to_le16(len);

	k_mutex_lock(&uart_mutex, K_FOREVER);
	uart_send((uint8_t *)&msg, sizeof(msg));
	if (data && len) {
		uart_send(data, len);
	}
	k_mutex_unlock(&uart_mutex);
}

static void tester_rsp_with_index(uint8_t service, uint8_t opcode, uint8_t index,
				  uint8_t status)
{
	struct btp_status s;

	LOG_DBG("service 0x%02x opcode 0x%02x index 0x%02x status 0x%02x", service, opcode, index,
		status);

	if (status == BTP_STATUS_SUCCESS) {
		tester_send_with_index(service, opcode, index, NULL, 0);
		return;
	}

	s.code = status;
	tester_send_with_index(service, BTP_STATUS, index, (uint8_t *) &s, sizeof(s));
}

#if defined(CONFIG_BTTESTER_ATT_FAULT)
struct fault_tx_frame {
	uint8_t service;
	uint8_t opcode;
	uint8_t index;
	uint16_t length;
	uint8_t data[BTP_DATA_MAX_SIZE];
};

/* Eight queued frames plus one owned by the UART worker. */
K_MEM_SLAB_DEFINE_STATIC(fault_tx_pool, ROUND_UP(sizeof(struct fault_tx_frame), 4), 9, 4);
K_MSGQ_DEFINE(fault_tx_frames, sizeof(struct fault_tx_frame *), 8, 4);
static atomic_t fault_tx_frames_pending;

#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION)
static K_SEM_DEFINE(fault_test_tx_gate, 1, 1);

void tester_fault_test_tx_pause(bool pause)
{
	if (pause) {
		int err = k_sem_take(&fault_test_tx_gate, K_FOREVER);

		__ASSERT_NO_MSG(err == 0);
	} else {
		k_sem_give(&fault_test_tx_gate);
	}
}

uint8_t tester_fault_test_tx_used(void)
{
	return k_mem_slab_num_used_get(&fault_tx_pool);
}
#endif

uint8_t tester_fault_evidence_pending(void)
{
	return atomic_get(&fault_tx_frames_pending);
}

static void fault_frame_tx(void *p1, void *p2, void *p3)
{
	struct fault_tx_frame *frame;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	while (true) {
#if defined(CONFIG_BT_TESTING_ATT_FAULT_REGRESSION)
		/* Pause before dequeue to isolate queue-full allocation rollback. */
		(void)k_sem_take(&fault_test_tx_gate, K_FOREVER);
		k_sem_give(&fault_test_tx_gate);
#endif
		(void)k_msgq_get(&fault_tx_frames, &frame, K_FOREVER);
		tester_uart_send(frame->service, frame->opcode, frame->index,
				 frame->data, frame->length);
		atomic_dec(&fault_tx_frames_pending);
		k_mem_slab_free(&fault_tx_pool, frame);
		bt_att_fault_evidence_drained();
	}
}

K_THREAD_DEFINE(fault_tx_thread, 2048, fault_frame_tx, NULL, NULL, NULL, 8, 0, 0);
#endif

static void tester_send_with_index(uint8_t service, uint8_t opcode, uint8_t index,
				   const uint8_t *data, size_t len)
{
#if defined(CONFIG_BTTESTER_ATT_FAULT)
	struct fault_tx_frame *frame;

	if (len > BTP_DATA_MAX_SIZE) {
		bt_att_fault_evidence_failed();
		return;
	}
	if (k_mem_slab_alloc(&fault_tx_pool, (void **)&frame, K_NO_WAIT) != 0) {
		bt_att_fault_evidence_failed();
		return;
	}
	frame->service = service;
	frame->opcode = opcode;
	frame->index = index;
	frame->length = len;
	if (len > 0U) {
		memcpy(frame->data, data, len);
	}
	atomic_inc(&fault_tx_frames_pending);
	if (k_msgq_put(&fault_tx_frames, &frame, K_NO_WAIT) != 0) {
		atomic_dec(&fault_tx_frames_pending);
		k_mem_slab_free(&fault_tx_pool, frame);
		bt_att_fault_evidence_failed();
	}
#else
	tester_uart_send(service, opcode, index, data, len);
#endif
}

void tester_event(uint8_t service, uint8_t opcode, const void *data, size_t len)
{
	__ASSERT_NO_MSG(opcode >= 0x80);
	tester_send_with_index(service, opcode, BTP_INDEX, data, len);
}

void tester_rsp_full(uint8_t service, uint8_t opcode, const void *rsp, size_t len)
{
	struct btp_buf *cmd;

	__ASSERT_NO_MSG(opcode < 0x80);
#if defined(CONFIG_BTTESTER_ATT_FAULT)
	cmd = fault_response_begin(service, opcode);
	if (cmd == NULL) {
		return;
	}
#else
	__ASSERT_NO_MSG(delayed_cmd != NULL);
#endif

	LOG_DBG("service 0x%02x opcode 0x%02x", service, opcode);

	tester_send_with_index(service, opcode, BTP_INDEX, rsp, len);

#if defined(CONFIG_BTTESTER_ATT_FAULT)
	fault_response_finish(cmd);
#else
	cmd = delayed_cmd;
	delayed_cmd = NULL;

	(void)memset(cmd, 0, sizeof(*cmd));
	k_fifo_put(&avail_queue, cmd);
#endif
}

void tester_rsp(uint8_t service, uint8_t opcode, uint8_t status)
{
	struct btp_buf *cmd;

	__ASSERT_NO_MSG(opcode < 0x80);
#if defined(CONFIG_BTTESTER_ATT_FAULT)
	cmd = fault_response_begin(service, opcode);
	if (cmd == NULL) {
		return;
	}
#else
	__ASSERT_NO_MSG(delayed_cmd != NULL);
#endif

	LOG_DBG("service 0x%02x opcode 0x%02x status 0x%02x", service, opcode, status);

	tester_rsp_with_index(service, opcode, BTP_INDEX, status);

#if defined(CONFIG_BTTESTER_ATT_FAULT)
	fault_response_finish(cmd);
#else
	cmd = delayed_cmd;
	delayed_cmd = NULL;

	(void)memset(cmd, 0, sizeof(*cmd));
	k_fifo_put(&avail_queue, cmd);
#endif
}

uint16_t tester_supported_commands(uint8_t service, uint8_t *cmds)
{
	uint8_t opcode_max = 0;
	const struct btp_handler *handlers;
	size_t num;

	if (service == BTP_SERVICE_ID_FIXTURE) {
		handlers = vendor_handler.handlers;
		num = vendor_handler.num;
	} else {
		__ASSERT_NO_MSG(service <= BTP_SERVICE_ID_MAX);
		handlers = service_handler[service].handlers;
		num = service_handler[service].num;
	}

	for (size_t i = 0U; i < num; i++) {
		const struct btp_handler *handler = &handlers[i];

		tester_set_bit(cmds, handler->opcode);

		if (handler->opcode > opcode_max) {
			opcode_max = handler->opcode;
		}
	}

	/* bytes used to store supported commands bitmask */
	return (opcode_max / 8U) + 1U;
}
