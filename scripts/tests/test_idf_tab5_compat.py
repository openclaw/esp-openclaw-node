"""Exercise SDK patch refusal and idempotence using task-owned Git fixtures."""

from contextlib import ExitStack, contextmanager
from pathlib import Path
import os
import sys
import tempfile
import unittest
from unittest.mock import patch


sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import idf_tab5_compat as compat


STOCK = {path: f"/* Stock fixture for {path} */\n".encode() for path in compat.STOCK_SOURCES}
ORIGINAL = (Path(__file__).parent / "fixtures/nvs_partition.cpp").read_bytes()


def seed_sdk(idf):
    for path, data in STOCK.items():
        source = idf / path
        source.parent.mkdir(parents=True, exist_ok=True)
        source.write_bytes(data)
    diagnostic = idf / compat.DIAGNOSTIC_SOURCE_PATH
    diagnostic.parent.mkdir(parents=True, exist_ok=True)
    diagnostic.write_bytes(ORIGINAL)
    (idf / "other.c").write_text("/* unchanged SDK fixture */\n")
    compat.git(idf, "add", ".")
    compat.git(
        idf, "-c", "user.name=Fixture", "-c", "user.email=fixture@example.com",
        "-c", "commit.gpgsign=false", "commit", "-qm", "SDK fixture",
    )
    return compat.git(idf, "rev-parse", "HEAD").decode().strip()


@contextmanager
def fixture_profile(base):
    # Use real Git state and the real tracked patch with a small synthetic base.
    with patch.multiple(
        compat, BASE_COMMIT=base,
        STOCK_SOURCES={path: compat.digest(data) for path, data in STOCK.items()},
    ):
        yield


class SdkCompatibilityTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="sdk-compat-test-")
        self.addCleanup(temporary.cleanup)
        self.idf = Path(temporary.name).resolve()
        contexts = ExitStack()
        self.addCleanup(contexts.close)
        contexts.enter_context(patch.dict(os.environ, {
            "GIT_CONFIG_GLOBAL": os.devnull, "GIT_CONFIG_NOSYSTEM": "1",
        }))
        compat.git(self.idf, "init", "-q")
        self.base = seed_sdk(self.idf)
        contexts.enter_context(fixture_profile(self.base))
        self.source = self.idf / compat.DIAGNOSTIC_SOURCE_PATH

    def test_nvs_is_the_only_change_and_repeating_verifies_real_bytes(self):
        metadata = compat.apply_sdk_patch(self.idf)
        self.assertEqual(compat.git(self.idf, "status", "--porcelain=v1", "-z"), compat.DIAGNOSTIC_STATUS)
        self.assertEqual(set(metadata), {"diagnostic_patch"})
        patch_record = metadata["diagnostic_patch"]
        self.assertEqual(patch_record["base_commit"], self.base)
        self.assertEqual(patch_record["patch_sha256"], compat.digest(compat.DIAGNOSTIC_PATCH_PATH.read_bytes()))
        self.assertEqual(patch_record["original_source_sha256"], compat.digest(ORIGINAL))
        self.assertEqual(patch_record["patched_source_sha256"], compat.digest(self.source.read_bytes()))
        self.assertEqual(compat.apply_sdk_patch(self.idf), metadata)
        self.assertEqual(compat.verify_sdk_patch(self.idf), metadata)
        for path, data in STOCK.items():
            self.assertEqual((self.idf / path).read_bytes(), data)

    def test_flash_or_csi_edit_prevents_application_and_verification(self):
        for path, data in STOCK.items():
            with self.subTest(path=path):
                source = self.idf / path
                source.write_bytes(data + b"/* changed */\n")
                with self.assertRaisesRegex(ValueError, "stock flash and CSI"):
                    compat.apply_sdk_patch(self.idf)
                self.assertEqual(self.source.read_bytes(), ORIGINAL)
                source.write_bytes(data)
        compat.apply_sdk_patch(self.idf)
        for path, data in STOCK.items():
            with self.subTest(path=path):
                source = self.idf / path
                source.write_bytes(data + b"/* changed */\n")
                with self.assertRaisesRegex(ValueError, "stock flash and CSI"):
                    compat.verify_sdk_patch(self.idf)
                source.write_bytes(data)

    def test_verify_does_not_apply_to_clean_sdk(self):
        with self.assertRaises(ValueError):
            compat.verify_sdk_patch(self.idf)
        self.assertEqual(self.source.read_bytes(), ORIGINAL)

    def test_wrong_base_is_rejected_before_mutation(self):
        with patch.object(compat, "BASE_COMMIT", "0" * 40), self.assertRaises(ValueError):
            compat.apply_sdk_patch(self.idf)
        self.assertEqual(self.source.read_bytes(), ORIGINAL)

    def test_unrelated_tracked_dirt_is_preserved_and_rejected(self):
        other = self.idf / "other.c"
        other.write_text("unrelated edit\n")
        with self.assertRaises(ValueError):
            compat.apply_sdk_patch(self.idf)
        self.assertEqual(self.source.read_bytes(), ORIGINAL)
        self.assertEqual(other.read_text(), "unrelated edit\n")

    def test_untracked_file_is_preserved_and_rejected(self):
        extra = self.idf / "extra.c"
        extra.write_text("unrelated file\n")
        with self.assertRaises(ValueError):
            compat.apply_sdk_patch(self.idf)
        self.assertEqual(self.source.read_bytes(), ORIGINAL)
        self.assertTrue(extra.exists())

    def test_patch_tampering_is_rejected_before_mutation(self):
        with tempfile.TemporaryDirectory(prefix="patch-tamper-") as root:
            altered = Path(root) / "altered.patch"
            altered.write_bytes(compat.DIAGNOSTIC_PATCH_PATH.read_bytes() + b"\n")
            with patch.object(compat, "DIAGNOSTIC_PATCH_PATH", altered), self.assertRaises(ValueError):
                compat.apply_sdk_patch(self.idf)
        self.assertEqual(self.source.read_bytes(), ORIGINAL)

    def test_unexpected_original_whole_file_is_rejected(self):
        with patch.object(compat, "DIAGNOSTIC_ORIGINAL_SHA256", "0" * 64), self.assertRaises(ValueError):
            compat.apply_sdk_patch(self.idf)
        self.assertEqual(self.source.read_bytes(), ORIGINAL)

    def test_patched_source_tampering_is_not_idempotent_success(self):
        compat.apply_sdk_patch(self.idf)
        tampered = self.source.read_bytes() + b"/* unrelated change */\n"
        self.source.write_bytes(tampered)
        for operation in (compat.apply_sdk_patch, compat.verify_sdk_patch):
            with self.subTest(operation=operation.__name__), self.assertRaises(ValueError):
                operation(self.idf)
        self.assertEqual(self.source.read_bytes(), tampered)

    def test_staged_patch_is_not_the_expected_worktree_delta(self):
        compat.apply_sdk_patch(self.idf)
        compat.git(self.idf, "add", compat.DIAGNOSTIC_SOURCE_PATH)
        with self.assertRaises(ValueError):
            compat.verify_sdk_patch(self.idf)

    def test_nested_sdk_path_is_rejected(self):
        with self.assertRaises(ValueError):
            compat.apply_sdk_patch(self.source.parent)
        self.assertEqual(self.source.read_bytes(), ORIGINAL)

    def test_diagnostic_input_is_checked_before_mutation(self):
        self.source.write_bytes(ORIGINAL + b"\n")
        with self.assertRaises(ValueError):
            compat.apply_sdk_patch(self.idf)
        self.assertEqual(self.source.read_bytes(), ORIGINAL + b"\n")


if __name__ == "__main__":
    unittest.main()
