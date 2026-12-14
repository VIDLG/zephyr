/* btp_fixture_attestation.c - Fixture image attestation */

/*
 * Copyright (c) 2026 The Zephyr Project Contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/autoconf.h>
#if defined(CONFIG_BTTESTER_NOTIFY_OBSERVATION)
#include <zephyr/bluetooth/bluetooth.h>
#endif
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "btp/btp.h"
#include "btp/btp_fixture_attestation.h"
#include "btp/btp_notify_observation.h"
#include "att_fault.h"

#if defined(CONFIG_BTTESTER_FIXTURE_ATTESTATION)

#define FIXTURE_ATTESTATION_OPCODE 0x01U
#define FIXTURE_ATTESTATION_SCHEMA_VERSION 1U
#define FIXTURE_ATTESTATION_FIELD_COUNT 8U
#define FIXTURE_ATTESTATION_CAPABILITY_MAX 16U
#define FIXTURE_ATTESTATION_SHA256_TEXT_LENGTH 64U
#define FIXTURE_ATTESTATION_UUID_TEXT_LENGTH 36U
#define FIXTURE_ATTESTATION_DIGEST_SLOT_MARKER \
	"FIXTURE_ATTESTATION_SHA256_SLOT_V1"

#define FIXTURE_TAG_IMAGE_ID 1U
#define FIXTURE_TAG_IMAGE_VERSION 2U
#define FIXTURE_TAG_IMAGE_SHA256 3U
#define FIXTURE_TAG_BOARD 4U
#define FIXTURE_TAG_PROFILE_ID 5U
#define FIXTURE_TAG_SERVICE_UUID 6U
#define FIXTURE_TAG_LOCAL_NAME 7U
#define FIXTURE_TAG_CAPABILITIES 8U

/* Advertising policy (vendor opcode 0x20).
 *
 * `one-shot` is the BTP default: one advertising window per `start advertising` command.
 * `persistent` keeps the declared advertisement alive across links, so a Central-side test
 * can connect, disconnect and connect again without a host round trip. The chosen policy
 * and the resume counters are returned in the same response, so the host records what the
 * image actually did rather than what it asked for. */
#define FIXTURE_ADVERTISING_POLICY_OPCODE 0x20U
#define FIXTURE_ADVERTISING_POLICY_VERSION 1U
#define FIXTURE_ADVERTISING_POLICY_ONE_SHOT 0U
#define FIXTURE_ADVERTISING_POLICY_PERSISTENT 1U
#define FIXTURE_ADVERTISING_POLICY_RESPONSE_LEN 9U

BUILD_ASSERT(sizeof(CONFIG_BTTESTER_FIXTURE_IMAGE_SHA256) ==
		     FIXTURE_ATTESTATION_SHA256_TEXT_LENGTH + 1U,
		     "Fixture image SHA-256 must be 64 characters");
BUILD_ASSERT(sizeof(CONFIG_BTTESTER_FIXTURE_SERVICE_UUID) ==
		     FIXTURE_ATTESTATION_UUID_TEXT_LENGTH + 1U,
		     "Fixture service UUID must be canonical hyphenated text");
BUILD_ASSERT(CONFIG_BTTESTER_FIXTURE_CAPABILITY_COUNT >= 1);
BUILD_ASSERT(CONFIG_BTTESTER_FIXTURE_CAPABILITY_COUNT <=
		     FIXTURE_ATTESTATION_CAPABILITY_MAX);

BUILD_ASSERT(sizeof(CONFIG_BTTESTER_FIXTURE_IMAGE_ID) +
	     sizeof(CONFIG_BTTESTER_FIXTURE_IMAGE_VERSION) +
	     sizeof(CONFIG_BTTESTER_FIXTURE_BOARD) + sizeof(CONFIG_BTTESTER_FIXTURE_PROFILE_ID) +
	     sizeof(CONFIG_BTTESTER_FIXTURE_LOCAL_NAME) - 5U <= 320U);

struct fixture_attestation_digest_slot {
	char marker[sizeof(FIXTURE_ATTESTATION_DIGEST_SLOT_MARKER) - 1U];
	char value[FIXTURE_ATTESTATION_SHA256_TEXT_LENGTH + 1U];
};

