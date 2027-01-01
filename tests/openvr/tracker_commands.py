"""Run real telemetry batches against the driver with an isolated replay and Proton log."""
import fcntl
import gzip
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
import tempfile
import time
import zipfile


def exercise(home, connection, log, settings, steam=None, capture=False, edits=None):
    replies = {}
    stream = connection.makefile()
    sent = 0

    def batch(*commands):
        nonlocal sent
        lines = []
        for command in commands:
            sent += 1
            lines.append(json.dumps(dict(command, type="command", id=sent)) + "\n")
        connection.sendall("".join(lines).encode())

    def state(predicate=lambda s: True, until=None):
        for line in stream:
            message = json.loads(line)
            if message["type"] == "reply":
                key = message["id"]
                assert key not in replies, message
                replies[key] = message["ok"]
                if key == until:
                    return
            if message["type"] == "state" and len(replies) == sent and predicate(message["settings"]):
                return message
        raise AssertionError(("driver exited", sent, replies))

    waist, excluded, third = "LHR-002169E6", "LHR-69965007", "LHR-8B8377F2"
    roles = settings.parent / "tracker_roles.json"
    exclude = dict(cmd="setBodyRole", serial=third, role="none")
    clear = dict(exclude, role="")
    archives = {}
    def report(number, expected=b"LHRAW001"):
        path = state(lambda s: s["report"]["count"] == number)["settings"]["report"]["path"]
        assert Path(path).is_relative_to(home)
        assert path not in archives
        archives[path] = Path(path).read_bytes()
        with zipfile.ZipFile(path) as archive:
            [recording] = [name for name in archive.namelist() if name.startswith("recording/") and name.endswith(".lhraw")]
            data = archive.read(recording)
            if expected == b"LHRAW001":
                assert data == expected
            else:
                assert gzip.decompress(data).startswith(b"LHRAW001") and expected in gzip.decompress(data)
                logs = [name for name in archive.namelist() if name.endswith(".driver.jsonl.gz")]
                assert len(logs) == int(expected == b"stopped recording")
                for name in logs:
                    gzip.decompress(archive.read(name))
            text = archive.read("info.txt").decode().split("Tracker assignments\n")[1].split("base stations:")[0]
            return " ".join(text.split())

    def advancing_poses():
        counts = home / "pose-counts"
        start = len(counts.read_text().splitlines())
        time.sleep(0.4)
        poses = list(map(int, counts.read_text().splitlines()[start:]))
        assert len(poses) >= 4 and poses[-1] > poses[0] > 0, poses

    if edits:
        state(lambda s: s["trackerRoles"].get(waist) == "waist")
        change = dict(cmd="setBodyRole", serial=waist, role="chest")
        height = dict(cmd="set", key="bodyHeightCm", value=172)
        on = dict(cmd="set", key="vrchatCalibration", value=True)
        off = dict(on, value=False)

        def delayed(path, *commands, reverse=False):
            with path.open("a") as output:
                fcntl.fcntl(output, fcntl.F_SETLEASE, fcntl.F_WRLCK)
                batch(*commands)
                assert signal.sigtimedwait({signal.SIGIO}, 2), path
                advancing_poses()
                if reverse:
                    batch(off)
                    state(until=sent - 1)  # keep the lease through cancellation
            return state()["settings"]

        # A report between two edits sees the first committed assignment.
        current = delayed(roles, change, dict(cmd="saveReport"), dict(change, role="waist"))
        assert current["trackerRoles"][waist] == "waist"
        assert waist + " Chest Manual" in report(1)
        with zipfile.ZipFile(next(iter(archives))) as archive:
            assert json.loads(archive.read("config/tracker_roles.json"))[excluded] == "none"
        assert json.loads(roles.read_text())[excluded] == "none"
        current = delayed(settings, height, dict(cmd="renameTracker", serial=waist, name="Test"),
                          dict(cmd="baseStations", manage=False))
        assert current["bodyHeightCm"] == 172
        assert delayed(settings, on)["vrchatCalibration"]
        assert all(replies.values()) and list(replies) == list(range(1, sent + 1)), replies
        batch(off)
        assert not state()["settings"]["vrchatCalibration"]
        assert not delayed(settings, on, reverse=True)["vrchatCalibration"]
        assert not replies[sent-1] and replies[sent], replies
        saved = json.loads(settings.read_text())
        assert saved["other"] == 42 and saved["trackerNames"][waist] == "Test" and saved["baseStations"]["manage"] is False

        settings.write_text("{")
        batch(height, on)
        assert not state()["settings"]["vrchatCalibration"]
        assert not replies[sent-1] and not replies[sent] and settings.read_text() == "{"
        settings.write_text(json.dumps(saved))
        temp = settings.with_suffix(".json.tmp")
        temp.write_bytes(b"unrelated")
        with temp.open("a") as output:
            fcntl.fcntl(output, fcntl.F_SETLEASE, fcntl.F_WRLCK)
            batch(dict(height, value=173))
            assert state()["settings"]["bodyHeightCm"] == 173 and replies[sent]
            # Hold both leases through unload. An unreadable optional report input must not stall a save.
            with roles.open("a") as held:
                fcntl.fcntl(held, fcntl.F_SETLEASE, fcntl.F_WRLCK)
                batch(dict(cmd="saveReport"))
                report(2)
                with zipfile.ZipFile(next(reversed(archives))) as archive:
                    assert "config/tracker_roles.json" not in archive.namelist()
                    assert b"missing: " + bytes(roles) in archive.read("info.txt")
                batch(*([change] * 6))  # keep an edit in flight until the five-second replay ends
                assert signal.sigtimedwait({signal.SIGIO}, 2)
                edits.stdin.close()
                assert edits.wait(timeout=10) == 0
        assert temp.read_bytes() == b"unrelated"
        temp.unlink()
        assert json.loads(roles.read_text())[waist] == "waist"
        return

    if capture:
        state(lambda s: s["recentCapture"] and s["trackerRoles"].get(waist) == "waist")
        change = dict(cmd="setBodyRole", serial=waist, role="chest")
        # Reserve the timestamped stems with orphan logs only, including a temporary.
        folder = home / ".local/share/openhouse/recordings"
        orphans = []
        for seconds in range(-1, 6):
            stamp = time.strftime("recording-%Y%m%d-%H%M%S", time.localtime(time.time() + seconds))
            for suffix in (".driver.jsonl.gz", "-last.driver.jsonl.gz", "-2.driver.jsonl.part.gz"):
                orphan = folder / (stamp + suffix)
                orphan.write_bytes(b"untouched")
                orphans.append(orphan)
        batch(dict(cmd="saveRecent"), change)
        assert state()["settings"]["trackerRoles"][waist] == "chest"
        assert waist + " Waist Manual" in report(1, b"recent recording")
        delay = home / "delay-storage"
        delay.touch()
        sidecar = home / "sidecar"
        sidecar.write_text("delay")
        batch(dict(cmd="record", on=True), dict(cmd="saveReport"))
        advancing_poses()
        current = state()["settings"]
        assert not delay.exists() and current["recording"] and not replies[sent]
        assert not Path(current["recordingPath"]).exists()
        advancing_poses()
        assert sidecar.read_text() == "opening"
        batch(dict(cmd="record", on=False), dict(change, role="waist"))
        state(until=sent-1)
        sidecar.unlink()
        assert state()["settings"]["trackerRoles"][waist] == "waist"
        assert waist + " Chest Manual" in report(2, b"stopped recording")
        with gzip.open(Path(current["recordingPath"]).with_suffix(".driver.jsonl.gz")) as lines:
            times = [row["t"] for row in map(json.loads, lines) if row.get("pose") == waist]
            assert times and times[-1] - times[0] > 0.25, times
        start, stop = dict(cmd="record", on=True), dict(cmd="record", on=False)
        batch(start, dict(cmd="saveRecent"), stop)
        raw = state()["settings"]["recordingPath"]
        assert raw and not replies[sent] and replies[sent-1]
        assert waist + " Waist Manual" in report(3, b"recent recording")
        (home / "fail-thread").touch()
        batch(stop)
        assert state()["settings"]["recordingPath"] == raw and not replies[sent]
        batch(stop)
        assert waist + " Waist Manual" in report(4, b"stopped recording")
        assert b"stopped recording" in gzip.decompress(Path(raw).read_bytes())
        for orphan in orphans:
            assert orphan.read_bytes() == b"untouched"
            orphan.unlink()
        assert all(Path(path).read_bytes() == data for path, data in archives.items())
        captures = list(Path(raw).parent.glob("*.lhraw"))
        assert len(captures) == 4 and len(list(Path(raw).parent.glob("*.driver.jsonl.gz"))) == 2
        (home / "fail-capture").touch()
        batch(dict(cmd="saveRecent"))
        failure = state(lambda s: s["report"]["count"] == 5)["settings"]
        assert replies[sent] and not failure["reportBusy"] and failure["report"]["error"] == "capture failed"
        batch(start, stop)
        failure = state(lambda s: s["report"]["count"] == 6)["settings"]["report"]
        assert not failure["path"] and "finish recording" in failure["error"]
        (home / "fail-capture").unlink()
        batch(dict(cmd="saveRecent"))
        report(7, b"recent recording")
        assert [i for i in replies if not replies[i]] == [4, 9, 10], replies
        batch(start, stop)
        report(8, b"stopped recording")
        commands = [dict(cmd=cmd, serial=waist, enabled=False) for cmd in ("enable", "imu", "holdCovered")]
        before = settings.read_bytes()
        settings.chmod(0)
        try:
            if not os.access(settings, os.R_OK):
                batch(*commands)
                device = state()["devices"][0]
                assert device["enabled"] and not device["imuDisabled"] and device["holdCovered"]
                assert not any(replies[i] for i in range(sent-2, sent+1))
        finally:
            settings.chmod(0o600)
        assert settings.read_bytes() == before
        good = sent + 1
        with settings.open("a") as output:
            fcntl.fcntl(output, fcntl.F_SETLEASE, fcntl.F_WRLCK)
            batch(*commands)
            assert signal.sigtimedwait({signal.SIGIO}, 2)
            advancing_poses()
        device = state()["devices"][0]
        assert not device["enabled"] and device["imuDisabled"] and not device["holdCovered"]
        saved = json.loads(settings.read_text())
        for key in ("disabledDevices", "disableImuDevices", "holdCoveredExcept"):
            assert saved[key] == [waist]
        assert saved["vrchatCalibration"] is False
        batch(*(dict(c, enabled=True) for c in commands))
        device = state()["devices"][0]
        assert device["enabled"] and not device["imuDisabled"] and device["holdCovered"]
        # Only one assigned waist. Waiting for feet needs no headset.
        launches = home / "launched"
        batch(dict(cmd="set", key="vrchatCalibration", value=True))
        assert state()["settings"]["vrchatCalibration"]
        with log.open("a") as out:
            out.write("[IK Debug Log] Calibrating trackers...\n"
                      f"[IK Debug Log] Avatar calibration for tracker: {waist} as 13 (primary)\n"
                      "[IK Debug Log] Restore tracking...\n")
        waiting = state(lambda s: s["vrchat"]["calibratedAt"])["settings"]
        assert waiting["roleDetection"]["status"] == "sampling" and "headposeSerials" not in waiting
        batch(dict(change, role=""))
        assert state()["settings"]["trackerRoleSources"][waist] == "VRChat"
        time.sleep(0.2)
        assert not launches.exists()
        # A healthy helper stops after detection and can restart in the next five-second window.
        helper = home / ".local/share/openhouse/openhouse-headpose"
        silent = helper.read_text()
        pose = dict(type="command", cmd="hostPose", head=[0, 1.65, 0, 1, 0, 0, 0], devices={waist: [0, 1, 0, 1, 0, 0, 0]})
        chest = dict(pose, devices={waist: [0, 1.29, 0, 1, 0, 0, 0]})
        tilted = dict(pose, head=[0, 1.65, 0, 0.70710678, 0.70710678, 0, 0])
        helper.write_text(f"""#!{sys.executable}
import os, socket, time
with open(os.environ["HOME"] + "/launched", "a") as f:
    print(os.getpid(), file=f)
with socket.create_connection(("127.0.0.1", int(os.environ["LH_TELEMETRY_PORT"]))) as s:
    while True:
        if os.path.exists(os.environ["HOME"] + "/lost"):
            time.sleep(0.04)
            continue
        data = {json.dumps(pose).encode()!r}
        if os.path.exists(os.environ["HOME"] + "/tilted"):
            data = {json.dumps(tilted).encode()!r}
        elif os.path.exists(os.environ["HOME"] + "/chest"):
            data = {json.dumps(chest).encode()!r}
        s.sendall(data + b"\\n")
        time.sleep(0.04)
""")
        batch(dict(cmd="set", key="vrchatCalibration", value=False))
        def detect(number, role, automatic=False):
            batch(dict(change, role="") if automatic else dict(cmd="detectRoles"))
            sampling = state()["settings"]
            assert sampling["roleDetection"]["status"] == "sampling"
            if automatic:
                assert waist not in sampling["trackerRoles"]
            detected = state(lambda s: s["roleDetection"]["status"] == "complete")["settings"]
            assert detected["trackerRoles"][waist] == role and detected["trackerRoleSources"][waist] == "Detected"
            batch(dict(cmd="saveRecent"))
            assert f"{waist} {role.title()} Detected" in report(number, b"recent recording")
            assert waist not in json.loads(roles.read_text())

        def failed_retry():
            (home / "tilted").touch()
            batch(dict(cmd="detectRoles"))
            current = state(lambda s: s["hostHeadset"])
            (home / "lost").touch()
            while current["settings"]["roleDetection"]["status"] == "sampling":
                assert current["settings"]["trackerRoles"][waist] == "waist"
                current = state()
            assert not current["settings"]["hostHeadset"]
            assert current["settings"]["roleDetection"]["status"] == "uncertain"
            assert current["settings"]["trackerRoleSources"][waist] == "Detected"
            assert current["settings"]["trackerRoles"][waist] == "waist"
            (home / "lost").unlink()
            (home / "tilted").unlink()
            (home / "chest").touch()

        detect(9, "waist")
        failed_retry()
        # A normal settings refresh cannot turn a retained guess into a fresh match.
        deadline = state()["t"] + 1.1
        while (current := state())["t"] < deadline:
            assert current["settings"]["roleDetection"]["status"] == "uncertain"
        detect(10, "chest")
        (home / "chest").unlink()
        detect(11, "waist")
        failed_retry()
        batch(dict(change, role="none"))
        assert waist not in state()["settings"]["trackerRoles"]
        detect(12, "chest", automatic=True)  # No role -> Automatic, without another detectRoles
        (home / "chest").unlink()
        detect(13, "waist")
        batch(dict(change, role="waist"))
        assert state()["settings"]["trackerRoleSources"][waist] == "Manual"
        (home / "chest").touch()
        detect(14, "chest", automatic=True)  # A matching manual choice also retires the old guess.
        assert len(launches.read_text().splitlines()) == 8
        launches.unlink()
        helper.write_text(silent)
        # A helper that never supplied a pose still backs off.
        batch(dict(cmd="detectRoles"))
        state(lambda s: bool(s.get("headposeSerials")) and launches.exists() and launches.stat().st_size)
        pid = int(launches.read_text())
        batch(change)
        state(lambda s: "headposeSerials" not in s and not Path(f"/proc/{pid}").exists())
        batch(dict(change, role=""), dict(cmd="detectRoles"))
        state(lambda s: bool(s.get("headposeSerials")))
        time.sleep(0.2)
        assert launches.read_text().splitlines() == [str(pid)]
        sidecar.write_text("fail")
        batch(start, stop)
        failure = state(lambda s: s["report"]["count"] == 15)["settings"]["report"]
        sidecar.unlink()
        assert not failure["path"] and "finish driver log" in failure["error"]
        assert all(replies[i] for i in range(good, sent+1)), replies
        # Reload and shut down with valid JSON but invalid power preferences.
        prefs = json.loads(settings.read_text())
        prefs.update(bodyHeightCm=181, baseStations=dict(manage="yes", autoPower=1, sleep=[]))
        settings.write_text(json.dumps(prefs))
        state(lambda s: s["bodyHeightCm"] == 181)
        base = state()["settings"]["baseStations"]
        assert not base["manage"] and not base["autoPower"] and base["sleep"] == "standby"
        return

    if steam:
        # Start with an unreadable manual baseline, then let the cache recover.
        current = state(lambda s: s["steamvr"])
        external = home / "Standable"
        (external / "saves").mkdir(parents=True)
        (external / "driver.vrdrivermanifest").write_text('{"name":"standable"}')
        paths = home / ".config/openvr/openvrpaths.vrpath"
        paths.parent.mkdir(exist_ok=True)
        paths.write_text(json.dumps(dict(external_drivers=[str(external)]), ensure_ascii=False))
        profile = external / "saves/dm_devices.json"
        profile.write_text(json.dumps({waist: dict(id=waist, deviceType=0, role=4),
                                       third: dict(id=third, deviceType=0, role=11)}))
        deadline = current["t"] + 1.25
        while current["t"] < deadline:
            current = state()
            assert not current["settings"]["trackerRoleSources"]
        roles.write_text(json.dumps({third: "none"}))
        current = state(lambda s: s["trackerRoleSources"].get(third) == "Manual" and
                        s["trackerRoleSources"].get(waist) == "Standable")
        assert current["settings"]["trackerRoles"][waist] == "left elbow"
        assert third not in current["settings"]["trackerRoles"]
        profile.write_text(json.dumps({waist: dict(id=waist, deviceType=0, role=11),
                                       third: dict(id=third, deviceType=0, role=4)}))
        roles.write_text("{")
        current = state()
        deadline = current["t"] + 1.25
        while current["t"] < deadline:
            current = state()
            assert current["settings"]["trackerRoleSources"][third] == "Manual"
        roles.write_text(json.dumps({third: "none"}))
        batch(clear)
        current = state(lambda s: s["trackerRoleSources"].get(third) == "SteamVR")
        assert current["settings"]["trackerRoles"][third] == "waist"
        steam.write_text("TrackerRole_Chest")
        state(lambda s: s["trackerRoles"].get(third) == "chest" and s["trackerRoles"].get(waist) == "right elbow")
        # The startup guess was the default library. Only a late runtime entry locates this profile.
        runtime = home / "unlisted/steamapps/common/SteamVR"
        (runtime / "drivers/lighthouse").mkdir(parents=True)
        standable = runtime / "drivers/standable"
        (standable / "resources").mkdir(parents=True)
        (standable / "saves").mkdir()
        (standable / "saves/dm_devices.json").write_text(json.dumps({waist: dict(id=waist, deviceType=0, role=3)}))
        paths.write_text(json.dumps(dict(runtime=[str(runtime)]), ensure_ascii=False))
        profile.unlink()
        current = state(lambda s: waist not in s["trackerRoleSources"])
        assert waist not in current["settings"]["trackerRoles"]
        assert current["settings"]["trackerRoles"][third] == "chest"
        current = state(lambda s: s["trackerRoleSources"].get(waist) == "Standable")
        assert current["settings"]["trackerRoles"][waist] == "waist"
        assert all(replies.values()) and json.loads(roles.read_text()) == {}
        return

    initial = state(lambda s: len(s["trackerRoleSources"]) == 2)
    assert not initial["settings"]["vrchatCalibration"]
    settings.write_text('{"vrchatCalibration":false,"bodyHeightCm":170}')
    state(lambda s: s["bodyHeightCm"] == 170)  # recovery through the background cache
    disable = dict(cmd="enable", serial=third, enabled=False)
    enable = dict(disable, enabled=True)
    batch(disable, dict(cmd="saveReport"), enable, dict(cmd="setBodyRole", serial=waist, role="chest"))
    current = state()
    assert current["settings"]["roleDetection"]["status"] == "uncertain"
    assert current["settings"]["trackerRoles"][waist] == "chest"

    assert "disabledDevices" not in json.loads(settings.read_text())  # default replay is session-only
    first = report(1)
    assert "Detection status: Complete" in first and third not in first, first
    assert waist + " Waist Manual" in first and excluded + " No role Manual" in first, first
    batch(disable)
    current = state()
    assert not next(d for d in current["devices"] if d["serial"] == third)["enabled"]
    assert current["settings"]["roleDetection"]["status"] == "complete"
    batch(enable, dict(cmd="saveReport"), disable)
    second = report(2)
    assert "Detection status: Uncertain" in second and third + " Unassigned" in second, second
    batch(enable, dict(cmd="detectRoles"))
    current = state()
    assert current["settings"]["roleDetection"]["status"] == "sampling"
    deadline = current["t"] + 0.35
    while current["t"] < deadline:
        current = state()
    elapsed = current["settings"]["roleDetection"]["elapsed"]
    batch(dict(cmd="detectRoles"))
    assert state()["settings"]["roleDetection"]["elapsed"] < elapsed
    batch(exclude)
    current = state()["settings"]
    assert current["roleDetection"]["status"] == "complete"
    assert current["trackerRoleSources"][third] == "Manual" and third not in current["trackerRoles"]
    assert json.loads(roles.read_text())[third] == "none"
    batch(clear)
    current = state()["settings"]
    assert current["roleDetection"]["status"] == "sampling" and third not in current["trackerRoleSources"]
    batch(dict(cmd="calibrateBody"))
    assert state()["settings"]["roleDetection"]["status"] == "sampling"
    assert all(replies.values()), replies

    on = dict(cmd="set", key="vrchatCalibration", value=True)
    off = dict(on, value=False)
    bad = log.parent / "output_log_bad.txt"
    bad.mkdir()
    batch(on)
    assert not state()["settings"]["vrchatCalibration"] and not replies[sent]
    assert json.loads(settings.read_text())["vrchatCalibration"] is False
    bad.rmdir()
    current = state()
    deadline = current["t"] + 0.75
    while current["t"] < deadline:
        current = state()
        assert not current["settings"]["vrchatCalibration"]
    batch(on, on, off)
    state()
    assert [replies[i] for i in range(sent - 2, sent + 1)] == [False, False, True], replies
    confirm = ("[IK Debug Log] Calibrating trackers...\n"
               f"[IK Debug Log] Avatar calibration for tracker: {third} as 12 (primary)\n"
               "[IK Debug Log] Restore tracking...\n")
    log.write_text(confirm)
    # A temporarily hidden Proton library must be included in the next successful baseline.
    vdf = home / ".local/share/Steam/steamapps/libraryfolders.vdf"
    external = home / "other" / log.relative_to(home / ".local/share/Steam")
    external.parent.mkdir(parents=True)
    external.write_text(confirm)
    with vdf.open("w") as output:
        output.write(f'"path" "{home / "other"}"')
        output.flush()
        fcntl.fcntl(output, fcntl.F_SETLEASE, fcntl.F_WRLCK)
        batch(on)
        assert signal.sigtimedwait({signal.SIGIO}, 2)
        assert not state()["settings"]["vrchatCalibration"] and not replies[sent]
    if os.geteuid():
        (home / "other").chmod(0)
        try:
            batch(on)
            assert not state()["settings"]["vrchatCalibration"] and not replies[sent]
        finally:
            (home / "other").chmod(0o700)
    batch(on)
    assert state()["settings"]["vrchatCalibration"] and replies[sent]
    with external.open("a") as output:
        output.write("noise\n")
    current = state()
    deadline = current["t"] + 0.75
    while current["t"] < deadline:
        current = state()
        assert not current["settings"]["vrchat"]["calibratedAt"]
    for height in (2.199, 2.201, 2.199):
        with external.open("a") as output:
            output.write(f"[IK Debug Log] Changed player height... eye height:{height * 0.936}\n")
        current = state(lambda s: abs(s["vrchat"]["eyeHeight"] - height * 0.936) < 1e-6)
        assert (current["settings"]["bodyHeightSource"] == "VRChat") == (height < 2.2)
    with external.open("a") as output:
        output.write(confirm)
    state(lambda s: s["vrchat"]["calibratedAt"])
    batch(off)
    state()

    external.unlink()  # restore the original log as the newest baseline for the cancellation checks

    # The first nonblocking open signals the lease holder. Keep the worker retrying while poses advance.
    def cancel_blocked_poll(initial):
        with log.open("a") as output:
            fcntl.fcntl(output, fcntl.F_SETLEASE, fcntl.F_WRLCK)
            if initial:
                batch(on)
            else:
                output.write(confirm)
                output.flush()
            assert signal.sigtimedwait({signal.SIGIO}, 2), "no log poll"
            advancing_poses()
            batch(off)
            assert not state()["settings"]["vrchatCalibration"] and replies[sent]
            if initial:
                assert not replies[sent - 1]
            # Re-enable before releasing the old poll. Its result must be discarded.
            batch(on)
        current = state()["settings"]
        assert replies[sent] and current["vrchatCalibration"] and not current["vrchat"]["calibratedAt"]

    cancel_blocked_poll(True)
    cancel_blocked_poll(False)
    batch(off)
    state()
    batch(enable, on)
    current = state()["settings"]
    assert replies[sent] and current["vrchatCalibration"] and not current["vrchat"]["calibratedAt"]
    with log.open("a") as out:
        out.write(confirm)
    current = state(lambda s: s["vrchat"]["calibratedAt"])["settings"]
    assert current["trackerRoleSources"][third] == "VRChat"
    batch(exclude)
    current = state()["settings"]
    assert current["trackerRoleSources"][third] == "Manual" and third not in current["trackerRoles"]
    batch(clear)
    assert state()["settings"]["trackerRoleSources"][third] == "VRChat"
    batch(off)
    assert third not in state()["settings"]["trackerRoles"]
    with log.open("a") as out:
        out.write(confirm)
    batch(on)
    current = state()
    deadline = current["t"] + 0.75
    while current["t"] < deadline:
        assert not current["settings"]["vrchat"]["calibratedAt"]
        current = state()
    assert all(replies[i] for i in range(sent - 3, sent + 1))
    assert json.loads((settings.parent / "tracker_roles.json").read_text()) == {waist: "chest", excluded: "none"}


