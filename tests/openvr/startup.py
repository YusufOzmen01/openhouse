"""Drive two real record commands across Cleanup on the same provider."""
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile


def record(address, starts, attempt):
    with socket.create_connection(address, timeout=5) as client, client.makefile() as stream:
        replies = set()

        def settings(after=None):
            for line in stream:
                message = json.loads(line)
                if message["type"] == "reply":
                    assert message["ok"], message
                    replies.add(message["id"])
                if message["type"] == "state" and "recording" in message["settings"]:
                    if after is None or after in replies:
                        return message["settings"]
            raise AssertionError("driver disconnected")

        initial = settings()
        assert not initial["recording"] and not initial["recordingPath"]
        assert not initial["reportBusy"] and initial["report"] == dict(count=0, path="", error="")
        if attempt == 1:
            client.sendall(b'{"type":"command","cmd":"saveReport","id":1}\n')
            while not settings(1)["report"]["count"]:
                pass
        client.sendall(b'{"type":"command","cmd":"record","on":true,"id":2}\n')
        while not settings(2)["recording"]:
            pass
        assert len(starts.read_text().splitlines()) == attempt


with tempfile.TemporaryDirectory() as directory:
    home = Path(directory)
    starts = home / "capture-starts"
    config = home / ".config/lh"
    config.mkdir(parents=True)
    (config / "settings.json").write_text('{"baseStations":{"manage":false},"vrchatCalibration":false}')
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        address = reserve.getsockname()
    env = {k: v for k, v in os.environ.items() if not k.startswith("LH_")}
    env.update(HOME=directory, TMPDIR=directory, XDG_CONFIG_HOME=str(config.parent), OPENHOUSE_BASESTATIONS="/bin/true",
               XDG_RUNTIME_DIR=directory, LH_STEAM_ROOT=str(home / "Steam"), STEAMVR_PATH=str(home / "SteamVR"),
               XDG_DATA_HOME=str(home / ".local/share"), LH_TELEMETRY_PORT=str(address[1]),
               LH_STOCK_DRIVER=sys.argv[3], LH_STOCK_HMD="1",
               LH_TEST_STARTS=str(starts), LH_NO_AUTO_RADIO_UPDATE="1", LH_NO_POWER_OFF_ON_EXIT="1")
    with subprocess.Popen([*sys.argv[1:3], "live", "0", "--startup"], env=env,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as host:
        for attempt in (1, 2):
            for line in host.stdout:
                if line.strip() == "record":
                    break
                print(line, end="")
            else:
                raise AssertionError("missing recording request")
            record(address, starts, attempt)
            host.stdin.write("\n")
            host.stdin.flush()
        print(host.stdout.read(), end="")
        if host.wait():
            raise SystemExit(host.returncode)