static const struct fixture_attestation_digest_slot digest_slot
	__attribute__((used, section(".rodata.fixture_attestation"))) = {
	.marker = FIXTURE_ATTESTATION_DIGEST_SLOT_MARKER,
	.value = CONFIG_BTTESTER_FIXTURE_IMAGE_SHA256,
};

static int hex_value(char value)
{
	if ((value >= '0') && (value <= '9')) {
		return value - '0';
	}

	if ((value >= 'a') && (value <= 'f')) {
		return value - 'a' + 10;
	}

	if ((value >= 'A') && (value <= 'F')) {
		return value - 'A' + 10;
	}

	return -1;
}

static bool decode_hex(const char *text, uint8_t *output, size_t output_len)
{
	for (size_t i = 0U; i < output_len; i++) {
		int high = hex_value(text[i * 2U]);
		int low = hex_value(text[(i * 2U) + 1U]);

		if ((high < 0) || (low < 0)) {
			return false;
		}

		output[i] = (uint8_t)((high << 4) | low);
	}

	return text[output_len * 2U] == '\0';
}

static bool decode_uuid(const char *text, uint8_t output[16])
{
	size_t text_offset = 0U;

	for (size_t output_offset = 0U; output_offset < 16U; output_offset++) {
		if ((text_offset == 8U) || (text_offset == 13U) ||
		    (text_offset == 18U) || (text_offset == 23U)) {
			if (text[text_offset] != '-') {
				return false;
			}
			text_offset++;
		}

		int high = hex_value(text[text_offset]);
		int low = hex_value(text[text_offset + 1U]);

		if ((high < 0) || (low < 0)) {
			return false;
		}

		output[output_offset] = (uint8_t)((high << 4) | low);
		text_offset += 2U;
	}

	return (text_offset == FIXTURE_ATTESTATION_UUID_TEXT_LENGTH) &&
	       (text[text_offset] == '\0');
}

static bool append_field(uint8_t *response, size_t *offset, uint8_t tag,
			 const uint8_t *value, size_t value_len)
{
	if ((value_len > UINT16_MAX) ||
	    (value_len > (BTP_DATA_MAX_SIZE - 3U)) ||
	    (*offset > (BTP_DATA_MAX_SIZE - 3U - value_len))) {
		return false;
	}

	response[*offset] = tag;
	sys_put_le16((uint16_t)value_len, &response[*offset + 1U]);
	memcpy(&response[*offset + 3U], value, value_len);
	*offset += 3U + value_len;

	return true;
}

static bool append_text_field(uint8_t *response, size_t *offset, uint8_t tag,
			      const char *value)
{
	return append_field(response, offset, tag, (const uint8_t *)value,
			    strlen(value));
}

static const char *capability_at(size_t index)
{
	static const char *const capabilities[] = {
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_0,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_1,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_2,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_3,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_4,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_5,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_6,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_7,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_8,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_9,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_10,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_11,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_12,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_13,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_14,
		CONFIG_BTTESTER_FIXTURE_CAPABILITY_15,
	};

	return capabilities[index];
}

static bool append_capabilities(uint8_t *response, size_t *offset)
{
	uint8_t encoded[BTP_DATA_MAX_SIZE];
	size_t encoded_len = 1U;
	bool notification_observation = false;

	encoded[0] = CONFIG_BTTESTER_FIXTURE_CAPABILITY_COUNT;
	for (size_t i = 0U; i < CONFIG_BTTESTER_FIXTURE_CAPABILITY_COUNT; i++) {
		const char *capability = capability_at(i);
		size_t length = strlen(capability);

		if ((length == 0U) || (length > 32U)) {
			return false;
		}
		if (strcmp(capability, BTP_NOTIFY_OBSERVATION_CAPABILITY) == 0) {
			notification_observation = true;
		}

		for (size_t previous = 0U; previous < i; previous++) {
			if (strcmp(capability, capability_at(previous)) == 0) {
				return false;
			}
		}

		if (encoded_len > (sizeof(encoded) - 1U - length)) {
			return false;
		}

		encoded[encoded_len++] = (uint8_t)length;
		memcpy(&encoded[encoded_len], capability, length);
		encoded_len += length;
	}

	if (notification_observation != IS_ENABLED(CONFIG_BTTESTER_NOTIFY_OBSERVATION)) {
		return false;
	}
	return append_field(response, offset, FIXTURE_TAG_CAPABILITIES, encoded,
			    encoded_len);
}

