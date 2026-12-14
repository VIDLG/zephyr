/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "btp/btp.h"
#include "btp/btp_blehub_attestation.h"

static const struct btp_handler *attestation;

/* The shared vendor table references GAP even in the standalone encoder build. */
int tester_gap_set_advertising_policy(uint8_t policy)
{
	ARG_UNUSED(policy);
	zassert_unreachable("Reading identity must not change advertising policy");
	return -ENOTSUP;
}

void tester_gap_advertising_state(struct tester_gap_advertising_state *state)
{
	ARG_UNUSED(state);
	zassert_unreachable("Reading identity must not query GAP");
}

void tester_register_vendor_command_handlers(const struct btp_handler *handlers, size_t num)
{
	bool policy_registered = false;

	for (size_t i = 0U; i < num; i++) {
		if (handlers[i].opcode == 0x01U) {
			attestation = &handlers[i];
		} else if (handlers[i].opcode == 0x20U) {
			zassert_equal(handlers[i].index, BTP_INDEX_NONE);
			zassert_equal(handlers[i].expect_len, 1);
			policy_registered = true;
		}
		zassert_true(handlers[i].opcode < 0x21U || handlers[i].opcode > 0x23U);
	}
	zassert_true(policy_registered);
}

ZTEST(attestation_encoder, test_capabilities)
{
	const char *const names[] = {
		CONFIG_BTTESTER_BLEHUB_CAPABILITY_0,
		CONFIG_BTTESTER_BLEHUB_CAPABILITY_1,
	};
	uint8_t response[BTP_DATA_MAX_SIZE + 1U];
	uint16_t length = 0U;
	uint8_t result;
	size_t offset = 2U;

	zassert_equal(tester_init_blehub_attestation(), BTP_STATUS_SUCCESS);
	zassert_not_null(attestation);
	memset(response, 0xa5, sizeof(response));
	result = attestation->func(NULL, 0U, response, &length);
	zassert_equal(response[BTP_DATA_MAX_SIZE], 0xa5U, "Response budget overrun");
	if (IS_ENABLED(CONFIG_TEST_ATTESTATION_INVALID)) {
		zassert_equal(result, BTP_STATUS_FAILED);
		zassert_equal(length, 0U, "Failed response published a payload");
		return;
	}

	zassert_equal(result, BTP_STATUS_SUCCESS);
	zassert_true(length <= BTP_DATA_MAX_SIZE);
	zassert_equal(response[0], 1U);
	zassert_equal(response[1], 8U);
	for (uint8_t tag = 1U; tag <= 8U; tag++) {
		uint16_t field_len;
		size_t end;

		zassert_true(offset + 3U <= length);
		zassert_equal(response[offset], tag);
		field_len = sys_get_le16(response + offset + 1U);
		offset += 3U;
		end = offset + field_len;
		zassert_true(end <= length);
		if (tag == 8U) {
			zassert_equal(response[offset++], CONFIG_BTTESTER_BLEHUB_CAPABILITY_COUNT);
			for (size_t i = 0U; i < CONFIG_BTTESTER_BLEHUB_CAPABILITY_COUNT; i++) {
				size_t name_len = strlen(names[i]);

				zassert_true(offset < end);
				zassert_equal(response[offset++], name_len);
				zassert_true(offset + name_len <= end);
				zassert_mem_equal(response + offset, names[i], name_len);
				offset += name_len;
			}
			zassert_equal(offset, end);
		}
		offset = end;
	}
	zassert_equal(offset, length);
}

ZTEST_SUITE(attestation_encoder, NULL, NULL, NULL, NULL, NULL);
