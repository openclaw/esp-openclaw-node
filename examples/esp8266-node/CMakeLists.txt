# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.16)
set(COMPONENTS main bootloader esptool_py)
set(EXCLUDE_COMPONENTS coap)
set(PROJECT_VER "1.4.1-lx106.2")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp8266-node)

# The SDK always compiles the unused Enterprise EAP-TLS adapter, which
# depends on private session fields removed in mbed TLS 3.6.8. This
# station only uses personal Wi-Fi; retain the SDK's WPA crypto provider.
idf_component_get_property(wpa wpa_supplicant COMPONENT_LIB)
get_target_property(wpa_sources ${wpa} SOURCES)
list(FILTER wpa_sources EXCLUDE REGEX "(^|/)src/crypto/tls_mbedtls[.]c$")
set_property(TARGET ${wpa} PROPERTY SOURCES "${wpa_sources}")