static uint8_t read_image_attestation(const void *cmd, uint16_t cmd_len,
				      void *rsp, uint16_t *rsp_len)
{
	uint8_t image_sha256[32];
	uint8_t service_uuid[16];
	uint8_t *response = rsp;
	size_t offset = 2U;

	ARG_UNUSED(cmd);
	ARG_UNUSED(cmd_len);

	if (!decode_hex(digest_slot.value, image_sha256, sizeof(image_sha256)) ||
	    !decode_uuid(CONFIG_BTTESTER_FIXTURE_SERVICE_UUID, service_uuid)) {
		return BTP_STATUS_FAILED;
	}

	response[0] = FIXTURE_ATTESTATION_SCHEMA_VERSION;
	response[1] = FIXTURE_ATTESTATION_FIELD_COUNT;

	if (!append_text_field(response, &offset, FIXTURE_TAG_IMAGE_ID,
			       CONFIG_BTTESTER_FIXTURE_IMAGE_ID) ||
	    !append_text_field(response, &offset, FIXTURE_TAG_IMAGE_VERSION,
			       CONFIG_BTTESTER_FIXTURE_IMAGE_VERSION) ||
	    !append_field(response, &offset, FIXTURE_TAG_IMAGE_SHA256, image_sha256,
			   sizeof(image_sha256)) ||
	    !append_text_field(response, &offset, FIXTURE_TAG_BOARD,
			       CONFIG_BTTESTER_FIXTURE_BOARD) ||
	    !append_text_field(response, &offset, FIXTURE_TAG_PROFILE_ID,
			       CONFIG_BTTESTER_FIXTURE_PROFILE_ID) ||
	    !append_field(response, &offset, FIXTURE_TAG_SERVICE_UUID, service_uuid,
			   sizeof(service_uuid)) ||
	    !append_text_field(response, &offset, FIXTURE_TAG_LOCAL_NAME,
			       CONFIG_BTTESTER_FIXTURE_LOCAL_NAME) ||
	    !append_capabilities(response, &offset)) {
		return BTP_STATUS_FAILED;
	}

	*rsp_len = (uint16_t)offset;
	return BTP_STATUS_SUCCESS;
}

