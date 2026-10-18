/* SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors */
/* SPDX-License-Identifier: Apache-2.0 */

#ifndef ATT_FAULT_ARM_COMPILE_H_
#define ATT_FAULT_ARM_COMPILE_H_

/* Compile/link adapter only. No simulated backchannel, verdict or RF result.
 * ARM main retains every role but never invokes one. Accidental execution of
 * a role or backchannel fails immediately instead of pretending to run bsim.
 */
#define TEST_ASSERT(condition, ...) __ASSERT(condition, __VA_ARGS__)
#define TEST_START(...) ((void)0)
#define TEST_PASS(...) k_panic()
#define TEST_FAIL(...) k_panic()

static void arm_compile_trap(void)
{
	k_panic();
}

static void (*volatile arm_compile_unavailable)(void) = arm_compile_trap;
static volatile int arm_compile_sync_status = -ENOTSUP;

static inline int bk_sync_init(void)
{
	arm_compile_unavailable();
	return arm_compile_sync_status;
}

static inline void bk_sync_send(void)
{
	arm_compile_unavailable();
}

static inline void bk_sync_wait(void)
{
	arm_compile_unavailable();
}

#endif /* ATT_FAULT_ARM_COMPILE_H_ */
