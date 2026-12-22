"""Exercise tool entry points with blank selectors and no real device or CI environment."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
TOOLS = {
    "scripts/check_certificate_bundle.py": "bundle",
    "scripts/check_component_release.py": "expected-version manifest commit-sha",
    "scripts/generate_agent_avatars.py": "output-dir",
    "scripts/generate_watch_lobster.py": "output-dir",
    "scripts/handwriting/train.py": "dataset-dir output-dir library",
    "scripts/idf_srp_salt.py": "idf-path",
    "scripts/idf_tab5_compat.py": "idf-path",
    "scripts/lan_tls_relay.py": "config",
    "scripts/package_firmware.py": "target repository event event-sha run-id run-attempt idf-image pr-head-sha",
    "scripts/publish_web_firmware.sh": "",
    "scripts/release-preflight.py": "",
    "scripts/stage_web_firmware.py": "input output version commit run-id run-attempt",
    "scripts/tab5_camera_compat.py": "project-path component-path build-path idf-path",
    "scripts/tab5_sdio_diagnostics.py": "project-path component-path build-path",
    "scripts/tests/run_idf_srp_host_tests.py": "idf-path mbedtls-path",
    "scripts/update_certificate_bundle.py": "idf-path output",
    "components/esp-openclaw-chat/tests/run_host_tests.py": "idf-path cjson-dir filter",
    "components/esp-openclaw-node/tests/run_connect_lease_host_tests.py": "",
    "components/esp-openclaw-node/tests/run_handshake_host_tests.py": "cjson-dir",
    "components/esp-openclaw-node/tests/run_scope_registry_host_tests.py": "cjson-dir",
    "components/esp-openclaw-node-provisioning/tests/run_security2_host_tests.py": "idf-path",
    "components/esp-openclaw-node-provisioning/tests/run_wifi_host_tests.py": "idf-path cjson-dir",
    "components/esp-openclaw-room-node/tests/run_audio_diagnostics_host_tests.py": "feed-source",
    "components/esp-openclaw-room-node/tests/run_file_host_tests.py": "idf-path mbedtls-dir cjson-dir filter",
    "components/esp-openclaw-room-node/tests/run_handwriting_host_tests.py": "",
    "components/esp-openclaw-room-node/tests/run_lifecycle_host_tests.py": "idf-path webrtc-dir managed-components cjson-dir case log-mode",
    "components/esp-openclaw-room-node/tests/run_recording_host_tests.py": "managed-components",
    "components/esp-openclaw-room-node/tests/run_ui_host_tests.py": "lvgl-dir cjson-dir snapshot watch-snapshot",
    "components/esp-openclaw-room-node/tests/test_room_audio_port_compat.py": "",
    "components/esp-openclaw-talk/tests/run_host_tests.py": "idf-path cjson-dir webrtc-dir filter",
    "components/esp-openclaw-talk/tests/run_http_host_tests.py": "cjson-dir webrtc-dir talk-source build-dir",
    "components/esp-openclaw-talk/tests/run_threaded_tests.py": "idf-path webrtc-dir cjson-dir",
    "components/esp-openclaw-ui/tests/run_preferences_host_tests.py": "",
    "components/esp-openclaw-ui/tests/run_setup_host_tests.py": "lvgl-dir snapshots",
    "examples/esp32-node/tests/run_reader_console_host_tests.py": "cjson-dir",
    "examples/esp32-node/tests/run_workspace_host_tests.py": "lvgl-dir cjson-dir snapshot-prefix",
    "examples/m5stack-dial-node/tests/run_input_host_tests.py": "lvgl-dir snapshot-prefix snapshot-name",
    "examples/m5stack-dial-node/tests/run_reader_host_tests.py": "cjson-dir",
}


class CliArguments(unittest.TestCase):
    def invoke(self, tool, *args):
        command = ["bash"] if tool.endswith(".sh") else [sys.executable, "-B"]
        with tempfile.TemporaryDirectory() as work:
            result = subprocess.run(
                [*command, str(ROOT / tool), *args], cwd=work, stdin=subprocess.DEVNULL,
                env={"PATH": os.environ["PATH"], "HOME": work}, capture_output=True, text=True, timeout=10,
            )
            self.assertEqual(list(Path(work).iterdir()), [])
            return result

    def test_help_without_sdk_or_configuration(self):
        for tool in TOOLS:
            for mode in ((), ("verify",), ("preflight",)) if tool.endswith("check_component_release.py") else ((),):
                with self.subTest(tool=tool, mode=mode):
                    result = self.invoke(tool, *mode, "--help")
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertIn("usage:", result.stdout.lower())
                    self.assertEqual(result.stderr, "")

    def test_explicit_inputs_are_nonblank(self):
        valid = {"target": "esp32", "event": "pull_request", "pr-head-sha": "a" * 40,
                 "commit-sha": "a" * 40, "log-mode": "tagged", "filter": "preflight"}
        for tool, names in TOOLS.items():
            options = names.split()
            for name in options:
                prefix = ["verify"] if tool.endswith("check_component_release.py") else []
                for other in options:
                    if other != name:
                        prefix.extend(["--" + other, valid.get(other, "fixture")])
                for value in ([""], [" \t "], []):
                    with self.subTest(tool=tool, name=name, value=value):
                        result = self.invoke(tool, *prefix, "--" + name, *value)
                        if name == "commit-sha" and value:
                            self.assertEqual(result.returncode, 1, result.stderr)
                            self.assertIn("dispatch commit SHA", result.stderr)
                        else:
                            self.assertEqual(result.returncode, 2, result.stderr)
                            self.assertIn("--" + name, result.stderr.splitlines()[-1])
                        self.assertNotIn("Traceback", result.stderr)

    def test_missing_relay_config(self):
        result = self.invoke("scripts/lan_tls_relay.py", "--config", "missing.json")
        self.assertEqual(result.returncode, 2)
        self.assertIn("cannot read --config", result.stderr)
        self.assertNotIn("Traceback", result.stderr)

    def test_relay_errors_explain_the_field_without_echoing_input(self):
        config = dict(interface="eth0", lan_network="10.42.0.0/24", listen_port=19443,
                      allowed_sources=["10.42.0.20"], upstream_host="gateway.example.test",
                      router_ip="10.42.0.1", router_mac="02:00:00:00:00:01")
        for content, reason in (
            (json.dumps(config), "interface must name a macOS Ethernet or Wi-Fi interface"),
            ('{\n "fixture-private": }', "line 2 column 21"),
            (json.dumps({**config, "lan_network": "fixture-private"}), "lan_network"),
        ):
            with self.subTest(reason=reason), tempfile.TemporaryDirectory() as directory:
                path = Path(directory) / "relay.json"
                path.write_text(content, encoding="utf-8")
                result = self.invoke("scripts/lan_tls_relay.py", "--config", str(path))
                self.assertEqual(result.returncode, 2)
                self.assertIn(reason, result.stderr)
                self.assertNotIn("fixture-private", result.stderr)
                self.assertNotIn("Traceback", result.stderr)


if __name__ == "__main__":
    unittest.main()