#if defined(CONFIG_BTTESTER_ATT_FAULT)
#define FAULT_CONTROL(name, code) \
	static uint8_t name##_owner(const void *cmd, uint16_t len, \
				    void *rsp, uint16_t *rsp_len) \
	{ \
		return bt_att_fault_command(code, cmd, len, rsp, rsp_len); \
	} \
	static uint8_t name(const void *cmd, uint16_t len, void *rsp, uint16_t *rsp_len) \
	{ \
		uint8_t result = bt_att_fault_call(name##_owner, cmd, len, rsp, rsp_len); \
		if (result != BTP_STATUS_SUCCESS) { \
			uint8_t *bytes = rsp; \
			bytes[0] = 2U; \
			bytes[1] = 7U; \
			*rsp_len = 2U; \
		} \
		return BTP_STATUS_SUCCESS; \
	}

FAULT_CONTROL(fault_limits, 0x10U)
FAULT_CONTROL(fault_arm_write, 0x11U)
FAULT_CONTROL(fault_arm_ccc, 0x12U)
FAULT_CONTROL(fault_resolve, 0x13U)
FAULT_CONTROL(fault_abort, 0x14U)
FAULT_CONTROL(fault_status, 0x15U)
FAULT_CONTROL(fault_arm_read, 0x16U)

#define FAULT_HANDLER(code, name) \
	{ .opcode = code, .index = BTP_INDEX_NONE, \
	  .expect_len = BTP_HANDLER_LENGTH_VARIABLE, .func = name }
#endif

#if defined(CONFIG_BTTESTER_NOTIFY_OBSERVATION)
#define NOTIFY_CONTROL(name, code) \
	static uint8_t name##_owner(const void *cmd, uint16_t len, \
				    void *rsp, uint16_t *rsp_len) \
	{ \
		if ((code) != BTP_NOTIFY_OBSERVATION_QUERY && !bt_is_ready()) { \
			return BTP_STATUS_FAILED; \
		} \
		return tester_notify_observation_command(code, cmd, len, rsp, rsp_len); \
	} \
	static uint8_t name(const void *cmd, uint16_t len, void *rsp, uint16_t *rsp_len) \
	{ \
		uint8_t result = bt_att_fault_call(name##_owner, cmd, len, rsp, rsp_len); \
		if (result != BTP_STATUS_SUCCESS) { \
			uint8_t *bytes = rsp; \
			bytes[0] = BTP_NOTIFY_OBSERVATION_VERSION; \
			bytes[1] = BTP_NO_NOT_READY; \
			*rsp_len = 2U; \
		} \
		return BTP_STATUS_SUCCESS; \
	}

NOTIFY_CONTROL(notify_query, BTP_NOTIFY_OBSERVATION_QUERY)
NOTIFY_CONTROL(notify_configure, BTP_NOTIFY_OBSERVATION_CONFIGURE)
NOTIFY_CONTROL(notify_read, BTP_NOTIFY_OBSERVATION_READ)
#endif

static uint8_t set_advertising_policy(const void *cmd, uint16_t cmd_len,
				      void *rsp, uint16_t *rsp_len)
{
	const uint8_t *request = cmd;
	uint8_t *response = rsp;
	struct tester_gap_advertising_state state;

	if ((cmd_len != 1U) ||
	    ((request[0] != FIXTURE_ADVERTISING_POLICY_ONE_SHOT) &&
	     (request[0] != FIXTURE_ADVERTISING_POLICY_PERSISTENT))) {
		return BTP_STATUS_FAILED;
	}

	if (tester_gap_set_advertising_policy(request[0]) != 0) {
		return BTP_STATUS_FAILED;
	}

	tester_gap_advertising_state(&state);

	response[0] = FIXTURE_ADVERTISING_POLICY_VERSION;
	response[1] = state.policy;
	response[2] = state.armed;
	response[3] = state.advertising;
	sys_put_le16(state.restarts, &response[4]);
	sys_put_le16(state.restart_failures, &response[6]);
	response[8] = (uint8_t)state.last_resume_error;
	*rsp_len = FIXTURE_ADVERTISING_POLICY_RESPONSE_LEN;

	return BTP_STATUS_SUCCESS;
}

static const struct btp_handler handlers[] = {
	{
		.opcode = FIXTURE_ATTESTATION_OPCODE,
		.index = BTP_INDEX_NONE,
		.expect_len = 0,
		.func = read_image_attestation,
	},
	{
		.opcode = FIXTURE_ADVERTISING_POLICY_OPCODE,
		.index = BTP_INDEX_NONE,
		.expect_len = 1,
		.func = set_advertising_policy,
	},
#if defined(CONFIG_BTTESTER_ATT_FAULT)
	FAULT_HANDLER(0x10U, fault_limits),
	FAULT_HANDLER(0x11U, fault_arm_write),
	FAULT_HANDLER(0x12U, fault_arm_ccc),
	FAULT_HANDLER(0x13U, fault_resolve),
	FAULT_HANDLER(0x14U, fault_abort),
	FAULT_HANDLER(0x15U, fault_status),
	FAULT_HANDLER(0x16U, fault_arm_read),
#endif
#if defined(CONFIG_BTTESTER_NOTIFY_OBSERVATION)
	{ .opcode = BTP_NOTIFY_OBSERVATION_QUERY, .index = BTP_INDEX_NONE,
	  .expect_len = BTP_HANDLER_LENGTH_VARIABLE, .func = notify_query },
	{ .opcode = BTP_NOTIFY_OBSERVATION_CONFIGURE, .index = BTP_INDEX_NONE,
	  .expect_len = BTP_HANDLER_LENGTH_VARIABLE, .func = notify_configure },
	{ .opcode = BTP_NOTIFY_OBSERVATION_READ, .index = BTP_INDEX_NONE,
	  .expect_len = BTP_HANDLER_LENGTH_VARIABLE, .func = notify_read },
#endif
};

uint8_t tester_init_fixture_attestation(void)
{
	tester_register_vendor_command_handlers(handlers, ARRAY_SIZE(handlers));
	return BTP_STATUS_SUCCESS;
}

#else

uint8_t tester_init_fixture_attestation(void)
{
	return BTP_STATUS_SUCCESS;
}

#endif /* CONFIG_BTTESTER_FIXTURE_ATTESTATION */
