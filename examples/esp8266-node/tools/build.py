#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build a stock ESP8266 node out of tree. Never touches a serial device."""

import argparse
import hashlib
import os
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(SOURCE.parents[1] / "scripts"))
from cli_args import nonblank_path

SDK = "57350732cb9f4db41d29352a614c21d58e357f3d"
LWIP = "4fd84abace0cd8a5a709c194fa54afb3cd39b3f7"
MBED = "63df813d34273dbc53d61fd13d47d1c97efdfc6f"
GH = "https://codeload.github.com/"
# Only the SDK submodules used by this target. No ESP32 project or SDK changes.
ARCHIVES = (
    (
        f"ESP8266_RTOS_SDK-{SDK}.tar.gz",
        "sdk",
        GH + f"espressif/ESP8266_RTOS_SDK/tar.gz/{SDK}",
        "4f8238a3e7d09fac89040b9091f56f93dc19af00ba0a0e6bc09f9dcc96c9aeb8",
    ),
    (
        f"esp-lwip-{LWIP}.tar.gz",
        "sdk/components/lwip/lwip",
        GH + f"espressif/esp-lwip/tar.gz/{LWIP}",
        "43aebd138e886eec03b0c0dd3236a0980a34b4e6d651368682882d83af622618",
    ),
    (
        f"mbedtls-{MBED}.tar.gz",
        "sdk/components/mbedtls/mbedtls_v3/mbedtls",
        GH + f"espressif/mbedtls/tar.gz/{MBED}",
        "5eb02e28f5fdc0d2a310fc6308f3100fb447549d40bd9ec5ea6f70b668958d48",
    ),
    (
        "cJSON-1.7.19.tar.gz",
        "lib/cJSON",
        GH + "DaveGamble/cJSON/tar.gz/refs/tags/v1.7.19",
        "7fa616e3046edfa7a28a32d5f9eacfd23f92900fe1f8ccd988c1662f30454562",
    ),
    (
        "wslay-1.1.1.tar.gz",
        "lib/wslay",
        GH + "tatsuhiro-t/wslay/tar.gz/refs/tags/release-1.1.1",
        "7b9f4b9df09adaa6e07ec309b68ab376c0db2cfd916613023b52a47adfda224a",
    ),
    (
        "gcc.tar.gz",
        "xtensa-lx106-elf",
        "https://dl.espressif.com/dl/xtensa-lx106-elf-gcc8_4_0-esp-2020r3-linux-amd64.tar.gz",
        "0a1804b5e2231c6db8b72af6bc2a0f9a5b6994cfba29956d412651109f13fe7e",
    ),
)


def sha(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def unpack(cache, root, name, dest, url, digest):
    out = root / dest
    mark = out / ".oc-archive-sha256"
    if mark.is_file() and mark.read_text().strip() == digest:
        return
    if out.exists() and any(out.iterdir()):
        raise SystemExit(f"Not modifying existing sources in {out}; choose a clean build directory")
    archive = cache / name
    if not archive.exists():
        cache.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=cache) as part:
            subprocess.run(
                [
                    "curl",
                    "--proto",
                    "=https",
                    "--proto-redir",
                    "=https",
                    "--max-time",
                    "300",
                    "-fLsS",
                    "-o",
                    part.name,
                    url,
                ],
                check=True,
            )
            if sha(Path(part.name)) != digest:
                raise SystemExit(f"Digest mismatch: {name}")
            os.link(part.name, archive)
    if sha(archive) != digest:
        raise SystemExit(f"Digest mismatch: {archive}")
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
        folder = Path(tmp) / "src"
        folder.mkdir()
        subprocess.run(
            ["tar", "--no-same-owner", "--strip-components=1", "-xzf", archive, "-C", folder],
            check=True,
        )
        if dest == "sdk":
            # Espressif's archive doesn't have a .git directory for git describe.
            (folder / "version.txt").write_text("v3.4-" + SDK[:12] + "\n")
        (folder / mark.name).write_text(digest + "\n")
        folder.replace(out)
    print("Verified", name, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--work", type=nonblank_path, required=True, help="Dedicated directory outside this repo"
    )
    parser.add_argument("--cache", type=nonblank_path, help="Optional separate tarball cache")
    parser.add_argument("-j", "--jobs", type=int, default=2)
    args = parser.parse_args()
    if platform.system() != "Linux" or platform.machine() != "x86_64":
        parser.error("The pinned GCC package is for Linux x86_64.")
    root = args.work.expanduser().resolve()
    cache = args.cache.expanduser().resolve() if args.cache else root / "archives"
    if any(d.is_relative_to(SOURCE.parents[1]) for d in (root, cache)):
        parser.error("Place the work directory and archive cache outside the checkout.")
    if args.jobs < 1 or any(c.isspace() for c in str(root) + str(SOURCE)):
        parser.error("Use at least one job and paths without spaces (SDK limitation).")
    os.umask(0o077)
    for tool in ("cmake", "cc", "curl", "tar", "uv"):
        if not shutil.which(tool):
            parser.error(f"Missing {tool}")
    root.mkdir(exist_ok=True, parents=True)
    os.chdir(root)
    for entry in ARCHIVES:
        unpack(cache, root, *entry)
    env = root / "venv"
    python = env / "bin" / "python"
    if not python.is_file():
        subprocess.run(["uv", "venv", "--python", "3.11", env], check=True)
    subprocess.run(
        ["uv", "pip", "install", "--python", python, "-r", SOURCE / "tools/requirements.txt"],
        check=True,
    )
    build = root / "build"
    os.environ.update(
        IDF_PATH=str(root / "sdk"),
        IDF_TARGET="esp8266",
        IDF_TOOLS_PATH=str(root),
        IDF_PYTHON_ENV_PATH=str(env),
        PATH=f"{root}/xtensa-lx106-elf/bin:{env}/bin:" + os.environ["PATH"],
        PYTHONNOUSERSITE="1",
        PYTHONDONTWRITEBYTECODE="1",
        BUILD_DIR=str(build),
        OC8266_DEPS=str(root / "lib"),
        CMAKE_BUILD_PARALLEL_LEVEL=str(args.jobs),
    )
    cfg = root / "sdkconfig"
    # The old SDK consumes sdkconfig.defaults only when creating a config.
    # This is a dedicated build environment; never reuse an ESP32 sdkconfig.
    defaults = SOURCE / "sdkconfig.defaults"
    stamp = root / ".oc-config"
    if cfg.exists() and (not stamp.is_file() or stamp.read_text().strip() != sha(defaults)):
        raise SystemExit(
            "Defaults have changed or config belongs to another build. Use a new --work."
        )
    if not cfg.exists():
        shutil.copyfile(defaults, cfg)
        stamp.write_text(sha(defaults) + "\n")
    subprocess.run(
        [
            "cmake",
            "-G",
            "Ninja",
            "-S",
            SOURCE,
            "-B",
            build,
            "-DPYTHON=python",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DSDKCONFIG={cfg}",
        ],
        check=True,
    )
    subprocess.run(["cmake", "--build", build, "-j", str(args.jobs)], check=True)
    subprocess.run([python, SOURCE / "tools" / "verify.py", build], check=True)
    subprocess.run(["bash", SOURCE / "tests" / "wire.sh"], check=True)


if __name__ == "__main__":
    main()
