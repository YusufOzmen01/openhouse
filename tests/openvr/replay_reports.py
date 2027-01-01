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
    capture = Path(home) / "short.lhraw"
    # First 1.25 seconds of the five-device capture, through a complete report.
    with open(sys.argv[3], "rb") as source:
        capture.write_bytes(source.read(164131))
    roles = Path(home) / "lh/tracker_roles.json"
    roles.parent.mkdir()
    roles.write_text('{"LHR-002169E6":"waist","LHR-69965007":"none"}')
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        address = reserve.getsockname()
    env = {k: v for k, v in os.environ.items() if not k.startswith("LH_")}
    env.update(HOME=home, XDG_CONFIG_HOME=home, XDG_DATA_HOME=home, TMPDIR=home, STEAMVR_PATH=home,
               LH_NO_STOCK_HMD="1", LH_TELEMETRY_PORT=str(address[1]))
    with subprocess.Popen([*sys.argv[1:3], capture, "5", "--telemetry"], env=env) as host:
        while host.poll() is None:
            try:
                client = socket.create_connection(address, timeout=5)
                break
            except ConnectionRefusedError:
                time.sleep(0.02)
        else:
            raise AssertionError("driver exited before accepting telemetry")
        with client, client.makefile() as stream:
            for packet in map(json.loads, stream):
                if packet["type"] == "state" and any(d["serial"] == "LHR-8B8377F2" for d in packet["devices"]):
                    break
            client.sendall(b'{"type":"command","id":1,"cmd":"detectRoles"}\n')
            replies = {}
            sampling = False
            for message in map(json.loads, stream):
                if message["type"] == "reply":
                    replies[message["id"]] = message["ok"]
                if message["type"] != "state" or not replies:
                    continue
                status = message["settings"]["roleDetection"]["status"]
                sampling |= status == "sampling"
                if sampling and status == "uncertain" and len(replies) == 1:
                    end = message["t"]
                    client.sendall(b'{"type":"command","id":2,"cmd":"detectRoles"}\n'
                                   b'{"type":"command","id":3,"cmd":"setBodyRole","serial":"LHR-8B8377F2","role":"chest"}\n'
                                   b'{"type":"command","id":4,"cmd":"setBodyRole","serial":"LHR-002169E6","role":""}\n'
                                   b'{"type":"command","id":5,"cmd":"saveReport"}\n')
                    sampling = False
                if len(replies) == 5:
                    assert replies == {1: True, 2: False, 3: True, 4: True, 5: True}, replies
                    report = message["settings"]["report"]
                    if report["count"] == 1:
                        assert status == "uncertain" and message["t"] == end
                        assert not report["error"], report
                        with zipfile.ZipFile(report["path"]) as archive:
                            text = " ".join(archive.read("info.txt").decode().split())
                            assert "Detection status: Uncertain" in text
                            assert "LHR-002169E6 Unassigned" in text
                            assert "LHR-69965007 No role Manual" in text
                            assert "LHR-8B8377F2 Chest Manual" in text
                        break
            else:
                raise AssertionError(f"report completion missing after EOF ({replies})")
        assert host.wait() == 0
