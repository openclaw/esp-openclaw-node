# SPDX-License-Identifier: Apache-2.0
# Override the SDK's 1.7.12 (no ParseWithLength) without mutating the SDK.
set(cjson "$ENV{OC8266_DEPS}/cJSON")
idf_component_register(SRCS "${cjson}/cJSON.c" INCLUDE_DIRS "${cjson}")
target_compile_definitions(${COMPONENT_LIB} PRIVATE CJSON_NESTING_LIMIT=16)
