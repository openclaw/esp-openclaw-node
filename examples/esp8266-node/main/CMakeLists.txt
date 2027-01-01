# SPDX-License-Identifier: Apache-2.0
# Build the stock node C sources directly, not a reimplementation of the RPCs.
set(node "${CMAKE_CURRENT_LIST_DIR}/../../../components/esp-openclaw-node")
set(prov "${CMAKE_CURRENT_LIST_DIR}/../../../components/esp-openclaw-node-provisioning")
set(stock "${CMAKE_CURRENT_LIST_DIR}/../../esp32-node/main")
idf_component_register(
    SRCS
        "${node}/src/esp_openclaw_node.c"
        "${node}/src/esp_openclaw_node_identity.c"
        "${node}/src/esp_openclaw_node_persisted_session.c"
        "${node}/src/esp_openclaw_node_connect_source.c"
        "${node}/src/esp_openclaw_node_registry.c"
        "${node}/src/esp_openclaw_node_protocol.c"
        "${node}/src/esp_openclaw_node_handshake.c"
        "${node}/src/esp_openclaw_node_runtime.c"
        "${node}/src/esp_openclaw_node_transport.c"
        "${prov}/esp_openclaw_node_common_device_node_cmd.c"
        "${prov}/esp_openclaw_node_example_json.c"
        "${prov}/esp_openclaw_node_example_repl_cmd.c"
        "${prov}/esp_openclaw_node_example_saved_session_reconnect.c"
        "${stock}/esp_openclaw_node_example_gpio_node_cmd.c"
        "${stock}/esp_openclaw_node_example_cmd.c"
        app_main.c wifi.c adc.c trust.c ws_client.c link.c endpoint.c project.c params.c
    INCLUDE_DIRS "compat" "." "${node}/include" "${node}/private_include" "${prov}/include" "${stock}"
    REQUIRES pthread wslay tcp_transport esp8266 esp_event esp_common esp_ringbuf freertos heap json libsodium
             mbedtls nvs_flash app_update log lwip tcpip_adapter console)
target_compile_definitions(${COMPONENT_LIB} PRIVATE WIFI_AUTH_WAPI_PSK=WIFI_AUTH_MAX)
target_compile_options(${COMPONENT_LIB} PRIVATE -fstack-usage)
# Only these two handlers need stricter LX106 physical-input validation.
set_source_files_properties("${stock}/esp_openclaw_node_example_gpio_node_cmd.c" adc.c
    PROPERTIES COMPILE_DEFINITIONS "esp_openclaw_node_example_parse_json_params=oc_parse_io_params")
# The SDK's console_run retains a second copy of Wi-Fi/auth input. Register
# the same handlers in a tiny in-place dispatcher using esp_console_split_argv.
set_source_files_properties("${prov}/esp_openclaw_node_example_repl_cmd.c"
    PROPERTIES COMPILE_DEFINITIONS "esp_console_cmd_register=oc_console_register")
