"""Report completion remains visible after a replay has stopped advancing."""
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import zipfile


with tempfile.TemporaryDirectory() as home:
    capture = Path(home) / "empty.lhraw"
    capture.write_bytes(b"LHRAW001")  # A complete capture with no reports to advance the clock.
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        address = reserve.getsockname()
    env = {k: v for k, v in os.environ.items() if not k.startswith("LH_")}
    env.update(HOME=home, XDG_CONFIG_HOME=home, XDG_DATA_HOME=home, TMPDIR=home, STEAMVR_PATH=home,
               LH_NO_STOCK_HMD="1", LH_TELEMETRY_PORT=str(address[1]))
    with subprocess.Popen([*sys.argv[1:], capture, "3", "--telemetry"], env=env) as host:
        while host.poll() is None:
            try:
                client = socket.create_connection(address, timeout=5)
                break
            except ConnectionRefusedError:
                time.sleep(0.02)
        else:
            raise AssertionError("driver exited before accepting telemetry")
        with client, client.makefile() as stream:
            client.sendall(b'{"type":"command","id":1,"cmd":"saveReport"}\n')
            accepted = False
            for message in map(json.loads, stream):
                if message["type"] == "reply":
                    assert message["id"] == 1 and message["ok"], message
                    accepted = True
                if message["type"] == "state" and accepted:
                    report = message["settings"]["report"]
                    if report["count"] == 1:
                        assert not report["error"], report
                        with zipfile.ZipFile(report["path"]) as archive:
                            assert "info.txt" in archive.namelist()
                        break
            else:
                raise AssertionError(f"report completion missing after EOF (accepted={accepted})")
        assert host.wait() == 0
