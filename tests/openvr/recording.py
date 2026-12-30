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


def exercise(client):
    stream = client.makefile()

    def command(number, on):
        request = dict(type="command", id=number, cmd="record", on=on)
        client.sendall((json.dumps(request) + "\n").encode())
        replied = False
        for line in stream:
            message = json.loads(line)
            if message["type"] == "reply" and message["id"] == number:
                assert message["ok"], message
                replied = True
            if replied and message["type"] == "state":
                settings = message["settings"]
                if settings["recording"] == on and (on or settings["report"]["count"] == number // 2):
                    return settings
        raise AssertionError("host exited before reporting completion")

    failed = Path(command(1, True)["recordingPath"])
    report = command(2, False)["report"]
    assert not report["path"] and report["error"], report
    assert not failed.exists()
    raw = Path(command(3, True)["recordingPath"])
    report = command(4, False)["report"]
    assert not report["error"], report
    with zipfile.ZipFile(report["path"]) as archive:
        data = archive.read("recording/" + raw.name)
        assert data == raw.read_bytes()
        assert gzip.decompress(data).endswith(bytes([1, 2, 3]))


with tempfile.TemporaryDirectory() as home:
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        address = reserve.getsockname()
    env = {k: v for k, v in os.environ.items() if not k.startswith("LH_")}
    env.update(HOME=home, XDG_CONFIG_HOME=home, XDG_DATA_HOME=home, STEAMVR_PATH=home,
               TMPDIR=home, LH_NO_STOCK_HMD="1", LH_TELEMETRY_PORT=str(address[1]))
    with subprocess.Popen([*sys.argv[1:], "live", "8", "--telemetry"], env=env) as host:
        while host.poll() is None:
            try:
                connection = socket.create_connection(address, timeout=4)
            except ConnectionRefusedError:
                time.sleep(0.02)
                continue
            with connection:
                exercise(connection)
            assert host.wait(timeout=15) == 0
            break
        else:
            raise AssertionError("host exited before accepting a connection")
