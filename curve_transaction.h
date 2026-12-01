// SPDX-License-Identifier: GPL-2.0-only
/* Called with curve_lock held. The test harness supplies a simulated EC. */
enum curve_state { FACTORY, ACTIVE, RECOVERY };
static enum curve_state state;
static u8 saved_row[ARRAY_SIZE(row_addr)], active_row[ARRAY_SIZE(row_addr)];

static int program_row(const u8 *row, bool activate)
{
	int i, ret, first_error = 0;

	if (!native_identity())
		return -ENODEV;
	if ((native_read(EC_MODE) & ~CURVE_MODE) ||
	    (native_read(EC_VALID) & ~CURVE_VALID))
		return -EBUSY;
	ret = native_set(EC_MODE, 0);
	if (ret)
		return ret;
	ret = native_set(EC_VALID, 0);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(row_addr); i++) {
		ret = native_set(row_addr[i], row[i]);
		if (ret && !first_error)
			first_error = ret;
	}
	if (first_error || !activate)
		return first_error;
	ret = native_set(EC_VALID, CURVE_VALID);
	return ret ? ret : native_set(EC_MODE, CURVE_MODE);
}

static int restore_locked(void)
{
	int ret;

	if (state == FACTORY)
		return 0;
	state = RECOVERY;
	ret = program_row(saved_row, false);
	if (!ret) {
		state = FACTORY;
		module_put(THIS_MODULE);
	}
	return ret;
}

static int replace_curve(const u8 *row)
{
	bool replacing = state == ACTIVE;
	int i, ret;

	if (state == RECOVERY)
		return -EBUSY;
	if (replacing) {
		if (native_read(EC_MODE) != CURVE_MODE ||
		    native_read(EC_VALID) != CURVE_VALID) {
			state = RECOVERY;
			return -EBUSY;
		}
	} else {
		if (native_read(EC_MODE) || native_read(EC_VALID))
			return -EBUSY;
		for (i = 0; i < ARRAY_SIZE(row_addr); i++)
			saved_row[i] = native_read(row_addr[i]);
		for (i = 0; i < ARRAY_SIZE(row_addr); i++)
			if (saved_row[i] != native_read(row_addr[i]))
				return -EAGAIN;
		if (!try_module_get(THIS_MODULE))
			return -ENODEV;
	}
	state = RECOVERY;
	ret = program_row(row, true);
	if (!ret) {
		memcpy(active_row, row, sizeof(active_row));
		state = ACTIVE;
	} else if (replacing && !program_row(active_row, true)) {
		state = ACTIVE;
	} else if (restore_locked()) {
		pr_err("pb19_fan: recovery pending; retry firmware handback\n");
	}
	return ret;
}
