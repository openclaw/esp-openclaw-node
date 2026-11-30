"""Exercise production callback admission, terminal handlers and worker under queue pressure."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class NodeDisconnectQueueTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = tempfile.TemporaryDirectory(prefix="node-disconnect-queue-")
        cls.addClassCleanup(temporary.cleanup)
        directory = Path(temporary.name)
        root = Path(os.environ.get("NODE_SOURCE_ROOT", ROOT))
        source = (root / "components/esp-openclaw-node/src/esp_openclaw_node_runtime.c").read_text()
        ranges = (
            ("esp_err_t esp_openclaw_node_enqueue_work_message(", "static bool cancel_connect_request_before_start("),
            ("static void handle_ws_disconnected(", "static void handle_shutdown_request("),
            ("static bool process_work_message(", "static void rollback_pending_control_locked("),
        )
        for index, (start, end) in enumerate(ranges):
            (directory / f"production_{index}.inc").write_text(source[source.index(start):source.index(end)])
        cls.binary = directory / "node-disconnect-queue"
        subprocess.run([
            os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-I", str(directory),
            str(Path(__file__).parent / "fixtures/test_node_disconnect_queue.c"),
            "-o", str(cls.binary),
        ], check=True, timeout=60)

    def test_terminal_delivery_and_transport_ownership(self):
        for scenario in ("full-ready", "full-connecting", "busy", "normal", "stale",
                         "replaced", "replaced-during-enqueue", "destroying", "closed", "fatal-and-disconnect"):
            with self.subTest(scenario=scenario):
                result = subprocess.run([str(self.binary), scenario], capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
