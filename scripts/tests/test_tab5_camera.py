"""Check stock component integrity, build identity and the real CSI format mapper."""

from contextlib import contextmanager
import copy
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from test_tab5_sdio_diagnostics import HAS_MANAGER, directory_hash, REGISTRY_SOURCE
import tab5_camera as camera


ORIGINAL = b"/* Synthetic camera component. */\nint original;\n"
MODIFIED = ORIGINAL.replace(b"original", b"changed")
OBJECT_PATH = "esp-idf/esp_video/CMakeFiles/esp_video.dir/src/device/esp_video_csi_format.c.obj"


def write_object(build, source):
    output = build / OBJECT_PATH
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(b"\x7fELF\x01\x01" + b"\x00" * 10 + b"\x01\x00\xf3\x00fixture-object")
    stamp = max(output.stat().st_mtime_ns, source.stat().st_mtime_ns + 1)
    os.utime(output, ns=(stamp, stamp))
    return output


@contextmanager
def camera_fixture(project, build, dependencies):
    component = project / "managed_components/espressif__esp_video"
    source = component / camera.SOURCE_PATH
    source.parent.mkdir(parents=True)
    source.write_bytes(ORIGINAL)
    (component / "other.c").write_text("/* Unrelated component source. */\n")
    manifest = component / "idf_component.yml"
    manifest.write_text(json.dumps({"version": camera.VERSION}))
    original_hash = directory_hash(component)
    (component / ".component_hash").write_text(original_hash)
    commands_file = build / "compile_commands.json"
    commands = json.loads(commands_file.read_text()) if commands_file.exists() else []
    commands.append({
        "directory": str(build), "file": str(source),
        "arguments": ["riscv32-esp-elf-gcc", "-o", OBJECT_PATH, "-c", str(source)],
    })
    commands_file.write_text(json.dumps(commands))
    dependencies["target"] = "esp32p4"
    dependencies.setdefault("dependencies", {})[camera.COMPONENT] = {
        "version": camera.VERSION, "component_hash": original_hash,
        "source": copy.deepcopy(REGISTRY_SOURCE),
    }
    with patch.object(camera, "SOURCE_SHA256", camera.digest(ORIGINAL)):
        yield component


def resolve_alternate_camera(component, build, dependencies):
    """A clean synthetic registry revision with a changed mapper layout."""
    (component / camera.SOURCE_PATH).rename(component / "replacement_mapper.c")
    manifest = component / "idf_component.yml"
    data = json.loads(manifest.read_text())
    data["version"] = "2.6.1"
    manifest.write_text(json.dumps(data))
    (build / "compile_commands.json").write_text("[]")
    component_hash = directory_hash(component)
    (component / ".component_hash").write_text(component_hash)
    dependencies["dependencies"][camera.COMPONENT].update(
        version=data["version"], component_hash=component_hash,
    )


