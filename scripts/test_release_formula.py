"""Tests for release-formula.py: python3 -m unittest discover -s scripts -p 'test_release_*.py'"""
import hashlib
import pathlib
import subprocess
import sys
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).with_name("release-formula.py")
TARGETS = [
    "aarch64-apple-darwin",
    "x86_64-apple-darwin",
    "x86_64-unknown-linux-gnu",
    "aarch64-unknown-linux-gnu",
]


def run(version: str, directory: pathlib.Path) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, str(SCRIPT), version, str(directory)], capture_output=True, text=True)


def archives(directory: pathlib.Path, version: str = "1.2.0") -> None:
    for target in TARGETS:
        (directory / f"midgard-v{version}-{target}.tar.gz").write_bytes(target.encode())


class HomebrewFormula(unittest.TestCase):
    def test_every_archive_has_a_stanza_with_its_checksum(self):
        with tempfile.TemporaryDirectory() as directory:
            archives(pathlib.Path(directory))
            text = run("1.2.0", pathlib.Path(directory)).stdout
        for target in TARGETS:
            url = f"https://github.com/leostera/midgard/releases/download/v1.2.0/midgard-v1.2.0-{target}.tar.gz"
            self.assertIn(f'url "{url}"\n      sha256 "{hashlib.sha256(target.encode()).hexdigest()}"', text)
        # Homebrew reads the version from the URLs; brew audit rejects a redundant one.
        self.assertNotIn("  version ", text)

    def test_each_platform_gets_its_own_architecture(self):
        with tempfile.TemporaryDirectory() as directory:
            archives(pathlib.Path(directory))
            text = run("1.2.0", pathlib.Path(directory)).stdout
        macos, linux = text[text.index("on_macos do") : text.index("on_linux do")], text[text.index("on_linux do") :]
        self.assertLess(macos.index("on_arm do"), macos.index("aarch64-apple-darwin"))
        self.assertLess(macos.index("on_intel do"), macos.index("x86_64-apple-darwin"))
        self.assertLess(linux.index("on_intel do"), linux.index("x86_64-unknown-linux-gnu"))
        self.assertLess(linux.index("on_arm do"), linux.index("aarch64-unknown-linux-gnu"))

    def test_the_test_block_escapes_ruby_correctly(self):
        with tempfile.TemporaryDirectory() as directory:
            archives(pathlib.Path(directory))
            text = run("1.2.0", pathlib.Path(directory)).stdout
        self.assertIn('assert_match(/^midgard \\d+\\.\\d+\\.\\d+/, shell_output("#{bin}/midgard --version"))', text)

    def test_a_missing_archive_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            archives(pathlib.Path(directory))
            pathlib.Path(directory, "midgard-v1.2.0-x86_64-apple-darwin.tar.gz").unlink()
            self.assertNotEqual(run("1.2.0", pathlib.Path(directory)).returncode, 0)

    def test_only_release_versions_pass(self):
        # We release MAJOR.MINOR.0: never a patch version or a prerelease.
        for version in ["1.2.1", "1.2.0-rc.1", "1.2"]:
            with tempfile.TemporaryDirectory() as directory:
                archives(pathlib.Path(directory), version)
                result = run(version, pathlib.Path(directory))
            self.assertNotEqual(result.returncode, 0, version)
            self.assertIn("MAJOR.MINOR.0", result.stderr)


if __name__ == "__main__":
    unittest.main()
