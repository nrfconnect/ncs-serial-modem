/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef TEST_AT_CMD_CUSTOM_H__
#define TEST_AT_CMD_CUSTOM_H__

#define AT_CMD_CUSTOM(entry, filter, callback)                                                     \
	int test_wifi_at_command(char *buf, size_t len, char *cmd)                                 \
	{                                                                                          \
		return callback(buf, len, cmd);                                                    \
	}

#endif /* TEST_AT_CMD_CUSTOM_H__ */
