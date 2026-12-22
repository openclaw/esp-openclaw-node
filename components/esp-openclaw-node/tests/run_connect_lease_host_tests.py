#!/usr/bin/env python3
"""Exercise production connection admission, NVS races and lease lifecycle."""

import argparse
from pathlib import Path
import subprocess
import tempfile


def section(source, start, end):
    return source[source.index(start):source.index(end)]


def main():
    argparse.ArgumentParser(description=__doc__).parse_args()
    component = Path(__file__).resolve().parents[1]
    control = (component / "src/esp_openclaw_node.c").read_text()
    runtime = (component / "src/esp_openclaw_node_runtime.c").read_text()
    source = (component / "src/esp_openclaw_node_connect_source.c").read_text()
    internal = (component / "private_include/esp_openclaw_node_internal.h").read_text()
    protocol = (component / "src/esp_openclaw_node_protocol.c").read_text()
    provisioning = component.parent / "esp-openclaw-node-provisioning"
    with tempfile.TemporaryDirectory(prefix="connect-lease-test-") as directory:
        work = Path(directory)
        (work / "esp_err.h").write_text("""#pragma once
            typedef int esp_err_t;
            enum { ESP_OK, ESP_FAIL, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE,
                   ESP_ERR_NOT_FOUND, ESP_ERR_NO_MEM };
        """)
        (work / "esp_openclaw_node_wifi.h").write_text("""#pragma once
            #include <stdbool.h>
            typedef struct { bool connected; } esp_openclaw_node_wifi_status_t;
            void esp_openclaw_node_wifi_get_status(esp_openclaw_node_wifi_status_t *status);
        """)
        start = internal.index("esp_openclaw_node_pending_control_request_t;")
        end = internal.index("esp_openclaw_node_connect_request_source_t;", start)
        (work / "source_types.inc").write_text(
            internal[internal.index("typedef enum", start):internal.index(";", end) + 1])
        (work / "request.inc").write_text("\n".join([
            section(control, "char *esp_openclaw_node_duplicate_string(", "void esp_openclaw_node_lock_state("),
            section(source, "static bool connect_source_requires_secret(", "static void wipe_string("),
            section(source, "static esp_err_t validate_connect_source(", "static esp_err_t decode_base64url_payload("),
            section(source, "static esp_err_t duplicate_explicit_connect_source(",
                    "const char *esp_openclaw_node_connect_source_kind_name("),
        ]))
        (work / "control.inc").write_text(section(
            control, "bool esp_openclaw_node_connect_lease_matches_locked(",
            "static esp_err_t gateway_request("))
        (work / "completion.inc").write_text(section(
            runtime, "static bool teardown_in_progress(",
            "void esp_openclaw_node_fail_if_connect_timed_out("))
        (work / "send.inc").write_text(section(
            protocol, "static bool websocket_send_json(", "static void invoke_gateway_callback("))
        (work / "handoff.inc").write_text(section(
            protocol, "static esp_err_t persist_handoff_device_token(",
            "static esp_err_t persist_handoff_device_tokens("))
        (work / "finalize.inc").write_text(section(
            protocol, "static connect_response_finalize_result_t finalize_connect_response_success(",
            "static void complete_connect_response_outcome("))
        (work / "admission.inc").write_text("\n".join([
            section(source, "static esp_err_t validate_saved_session_connect_preflight_locked(",
                    "esp_err_t esp_openclaw_node_resolve_active_connect_material_locked("),
            source[source.index("esp_err_t esp_openclaw_node_reserve_connect_request_locked("):],
            section(runtime, "static void rollback_pending_control_locked(",
                    "esp_err_t esp_openclaw_node_submit_gateway_request("),
            section(runtime, "static bool cancel_connect_request_before_start(",
                    "static void handle_request_gateway("),
        ]))
        binary = work / "connect-lease-test"
        subprocess.run([
            "cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
            "-I", str(work), "-I", str(component / "include"),
            "-I", str(provisioning / "include"),
            str(component / "tests/test_connect_lease.c"),
            str(provisioning / "esp_openclaw_setup_session.c"),
            str(provisioning / "esp_openclaw_setup_gateway.c"), "-o", str(binary),
        ], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