@unittest.skipUnless(HAS_MANAGER, "requires the real IDF component-manager environment")
class CameraComponentTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="camera-component-test-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.project = self.root / "examples/m5stack-tab5-room-node"
        self.build = self.project / "build"
        self.build.mkdir(parents=True)
        self.dependencies = {}
        self.component = self.enterContext(camera_fixture(
            self.project, self.build, self.dependencies))
        self.source = self.component / camera.SOURCE_PATH
        self.output = write_object(self.build, self.source)

    def verify(self):
        return camera.verify_component(self.project, self.component, self.build, self.dependencies)

    def test_ordinary_integrity_rejects_changed_bytes_markers_and_lock_hashes(self):
        self.verify()
        original = copy.deepcopy(self.dependencies)
        marker = self.component / ".component_hash"
        component_hash = original["dependencies"][camera.COMPONENT]["component_hash"]
        self.source.write_bytes(MODIFIED)
        modified_hash = directory_hash(self.component)
        for source_bytes, marker_hash, lock_hash in (
            (MODIFIED, component_hash, component_hash),
            (ORIGINAL, "0" * 64, component_hash),
            (ORIGINAL, component_hash, "0" * 64),
            (MODIFIED, modified_hash, component_hash),
            (ORIGINAL, "0" * 64, "0" * 64),
        ):
            with self.subTest(source=source_bytes, marker=marker_hash, lock=lock_hash):
                self.dependencies = copy.deepcopy(original)
                self.dependencies["dependencies"][camera.COMPONENT]["component_hash"] = lock_hash
                self.source.write_bytes(source_bytes)
                marker.write_text(marker_hash)
                with self.assertRaisesRegex(ValueError, "component bytes"):
                    self.verify()

    def test_ordinary_identity_and_path_checks_remain_required(self):
        original = copy.deepcopy(self.dependencies)
        for key, value in (
            ("version", ""), ("version", "2.4.2"), ("component_hash", "../not-a-hash"),
            ("source", {"type": "local", "path": "."}),
            ("source", {"type": "service", "service_url": REGISTRY_SOURCE["registry_url"]}),
        ):
            with self.subTest(key=key, value=value):
                self.dependencies = copy.deepcopy(original)
                self.dependencies["dependencies"][camera.COMPONENT][key] = value
                with self.assertRaises(ValueError):
                    self.verify()
        self.dependencies = original
        for bad in (None, {"dependencies": []}, {"dependencies": {}}):
            with self.subTest(lock=bad), self.assertRaises(ValueError):
                camera.verify_component(self.project, self.component, self.build, bad)
        link = self.component / "alias.c"
        link.symlink_to(self.source)
        with self.assertRaisesRegex(ValueError, "symbolic links"):
            self.verify()
        link.unlink()
        self.component.rename(self.project / "external-video")
        self.component.symlink_to(self.project / "external-video")
        with self.assertRaisesRegex(ValueError, "managed esp_video"):
            self.verify()

    def test_mapper_must_match_the_pinned_source_and_have_a_current_native_object(self):
        before = self.source.read_bytes()
        with patch.object(camera, "SOURCE_SHA256", "0" * 64), self.assertRaises(ValueError):
            self.verify()
        self.output.unlink()
        with self.assertRaises(FileNotFoundError):
            self.verify()
        self.output.write_bytes(b"not-an-ELF")
        with self.assertRaises(ValueError):
            self.verify()
        write_object(self.build, self.source)
        os.utime(self.output, ns=(1, 1))
        with self.assertRaises(ValueError):
            self.verify()
        write_object(self.build, self.source)
        record = self.verify()
        self.assertEqual(record["compiled_object"]["sha256"], camera.digest(self.output.read_bytes()))
        self.assertEqual(record["source_sha256"], camera.digest(before))
        self.assertEqual(self.source.read_bytes(), before)

    def test_native_compile_path_cannot_select_another_mapper(self):
        path = self.build / "compile_commands.json"
        original = json.loads(path.read_text())
        wrong = self.build / Path(camera.SOURCE_PATH).name
        wrong.write_bytes(ORIGINAL)
        wrong_arguments = original[0]["arguments"][:-1] + [str(wrong)]
        for commands in ([], original * 2, [{**original[0], "file": str(wrong)}],
                         [{**original[0], "arguments": wrong_arguments}]):
            path.write_text(json.dumps(commands))
            with self.subTest(count=len(commands)), self.assertRaises(ValueError):
                self.verify()
        self.assertEqual(self.source.read_bytes(), ORIGINAL)

    def test_native_command_string_resolves_the_same_source_and_output(self):
        path = self.build / "compile_commands.json"
        commands = json.loads(path.read_text())
        commands[0]["command"] = shlex.join(commands[0].pop("arguments"))
        path.write_text(json.dumps(commands))
        self.assertEqual(self.verify()["compiled_object"]["path"], OBJECT_PATH)

    def test_build_and_output_must_stay_in_the_selected_project(self):
        with self.assertRaises(ValueError):
            camera.verify_component(self.project, self.component, self.root, self.dependencies)
        path = self.build / "compile_commands.json"
        commands = json.loads(path.read_text())
        commands[0]["arguments"][2] = str(self.root / "another.obj")
        path.write_text(json.dumps(commands))
        with self.assertRaisesRegex(ValueError, "inside the selected build"):
            self.verify()


class ActualMapperTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        component = Path(os.environ.get(
            "ESP_VIDEO_COMPONENT_DIR", "managed_components/espressif__esp_video"))
        source = component / camera.SOURCE_PATH
        if not source.is_file() and "ESP_VIDEO_COMPONENT_DIR" not in os.environ:
            raise unittest.SkipTest("requires the configured esp_video 2.6.0 source")
        if camera.digest(source.read_bytes()) != camera.SOURCE_SHA256:
            raise AssertionError("mapper fixture requires the stock esp_video 2.6.0 source")
        temporary = tempfile.TemporaryDirectory(prefix="camera-mapper-test-")
        cls.addClassCleanup(temporary.cleanup)
        root = Path(temporary.name)
        include = root / "camera_mapper_under_test.inc"
        # Compile the complete registry implementation with the fixture's SDK declarations.
        include.write_text("".join(
            line for line in source.read_text().splitlines(keepends=True)
            if not line.startswith("#include ")
        ))
        cls.binaries = {}
        for version in ("0x050505", "0x050506", "0x050507", "0x060000"):
            output = root / version
            subprocess.run([
                os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-Wno-sign-compare", f"-DESP_IDF_VERSION={version}", "-I", str(root),
                str(Path(__file__).parent / "fixtures/test_tab5_camera_format.c"),
                "-o", str(output),
            ], check=True)
            cls.binaries[version] = output

    def test_processing_uses_post_isp_format_starting_at_sdk_5_5_6(self):
        for version, binary in self.binaries.items():
            with self.subTest(version=version):
                result = subprocess.run([str(binary), "processing"], capture_output=True, text=True)
                if version == "0x050505":
                    self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                    self.assertIn("post-ISP CSI input mismatch", result.stderr)
                else:
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_raw_bypass_and_unsupported_formats_are_unchanged(self):
        for version, binary in self.binaries.items():
            for case in ("bypass", "unsupported"):
                with self.subTest(version=version, case=case):
                    result = subprocess.run([str(binary), case], capture_output=True, text=True)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
