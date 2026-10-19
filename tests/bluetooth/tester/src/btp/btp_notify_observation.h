/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors */
/* SPDX-License-Identifier: Apache-2.0 */

#ifndef TESTS_BLUETOOTH_TESTER_BTP_NOTIFY_OBSERVATION_H_
#define TESTS_BLUETOOTH_TESTER_BTP_NOTIFY_OBSERVATION_H_

#include <zephyr/types.h>
#include <zephyr/sys/util.h>

#define BTP_NOTIFY_OBSERVATION_CAPABILITY "notification-tx-observation-v1"
#define BTP_NOTIFY_OBSERVATION_VERSION 1U
#define BTP_NOTIFY_OBSERVATION_QUERY 0x20U
#define BTP_NOTIFY_OBSERVATION_CONFIGURE 0x21U
#define BTP_NOTIFY_OBSERVATION_READ 0x22U
#define BTP_NOTIFY_OBSERVATION_CAPACITY 8U
#define BTP_NOTIFY_OBSERVATION_VALUE_MAX 20U
#define BTP_NOTIFY_OBSERVATION_QUERY_SIZE 156U
#define BTP_NOTIFY_OBSERVATION_CONFIGURE_SIZE 54U
#define BTP_NOTIFY_OBSERVATION_READ_COMMAND_SIZE 37U
#define BTP_NOTIFY_OBSERVATION_RECORD_SIZE 257U
#define BTP_NOTIFY_OBSERVATION_READ_REPLY_SIZE 259U

#define BTP_NO_LOSS_VECTOR 1U
#define BTP_NO_LOSS_GROUP 2U
#define BTP_NO_LOSS_PDU_TOKEN 4U

/* All multibyte arrays below are little-endian integers, never native structs. */
enum btp_notify_observation_result {
	BTP_NO_OK, BTP_NO_INVALID, BTP_NO_VERSION, BTP_NO_NOT_READY,
	BTP_NO_BOOT_MISMATCH, BTP_NO_OWNER_MISMATCH, BTP_NO_NOT_FOUND,
	BTP_NO_BUSY, BTP_NO_STALE_OWNER, BTP_NO_OWNER_EXHAUSTED,
};

enum btp_notify_observation_decision {
	BTP_NO_PENDING, BTP_NO_STORAGE_FAILED, BTP_NO_NO_CCC_FLAG,
	BTP_NO_NO_ASSOCIATION, BTP_NO_CCC_ZERO, BTP_NO_UNSUPPORTED_CCC,
	BTP_NO_NOTIFY_SELECTED, BTP_NO_SELECTION_FAILED, BTP_NO_OTHER_MODE,
};

#define BTP_NO_ASSOCIATION BIT(0)
#define BTP_NO_CCC_FLAG BIT(1)
#define BTP_NO_MANAGED_VALID BIT(2)
#define BTP_NO_PER_PEER_VALID BIT(3)
#define BTP_NO_COUNT_VALID BIT(4)
#define BTP_NO_SELECTED_PEER BIT(5)

#define BTP_NO_UPDATED BIT(0)
#define BTP_NO_API_CALLED BIT(1)
#define BTP_NO_API_RETURNED BIT(2)
#define BTP_NO_PDU_SEEN BIT(3)
#define BTP_NO_ATT_QUEUED BIT(4)
#define BTP_NO_ATT_REJECTED BIT(5)
#define BTP_NO_BUFFER_RELEASED BIT(6)
#define BTP_NO_TX_CALLBACK BIT(7)
#define BTP_NO_DISCONNECTED BIT(8)
#define BTP_NO_TRUNCATED BIT(9)
#define BTP_NO_INCOMPLETE BIT(10)
#define BTP_NO_PDU_MISMATCH BIT(11)
#define BTP_NO_SUBMIT_RETURNED BIT(12)
#define BTP_NO_BOUND BIT(13)
#define BTP_NO_BATCH_APPEND BIT(14)
#define BTP_NO_TRACE_LOST BIT(15)

#define BTP_NO_EVICTED BIT(0)
#define BTP_NO_EXHAUSTED BIT(1)
#define BTP_NO_HISTORY_INCOMPLETE BIT(2)
#define BTP_NO_COUNTER_SATURATED BIT(3)
#define BTP_NO_TRACE_LOSS BIT(4)
#define BTP_NO_PDU_EXHAUSTED BIT(5)

#define BTP_NO_BATCH_COMPILED BIT(0)
#define BTP_NO_AUTO_BATCHING BIT(1)
#define BTP_NO_LIVE_PEER BIT(2)
#define BTP_NO_PEER_BATCHING BIT(3)

