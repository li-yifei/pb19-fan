// SPDX-License-Identifier: GPL-2.0-only
/* Offline tests for the same transaction functions compiled into the driver. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
#define ARRAY_SIZE(a) (int)(sizeof(a) / sizeof(*(a)))
#define EC_MODE 0
#define EC_VALID 1
#define CURVE_MODE 0x11
#define CURVE_VALID 2
#define THIS_MODULE NULL
#define pr_err(...) ((void)0)

static const int row_addr[] = {2, 3, 4, 5, 6, 7};
static u8 regs[8];
static int refs, writes, fail_at;
static bool stuck, present = true;

static bool native_identity(void) { return present; }
static u8 native_read(int addr) { return regs[addr]; }
static int native_set(int addr, u8 value)
{
	if (++writes == fail_at || stuck)
		return -EIO;
	regs[addr] = value;
	return 0;
}
static bool try_module_get(void *m) { (void)m; assert(refs++ == 0); return true; }
static void module_put(void *m) { (void)m; assert(--refs == 0); }

#include "curve_transaction.h"

int main(void)
{
	const u8 factory[] = {3, 41, 73, 55, 99, 155};
	const u8 a[] = {2, 50, 70, 73, 110, 183};
	const u8 b[] = {2, 45, 65, 65, 100, 183};
	int n;

	memcpy(regs + 2, factory, sizeof(factory));
	for (n = 1; n <= 10; n++) {
		writes = 0;
		fail_at = n;
		assert(replace_curve(a) == -EIO);
		assert(state == FACTORY && !refs);
		assert(!memcmp(regs + 2, factory, sizeof(factory)));
	}
	assert(replace_curve(a) == 0);
	for (n = 1; n <= 10; n++) {
		writes = 0;
		fail_at = n;
		assert(replace_curve(b) == -EIO);
		assert(state == ACTIVE && refs == 1);
		assert(!memcmp(regs + 2, a, sizeof(a)));
		assert(regs[EC_MODE] == CURVE_MODE && regs[EC_VALID] == CURVE_VALID);
	}
	assert(replace_curve(b) == 0);
	regs[EC_VALID] |= 0x80;
	assert(restore_locked() == -EBUSY && regs[EC_VALID] == 0x82);
	assert(state == RECOVERY && refs == 1);
	assert(replace_curve(a) == -EBUSY);
	regs[EC_VALID] = CURVE_VALID;
	assert(restore_locked() == 0);
	for (n = 1; n <= 8; n++) {
		assert(replace_curve(a) == 0);
		writes = 0;
		fail_at = n;
		assert(restore_locked() == -EIO && state == RECOVERY && refs == 1);
		assert(restore_locked() == 0 && state == FACTORY && !refs);
		assert(!memcmp(regs + 2, factory, sizeof(factory)));
	}
	assert(replace_curve(a) == 0);
	stuck = true;
	assert(replace_curve(b) == -EIO && state == RECOVERY && refs == 1);
	stuck = false;
	present = false;
	assert(restore_locked() == -ENODEV && refs == 1);
	present = true;
	assert(restore_locked() == 0 && !refs);
	assert(!memcmp(regs + 2, factory, sizeof(factory)));
	puts("PB19 transaction fault tests passed");
}
