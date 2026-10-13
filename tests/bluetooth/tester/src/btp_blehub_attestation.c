/* btp_blehub_attestation.c - BleHub fixture image attestation */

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
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "btp/btp.h"
#include "btp/btp_blehub_attestation.h"

#if defined(CONFIG_BTTESTER_BLEHUB_ATTESTATION)

#define BLEHUB_ATTESTATION_OPCODE 0x01U
#define BLEHUB_ATTESTATION_SCHEMA_VERSION 1U
#define BLEHUB_ATTESTATION_FIELD_COUNT 8U
#define BLEHUB_ATTESTATION_CAPABILITY_MAX 8U
#define BLEHUB_ATTESTATION_SHA256_TEXT_LENGTH 64U
#define BLEHUB_ATTESTATION_UUID_TEXT_LENGTH 36U
#define BLEHUB_ATTESTATION_DIGEST_SLOT_MARKER \
	"BLEHUB_ATTESTATION_SHA256_SLOT_V1"

#define BLEHUB_TAG_IMAGE_ID 1U
#define BLEHUB_TAG_IMAGE_VERSION 2U
#define BLEHUB_TAG_IMAGE_SHA256 3U
#define BLEHUB_TAG_BOARD 4U
#define BLEHUB_TAG_PROFILE_ID 5U
#define BLEHUB_TAG_SERVICE_UUID 6U
#define BLEHUB_TAG_LOCAL_NAME 7U
#define BLEHUB_TAG_CAPABILITIES 8U

BUILD_ASSERT(sizeof(CONFIG_BTTESTER_BLEHUB_IMAGE_SHA256) ==
		     BLEHUB_ATTESTATION_SHA256_TEXT_LENGTH + 1U,
		     "BleHub image SHA-256 must be 64 characters");
BUILD_ASSERT(sizeof(CONFIG_BTTESTER_BLEHUB_SERVICE_UUID) ==
		     BLEHUB_ATTESTATION_UUID_TEXT_LENGTH + 1U,
		     "BleHub service UUID must be canonical hyphenated text");
BUILD_ASSERT(CONFIG_BTTESTER_BLEHUB_CAPABILITY_COUNT >= 1);
BUILD_ASSERT(CONFIG_BTTESTER_BLEHUB_CAPABILITY_COUNT <=
		     BLEHUB_ATTESTATION_CAPABILITY_MAX);

struct blehub_attestation_digest_slot {
	char marker[sizeof(BLEHUB_ATTESTATION_DIGEST_SLOT_MARKER) - 1U];
	char value[BLEHUB_ATTESTATION_SHA256_TEXT_LENGTH + 1U];
};

static const struct blehub_attestation_digest_slot digest_slot
	__attribute__((used, section(".rodata.blehub_attestation"))) = {
	.marker = BLEHUB_ATTESTATION_DIGEST_SLOT_MARKER,
	.value = CONFIG_BTTESTER_BLEHUB_IMAGE_SHA256,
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

	return (text_offset == BLEHUB_ATTESTATION_UUID_TEXT_LENGTH) &&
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
		CONFIG_BTTESTER_BLEHUB_CAPABILITY_0,
		CONFIG_BTTESTER_BLEHUB_CAPABILITY_1,
		CONFIG_BTTESTER_BLEHUB_CAPABILITY_2,
		CONFIG_BTTESTER_BLEHUB_CAPABILITY_3,
		CONFIG_BTTESTER_BLEHUB_CAPABILITY_4,
		CONFIG_BTTESTER_BLEHUB_CAPABILITY_5,
		CONFIG_BTTESTER_BLEHUB_CAPABILITY_6,
		CONFIG_BTTESTER_BLEHUB_CAPABILITY_7,
	};

	return capabilities[index];
}

static bool append_capabilities(uint8_t *response, size_t *offset)
{
	uint8_t encoded[BTP_DATA_MAX_SIZE];
	size_t encoded_len = 1U;

	encoded[0] = CONFIG_BTTESTER_BLEHUB_CAPABILITY_COUNT;
	for (size_t i = 0U; i < CONFIG_BTTESTER_BLEHUB_CAPABILITY_COUNT; i++) {
		const char *capability = capability_at(i);
		size_t length = strlen(capability);

		if ((length == 0U) || (length > UINT8_MAX)) {
			return false;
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

	return append_field(response, offset, BLEHUB_TAG_CAPABILITIES, encoded,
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
	    !decode_uuid(CONFIG_BTTESTER_BLEHUB_SERVICE_UUID, service_uuid)) {
		return BTP_STATUS_FAILED;
	}

	response[0] = BLEHUB_ATTESTATION_SCHEMA_VERSION;
	response[1] = BLEHUB_ATTESTATION_FIELD_COUNT;

	if (!append_text_field(response, &offset, BLEHUB_TAG_IMAGE_ID,
			       CONFIG_BTTESTER_BLEHUB_IMAGE_ID) ||
	    !append_text_field(response, &offset, BLEHUB_TAG_IMAGE_VERSION,
			       CONFIG_BTTESTER_BLEHUB_IMAGE_VERSION) ||
	    !append_field(response, &offset, BLEHUB_TAG_IMAGE_SHA256, image_sha256,
			   sizeof(image_sha256)) ||
	    !append_text_field(response, &offset, BLEHUB_TAG_BOARD,
			       CONFIG_BTTESTER_BLEHUB_BOARD) ||
	    !append_text_field(response, &offset, BLEHUB_TAG_PROFILE_ID,
			       CONFIG_BTTESTER_BLEHUB_PROFILE_ID) ||
	    !append_field(response, &offset, BLEHUB_TAG_SERVICE_UUID, service_uuid,
			   sizeof(service_uuid)) ||
	    !append_text_field(response, &offset, BLEHUB_TAG_LOCAL_NAME,
			       CONFIG_BTTESTER_BLEHUB_LOCAL_NAME) ||
	    !append_capabilities(response, &offset)) {
		return BTP_STATUS_FAILED;
	}

	*rsp_len = (uint16_t)offset;
	return BTP_STATUS_SUCCESS;
}

static const struct btp_handler handlers[] = {
	{
		.opcode = BLEHUB_ATTESTATION_OPCODE,
		.index = BTP_INDEX_NONE,
		.expect_len = 0,
		.func = read_image_attestation,
	},
};

uint8_t tester_init_blehub_attestation(void)
{
	tester_register_vendor_command_handlers(handlers, ARRAY_SIZE(handlers));
	return BTP_STATUS_SUCCESS;
}

#else

uint8_t tester_init_blehub_attestation(void)
{
	return BTP_STATUS_SUCCESS;
}

#endif /* CONFIG_BTTESTER_BLEHUB_ATTESTATION */
