# Configuration

[Back to the README](../README.md)

- [Configuration](#configuration)
  - [Files](#files)
  - [settings.json](#settingsjson)
  - [Tracker estimation](#tracker-estimation)
  - [Tracker roles](#tracker-roles)
  - [Use SteamVR's rooms](#use-steamvrs-rooms)
  - [Devices at startup (preinit)](#devices-at-startup-preinit)
  - [Recording from the start](#recording-from-the-start)
  - [Environment variables](#environment-variables)

## Files
Settings are in `~/.config/lh/` on Linux and `%APPDATA%\lh\` on Windows.

| File | What it is |
|---|---|
| `roommap.json` | The learned room. Delete it to learn the room from scratch. You can do this while openhouse is running too (it's the same as **Reset room** in openhouse-overlay) |
| `hostframe.json` | Where your play area is. Delete it to set it again |
| `lastroom.json` | The last room you were in, so SteamVR starts in it |
| `settings.json` | The settings of openhouse, see below |
| `tracker_roles.json` | Manual overrides by tracker serial, see [tracker roles](#tracker-roles) |
| `language.txt` | The language of the apps (`en`, `tr`, `ja`, `zh-Hans`, `ru`, `ko`). Delete it to go back to your system's language |
| `preinit/` | Device configs for Monado, see [preinit](#devices-at-startup-preinit) |

If you've changed openhouse's settings from SteamVR's settings in an older version, they get moved to `settings.json` when you start the new version for the first time

## settings.json
You can change most of these from openhouse-overlay, but you can also edit the file yourself. The smoothing, prediction, hiding lost devices, Index finger tracking, tracker estimation and mixed base station settings apply within a second. You need to restart SteamVR/Monado for `slideCoveredDevices`, `holdCoveredExcept` and the rest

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
  "hideLostDevices": true,
  "lostGraceMs": 0,
  "experimentalIndexFingers": false,
  "showRepeatersInSteamVR": true,
  "ignoreUpdates": false,
  "baseStations": { "manage": true, "autoPower": true, "sleep": "standby" },
  "mixedLight": { "enabled": true, "controllers": true, "trackers": true, "scout": true, "rotorReference": true, "preferLh2": false }
}
```

| Key | What it does |
|---|---|
| `roles` | Changes the role of a device to `left_hand`, `right_hand` or `generic_tracker`. For example, you can use this to put a Vive controller on your hip as a tracker |
| `controllers` | Which controller is left and which is right |
| `disabledDevices` | openhouse completely ignores these devices |
| `disableImuDevices` | Tracks these devices without using their IMU (useful if a device has a broken or noisy IMU) |
| `positionSmoothingMs`, `rotationSmoothingMs` | Smooths out the tracking corrections. It's 60 ms by default. Lowering it reduces the delay, but you might see tiny jumps. 0 turns it off |
| `hideLostDevices` | Hides a controller or tracker when it loses tracking (SteamVR only). If you turn it off, the device stays where it was last seen. On by default |
| `lostGraceMs` | **Hide after** in openhouse-overlay. How long to wait before hiding a lost device (0 to 500 ms), so it doesn't blink when it loses tracking for a moment. It's 0 by default, and 150 is enough for most cases |
| `experimentalIndexFingers` | Makes your fingers smoother on Index controllers and lets them spread apart. Off by default |
| `predictWithAcceleration` | Helps SteamVR guess where your controllers will be when you're moving fast. On by default |
| `holdCoveredTrackers`, `holdCoveredControllers` | Keeps your trackers or controllers when they're covered, see [Tracker estimation](#tracker-estimation). Off by default |
| `moveCoveredBody`, `moveCoveredArms` | Moves covered devices with the rest of your body, see [Tracker estimation](#tracker-estimation). Off by default |
| `bodyHeightCm` | **Your height** in openhouse-overlay (120 to 220 cm). See [Tracker estimation](#tracker-estimation) for how openhouse chooses your height |
| `holdCoveredExcept` | The devices you turned **Keep when covered** off for in openhouse-overlay. These will disappear when they're covered, even if tracker estimation is on |
| `vrchatCalibration` | **Roles from VRChat** in openhouse-overlay. If you don't set it, it's on when VRChat's logs are found |
| `slideCoveredDevices` | Experimental and not in the overlay. Lets the covered devices on this list slide a little (30 cm at most at a time) with their accelerometer after staying still for a while, if they have nothing else to move with. Empty by default |
| `useSteamVRRooms` | Uses the rooms you already have on SteamVR, see [below](#use-steamvrs-rooms). On by default |
| `showRepeatersInSteamVR` | Shows your Doorman repeaters on SteamVR's device list. On by default |
| `ignoreUpdates` | **Disable openhouse updates** in openhouse-overlay. Stops checking for new openhouse versions. Doorman dongles and devices still get updated as they have to match the driver. Off by default |
| `baseStations` | Turning your base stations on and off over Bluetooth. `manage` enables it, `autoPower` turns them on and off with SteamVR/Monado, `sleep` is what your 2.0 base stations do when they're off (`standby` or `off`) and `noAutoOn` is the list of base stations that don't turn on automatically. See [Base stations](basestations.md#turning-base-stations-on-and-off) |
| `mixedLight` | Using 1.0 and 2.0 base stations together. You can just set it to `true` to turn it on. Off by default, see [Base stations](basestations.md#mixed-10-and-20-base-stations-experimental) |

## Tracker estimation
You can turn all of these on from the overlay's [Tracker estimation](overlay.md#tracker-estimation) page

**Keeping covered devices** (`holdCoveredTrackers` and `holdCoveredControllers`)
- A covered device stays instead of disappearing, and keeps turning with you for as long as it's connected
- It can follow small movements, but it can't follow you if you keep moving

**Move covered body** (`moveCoveredBody`)
- Your chest moves with your head, your waist with your chest, your knees with your waist and your feet with your knees
- If you don't have knee trackers, your knees get estimated from your waist and feet
- If a tracker has nothing to move with, it stays in place and only turns
- It needs `holdCoveredTrackers` to be on

**Move covered arms** (`moveCoveredArms`)
- Your elbow trackers move with your shoulders, and your wrist trackers and controllers move with your elbow trackers
- If you don't have elbow trackers, your controllers still work but your wrist trackers will only stay in place
- Elbow and wrist trackers need `holdCoveredTrackers`, and controllers need `holdCoveredControllers`

If your headset isn't lighthouse tracked, the chest and arms only work on SteamVR

**Your height and legs**
- With **Roles from VRChat** on, a valid height from VRChat takes priority. Otherwise openhouse uses your saved height, then the height measured standing in SteamVR this session, then 175 cm
- Your legs get measured when you stand still and straight for 2 seconds with your waist and both feet visible
- **Measure my legs** and a confirmed VRChat calibration wait up to five seconds for waist and foot assignments, then up to five seconds for all three trackers to be visible and still. The button requires half a second of stillness. VRChat allows slight movement. If measurement fails, stand straight and try again
- The measurement survives a temporary disconnect. It clears when a different tracker takes the waist or either foot, or when the driver stops

**Roles from VRChat** (`vrchatCalibration`)
- When you confirm a full-body calibration, openhouse can use the waist, chest, feet, knees and elbows, your real height setting and the calibration pose for leg measurement
- These are only used for that session, so the roles you set yourself don't change
- Enable **Settings > Tracking & IK > IK Debug Logging** in VRChat

## Tracker roles
For each connected tracker, openhouse uses the first available assignment in this order.

1. A manual override in `tracker_roles.json`
2. The latest confirmed VRChat calibration this session, if enabled
3. SteamVR's **Manage Trackers** assignment, refreshed every second under SteamVR
4. Standable's saved `saves/dm_devices.json` profile, checked at startup and in the background even if Standable is closed
5. A standing pose detected this session

SteamVR wrist and ankle assignments map to hands and feet. Standable upper arm and forearm assignments map to the elbow on that side (3.1.0 Beta 3). Unknown roles are ignored. Openhouse picks up a new or changed Standable profile without a restart. It keeps the last readable assignments through a failed read and drops them if the file is missing on checks at least a second apart.

If two trackers claim the same role, the higher source in this list wins. For equal sources the connected owner keeps the role, with the lower serial winning a simultaneous tie. The overlay identifies the owner and leaves the other tracker without a role.

Only manual choices are saved. Existing entries such as `{"LHR-XXXXXXXX": "left foot"}` work on SteamVR, Monado and WiVRn. Valid names are `chest`, `waist`, `left elbow`, `right elbow`, `left hand`, `right hand`, `left knee`, `right knee`, `left foot` and `right foot`. **No role** stores `none` to exclude a tracker. **Automatic** removes its override.

## Use SteamVR's rooms
`useSteamVRRooms` (**Use SteamVR's rooms** in openhouse-overlay) makes openhouse use SteamVR's own room files, so you don't have to do Room Setup every time you start it. This is only for SteamVR

- If you've already done Room Setup with SteamVR's own driver, openhouse uses that room with its play area and floor height
- If you haven't, openhouse adds its own room to SteamVR's `lighthousedb.json`. That way, you only do Room Setup once, and other apps that read SteamVR's room can see your base stations too. The original file is kept as `lighthousedb.json.openhouse-backup`
- The rooms you already have on SteamVR never get changed

If you want to keep openhouse's room completely separate from SteamVR's, turn this off and restart SteamVR

## Devices at startup (preinit)
Monado only takes devices at startup, so normally you have to turn on all of your devices before starting it. With preinit, you can avoid that. openhouse adds the devices in the `preinit/` folder (`<serial>.json`) when it starts, so Monado sees them as connected. They start tracking once you turn them on, and you can turn them off and on normally after that

To set it up, close SteamVR/Monado, turn on all of your devices and run `lhtool configs ~/.config/lh/preinit`. If the config of a device changes later, openhouse updates the file for you

## Recording from the start
If a problem happens right when SteamVR starts, you can't click **Record session** in time. For this, you can record the whole session from the start by setting `LH_CAPTURE=/some/folder`, or by adding `"capture": "C:\\lh-capture\\run1"` under `"driver_lighthouse"` in `steamvr.vrsettings`. This one doesn't get put into a zip, so send me that folder along with SteamVR's `vrserver.txt`. Don't use **Record session** at the same time, as it takes over the recording

You can also record without SteamVR by using `lhcapture` (close SteamVR first). You can type a note and press enter while it's recording to mark that moment, like `left foot jumping`

## Environment variables
Normally, you don't need any of these. On Linux, put them in SteamVR's launch options like `LH_LOG_LEVEL=DEBUG %command%`. On Windows, set them as system environment variables and restart Steam

| Variable | What it does |
|---|---|
| `LH_LOG_LEVEL=DEBUG` | Shows DEBUG logs in SteamVR's logs (`INFO` by default, also `WARN` and `ERR`) |
| `LH_TELEMETRY_PORT=N` | The port openhouse-overlay connects to. It's 36840 by default, and `0` turns it off (the overlay won't work then) |
| `LH_CAPTURE=DIR` | Records the whole session from the start into a folder |
| `LH_NO_RECENT_CAPTURE=1` | Don't keep the last few minutes of tracking data (**Save last 5 minutes** in the overlay). Recent history stays in memory. Saving a report or recording writes a file to `recordings` |
| `LH_NO_POWER_OFF_ON_EXIT=1` | Don't turn off devices when SteamVR closes. Overrides SteamVR's own setting |
| `LH_NO_AUTO_RADIO_UPDATE=1` | Don't update devices automatically when their Doorman firmware is too old for this openhouse version |
| `LH_NO_UPDATER_WINDOW=1` | Don't open `openhouse-updater` automatically. You'll need to open it yourself to update your dongles and repeaters |
| `LH_STOCK_HMD=1` / `LH_NO_STOCK_HMD=1` | Always/never load SteamVR's display driver for the headset |
| `LH_STOCK_DRIVER=PATH` | Where SteamVR's original driver is, if it's not next to ours |
| `LH_STOCK_ALL_DEVICES=1` | Let SteamVR's driver see every device instead of only the headset. Not recommended as it causes issues with tracking |
| `LH_ROOM_MAP=FILE` | Use another room file |
| `LH_STEAM_DB=auto\|-` | `auto` imports the base station positions from SteamVR's own room, and `-` never imports them. You can also give it a file with `=FILE`. On SteamVR, it's on with **Use SteamVR's rooms** |
| `LH_HOST_FRAME=steamvr\|openhouse` | `steamvr` always uses SteamVR's own play space (you can pick the room file with `LH_REFERENCE_DB=FILE`). `openhouse` always uses its own and doesn't touch SteamVR's room files |
| `LH_MULTISTATION=on\|off` | Force the lhbs multi-station mode on or off for 1.0 base stations |
| `LH_PREFER_STEAM_CONFIG=1` | Use SteamVR's cached device configs instead of reading them from the devices |
| `LH_STEAM_ROOT`, `LH_STEAM_CONFIG_DIR`, `STEAMVR_PATH` | Where Steam and SteamVR are, if they can't be found |
| `LH_HAND_POSES`, `LH_HAND_ANIMS` | Where the Index hand animation files are, if they can't be found |
| `LH_REPLAY=FILE.lhraw` | Run the driver on a recording instead of your devices |
| `LH_STOCK_FILTER=1` | Turns off openhouse's tracking improvements. This is only for testing and it's not the same as SteamVR's own tracking |
| `LH_EVALUATE_ROOM=1` | Freezes the room (for development) |
| `LH_SOLVER_THREADS=N` | How many threads the room solver uses (4 by default). Set it to `1` to get the same result every time you replay a recording (for development) |
| `LH_NO_LH2_KEYFRAMES=1` | Turns off the room solver for 2.0 base stations like in earlier versions (for development) |
