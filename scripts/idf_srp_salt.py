#!/usr/bin/env python3
"""Verify the native Security2 SDK without modifying it."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess

from cli_args import nonblank_path


BASE_COMMIT = "90072eb93770b5edeea9fe97456a240fc71645fd"
SOURCE_PATH = "components/protocomm/src/crypto/srp6a/esp_srp.c"
SOURCE_SHA256 = "4eaf8cef0b189d6f2122816fdadde1ddf9e2d9efe19b89a34dae199ada53ecaf"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def git(idf, *arguments):
    return subprocess.check_output(
        ["git", "--no-optional-locks", "-C", str(idf), *arguments], stderr=subprocess.PIPE)


def verify_sdk(idf):
    idf = Path(idf).resolve(strict=True)
    root = Path(git(idf, "rev-parse", "--show-toplevel").decode().strip()).resolve()
    if root != idf or git(idf, "rev-parse", "HEAD").decode().strip() != BASE_COMMIT:
        raise ValueError("Select the approved ESP-IDF v5.5.7 repository root")
    source = idf / SOURCE_PATH
    if source.resolve(strict=True) != source or not source.is_file():
        raise ValueError("SDK source must be a regular file at the approved path")
    status = git(idf, "status", "--porcelain=v1", "-z",
                 "--untracked-files=all", "--ignore-submodules=none")
    if status or digest(source.read_bytes()) != SOURCE_SHA256:
        raise ValueError("Native Security2 requires a clean ESP-IDF v5.5.7 checkout")
    return {"base_commit": BASE_COMMIT, "source": SOURCE_PATH, "source_sha256": SOURCE_SHA256}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--idf-path", type=nonblank_path, required=True)
    parser.add_argument("--verify-only", action="store_true", help="Verification is now the default")
    args = parser.parse_args()
    try:
        result = verify_sdk(args.idf_path)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"SDK SRP source check failed: {error}\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
