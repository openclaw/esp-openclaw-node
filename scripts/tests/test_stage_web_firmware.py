"""Browser catalog integrity and release lineage tests; no physical device required."""

import copy
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


SPEC = importlib.util.spec_from_file_location(
    "stage_web_firmware", Path(__file__).resolve().parents[1] / "stage_web_firmware.py")
web = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(web)
COMMIT = "a" * 40


class WebFirmwareTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.input = self.root / "bundles"
        self.output = self.root / "web-flash"
        self.bundles = {}
        for example, board in web.BOARDS.items():
            root = self.input / f"firmware-{example}-{board.target}-{COMMIT}-1"
            (root / "images").mkdir(parents=True)
            boot = "0x1000" if board.target == "esp32" else "0x0"
            size = board.flash_size or "4MB"
            files = {boot: f"images/{int(boot, 16):08x}.bin", "0x8000": "images/00008000.bin",
                     "0x10000": "images/00010000.bin", "0x200000": "images/00200000.bin"}
            flash = {
                "flash_settings": {"flash_mode": "dio", "flash_size": size, "flash_freq": "40m"},
                "write_flash_args": ["--flash_mode", "dio", "--flash_size", size, "--flash_freq", "40m"],
                "extra_esptool_args": {"chip": board.target, "before": "default_reset",
                                       "after": "hard_reset", "stub": True},
                "flash_files": files,
            }
            for name, offset in (("bootloader", boot), ("partition-table", "0x8000"), ("app", "0x10000")):
                flash[name] = {"offset": offset, "file": files[offset], "encrypted": "false"}
            for image in files.values():
                (root / image).write_bytes(b"synthetic image" * 37)
            (root / "flasher_args.json").write_text(json.dumps(flash))
            config = {"CONFIG_IDF_TARGET": board.target, "CONFIG_ESPTOOLPY_FLASHSIZE": size,
                      **board.required_config}
            (root / "sdkconfig.sanitized.json").write_text(json.dumps(config))
            manifest = {"schema_version": 1, "example": board.example, "target": board.target,
                        "source": {"repository": web.REPOSITORY, "commit": COMMIT},
                        "ci": {"event": "push", "event_sha": COMMIT, "pr_head_sha": "",
                               "run_id": "123", "run_attempt": "1"}}
            self.bundles[example] = (root, flash, manifest)
            self.seal(example)

    def seal(self, example):
        root, flash, manifest = self.bundles[example]
        (root / "flasher_args.json").write_text(json.dumps(flash))
        manifest["files"] = {
            p.relative_to(root).as_posix(): {"sha256": web.digest(p), "size": p.stat().st_size}
            for p in root.rglob("*") if p.is_file() and p.name not in {"manifest.json", "SHA256SUMS"}}
        (root / "manifest.json").write_text(json.dumps(manifest))
        (root / "SHA256SUMS").write_text("".join(
            f"{web.digest(p)}  {p.relative_to(root).as_posix()}\n"
            for p in sorted(root.rglob("*")) if p.is_file() and p.name != "SHA256SUMS"))

    def stage(self, **kwargs):
        return web.stage(self.input, self.output, kwargs.get("version", "v1.3.1"),
                         kwargs.get("commit", COMMIT), "123", "1")

    def test_catalog_preserves_sparse_images_hashes_settings_and_provenance(self):
        result = self.stage()
        self.assertEqual(result["source"]["commit"], COMMIT)
        self.assertEqual(result["version"], "v1.3.1")
        self.assertEqual([b["id"] for b in result["boards"]], list(web.BOARDS))
        for board in result["boards"]:
            self.assertEqual(board["qualification"], "ci-build")
            profile = web.BOARDS[board["id"]]
            self.assertEqual(board["flashSize"], profile.flash_size or "4MB")
            self.assertEqual(board["chipFamily"], "ESP32" if profile.target == "esp32" else "ESP32-S3")
            self.assertTrue(board["documentationUrl"].endswith(f"examples/{profile.example}/README.md"))
            self.assertEqual(board["flashFrequency"], "40m")
            self.assertEqual(len(board["parts"]), 4)
            self.assertIn(COMMIT, board["documentationUrl"])
            for part in board["parts"]:
                self.assertTrue(part["path"].startswith("v1.3.1/"))
                self.assertEqual(web.digest(self.output / part["path"]), part["sha256"])
                self.assertEqual((self.output / part["path"]).stat().st_size, part["size"])
            copied = self.output / "v1.3.1" / board["id"]
            for line in (copied / "SHA256SUMS").read_text().splitlines():
                digest, name = line.split("  ", 1)
                self.assertEqual(web.digest(copied / name), digest)

    def test_compact_profiles_keep_chip_and_bootloader_offsets(self):
        boards = {b["id"]: b for b in self.stage()["boards"]}
        self.assertEqual(boards["m5stickc-node"]["parts"][0]["offset"], 0x1000)
        self.assertEqual(boards["t-embed-node"]["parts"][0]["offset"], 0)
        self.assertEqual(boards["m5stickc-node"]["flashSize"], "4MB")
        self.assertEqual(boards["t-embed-node"]["flashSize"], "16MB")

    def test_rejects_resealed_wrong_board_console_capacity_or_private_name(self):
        for profile in ("esp32-node", "m5stickc-node", "t-embed-node"):
            root, _, _ = self.bundles[profile]
            path = root / "sdkconfig.sanitized.json"
            original = json.loads(path.read_text())
            changes = [{"CONFIG_IDF_TARGET": "esp32c3"},
                       {"CONFIG_EXAMPLE_GATEWAY_TLS_SERVER_NAME": "gateway.example"}]
            changes += [{key: "n"} for key in web.BOARDS[profile].required_config]
            changes += [{key: "y"} for key in web.BOARD_FLAGS if key not in web.BOARDS[profile].required_config]
            changes += [{key: "y"} for key in web.CONSOLE_FLAGS if key not in web.BOARDS[profile].required_config]
            if web.BOARDS[profile].flash_size:
                changes.append({"CONFIG_ESPTOOLPY_FLASHSIZE": "8MB"})
            if web.BOARDS[profile].required_config.get("CONFIG_ESP_CONSOLE_SECONDARY_NONE") == "y":
                changes.append({"CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG": "y"})
            for change in changes:
                with self.subTest(profile=profile, change=change):
                    path.write_text(json.dumps({**original, **change}))
                    self.seal(profile)
                    with self.assertRaises(ValueError):
                        self.stage()
                    self.assertFalse(self.output.exists())
            path.write_text(json.dumps(original))
            self.seal(profile)

    def test_rejects_profile_configuration_missing_from_manifest(self):
        _, _, manifest = self.bundles["m5stickc-node"]
        root = self.bundles["m5stickc-node"][0]
        (root / "sdkconfig.sanitized.json").unlink()
        self.seal("m5stickc-node")
        self.assertNotIn("sdkconfig.sanitized.json", manifest["files"])
        with self.assertRaisesRegex(ValueError, "verified board configuration"):
            self.stage()
        self.assertFalse(self.output.exists())

    def test_rejects_wrong_compact_flash_size_even_with_consistent_flash_arguments(self):
        for profile in ("m5stickc-node", "t-embed-node"):
            _, flash, _ = self.bundles[profile]
            flash["flash_settings"]["flash_size"] = "8MB"
            flash["write_flash_args"][3] = "8MB"
            self.seal(profile)
            with self.assertRaisesRegex(ValueError, "flash capacity"):
                self.stage()
            self.assertFalse(self.output.exists())
            flash["flash_settings"]["flash_size"] = web.BOARDS[profile].flash_size
            flash["write_flash_args"][3] = web.BOARDS[profile].flash_size
            self.seal(profile)

    def test_rejects_pr_wrong_commit_or_wrong_run_without_partial_output(self):
        for field, value in (("event", "pull_request"), ("pr_head_sha", COMMIT),
                             ("event_sha", "b" * 40), ("run_id", "456"), ("run_attempt", "2")):
            with self.subTest(field=field):
                _, _, manifest = self.bundles["esp32-node"]
                old = manifest["ci"][field]
                manifest["ci"][field] = value
                self.seal("esp32-node")
                with self.assertRaises(ValueError):
                    self.stage()
                self.assertFalse(self.output.exists())
                manifest["ci"][field] = old
                self.seal("esp32-node")

    def test_rejects_corrupt_image_before_any_output(self):
        root, _, _ = self.bundles["m5stack-dial-node"]
        (root / "images/00010000.bin").write_bytes(b"corrupt")
        with self.assertRaisesRegex(ValueError, "checksum mismatch"):
            self.stage()
        self.assertFalse(self.output.exists())

    def test_rejects_unsupported_transport_and_settings(self):
        _, flash, _ = self.bundles["esp32-node"]
        for key, value in (("stub", False), ("before", "no_reset"), ("chip", "esp32")):
            original = flash["extra_esptool_args"][key]
            flash["extra_esptool_args"][key] = value
            self.seal("esp32-node")
            with self.assertRaises(ValueError):
                self.stage()
            flash["extra_esptool_args"][key] = original
        flash["flash_settings"]["flash_size"] = "detect"
        self.seal("esp32-node")
        with self.assertRaises(ValueError):
            self.stage()

    def test_rejects_sector_overlap_and_out_of_range_images(self):
        _, flash, _ = self.bundles["esp32-node"]
        original = copy.deepcopy(flash["flash_files"])
        for offset in ("0x1", "0x400000", "0x1000"):
            flash["flash_files"] = dict(original)
            flash["flash_files"][offset] = "images/00200000.bin"
            if offset == "0x1000":
                root, _, _ = self.bundles["esp32-node"]
                (root / "images/00000000.bin").write_bytes(b"a" * 4097)
            self.seal("esp32-node")
            with self.assertRaises(ValueError):
                self.stage()
        self.assertFalse(self.output.exists())

    def test_rejects_path_escape_and_symlink(self):
        root, _, _ = self.bundles["esp32-node"]
        for name in ("../outside.bin", "/outside.bin", "images\\outside.bin"):
            with self.assertRaises(ValueError):
                web.file_at(root, name)
        outside = self.root / "outside.bin"
        outside.write_bytes(b"external")
        image = root / "images/00010000.bin"
        image.unlink()
        image.symlink_to(outside)
        with self.assertRaises(ValueError):
            self.stage()
        self.assertFalse(self.output.exists())

    def test_stable_version_and_existing_output_are_required(self):
        for version in ("v1.3.1-rc.1", "main", "../v1.3.1"):
            with self.assertRaises(ValueError):
                self.stage(version=version)
        self.output.mkdir()
        with self.assertRaises(ValueError):
            self.stage()

    def test_publication_rechecks_authority_before_each_write(self):
        self.stage()
        site = self.root / "site"
        site.mkdir()
        remote = self.root / "pages.git"
        api = self.root / "api"
        api.mkdir()
        stub = api / "gh"
        stub.write_text('''#!/bin/sh
set -eu
case "$*" in
  "api repos/$GITHUB_REPOSITORY/pages --jq "*) echo true ;;
  "api repos/$GITHUB_REPOSITORY/actions/runs/123/attempts/1") cat "$FIXTURE_API/run" ;;
  "api repos/$GITHUB_REPOSITORY/git/ref/tags/v1.3.1") cat "$FIXTURE_API/tag" ;;
  "api repos/$GITHUB_REPOSITORY/releases/tags/v1.3.1") cat "$FIXTURE_API/release" ;;
  "api --method POST repos/$GITHUB_REPOSITORY/pages/builds --silent") echo build >> "$FIXTURE_API/writes" ;;
  *) echo "unexpected fixture API request" >&2; exit 1 ;;
esac
''')
        stub.chmod(0o755)
        env = {"PATH": str(api) + os.pathsep + os.environ["PATH"], "HOME": str(self.root),
               "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull,
               "PAYLOAD": str(self.root), "GITHUB_REPOSITORY": web.REPOSITORY,
               "VERSION": "v1.3.1", "COMMIT": COMMIT, "RELEASE_ID": "42",
               "TAG_OID": "c" * 40, "RUN_ID": "123", "ATTEMPT": "1", "FIXTURE_API": str(api)}

        def git(*args):
            return subprocess.check_output(["git", *args], cwd=site, env=env,
                                           stderr=subprocess.PIPE, text=True).strip()

        git("init", "--bare", str(remote))
        git("init", "-b", "gh-pages")
        (site / "index.html").write_text("Launchpad")
        git("add", "index.html")
        git("-c", "user.name=fixture", "-c", "user.email=fixture@example.org",
            "commit", "-m", "existing Pages site")
        git("remote", "add", "origin", str(remote))
        git("push", "origin", "HEAD:gh-pages")
        start = git("rev-parse", "HEAD")

        refs = {"tag": {"ref": "refs/tags/v1.3.1", "object": {"type": "tag", "sha": env["TAG_OID"]}},
                "run": {"id": 123, "run_attempt": 1, "path": ".github/workflows/ci.yml",
                        "event": "push", "head_branch": "main", "head_sha": COMMIT,
                        "repository": {"full_name": web.REPOSITORY},
                        "head_repository": {"full_name": web.REPOSITORY},
                        "status": "completed", "conclusion": "success"},
                "release": {"id": 42, "tag_name": "v1.3.1", "draft": False, "prerelease": False,
                            "published_at": "2026-01-01T00:00:00Z"}}
        for name, value in refs.items():
            (api / name).write_text(json.dumps(value))
        publisher = Path(__file__).resolve().parents[1] / "publish_web_firmware.sh"

        def publish():
            # Each publish job checks out the current Pages branch before running.
            git("reset", "--hard", pages_head())
            return subprocess.run(["bash", str(publisher)], cwd=site, env=env,
                                  capture_output=True, text=True)

        def pages_head():
            return git("--git-dir", str(remote), "rev-parse", "refs/heads/gh-pages")

        for name, change in (("release", {"draft": True}), ("release", {"id": 43}),
                             ("tag", {"object": {"type": "tag", "sha": "d" * 40}}),
                             ("run", {"event": "pull_request"})):
            with self.subTest(name=name, change=change):
                (api / name).write_text(json.dumps({**refs[name], **change}))
                self.assertNotEqual(publish().returncode, 0)
                self.assertEqual(pages_head(), start)
                self.assertFalse((api / "writes").exists())
                (api / name).write_text(json.dumps(refs[name]))

        # A withdrawal between the push and the build must also stop the build request.
        hook = remote / "hooks" / "post-receive"
        hook.write_text('#!/bin/sh\ncp "$FIXTURE_API/withdrawn" "$FIXTURE_API/release"\n')
        hook.chmod(0o755)
        (api / "withdrawn").write_text(json.dumps({**refs["release"], "draft": True}))
        self.assertNotEqual(publish().returncode, 0)
        self.assertNotEqual(pages_head(), start)
        self.assertFalse((api / "writes").exists())

        hook.unlink()
        (api / "release").write_text(json.dumps(refs["release"]))
        published = pages_head()
        retry = publish()
        self.assertEqual(retry.returncode, 0, retry.stderr)
        self.assertEqual(pages_head(), published)
        self.assertEqual((api / "writes").read_text().splitlines(), ["build"])

        # A fresh eligible publication also completes both writes in a single job.
        git("--git-dir", str(remote), "update-ref", "refs/heads/gh-pages", start)
        (api / "writes").unlink()
        result = publish()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((api / "writes").read_text().splitlines(), ["build"])
        self.assertEqual(git("--git-dir", str(remote), "show", "gh-pages:index.html"), "Launchpad")
        self.assertEqual(json.loads(git("--git-dir", str(remote), "show", "gh-pages:web-flash/manifest.json")),
                         json.loads((self.output / "manifest.json").read_text()))


if __name__ == "__main__":
    unittest.main()
