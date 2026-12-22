"""Run the registered USB commands with counted device operations."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class ReplCommands(unittest.TestCase):
    def test_command_dispatch(self):
        components = Path(__file__).resolve().parents[2] / "components"
        provisioning = components / "esp-openclaw-node-provisioning"
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            (work / "freertos").mkdir()
            for header in ("esp_err.h", "esp_wifi.h", "esp_check.h", "freertos/FreeRTOS.h"):
                (work / header).write_text('#include "wifi_host_sdk.h"\n')
            (work / "esp_system.h").write_text("void esp_restart(void);\n#define pdMS_TO_TICKS(t) (t)\n")
            (work / "esp_console.h").write_text("""
                typedef struct {
                    const char *command, *help, *hint;
                    int (*func)(int, char **);
                } esp_console_cmd_t;
                esp_err_t esp_console_cmd_register(const esp_console_cmd_t *);
            """)
            binary = work / "test-repl"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all", "-I", directory, "-I", str(provisioning / "tests/host"),
                "-I", str(provisioning / "include"), "-I", str(components / "esp-openclaw-node/include"),
                str(provisioning / "esp_openclaw_node_example_repl_cmd.c"),
                str(provisioning / "tests/test_repl_commands.c"), "-o", str(binary),
            ], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
