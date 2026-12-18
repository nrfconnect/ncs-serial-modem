#
# Copyright (c) 2019 Nordic Semiconductor
#
# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
#

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(serial_modem)

# NORDIC SDK APP START
target_sources(app PRIVATE src/main.c)
target_sources(app PRIVATE src/sm_util.c)
target_sources(app PRIVATE src/sm_ctrl_pin.c)
target_sources(app PRIVATE src/sm_settings.c)
target_sources(app PRIVATE src/sm_at_host.c)
target_sources(app PRIVATE src/sm_at_commands.c)
target_sources(app PRIVATE src/sm_at_socket.c)
target_sources(app PRIVATE src/sm_uart_handler.c)
target_sources(app PRIVATE src/sm_log.c)
target_sources(app PRIVATE src/sm_at_urc_filter.c)
# NORDIC SDK APP END
target_sources_ifdef(CONFIG_SM_FW_UPDATE app PRIVATE src/sm_fw_update.c)
target_sources_ifdef(CONFIG_SM_FOTA_SESSION app PRIVATE src/sm_fota_session.c)
target_sources_ifdef(CONFIG_SM_FOTA app PRIVATE src/sm_at_fota.c)
target_sources_ifdef(CONFIG_SM_DFU app PRIVATE src/sm_at_dfu.c)
target_sources_ifdef(CONFIG_SM_SMS app PRIVATE src/sm_at_sms.c)
target_sources_ifdef(CONFIG_SM_PPP app PRIVATE src/sm_ppp.c)
target_sources_ifdef(CONFIG_SM_CMUX app PRIVATE src/sm_cmux.c)
target_sources_ifdef(CONFIG_SM_ICMP app PRIVATE src/sm_at_icmp.c)
target_sources_ifdef(CONFIG_SM_GNSS app PRIVATE src/sm_at_gnss.c)
target_sources_ifdef(CONFIG_SM_WIFI_SCAN app PRIVATE src/sm_wifi_scan.c)
target_sources_ifdef(CONFIG_SM_AT_WIFI app PRIVATE src/sm_at_wifi.c)
target_sources_ifdef(CONFIG_SM_NRF_CLOUD app PRIVATE src/sm_at_nrfcloud.c)
target_sources_ifdef(CONFIG_SM_NRF_CLOUD_OBSERVABILITY app PRIVATE src/sm_at_nrfcloud_obs.c)
target_sources_ifdef(CONFIG_SM_NRF_CLOUD_FOTA app PRIVATE src/sm_at_nrfcloud_fota.c)
target_sources_ifdef(CONFIG_SM_MQTTC app PRIVATE src/sm_at_mqtt.c)
target_sources_ifdef(CONFIG_SM_COAPC app PRIVATE src/sm_at_coap.c)
target_sources_ifdef(CONFIG_SM_HTTPC app PRIVATE src/sm_at_httpc.c)
target_sources_ifdef(CONFIG_SM_MODEM_TRACE_BACKEND_CMUX app PRIVATE src/sm_trace_backend_cmux.c)
target_sources_ifdef(CONFIG_SM_MODEM_TRACE_BACKEND_UART app PRIVATE src/sm_trace_backend_uart.c)
target_sources_ifdef(CONFIG_NRF_PROVISIONING app PRIVATE src/sm_at_provisioning.c)
target_sources_ifdef(CONFIG_SM_NRF_CLOUD_OBSERVABILITY_LTE_METRICS app PRIVATE src/sm_at_nrfcloud_obs_lte_metrics.c)

add_subdirectory_ifdef(CONFIG_SM_CARRIER src/lwm2m_carrier)

zephyr_include_directories(src)
zephyr_include_directories(memfault)

include(cmake/sm_version.cmake)
