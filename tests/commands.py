import hashlib
import subprocess
import tempfile
import unittest
from pathlib import Path

BINARY = Path(__file__).resolve().parents[1] / "build" / "minigit"


class Commands(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.meta = self.root / ".minigit"

    def run_cmd(self, *args, cwd=None, ok=True):
        result = subprocess.run(
            [str(BINARY), *args], cwd=cwd or self.root, text=True, capture_output=True
        )
        self.assertEqual(result.returncode == 0, ok, result.stdout + result.stderr)
        return result.stdout if ok else result.stderr

    def file(self, name, content):
        target = self.root / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(content.encode() if isinstance(content, str) else content)
        return target

    def first_commit(self):
        self.run_cmd("init")
        file = self.file("note.txt", "first\n")
        self.run_cmd("add", file.name)
        self.run_cmd("commit", "-m", "initial")
        return file

    def test_init_and_reinit(self):
        self.assertIn("init first", self.run_cmd("log", ok=False))
        self.run_cmd("init")
        self.assertEqual((self.meta / "HEAD").read_text(), "ref: refs/heads/main\n")
        self.assertEqual((self.meta / "index").read_bytes(), b"")
        self.file("note", "preserve")
        self.run_cmd("add", "note")
        index = (self.meta / "index").read_bytes()
        self.run_cmd("init")
        self.assertEqual((self.meta / "index").read_bytes(), index)
        self.assertEqual(self.run_cmd("branch"), "* main\n")
        self.assertEqual(self.run_cmd("log"), "")

    def test_add_deduplicates_and_stages_file_bytes(self):
        self.run_cmd("init")
        content = b"a\x00\xff"
        self.file("nested/file with spaces", content)
        self.file("duplicate", content)
        self.run_cmd("add", "file with spaces", cwd=self.root / "nested")
        self.run_cmd("add", "duplicate")
        oid = hashlib.sha1(b"blob 3\0" + content).hexdigest()
        self.assertEqual((self.meta / "objects" / oid[:2] / oid[2:]).read_bytes(), b"blob 3\0" + content)
        self.assertEqual(len(list((self.meta / "objects").glob("*/*"))), 1)
        self.assertIn(f"{oid} nested/file with spaces\n", (self.meta / "index").read_text())
        self.assertIn("Invalid tracked path", self.run_cmd("add", ".minigit/HEAD", ok=False))
        (self.root / "shortcut").symlink_to(self.root / "nested", target_is_directory=True)
        self.assertIn("Symbolic links", self.run_cmd("add", "shortcut/file with spaces", ok=False))
        self.run_cmd("add", "missing", ok=False)
        (self.root / "duplicate").unlink()
        self.run_cmd("add", "duplicate")
        self.assertNotIn("duplicate", (self.meta / "index").read_text())

    def test_commit_uses_index_and_log_walks_parents(self):
        file = self.first_commit()
        first = (self.meta / "refs/heads/main").read_text().strip()
        file.write_text("staged\n")
        self.run_cmd("add", file.name)
        file.write_text("working copy\n")
        self.run_cmd("commit", "-m", "second\nmessage")
        second = (self.meta / "refs/heads/main").read_text().strip()
        record = (self.meta / "objects" / second[:2] / second[2:]).read_bytes()
        self.assertIn(f"\nparent {first}\n".encode(), record)
        self.assertIn("+working copy", self.run_cmd("diff"))
        self.assertEqual(self.run_cmd("diff", "--staged"), "")
        log = self.run_cmd("log")
        self.assertLess(log.index(second), log.index(first))
        self.assertIn("second\nmessage", log)
        self.assertIn("Nothing staged", self.run_cmd("commit", "-m", "empty", ok=False))

    def test_branch_and_checkout_update_worktree_and_index(self):
        file = self.first_commit()
        self.run_cmd("branch", "topic")
        self.assertEqual(self.run_cmd("branch"), "* main\n  topic\n")
        self.run_cmd("branch", "topic", ok=False)
        self.run_cmd("branch", "../bad", ok=False)
        self.run_cmd("checkout", "topic")
        file.unlink()
        self.file("nested/other", b"\x00\xff\r\n")
        self.run_cmd("add", file.name, "nested/other")
        self.run_cmd("commit", "-m", "topic only")
        self.file("local", "keep")
        self.run_cmd("checkout", "main")
        self.assertEqual(file.read_text(), "first\n")
        self.assertFalse((self.root / "nested/other").exists())
        self.assertEqual((self.root / "local").read_text(), "keep")
        self.assertNotIn("topic only", self.run_cmd("log"))
        self.assertEqual(self.run_cmd("diff", "--staged"), "")
        self.run_cmd("checkout", "topic")
        self.assertEqual((self.root / "nested/other").read_bytes(), b"\x00\xff\r\n")

    def test_checkout_preserves_dirty_staged_and_untracked_files(self):
        file = self.first_commit()
        self.run_cmd("branch", "topic")
        self.run_cmd("checkout", "topic")
        self.file("new.txt", "tracked on topic")
        self.run_cmd("add", "new.txt")
        self.run_cmd("commit", "-m", "add file")
        self.run_cmd("checkout", "main")
        file.write_text("dirty")
        self.assertIn("local changes", self.run_cmd("checkout", "topic", ok=False))
        self.run_cmd("add", file.name)
        self.assertIn("staged changes", self.run_cmd("checkout", "topic", ok=False))
        file.write_text("first\n")
        self.run_cmd("add", file.name)
        path = self.file("new.txt", "untracked")
        self.assertIn("untracked path", self.run_cmd("checkout", "topic", ok=False))
        self.assertEqual(path.read_text(), "untracked")
        self.assertEqual(self.run_cmd("branch"), "* main\n  topic\n")

    def test_diff_unstaged_staged_deletion_and_empty_file(self):
        file = self.first_commit()
        file.write_text("edited\n")
        self.assertIn("-first\n+edited", self.run_cmd("diff"))
        self.assertEqual(self.run_cmd("diff", "--staged"), "")
        self.run_cmd("add", file.name)
        self.assertEqual(self.run_cmd("diff"), "")
        self.assertIn("-first\n+edited", self.run_cmd("diff", "--staged"))
        file.unlink()
        self.assertIn("+++ /dev/null", self.run_cmd("diff"))
        self.run_cmd("add", file.name)
        self.file("empty", "")
        self.run_cmd("add", "empty")
        self.assertIn("diff -- empty\nnew file", self.run_cmd("diff", "--staged"))
        self.assertIn("deleted file", self.run_cmd("diff", "--staged"))

    def test_rejects_corrupt_object(self):
        self.first_commit()
        oid = (self.meta / "index").read_text().split()[0]
        path = self.meta / "objects" / oid[:2] / oid[2:]
        path.write_bytes(b"blob 6\0broken")
        self.assertIn("Invalid blob object", self.run_cmd("diff", ok=False))


if __name__ == "__main__":
    unittest.main()