/* Timestamps are device monotonic uptime milliseconds; validity comes from flags/counts. */
enum btp_notify_observation_time {
	BTP_NO_BEGIN_TIME, BTP_NO_UPDATE_TIME, BTP_NO_CALL_TIME, BTP_NO_RETURN_TIME,
	BTP_NO_PDU_TIME, BTP_NO_QUEUE_TIME, BTP_NO_SUBMIT_TIME, BTP_NO_TX_TIME,
	BTP_NO_RELEASE_TIME, BTP_NO_DISCONNECT_TIME, BTP_NO_RETRY_TIME,
		BTP_NO_BIND_TIME, BTP_NO_TIME_COUNT,
};

enum btp_notify_observation_counter {
	BTP_NO_RECORDS, BTP_NO_UPDATES, BTP_NO_UPDATE_ONLY, BTP_NO_CALLS,
	BTP_NO_API_OK, BTP_NO_API_ERRORS, BTP_NO_PDUS, BTP_NO_QUEUED,
	BTP_NO_ATT_ERRORS, BTP_NO_SUBMIT_ATTEMPTS, BTP_NO_SUBMIT_OK,
	BTP_NO_SUBMIT_ERRORS, BTP_NO_TX_OK, BTP_NO_TX_ERRORS, BTP_NO_RELEASES,
	BTP_NO_DISCONNECTS, BTP_NO_EVICTIONS, BTP_NO_UNMATCHED,
	BTP_NO_OMITTED, BTP_NO_QUEUE_RETRIES, BTP_NO_BINDINGS, BTP_NO_TRACE_LOSSES,
		BTP_NO_OWNER_ROTATIONS, BTP_NO_COUNTER_COUNT,
};

struct btp_notify_observation_configure_cmd {
	uint8_t version;
	uint8_t boot[16];
	uint8_t expected_owner[16];
	uint8_t expected_owner_generation[4];
	uint8_t owner[16];
	uint8_t enable;
} __packed;

struct btp_notify_observation_read_cmd {
	uint8_t version;
	uint8_t boot[16];
	uint8_t owner[16];
	uint8_t sequence[4];
} __packed;

/* QUERY/CONFIGURE: fixed ATT, one LE connection. Profile 1 has no automatic batching;
 * profile 2 preserves the compiled automatic batching path (actual peer support is separate).
 * QUERY request is {1}. Errors are exactly {1, result}. READ success is {1, 0} plus one record.
 */
struct btp_notify_observation_query_rp {
	uint8_t version;
	uint8_t result;
	uint8_t boot[16];
	uint8_t owner[16];
	uint8_t owner_generation[4];
	uint8_t enabled;
	uint8_t capacity;
	uint8_t value_max;
	uint8_t profile;
	uint8_t batch_flags;
	uint8_t flush_ms[2];
	uint8_t trace_capacity;
	uint8_t tx_group_capacity;
	uint8_t trace_loss;
	uint8_t state_flags[2];
	uint8_t last_sequence[4];
	uint8_t oldest_sequence[4];
	uint8_t newest_sequence[4];
	uint8_t count;
	uint8_t counter_count;
	uint8_t counters[BTP_NO_COUNTER_COUNT][4];
} __packed;

struct btp_notify_observation_record {
	uint8_t boot[16];
	uint8_t owner[16];
	uint8_t owner_generation[4];
	uint8_t sequence[4];
	uint8_t connection_epoch[4];
	uint8_t bearer_epoch[4];
	uint8_t database_epoch[4];
	uint8_t live_local_id;
	uint8_t live_peer_present;
	uint8_t live_peer[7];
	uint8_t value_handle[2];
	uint8_t value_length[2];
	uint8_t copied_length;
	uint8_t value[20];
	uint8_t ccc_flags;
	uint8_t cached_ccc;
	uint8_t aggregate_ccc[2];
	uint8_t per_peer_ccc[2];
	uint8_t subscriber_count;
	uint8_t selected_local_id;
	uint8_t selected_peer[7];
	uint8_t decision;
	uint8_t flags[4];
	uint8_t selection_errno[4];
	uint8_t api_errno[4];
	uint8_t att_errno[4];
	uint8_t queue_retries[4];
	uint8_t queue_errno[4];
	uint8_t submit_errno[4];
	uint8_t buffer_errno[4];
	uint8_t tx_errno[4];
	uint8_t submit_attempts[4];
	uint8_t submit_admitted[4];
	uint8_t tx_callbacks[4];
	uint8_t entry_index[2];
	uint8_t pdu_sequence[4];
	uint8_t pdu_entries[2];
	uint8_t pdu_tracked;
	uint8_t pdu_opcode;
	uint8_t trace_loss;
	uint8_t times[BTP_NO_TIME_COUNT][8];
} __packed;

#if defined(CONFIG_BTTESTER_NOTIFY_OBSERVATION)
uint8_t tester_notify_observation_command(uint8_t opcode, const void *cmd, uint16_t len,
					 void *rsp, uint16_t *rsp_len);
#endif

#endif /* TESTS_BLUETOOTH_TESTER_BTP_NOTIFY_OBSERVATION_H_ */
