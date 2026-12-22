#!/usr/bin/env python3
"""Execute the existing Talk Unity cases against their included production C."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
from cli_args import nonblank, nonblank_path


def main():
    tests = Path(__file__).resolve().parent
    repo = tests.parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--idf-path", type=nonblank_path, default=os.environ.get("IDF_PATH", Path.home() / "esp-idf"))
    parser.add_argument("--cjson-dir", type=nonblank_path, default=repo / "components/esp-openclaw-node/test_apps/esp_openclaw_node_unity_tests/managed_components/espressif__cjson/cJSON")
    parser.add_argument("--webrtc-dir", type=nonblank_path, default=repo / "third_party/esp-webrtc-solution", help="Read-only pinned SDK checkout (also supports unpopulated worktree submodules)")
    parser.add_argument("--filter", type=nonblank)
    parser.add_argument("--transcription", action="store_true", help="Run the transcription-only RPC lifecycle suite")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--sanitize", action="store_true")
    mode.add_argument("--analyze", action="store_true", help="Analyze the real Talk test/production translation unit with Clang")
    args = parser.parse_args()
    unity = args.idf_path.resolve() / "components/unity/unity/src"
    cjson = args.cjson_dir.resolve()
    webrtc = args.webrtc_dir.resolve()
    for source in [unity / "unity.c", cjson / "cJSON.c"]:
        if not source.is_file():
            parser.error(f"Missing {source}; provide an installed ESP-IDF and configured test-app cJSON sources")
    source = tests / ("test_transcription.c" if args.transcription else "test_esp_openclaw_talk.c")
    includes = [
        tests / "host", tests.parent / "include", unity, cjson,
        repo / "components/esp-openclaw-node/include",
        webrtc / "components/esp_webrtc/include",
        webrtc / "components/esp_peer/include",
    ]
    with tempfile.TemporaryDirectory(prefix="openclaw-talk-host-") as directory:
        binary = Path(directory) / "talk-tests"
        command = ["clang" if args.analyze else "cc", "-std=c11", "-pthread", "-D_POSIX_C_SOURCE=200809L", "-DOPENCLAW_TALK_HOST_TEST=1", "-Wall", "-Wextra", "-Werror"]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-g"]
        for include in includes:
            command += ["-I", str(include)]
        command += ["-include", str(tests / "host/talk_host_runner.h")]
        if args.analyze:
            command += ["--analyze", "-Xanalyzer", "-analyzer-output=text", str(source)]
            return subprocess.run(command, cwd=directory).returncode
        command += [
            str(source),
            str(tests / "host/talk_host_runner.c"),
            str(unity / "unity.c"), str(cjson / "cJSON.c"),
            "-lm", "-o", str(binary),
        ]
        subprocess.run(command, check=True)
        return subprocess.run([str(binary), args.filter or ""]).returncode


if __name__ == "__main__":
    raise SystemExit(main())
