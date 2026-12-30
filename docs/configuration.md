# Configuration

[Back to the README](../README.md)

- [Files](#files)
- [settings.json](#settingsjson)
- [Use SteamVR's rooms](#use-steamvrs-rooms)
- [Devices at startup (preinit)](#devices-at-startup-preinit)
- [Recording from the start](#recording-from-the-start)
- [Environment variables](#environment-variables)

## Files
Settings are in `~/.config/lh/` on Linux and `%APPDATA%\lh\` on Windows.

| File | What it is |
|---|---|
| `roommap.json` | Delete it to learn the room from scratch. You can delete it while openhouse is running too, it notices and starts learning again right away (same as **Reset room** in openhouse-overlay) |
| `hostframe.json` | Where your play area is anchored. Delete it to re-anchor |
| `lastroom.json` | The room you were last in, so SteamVR starts in it |
| `settings.json` | openhouse's settings, see below |
| `index_fingers.json` | Optional [Index finger calibration](overlay.md#finger-tracking). Version 1 stores four open, resting and closed proximity readings per serial in index, middle, ring and little finger order. The profile follows the controller when it reconnects or changes hands. Optional `sensorOverrides` entries in the same version-1 file store per-serial rescue controls independently of the calibrated endpoints. |
| `tracker_roles.json` | Each tracker's body role, see [tracker roles](#tracker-roles) |
| `language.txt` | The language the apps use (`en`, `tr`, `ja`, `zh-Hans`, `ru`, `ko`). Delete it to go back to your system's language |
| `preinit/` | Optional device configs, see [preinit](#devices-at-startup-preinit) |

If you used the openhouse page in SteamVR's settings in an older version, your settings there are moved into `settings.json` the first time the new version starts.

## settings.json
openhouse-overlay's Settings page changes it for you, but you can also edit it by hand. Smoothing, prediction, the covered-device options (except the `slideCoveredDevices` and `holdCoveredExcept` lists) and the mixed options apply within a second, the rest after a restart.

```json
{
  "roles": { "LHR-180D3882": "generic_tracker" },
  "controllers": { "left": "LHR-8F9BE6F2", "right": "LHR-13DA81D1" },
  "disabledDevices": ["LHR-0AC3E7C8"],
  "disableImuDevices": ["LHR-61420433"],
  "positionSmoothingMs": 60,
  "rotationSmoothingMs": 60,
  "predictWithAcceleration": true,
  "holdCoveredTrackers": false,
  "holdCoveredControllers": false,
  "moveCoveredBody": false,
  "moveCoveredArms": false,
  "holdCoveredExcept": [],
  "useSteamVRRooms": true,
  "showRepeatersInSteamVR": true,
  "ignoreUpdates": false,
  "baseStations": { "manage": true, "autoPower": true, "sleep": "standby" },
  "mixedLight": { "enabled": true, "controllers": true, "trackers": true, "scout": true, "rotorReference": true, "preferLh2": false }
}
```

| Key | What it does |
|---|---|
| `roles` | Changes a device's role: `left_hand`, `right_hand` or `generic_tracker`. For example a Vive controller on your hip as a tracker |
| `controllers` | Which controller is left and which is right |
| `disabledDevices` | openhouse ignores these devices completely |
| `disableImuDevices` | Ignores the IMU on these devices and tracks them optically only (useful for devices with a broken or noisy IMU) |
| `positionSmoothingMs`, `rotationSmoothingMs` | How long a tracking correction takes to show up, 60 ms by default. Lower means less delay, but small corrections can show up as tiny jumps. 0 turns it off |
| `hideLostDevices` | SteamVR only: hides a controller or tracker that loses tracking. Off keeps it where it was last seen until it's found again. On by default |
| `lostGraceMs` | With `hideLostDevices` on, waits up to this many ms (0–500, the overlay's "Hide after" slider) before hiding a lost device, so short dropouts don't make it blink out. 0 (hidden at once) by default; 150 covers most dropouts |
| `experimentalIndexFingers` | Index controllers: **Index Splay Estimation**: smoother fingers, thumb-tip bending and spread estimated from proximity and neighboring finger movement. Does not measure sideways movement directly. Off by default. Turning it off restores stock tracking and keeps saved calibration. With no profile the experimental solver uses its default ranges. Record session logs the finger inputs and estimates at up to 20 Hz. Adapted from [Frame Finger Tuning](https://github.com/WhitefoxQAQ/frame-finger-tuning), forked from [Frame Finger Correction](https://github.com/wassan0330/frame-finger-correction) (MIT). |
| `predictWithAcceleration` | Helps SteamVR predict where your controllers will be during fast motion. On by default |
| `holdCoveredTrackers`, `holdCoveredControllers` | **Keep covered trackers** and **Keep covered controllers** in openhouse-overlay: a tracker (or controller) under a blanket coasts for about 2 s as before, then keeps turning with its gyro for as long as it's connected, instead of dropping out. Its position follows its accelerometer from where the light last saw it: a move counts once the device has been still for 0.4 s after it, so a shift in bed that ends at rest is followed and steady motion, which the accelerometer can't follow, isn't added up. With **Move covered body** or **Move covered arms**, a device that has a joint to swing around is placed by that instead. A tracker or controller whose light stops fitting its pose (light keeps arriving but none fits for 0.5 s) is held the same way. With either on, a Doorman device that goes dark on a link that had light isn't made to rejoin while it's held, and its dongle is never restarted for it (that would drop the dongle's other devices); one whose link drops and comes back still dark before then is taken for a stuck radio, as before; with both off, it rejoins after 15 s as before. Off by default |
| `moveCoveredBody` | **Move covered body** in openhouse-overlay, with `holdCoveredTrackers` (the old `moveCoveredLegs` still works): a covered tracker swings around the joint above it as its gyro turns. A chest tracker swings around your neck, which turns with your head (it needs a headset, see below); a waist tracker around a lower back point 60% of the way down from the chest tracker, which turns with it, or without one it turns in place; a knee tracker around the waist tracker; a foot tracker around the knee tracker on that side. Without a knee tracker, a foot hangs off a hip joint under the waist tracker that turns with it: the shin turns with the foot around a knee halfway down, and when that would put the foot below the height it was covered at, the knee rises instead, so drawing a knee up in bed slides the foot in. A swing around a knee or another joint moves it at most 65 cm; the joint above carries it as far as that goes. A foot under its knee tracker instead stays at the height it was covered at, and its leg's length from the knee, however far the knee goes, until the knee is a leg's length above or below that height (then it swings like any other covered tracker), so raising the knee slides the foot in and pointing the foot doesn't move it. The joint above has to be in the light, or covered and moved itself; a foot follows a knee in the light even while the waist is covered. A joint that comes back later is picked up from there, and a jump glides. The roles come from the overlay's Tracker estimation page ([tracker roles](#tracker-roles)). With nothing to swing around it is the plain hold. Without a lighthouse headset, the chest needs SteamVR, which gives openhouse the pose of a streamed headset; Monado and WiVRn don't. Off by default |
| `moveCoveredArms` | **Move covered arms** in openhouse-overlay, with `holdCoveredTrackers` or `holdCoveredControllers` (each device needs its own group's: trackers **Keep covered trackers**, controllers **Keep covered controllers**): a covered elbow tracker swings around a shoulder hung off your neck, sized by **Your height** (below) (on the chest tracker, turning with it, when there is one in use; else on the head), and a covered wrist tracker or controller around the elbow tracker on that side. A controller with no elbow tracker swings around an elbow estimated about 39 cm behind it (for someone 175 cm tall, scaled by **Your height**), carried like the shoulder. The shoulder and the estimated elbow need a headset (one that isn't lighthouse-tracked under SteamVR only, as for `moveCoveredBody`); a wrist tracker needs an elbow tracker. A controller's hand comes from its role. Off by default |
| `bodyHeightCm`, `bodyHeightMeasuredCm` | **Your height** in openhouse-overlay (`bodyHeightCm`, 120 to 220 cm), which sizes the neck, shoulders and arms that **Move covered body** and **Move covered arms** use. The height is taken from the first of these that has one: this slider, then the height measured standing (`bodyHeightMeasuredCm`), and otherwise 175 cm. The measured height is taken the first time you stand up straight in SteamVR with either setting on, while openhouse-overlay runs and Room Setup is done. After that it is only raised, by 2 cm or more, so a reading taken sitting is corrected by the first real stand, and one that came out too high (on tiptoe, on a step) stays until you set the slider. Remove `bodyHeightCm` to go back to the measured height |
| `holdCoveredExcept` | **Keep when covered** in a device's Actions in openhouse-overlay, off: these devices are lost when covered, as if their group's hold were off. A Doorman one still gets the Doorman wait above (no rejoin while it's held, no dongle restart), since a restart would drop the dongle's other devices. Only written once a device is in it |
| `vrchatCalibration` | **Roles from VRChat** in openhouse-overlay: when you confirm your FBT calibration in VRChat, openhouse reads VRChat's log and takes the tracker roles it gave, for this session only (manual roles are the saved ones and come back when it's off) (waist and feet so far; other slots are logged and keep their role), your height from VRChat's real height setting, and measures your legs from that pose. Needs IK debug logging on in VRChat's debug settings. Unset, it's on when VRChat's logs are found. The driver logs each step ("VRChat calibration: ...") |
| Body calibration | Not a setting: with the waist and both feet lit, standing still and straight for 2 s, openhouse measures where your hip joints sit on the waist tracker, which way each shin runs through its foot tracker, and your leg length, and logs "body calibrated". It's kept until the driver stops, so it's there when you lie down later, and never saved, since the trackers sit differently each session. **Measure my legs** in openhouse-overlay asks for it at once. A covered foot without a knee tracker then hangs off its hip on a two-bone leg: its shin points where the tracker points it and the knee bends to fit, so rolling over and drawing up a knee move the foot. While both are lit, openhouse also remembers where each foot sits against the waist for every way it's turned, and a covered foot turned a way it remembers goes there |
| `slideCoveredDevices` | Experimental, not in the overlay: a covered device listed here, with nothing to swing around and no accelerometer estimate (one started only during the hold), also moves on its accelerometer for up to 1.5 s, flat, after it lay still for 4 s or more (at most 0.3 m at a time and 0.5 m from where it was covered). Empty by default |
| `useSteamVRRooms` | See [below](#use-steamvrs-rooms). On by default |
| `showRepeatersInSteamVR` | Lists Doorman repeaters in SteamVR's device list, for their status. On by default. Restart SteamVR after changing it |
| `ignoreUpdates` | Off by default. On: no check for new openhouse releases. Doorman dongle and device firmware still updates, since it has to match the driver |
| `baseStations` | Turning base stations on and off over Bluetooth: `manage` turns it on, `autoPower` turns them on and off with SteamVR/Monado, `sleep` is `standby` or `off` for 2.0 base stations. See [Base stations](basestations.md#turning-base-stations-on-and-off) |
| `mixedLight` | Mixed 1.0 and 2.0 base stations, off by default. `"mixedLight": true` is enough to turn it on. See [Base stations](basestations.md#mixed-10-and-20-base-stations-experimental) |

## Tracker roles
`tracker_roles.json` holds the body role of each tracker for **Move covered body** and **Move covered arms**, set on the overlay's Tracker estimation page: `{"LHR-XXXXXXXX": "left foot"}`. The roles are `chest`, `waist`, `left elbow`, `right elbow`, `left hand`, `right hand`, `left knee`, `right knee`, `left foot` and `right foot`; an unknown one is ignored. It's kept by serial, so a role follows its tracker when you swap one. It works under SteamVR, Monado and WiVRn.

If two connected trackers have the same role, the one connected first keeps it (both at once: the lower serial) and the other is held without swinging (the overlay says which tracker has it).

## Use SteamVR's rooms
`useSteamVRRooms` (**Use SteamVR's rooms** in openhouse-overlay, SteamVR only) keeps openhouse in step with SteamVR's own room files, so Room Setup isn't asked for on every start.

- If you already did Room Setup with SteamVR's driver for the same base stations, openhouse uses that room (its play area and standing height).
- Otherwise openhouse adds its room to SteamVR's `lighthousedb.json` (a backup of the original is kept as `lighthousedb.json.openhouse-backup`), so Room Setup is done once and remembered, and other apps that read SteamVR's room see where the base stations are.
- SteamVR's own rooms are never changed.

Turn it off (and restart SteamVR) to keep openhouse's room completely separate from SteamVR's

## Devices at startup (preinit)
Device configs in `preinit/` (`<serial>.json`) are created when openhouse starts and show up as connected but not tracking until you turn them on. After that they connect and disconnect normally. This is mainly for Monado, which only takes devices at startup.

Save the configs of your connected devices with `lhtool configs ~/.config/lh/preinit` (close SteamVR/Monado first and turn everything on). If a device's own config differs from its file, openhouse uses the device's and updates the file.

## Recording from the start
If a problem happens right when SteamVR starts, **Record session** is too late. Set `LH_CAPTURE=/some/folder` (or add `"capture": "C:\\lh-capture\\run1"` under `"driver_lighthouse"` in `steamvr.vrsettings`) to record the whole session from the start. That recording isn't put in a zip, so send that folder along with SteamVR's `vrserver.txt`. Don't use **Record session** at the same time, as it takes over the recording.

You can also record without SteamVR with `lhcapture` (close SteamVR first). While it's recording, you can type a note and press enter to mark the time, like `left foot jumping`.

## Environment variables
You don't need any of these normally. On Linux, put them in SteamVR's launch options like `LH_LOG_LEVEL=DEBUG %command%`. On Windows, set them as system environment variables and restart Steam.

| Variable | What it does |
|---|---|
| `LH_LOG_LEVEL=DEBUG` | Shows DEBUG logs in SteamVR's logs (`INFO` by default, also `WARN` and `ERR`) |
| `LH_TELEMETRY_PORT=N` | The port openhouse-overlay connects to (36840 by default, `0` turns it off, and the overlay with it) |
| `LH_CAPTURE=DIR` | Records the whole session from the start into a folder |
| `LH_NO_RECENT_CAPTURE=1` | Don't keep the last few minutes of tracking data (**Save last 5 minutes** in the overlay). It uses up to about 100 MB in openhouse's `recordings/recent` folder |
| `LH_NO_POWER_OFF_ON_EXIT=1` | Don't turn off devices when SteamVR exits, overrides SteamVR's setting |
| `LH_STOCK_HMD=1` / `LH_NO_STOCK_HMD=1` | Always/never load SteamVR's display driver for the headset |
| `LH_STOCK_DRIVER=PATH` | Where SteamVR's original driver is, if it's not next to ours |
| `LH_STOCK_ALL_DEVICES=1` | Let SteamVR's driver see every device, not only the headset. Not recommended as it causes issues with tracking |
| `LH_ROOM_MAP=FILE` | Use another room file |
| `LH_STEAM_DB=auto\|-` | Import the base station positions from SteamVR's own room (or `=FILE`); `-` never imports. Under SteamVR it's on with **Use SteamVR's rooms** |
| `LH_HOST_FRAME=steamvr\|openhouse` | `steamvr`: always use SteamVR's own play space (`LH_REFERENCE_DB=FILE` for the room file it uses). `openhouse`: always openhouse's, and SteamVR's room files are left alone |
| `LH_MULTISTATION=on\|off` | Force the lhbs multi-station mode on or off for 1.0 base stations |
| `LH_PREFER_STEAM_CONFIG=1` | Use SteamVR's cached device configs instead of reading them from the devices |
| `LH_STEAM_ROOT`, `LH_STEAM_CONFIG_DIR`, `STEAMVR_PATH` | Where Steam and SteamVR are, if they can't be found |
| `LH_HAND_POSES`, `LH_HAND_ANIMS` | Where the Index hand animation files are, if they can't be found |
| `LH_REPLAY=FILE.lhraw` | Run the driver on a recording instead of your devices |
| `LH_STOCK_FILTER=1` | Turns off openhouse's tracking improvements (only for testing, it isn't the same as SteamVR's own tracking) |
| `LH_EVALUATE_ROOM=1` | Freezes the room (development) |
| `LH_SOLVER_THREADS=N` | Threads for the room solver (4 by default). `1` makes replays come out the same every time (development) |
| `LH_NO_LH2_KEYFRAMES=1` | Turns off the room solver for 2.0 base stations, as in earlier versions (development, for comparisons) |
