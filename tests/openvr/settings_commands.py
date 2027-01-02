"""Keep publishing poses while the manager holds the settings lock."""
import fcntl
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time


def exercise(client, settings, counts):
    stream = client.makefile()
    messages = map(json.loads, stream)
    serial = "LHR-002169E6"
    height = dict(cmd="set", key="bodyHeightCm", value=172)
    role = dict(cmd="setBodyRole", serial=serial, role="waist")
    roles = settings.with_name("tracker_roles.json")
    next(m for m in messages if m["type"] == "state" and any(d["serial"] == serial for d in m["devices"]))

    def batch(*commands):
        client.sendall("".join(json.dumps(dict(c, id=i, type="command")) + "\n"
                               for i, c in enumerate(commands)).encode())

    def expect(*results):
        for i, ok in enumerate(results):
            reply = next(m for m in messages if m["type"] == "reply")
            assert reply["id"] == i and reply["ok"] == ok, reply
            assert ok or reply["error"], reply

    hold = dict(cmd="holdCovered", serial=serial, enabled=False)
    if sys.argv[3] == "live":
        def live_hold():
            # The command reply can precede the next device snapshot.
            states = (m for m in messages if m["type"] == "state")
            after = next(states)["t"] + 0.25
            state = next(m for m in states if m["t"] > after)
            return next(d["holdCovered"] for d in state["devices"] if d["serial"] == serial)

        assert live_hold()
        before = settings.read_bytes()
        directory = os.open(settings.parent, os.O_DIRECTORY)
        try:
            fcntl.flock(directory, fcntl.LOCK_EX)
            batch(hold)
            expect(False)
            assert live_hold() and settings.read_bytes() == before
        finally:
            os.close(directory)
        batch(hold)
        expect(True)
        assert not live_hold()
        assert json.loads(settings.read_text())["holdCoveredExcept"] == [serial]
        return

    directory = os.open(settings.parent, os.O_DIRECTORY)
    try:
        fcntl.flock(directory, fcntl.LOCK_EX)
        batch(height, hold)
        start = len(counts.read_text().splitlines())
        time.sleep(0.4)
        poses = list(map(int, counts.read_text().splitlines()[start:]))
        assert len(poses) >= 4 and poses[-1] > poses[0] > 0, poses
        expect(False, True)  # replay device preferences stay in memory
        assert json.loads(settings.read_text()) == {"vrchatCalibration": False}

        batch(height, role)
        settings.write_text('{"vrchatCalibration":false,"doormanChannels":{"blacklist":[2404]}}')
    finally:
        os.close(directory)
    expect(True, True)
    saved = json.loads(settings.read_text())
    assert saved["bodyHeightCm"] == 172 and saved["doormanChannels"]["blacklist"] == [2404]
    assert json.loads(roles.read_text())[serial] == "waist"
    roles.write_text("{")
    batch(dict(role, role="chest"))
    expect(False)
    assert roles.read_text() == "{"


with tempfile.TemporaryDirectory() as temp:
    home = Path(temp)
    settings = home / "lh/settings.json"
    settings.parent.mkdir()
    settings.write_text('{"vrchatCalibration":false}')
    counts = home / "pose-counts"
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        address = reserve.getsockname()
    env = {k: v for k, v in os.environ.items() if not k.startswith("LH_")}
    env.update(OPENHOUSE_BASESTATIONS="/bin/true", HOME=temp, XDG_CONFIG_HOME=temp, XDG_DATA_HOME=temp, TMPDIR=temp,
               LH_NO_STOCK_HMD="1", LH_TEST_POSE_COUNTS=str(counts), LH_TELEMETRY_PORT=str(address[1]))
    with subprocess.Popen([*sys.argv[1:], "5", "--telemetry"], env=env) as host:
        while host.poll() is None:
            try:
                connection = socket.create_connection(address, timeout=3)
            except ConnectionRefusedError:
                time.sleep(0.02)
                continue
            with connection:
                exercise(connection, settings, counts)
            assert host.wait(timeout=10) == 0
            break
        else:
            raise AssertionError("no driver telemetry")
