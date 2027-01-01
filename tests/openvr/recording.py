"""Exercise the driver's real report worker with a synthetic capture session."""
import gzip
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import zipfile


def exercise(client, gate, home, sidecar):
    messages = map(json.loads, client.makefile())
    counts = home / "pose-counts"
    next(m for m in messages if m["type"] == "state" and m["devices"])

    def command(number, cmd, count, recording, hold=None):
        marker = f"hold-log-{number}" if hold == b"l" else ""
        request = dict(type="command", id=number, cmd=cmd, on=recording, serial=marker)
        client.sendall((json.dumps(request) + "\n").encode())
        replied = False
        if hold:
            assert gate.recv(1) == hold
            start = len(counts.read_text().splitlines())
        for message in messages:
            if message["type"] == "reply":
                assert message["id"] == number and message["ok"] and hold != b"p", message
                replied = True
            if message["type"] != "state":
                continue
            settings = message["settings"]
            report = settings["report"]
            if hold:
                assert not replied or report["count"] < count, report
                poses = counts.read_text().splitlines()[start:]
                if len(poses) >= 4:
                    assert int(poses[-1]) > int(poses[0]), poses
                    gate.sendall(hold)
                    hold = None
            elif replied and settings["recording"] == recording and report["count"] == count:
                if marker:
                    with zipfile.ZipFile(report["path"]) as archive:
                        assert marker.encode() in archive.read("logs/openhouse.txt")
                return settings
        raise AssertionError("host exited before reporting completion")

    command(1, "saveReport", 1, False, b"l")
    (home / "delay-storage").touch()
    failed = Path(command(2, "record", 1, True, b"p")["recordingPath"])
    report = command(3, "record", 2, False)["report"]
    assert not report["path"] and report["error"], report
    assert not failed.exists()
    count = 2
    if sidecar:
        (home / "sidecar").write_text("fail")
        broken = Path(command(4, "record", 2, True)["recordingPath"])
        report = command(5, "record", 3, False)["report"]
        assert not report["path"] and "couldn't finish driver log" in report["error"], report
        assert not broken.exists()
        assert gzip.decompress(broken.with_suffix(".lhraw.part").read_bytes()).endswith(bytes([1, 2, 3]))
        (home / "sidecar").unlink()
        count += 1
    raw = Path(command(6, "record", count, True)["recordingPath"])
    assert not raw.exists()
    command(7, "saveRecent", count + 1, True, b"l")
    (home / "fail-thread").touch()
    client.sendall(b'{"type":"command","id":8,"cmd":"record","on":false}\n')
    reply = next(m for m in messages if m["type"] == "reply")
    assert reply["id"] == 8 and not reply["ok"], reply
    assert next(m for m in messages if m["type"] == "state")["settings"]["recordingPath"] == str(raw)
    report = command(9, "record", count + 2, False, b"l")["report"]
    assert not report["error"], report
    with zipfile.ZipFile(report["path"]) as archive:
        data = archive.read("recording/" + raw.name)
        assert data == raw.read_bytes()
        assert gzip.decompress(data).endswith(bytes([1, 2, 3]))
        poses = raw.with_suffix(".driver.jsonl.gz")
        assert poses.exists() == sidecar
        if sidecar:
            assert gzip.decompress(archive.read("recording/" + poses.name))


def run(home, sidecar):
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        address = reserve.getsockname()
    env = {k: v for k, v in os.environ.items() if not k.startswith("LH_")}
    env.update(HOME=home, XDG_CONFIG_HOME=home, XDG_DATA_HOME=home, STEAMVR_PATH=home,
               TMPDIR=home, LH_NO_STOCK_HMD="1", LH_TELEMETRY_PORT=str(address[1]),
               LH_LOG_LEVEL="debug", LH_TEST_POSE_COUNTS=home / "pose-counts", LH_TEST_SIDECAR=home / "sidecar",
               LH_TEST_DELAY_STORAGE=home / "delay-storage", LH_TEST_FAIL_THREAD=home / "fail-thread")
    if not sidecar:
        env["LH_CAPTURE"] = home / "existing"
    gate, worker = socket.socketpair()
    gate.settimeout(4)
    env["LH_TEST_RECORDING_GATE"] = str(worker.fileno())
    with subprocess.Popen([*sys.argv[1:], "live", "8", "--telemetry"], env=env,
                          pass_fds=(worker.fileno(),)) as host, gate:
        worker.close()
        while host.poll() is None:
            try:
                connection = socket.create_connection(address, timeout=4)
            except ConnectionRefusedError:
                time.sleep(0.02)
                continue
            with connection:
                exercise(connection, gate, home, sidecar)
            assert host.wait(timeout=15) == 0
            break
        else:
            raise AssertionError("host exited before accepting a connection")


for sidecar in (True, False):
    with tempfile.TemporaryDirectory() as temp:
        run(Path(temp), sidecar)