def run(home):
    config = home / ".config/lh"
    config.mkdir(parents=True)
    settings = config / "settings.json"
    settings.write_text('{"vrchatCalibration":false,"moveCoveredBody":true}')
    roles = config / "tracker_roles.json"
    roles.write_text('{"LHR-002169E6":"waist","LHR-69965007":"none"}')
    log = home / ".local/share/Steam/steamapps/compatdata/438100/pfx/drive_c/users/steamuser/AppData/LocalLow/VRChat/VRChat/output_log_A.txt"
    log.parent.mkdir(parents=True)
    app = home / ".local/share/openhouse"
    (app / "recordings").mkdir(parents=True)
    helper = app / "openhouse-headpose"
    helper.write_text('#!/bin/sh\necho $$ >> "$HOME/launched"\nexec sleep 30\n')
    helper.chmod(0o700)
    env = {k: v for k, v in os.environ.items() if not k.startswith("LH_")}
    env.update(HOME=str(home), XDG_CONFIG_HOME=str(config.parent), XDG_DATA_HOME=str(app.parent),
               TMPDIR=str(home), LH_NO_STOCK_HMD="1", LH_TEST_POSE_COUNTS=str(home / "pose-counts"))
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        address = reserve.getsockname()
        reserve.listen()
        env["LH_TELEMETRY_PORT"] = str(address[1])
        subprocess.run([*sys.argv[1:4], "1", "--telemetry"], env=env, check=True, timeout=14)
        assert not (home / "launched").exists()
    signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGIO})
    # Check the optional profile at Init, then cancellation during automatic Steam library discovery.
    standable = home / "SteamVR/drivers/standable"
    env["STEAMVR_PATH"] = str(home / "SteamVR")
    (standable / "resources").mkdir(parents=True)
    (standable / "saves").mkdir()
    profile = standable / "saves/dm_devices.json"
    os.mkfifo(profile)
    subprocess.run([*sys.argv[1:4], "1", "--telemetry"], env=env, check=True, timeout=6)
    pid = int((home / "launched").read_text())
    assert not Path(f"/proc/{pid}").exists()
    (home / "launched").unlink()
    profile.unlink()
    settings.write_text('{"vrchatCalibration":true}')
    subprocess.run([sys.argv[1], sys.argv[4], "live", "0", "--startup"], env=env, check=True, timeout=12)
    # Independent desktop apps must survive unload without a reaper thread in the module.
    for name in ("doorman-dongle-manager", "notify-send"):
        stub = app / name
        stub.write_text(f"""#!{sys.executable}
from pathlib import Path
import os, time
home = Path(os.environ["HOME"])
(home / "started").touch()
for _ in range(250):
    if (home / "unloaded").exists():
        (home / "finished").touch()
        break
    time.sleep(0.02)
""")
        stub.chmod(0o700)
        subprocess.run([sys.argv[1], sys.argv[4], "live", "0.5", "--telemetry"],
                       env=dict(env, PATH=str(app), LH_TEST_HELPERS="1"), check=True, timeout=5)
        assert (home / "started").exists() and not (home / "finished").exists()
        (home / "unloaded").touch()
        for _ in range(100):
            if (home / "finished").exists():
                break
            time.sleep(0.02)
        for file in ("started", "finished", "unloaded"):
            (home / file).unlink()
        stub.unlink()
    settings.write_text("{}")
    vdf = home / ".local/share/Steam/steamapps/libraryfolders.vdf"
    env.pop("STEAMVR_PATH")
    os.mkfifo(vdf)
    subprocess.run([*sys.argv[1:4], "0.5", "--telemetry"], env=env, check=True, timeout=6)
    vdf.unlink()
    for path in (vdf, profile):
        if path == profile:
            env["STEAMVR_PATH"] = str(home / "SteamVR")
        with path.open("w") as output:
            fcntl.fcntl(output, fcntl.F_SETLEASE, fcntl.F_WRLCK)
            host = subprocess.Popen([*sys.argv[1:4], "0.5", "--telemetry"], env=env)
            try:
                assert signal.sigtimedwait({signal.SIGIO}, 3), path
                assert host.wait(timeout=10) == 0
            finally:
                if host.poll() is None:
                    host.kill()
                    host.wait()
    profile.unlink()

    def replay(executable, steam=None, capture=False, edits=False):
        driver, source = (sys.argv[4], "live") if capture else sys.argv[2:4]
        with subprocess.Popen([executable, driver, source, "0", "--telemetry"], env=env, stdin=subprocess.PIPE) as host:
            while host.poll() is None:
                try:
                    connection = socket.create_connection(address, timeout=3)
                except ConnectionRefusedError:
                    time.sleep(0.02)
                    continue
                with connection:
                    exercise(home, connection, log, settings, steam, capture, host if edits else None)
                if steam or capture or edits:
                    host.stdin.close()
                    assert host.wait(timeout=18) == 0
                else:
                    # Keep the log leased through Cleanup. A blocking open would wait for the 45 s lease timeout.
                    with log.open("a") as output:
                        fcntl.fcntl(output, fcntl.F_SETLEASE, fcntl.F_WRLCK)
                        output.write("one last append\n")
                        output.flush()
                        log.with_name("output_log_newer.txt").write_text("newer log\n")
                        assert signal.sigtimedwait({signal.SIGIO}, 2), "no shutdown poll"
                        host.stdin.close()
                        assert host.wait(timeout=11) == 0
                return
            raise AssertionError("no driver telemetry")

    settings.write_text('{"vrchatCalibration":false}')
    initial_roles = roles.read_text()
    env.update(LH_TEST_SIDECAR=str(home / "sidecar"), LH_TEST_DELAY_STORAGE=str(home / "delay-storage"), LH_TEST_FAIL_THREAD=str(home / "fail-thread"), LH_TEST_FAIL_CAPTURE=str(home / "fail-capture"))
    env["LH_REPLAY"] = ""  # empty and unset both use the live clock
    replay(sys.argv[1], capture=True)
    del env["LH_REPLAY"]
    roles.write_text(initial_roles)  # the helper test clears the waist override
    helper.unlink()
    (app / "recordings/earlier.lhraw").write_bytes(b"LHRAW001")
    settings.write_text('{"vrchatCalibration":false,"other":42}')
    replay(sys.argv[1], edits=True)
    settings.write_text("{")  # a half-written preference file must not enable VRChat
    replay(sys.argv[1])
    vrserver = home / "vrserver"
    vrserver.symlink_to(Path(sys.argv[1]).resolve())
    steam = home / "steam-role"
    steam.write_text("TrackerRole_Waist")
    env.update(LH_TEST_STEAM_ROLE=str(steam), LH_HOST_FRAME="openhouse")
    settings.write_text('{"vrchatCalibration":false,"showRepeatersInSteamVR":false}')
    roles.write_text("{")
    migration = home / ".local/share/Steam/config/steamvr.vrsettings"
    migration.parent.mkdir(exist_ok=True)
    os.mkfifo(migration)
    env.pop("STEAMVR_PATH")
    replay(vrserver, steam)
    # A late external search must not block shutdown on a leased manifest.
    paths = config.parent / "openvr/openvrpaths.vrpath"
    paths.unlink()
    with (home / "Standable/driver.vrdrivermanifest").open("a") as output:
        fcntl.fcntl(output, fcntl.F_SETLEASE, fcntl.F_WRLCK)
        with subprocess.Popen([sys.argv[1], sys.argv[4], "live", "1.5", "--telemetry"], env=env) as host:
            time.sleep(0.3)
            paths.write_text(json.dumps(dict(external_drivers=[str(home / "Standable")] * 32), ensure_ascii=False))
            assert signal.sigtimedwait({signal.SIGIO}, 2), "no external discovery"
            assert host.wait(timeout=3) == 0
    paths.unlink()
    migration.unlink()
    migration.write_text(json.dumps(dict(driver_openhouse=dict(useSteamVRRooms=True, mixedLight=False,
                                                                mixedLightTrackers=False, mixedLightControllers=False))))
    settings.write_text(json.dumps(dict(vrchatCalibration=False, showRepeatersInSteamVR=False, useSteamVRRooms=False,
                                        mixedLight=dict(enabled=True, trackers=True))))
    def migrate():
        subprocess.run([vrserver, *sys.argv[2:4], "0.3", "--telemetry"], env=env, check=True, timeout=5)
    before = settings.read_bytes()
    settings.chmod(0)
    if not os.access(settings, os.R_OK):
        migrate()
    settings.chmod(0o600)
    assert settings.read_bytes() == before
    migrate()
    prefs = json.loads(settings.read_text())
    assert prefs["useSteamVRRooms"] is False
    assert prefs["mixedLight"] == dict(enabled=True, trackers=True, controllers=False)
    stamp = settings.stat().st_mtime_ns
    migrate()
    assert settings.stat().st_mtime_ns == stamp

    # Same provider and port. A new session starts with no active recording, even on a rewound clock.
    roles.write_text(initial_roles)
    env["LH_TEST_REUSE"] = "1"
    for driver, source in ((sys.argv[4], "live"), sys.argv[2:4]):
        with subprocess.Popen([sys.argv[1], driver, source, "3", "--reuse"], env=env) as host:
            for attempt in (1, 2):
                while host.poll() is None:
                    try:
                        client = socket.create_connection(address, timeout=3)
                    except ConnectionRefusedError:
                        time.sleep(0.02)
                        continue
                    # A TCP connect can still reach the previous listener during cleanup.
                    try:
                        if client.recv(1, socket.MSG_PEEK):
                            break  # the provider sent its hello
                    except ConnectionResetError:
                        pass
                    client.close()
                else:
                    raise AssertionError("provider did not restart")
                with client, client.makefile() as stream:
                    if attempt == 1 and source == "live":
                        client.sendall(b'{"type":"command","cmd":"record","on":true}\n')
                    states = [packet for packet in map(json.loads, stream) if packet["type"] == "state"]
                    assert len(states) > 10, (source, attempt, len(states))
                    assert states[-1]["settings"]["recording"] == (attempt == 1 and source == "live")
                    if attempt == 1 and source == "live":
                        stopped = Path(states[-1]["settings"]["recordingPath"])
                    if attempt == 2 and source == "live":
                        assert b"stopped recording" in gzip.decompress(stopped.read_bytes())
                        gzip.decompress(stopped.with_suffix(".driver.jsonl.gz").read_bytes())
                    if attempt == 2:
                        assert not states[0]["settings"]["recordingPath"]
            assert host.wait(timeout=5) == 0


with tempfile.TemporaryDirectory() as temp:
    run(Path(temp) / "測試")
