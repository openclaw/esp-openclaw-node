#!/usr/bin/env python3
"""Apply or verify the Tab5 NVS diagnostic patch in an explicitly selected SDK."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess

from cli_args import nonblank_path


BASE_COMMIT = "90072eb93770b5edeea9fe97456a240fc71645fd"
STOCK_SOURCES = {
    "components/spi_flash/cache_utils.c":
        "cce0a8775f94f9f84e1f1dd52a3d7f78b5aa7511868de245d9e53baf22f10bff",
    "components/esp_driver_cam/csi/src/esp_cam_ctlr_csi.c":
        "2ec4c6e9fa2f6b83760e04d8dce269b02f5eafaae3feed7d761de5699fac152b",
}
DIAGNOSTIC_SOURCE_PATH = "components/nvs_flash/src/nvs_partition.cpp"
DIAGNOSTIC_ORIGINAL_SHA256 = "84ebf8ce5f76de96e839f3d43b1b5a75704617c9050598ee1c10f19ed45a42f3"
DIAGNOSTIC_PATCHED_SHA256 = "e2dc534f82d1b0f47d8b7236f697b075ea034e85b55ef0d09b08297a00eca5ee"
DIAGNOSTIC_PATCH_RELATIVE = "patches/esp-idf/tab5-nvs-first-failure.patch"
DIAGNOSTIC_PATCH_PATH = Path(__file__).resolve().parents[1] / DIAGNOSTIC_PATCH_RELATIVE
DIAGNOSTIC_PATCH_SHA256 = "a921a244bd79a5a6a29a0b184787e95d08a3fc4e6e71fb73f4dd5b92e9d94968"
DIAGNOSTIC_STATUS = b" M " + DIAGNOSTIC_SOURCE_PATH.encode() + b"\0"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def git(idf, *arguments):
    return subprocess.check_output(
        ["git", "--no-optional-locks", "-C", str(idf), *arguments],
        stderr=subprocess.PIPE,
    )


def source_digest(idf, path, original):
    source = idf / path
    if source.resolve(strict=True) != source or not source.is_file():
        raise ValueError("SDK source must be a regular file at the approved path")
    if digest(git(idf, "show", f"HEAD:{path}")) != original:
        raise ValueError("SDK base source does not match the approved whole-file hash")
    return digest(source.read_bytes())


def inspect_sdk(idf):
    idf = Path(idf).resolve(strict=True)
    root = Path(git(idf, "rev-parse", "--show-toplevel").decode().strip()).resolve()
    if root != idf or git(idf, "rev-parse", "HEAD").decode().strip() != BASE_COMMIT:
        raise ValueError("Select the approved Tab5 ESP-IDF v5.5.7 repository root")
    if (DIAGNOSTIC_PATCH_PATH.is_symlink()
            or digest(DIAGNOSTIC_PATCH_PATH.read_bytes()) != DIAGNOSTIC_PATCH_SHA256):
        raise ValueError("Tracked diagnostic patch has unexpected contents")
    for path, expected in STOCK_SOURCES.items():
        if source_digest(idf, path, expected) != expected:
            raise ValueError("Tab5 requires the stock flash and CSI drivers")
    current = source_digest(idf, DIAGNOSTIC_SOURCE_PATH, DIAGNOSTIC_ORIGINAL_SHA256)
    status = git(idf, "status", "--porcelain=v1", "-z",
                 "--untracked-files=all", "--ignore-submodules=none")
    return idf, status, current


def verify_sdk_patch(idf):
    _, status, current = inspect_sdk(idf)
    if status != DIAGNOSTIC_STATUS or current != DIAGNOSTIC_PATCHED_SHA256:
        raise ValueError("SDK must contain only the verified Tab5 NVS diagnostic patch")
    return {"diagnostic_patch": {
        "base_commit": BASE_COMMIT,
        "patch": DIAGNOSTIC_PATCH_RELATIVE,
        "patch_sha256": DIAGNOSTIC_PATCH_SHA256,
        "source": DIAGNOSTIC_SOURCE_PATH,
        "original_source_sha256": DIAGNOSTIC_ORIGINAL_SHA256,
        "patched_source_sha256": current,
    }}


def apply_sdk_patch(idf):
    idf, status, current = inspect_sdk(idf)
    if status == DIAGNOSTIC_STATUS:
        return verify_sdk_patch(idf)
    if status or current != DIAGNOSTIC_ORIGINAL_SHA256:
        raise ValueError("Select a clean SDK before applying NVS diagnostics")
    git(idf, "apply", "--check", str(DIAGNOSTIC_PATCH_PATH))
    git(idf, "apply", str(DIAGNOSTIC_PATCH_PATH))
    return verify_sdk_patch(idf)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--idf-path", type=nonblank_path, required=True)
    parser.add_argument("--verify-only", action="store_true")
    parser.add_argument("--nvs-diagnostics", action="store_true", required=True)
    arguments = parser.parse_args()
    try:
        operation = verify_sdk_patch if arguments.verify_only else apply_sdk_patch
        result = operation(arguments.idf_path)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"NVS diagnostic patch refused: {error}\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
