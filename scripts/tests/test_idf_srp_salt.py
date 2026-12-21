"""Check the native Security2 SDK pin against disposable Git checkouts."""

from contextlib import ExitStack, contextmanager
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import idf_srp_salt as guard


ORIGINAL = b"synthetic SDK source\n"


@contextmanager
def native_sdk(idf):
    source = idf / guard.SOURCE_PATH
    source.parent.mkdir(parents=True, exist_ok=True)
    source.write_bytes(ORIGINAL)
    guard.git(idf, "add", ".")
    guard.git(idf, "-c", "user.name=Fixture", "-c", "user.email=fixture@example.com",
              "-c", "commit.gpgsign=false", "commit", "-qm", "SDK fixture")
    base = guard.git(idf, "rev-parse", "HEAD").decode().strip()
    with patch.multiple(guard, BASE_COMMIT=base, SOURCE_SHA256=guard.digest(ORIGINAL)):
        yield base


class SaltSourceTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="srp-source-test-")
        self.addCleanup(temporary.cleanup)
        self.idf = Path(temporary.name).resolve()
        contexts = ExitStack()
        self.addCleanup(contexts.close)
        contexts.enter_context(patch.dict(os.environ, {
            "GIT_CONFIG_GLOBAL": os.devnull, "GIT_CONFIG_NOSYSTEM": "1"}))
        guard.git(self.idf, "init", "-q")
        contexts.enter_context(native_sdk(self.idf))
        self.source = self.idf / guard.SOURCE_PATH

    def test_clean_sdk_reports_source_without_mutation(self):
        metadata = guard.verify_sdk(self.idf)
        self.assertEqual(metadata["source_sha256"], guard.digest(ORIGINAL))
        self.assertEqual(guard.git(self.idf, "status", "--porcelain"), b"")

    def test_wrong_base_or_source_refused_without_mutation(self):
        for field in ("BASE_COMMIT", "SOURCE_SHA256"):
            with self.subTest(field=field), patch.object(guard, field, "0" * 64):
                with self.assertRaises(ValueError):
                    guard.verify_sdk(self.idf)
                self.assertEqual(self.source.read_bytes(), ORIGINAL)

    def test_unrelated_dirt_and_staged_sdk_edits_are_preserved_and_refused(self):
        other = self.idf / "untracked.c"
        other.write_text("unrelated\n")
        with self.assertRaises(ValueError):
            guard.verify_sdk(self.idf)
        self.assertEqual(other.read_text(), "unrelated\n")
        other.unlink()
        self.source.write_bytes(b"staged change")
        guard.git(self.idf, "add", guard.SOURCE_PATH)
        with self.assertRaises(ValueError):
            guard.verify_sdk(self.idf)
        self.assertEqual(self.source.read_bytes(), b"staged change")

    def test_changed_or_symlinked_source_is_preserved_and_refused(self):
        self.source.write_bytes(ORIGINAL + b"unexpected\n")
        with self.assertRaises(ValueError):
            guard.verify_sdk(self.idf)
        self.assertTrue(self.source.read_bytes().endswith(b"unexpected\n"))
        target = self.idf / "external.c"
        target.write_bytes(ORIGINAL)
        self.source.unlink()
        self.source.symlink_to(target)
        with self.assertRaises(ValueError):
            guard.verify_sdk(self.idf)
        self.assertEqual(target.read_bytes(), ORIGINAL)


if __name__ == "__main__":
    unittest.main()
