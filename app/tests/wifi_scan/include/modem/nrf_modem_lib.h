/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef TEST_NRF_MODEM_LIB_H__
#define TEST_NRF_MODEM_LIB_H__

#define NRF_MODEM_LIB_ON_INIT(name, callback, context)                                             \
	void test_modem_init(int ret)                                                              \
	{                                                                                          \
		callback(ret, context);                                                            \
	}
#define NRF_MODEM_LIB_ON_SHUTDOWN(name, callback, context)                                         \
	void test_modem_shutdown(void)                                                             \
	{                                                                                          \
		callback(context);                                                                 \
	}

#endif /* TEST_NRF_MODEM_LIB_H__ */
