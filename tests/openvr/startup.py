"""Drive two real record commands across Cleanup on the same provider."""
import gzip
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
        while not (state := settings(2))["recording"]:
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
        return Path(state["recordingPath"])


with tempfile.TemporaryDirectory() as directory:
    home = Path(directory)
    starts = home / "capture-starts"
    settings = home / ".config/lh/settings.json"
    settings.parent.mkdir(parents=True)
    settings.write_text('{"moveCoveredBody":true,"vrchatCalibration":false,"baseStations":{"manage":true,"autoPower":true}}')
    data = home / ".local/share/openhouse"
    recordings = data / "recordings"
    recordings.mkdir(parents=True)
    stem = "recording-20270101-120000"
    previous = {}
    for suffix, content in ((".lhraw", b"LHRAW001"), (".driver.jsonl.gz", b"{}\n"), ("-2.driver.jsonl.gz", b'{"n":2}\n')):
        path = recordings / (stem + suffix)
        previous[path] = gzip.compress(content)
        path.write_bytes(previous[path])

    headpose = data / "openhouse-headpose"
    headpose.write_text('#!/bin/sh\necho $$ > "$LH_TEST_STARTS.pid"\nexec /bin/sleep 30\n')
    headpose.chmod(0o700)
    notify = home / "notify-send"
    notify.write_text('#!/bin/sh\ncase "$*" in *"lost its USB connection"*) echo "$@" >> "$HOME/notifications" ;; esac\n')
    notify.chmod(0o700)
    manager = data / "doorman-dongle-manager"
    manager.write_text(f"#!{home}/missing-interpreter\n")
    manager.chmod(0o700)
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
    env.update(HOME=directory, TMPDIR=directory, TZ="UTC", XDG_CONFIG_HOME=str(home / ".config"),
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
            path = record(address, starts, attempt)
            assert path == recordings / f"{stem}-{attempt + 2}.lhraw", path
            if attempt == 1:
                manager.write_text('#!/bin/sh\necho "$@" >> "$HOME/launched"\n'
                                   f'while test -e "$HOME/hold" && test -d /proc/{host.pid}; do /bin/sleep .02; done\n')
            else:
                (home / "hold").unlink()
            host.stdin.write("\n")
            host.stdin.flush()
        print(host.stdout.read(), end="")
        if host.wait():
            raise SystemExit(host.returncode)
    for path, content in previous.items():
        assert path.read_bytes() == content
    for n in (3, 4):
        path = recordings / f"{stem}-{n}.lhraw"
        assert gzip.decompress(path.read_bytes()).startswith(b"LHRAW001")
        assert gzip.decompress(path.with_suffix(".driver.jsonl.gz").read_bytes())
    warnings = (home / "notifications").read_text().splitlines()
    assert len(warnings) == 1 and "OHDG-00000001" in warnings[0], warnings
    assert (home / "launched").read_text().splitlines() == ["--failsafe OHDG-00000002"]
