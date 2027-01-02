"""Replay settings must not inherit the previous live room or its power preferences."""
import json
from pathlib import Path
import socket
import subprocess
import sys
import tempfile


with tempfile.TemporaryDirectory() as home:
    config = Path(home) / "lh/settings.json"
    config.parent.mkdir()
    config.write_text(json.dumps(dict(baseStations=dict(manage=True, autoPower=True, sleep="off",
                                                        noAutoOn=["LHB-1234ABCD"]))))
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        address = reserve.getsockname()
    env = dict(HOME=home, PATH=home, XDG_CONFIG_HOME=home, XDG_DATA_HOME=home, TMPDIR=home,
               LH_STEAM_ROOT=home, LH_STEAM_CONFIG_DIR=home, STEAMVR_PATH=home,
               LH_NO_STOCK_HMD="1", LH_TELEMETRY_PORT=str(address[1]))
    with subprocess.Popen([sys.argv[1]], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as host:
        for live in (True, False):
            if host.stdout.readline() != b"ready\n":
                raise AssertionError("provider failed to start")
            with socket.create_connection(address, timeout=3) as client, client.makefile() as stream:
                # The server can still have a cached live packet when replay starts.
                settings = next(m["settings"] for m in map(json.loads, stream)
                                if m["type"] == "state" and m["settings"].get("live") is live)
                stations = settings["baseStations"]
                print(live, stations)
                if live:
                    config.unlink()
                host.stdin.write(b"\n")
                host.stdin.flush()
                expected = [dict(serial="LHB-1234ABCD", bluetooth="Test", lh2=True, autoOn=False)] if live else []
                if (stations["bases"] != expected or stations["manage"] is not live or
                        stations["autoPower"] is not live or stations["sleep"] != ("off" if live else "standby")):
                    raise AssertionError(stations)
        if host.wait(timeout=3):
            raise AssertionError("provider failed to stop")
