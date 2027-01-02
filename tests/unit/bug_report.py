"""Check both the explicitly requested recording and viewer discovery."""
import gzip
import os
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile
import zipfile


with tempfile.TemporaryDirectory() as home:
    env = dict(os.environ, HOME=home, XDG_DATA_HOME=home, XDG_CONFIG_HOME=home,
               LH_STEAM_ROOT=home, LH_STEAM_CONFIG_DIR=home)
    raw = Path(home, "openhouse/recordings/test.lhraw")
    raw.parent.mkdir(parents=True)
    poses = raw.with_suffix(".driver.jsonl.gz")
    Path(home, "openhouse/logs/openhouse.txt").mkdir(parents=True)  # Optional even if unreadable.

    def save(ok, fault="", newest=False):
        result = subprocess.run([sys.argv[1], "" if newest else raw, fault],
                                env=env, text=True, stdout=subprocess.PIPE)
        assert result.returncode == (0 if ok else 1) and result.stdout.strip(), result
        if ok:
            path = Path(result.stdout.strip())
            with zipfile.ZipFile(path) as archive:
                assert archive.read("recording/test.lhraw") == raw.read_bytes()
                if poses.is_file():
                    assert archive.read("recording/" + poses.name) == poses.read_bytes()
            path.unlink()
        assert not list(Path(home).rglob("*.zip"))

    save(False)
    header = b"LHRAW001"
    endpoint = struct.pack("<BHHHBBI3sbbI", 1, 3, 1, 2, 0, 1, 3, b"dev", -1, -1, 2) + b"{}"
    rng = random.Random(42)
    reports = b"".join(struct.pack("<BdHBH", 2, t, 3, 1, 50000) + rng.randbytes(50000) for t in range(4))
    plain = header + endpoint + reports
    member = gzip.compress(plain)
    raw.write_bytes(plain)
    log = gzip.compress(b"{}\n")
    for newest in (False, True):
        poses.mkdir()  # Discovered, but cannot be opened as a file.
        save(False, newest=newest)
        poses.rmdir()
        poses.symlink_to(poses.name)  # Discovery fails with ELOOP.
        save(False, newest=newest)
        poses.unlink()
        poses.write_bytes(b"X" + log[1:])
        save(False, newest=newest)
        poses.write_bytes(log)
        save(True, newest=newest)
        poses.unlink()
    for data in (plain, member, member + member):
        raw.write_bytes(data)
        save(True)
        save(True, newest=True)
        for fault in ("probe", "seek", "copy"):
            save(False, fault)
    for data in (b"", header[:2], header + endpoint[:-1], plain[:-1], plain + header[:5],
                 gzip.compress(plain[:-1]), member + gzip.compress(header + endpoint[:-1]),
                 b"X" + member[1:], member[:1], member[:-1], member + member[:1], member + member[:-8]):
        raw.write_bytes(data)
        save(False)
        save(False, newest=True)
