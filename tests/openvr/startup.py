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
        # Only the first session has a tracker pose to align the host's headset.
        devices = {"LHR-002169E6": [1, 0, 0, 1, 0, 0, 0]} if attempt == 1 else {}
        pose = dict(type="command", cmd="hostPose", head=[3, 1.6, 0, 1, 0, 0, 0], devices=devices)
        client.sendall((json.dumps(pose) + "\n").encode())
        if attempt == 1:
            client.sendall(b'{"type":"command","cmd":"saveReport","id":1}\n')
            while not settings(1)["report"]["count"]:
                pass
        client.sendall(b'{"type":"command","cmd":"record","on":true,"id":2}\n')
        while not settings(2)["recording"]:
            pass
        assert len(starts.read_text().splitlines()) == attempt
        # Let each helper receive both the one-shot wake and the steady configuration.
        trace = starts.parent / "base-commands"
        while not trace.exists() or len(trace.read_text().splitlines()) < 3 * attempt:
            settings()
        launch, wake, steady = trace.read_text().splitlines()[3 * (attempt - 1):]
        assert launch == "start"
        wake, steady = json.loads(wake), json.loads(steady)
        assert wake.pop("autoOn") and wake == steady and steady["manage"] and steady["autoPower"]
        assert steady["cmd"] == "config"
        assert starts.with_suffix(".heads").read_text().splitlines() == ["2"]


with tempfile.TemporaryDirectory() as directory:
    home = Path(directory)
    starts = home / "capture-starts"
    settings = home / ".config/lh/settings.json"
    settings.parent.mkdir(parents=True)
    settings.write_text('{"moveCoveredBody":true,"vrchatCalibration":false,"baseStations":{"manage":true,"autoPower":true}}')
    (home / "notify-send").symlink_to("/bin/true")
    helper = home / "openhouse-basestations"
    # Like the real helper, close stdout before finishing the power operation.
    helper.write_text(r'''#!/bin/sh
echo start >> "$HOME/base-commands"
while IFS= read -r line; do
    case "$line" in
        *'"exit"'*) exec 1>&-
            while test -e "$HOME/hold" && test -d "/proc/$PPID"; do /bin/sleep .02; done
            exit 0 ;;
        *) echo "$line" >> "$HOME/base-commands" ;;
    esac
done
''')
    helper.chmod(0o700)
    (home / "hold").touch()
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        address = reserve.getsockname()
    env = {k: v for k, v in os.environ.items() if not k.startswith("LH_")}
    env.update(HOME=directory, TMPDIR=directory, XDG_CONFIG_HOME=str(home / ".config"),
               PATH=directory, OPENHOUSE_BASESTATIONS=str(helper),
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
            if attempt == 2:
                (home / "hold").unlink()
            host.stdin.write("\n")
            host.stdin.flush()
        print(host.stdout.read(), end="")
        if host.wait():
            raise SystemExit(host.returncode)
