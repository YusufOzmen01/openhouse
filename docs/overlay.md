# openhouse-overlay and the apps

[Back to the README](../README.md)

`openhouse-overlay` is the main overlay/manager for openhouse. The installer adds it to SteamVR, so it starts with SteamVR and you'll find an openhouse button in the SteamVR dashboard. Under Monado/WiVRn (or without SteamVR running) you can open it as a normal window, it's in the package's `apps` folder.

- [openhouse-overlay and the apps](#openhouse-overlay-and-the-apps)
  - [Pages](#pages)
    - [Overview](#overview)
    - [Devices](#devices)
    - [Base stations](#base-stations)
      - [Power and channels over Bluetooth](#power-and-channels-over-bluetooth)
    - [Dongles](#dongles)
    - [Room map](#room-map)
    - [Settings](#settings)
    - [Debug](#debug)
    - [About](#about)
  - [Left Panel Buttons](#left-panel-buttons)
  - [Updates and broken installs](#updates-and-broken-installs)
  - [Other apps](#other-apps)

## Pages

### Overview
<img src="../images/overlay-overview.png" alt="Overview" width="720">

A base station is **learning** while openhouse is still working out where it is, **locked** once it's well learned (it then only moves if the base station itself gets bumped), and the **origin** is the one the room is built around.

### Devices
Details for each device: its state, battery, position and speed, and which base stations it sees (with how many sensors and sweeps). You can vibrate a device, power it off or disable it here. A disabled device is ignored by openhouse completely.

Trackers can also be **named** here (for example _Waist_, _Left foot_): **Rename tracker** asks for a name, which openhouse keeps by the tracker's hardware serial so it follows that tracker across reconnects and restarts, and **Clear name** goes back to the default label. In the SteamVR dashboard the name is typed on SteamVR's own keyboard; in the desktop window it's an ordinary text box. SteamVR itself keeps identifying the tracker by its serial.

**Keep when covered** turns the covered hold off for one device (it's greyed out while its group's **Keep covered** setting is off); a device being held shows _Held (covered), N s_ with the seconds it has left. See [Configuration](configuration.md#settingsjson).

The body roles are set on the [Tracker estimation](#tracker-estimation) page.

<img src="../images/overlay-devices.png" alt="Devices" width="720">

### Tracker estimation
Keeps trackers that lose tracking, like when you're under a blanket or lying on them, and moves them with your body. Click **Enable** to turn it on. It tells you what it does first, then walks you through setting your tracker roles and your height.

- **Trackers** shows each connected tracker's role and [assignment source](configuration.md#tracker-roles). Move a tracker to highlight its row. Pick a role to override any source, **No role** to exclude it, or **Automatic** to remove the override.
- **Setup** works without VRChat. Check your height, wear your headset and stand still facing forward with your feet apart. Openhouse looks for about a second of stable tracking within five seconds. Keep trackers visible to the base stations. Use **Detect again** for uncertain matches or after swapping trackers. Manual choices survive a retry.
- **Measure my legs** resolves missing roles before measuring. Stand straight with your waist and both foot trackers visible. **Roles from VRChat** optionally uses confirmed FBT calibration with IK Debug Logging enabled.
- **Body**: which joints have a tracker and what's still missing. A tracker lights up on the body when it moves and turns yellow while it's covered
- **Move covered body**: a covered chest, waist, knee or foot moves with the joint above it
- **Move covered arms**: a covered elbow, wrist tracker or controller moves with the joint above it
- **Keep covered controllers**: controllers are kept the same way
- **Your height**: sizes your neck, shoulders and arms. It's measured when you stand up straight in VR

See [Configuration](configuration.md#settingsjson) for how each one works.

### Base stations
Where each base station is, how well it's placed (uncertainty), its faults and which devices see it.

<img src="../images/overlay-base-stations.png" alt="Base stations" width="720">

#### Power and channels over Bluetooth
openhouse can turn your base stations on and off, and change the channel of 2.0 base stations, with your PC's Bluetooth. This works on Windows and Linux, with or without the overlay open.

- **Manage base stations**: turns it on. openhouse looks for your base stations over Bluetooth and links them to the ones in your room. It only shows up if your PC has a Bluetooth adapter
- **Turn on and off with openhouse**: turns the base stations in your room on when SteamVR or Monado starts and off when it closes. **2.0 stations** picks what 2.0 base stations do when they're off: **Standby** (faster to wake up) or **Off**
- **All on**, **All off**: every base station in your room at once
- **Scan again**: looks for base stations again, for example after plugging a new one in
- Each base station has **On**, **Off** (and **Standby** on 2.0) and, for 2.0 base stations, a **Channel** box

While base stations are waking up, you get a notification (in SteamVR, or on your desktop under Monado). See [Base stations](basestations.md#turning-base-stations-on-and-off) for more detail.

### Dongles
Each dongle, the devices paired to it with their signal and loss, and a button to put a single dongle into pairing mode. Doorman dongles show their slots too, and the **Repeaters** at the top show which repeater helps which dongle and what it's doing (relaying, standby, weak signal). Hover over a repeater or a device for more detail. For more information and per-slot pairing of Doorman dongles, use the [dongle manager](doorman.md#the-dongle-manager).

<img src="../images/overlay-dongles.png" alt="Dongles" width="720">

### Room map
A 3D view of the room, your base stations and your devices, along with how far the room learning is

<img src="../images/overlay-room-map.png" alt="Room map" width="720">

Under Monado/WiVRn you can also set the floor level from here with **Calibrate floor**. Put your controllers on the floor and wait 7 seconds. **This is not needed for SteamVR, Room Setup already does this**

When the view follows SteamVR's Room Setup (under SteamVR, or Monado/WiVRn with its room setup imported), **Level the view** levels it to the gravity openhouse measures right away, instead of gliding there slowly. Useful after a base station was moved or bumped. It can be used once the room is ready.

### Settings

<img src="../images/overlay-settings.png" alt="Settings" width="640">

- **Position / Rotation smoothing**: how long a tracking correction takes to show up, 60 ms by default. Lower means less delay, but small corrections can show up as tiny jumps. 0 turns it off
- **Acceleration prediction**: helps SteamVR predict where your controllers will be during fast motion. On by default
- **Mixed basestations**: using 1.0 and 2.0 base stations in one room. Experimental and off by default, see [Base stations](basestations.md#mixed-10-and-20-base-stations-experimental)
- **Use SteamVR's rooms**: keeps openhouse in step with SteamVR's own room files, so Room Setup isn't asked for on every start. See [Configuration](configuration.md#use-steamvrs-rooms)

They're saved to `settings.json` and apply while you play.

### Debug
Detailed information about the tracking and the driver's log. Mostly useful when something goes wrong.

### About
The overlay's and the driver's versions, and the update check.

## Left Panel Buttons
- **Save last 5 minutes**: saves a bug report with the last 5 minutes of tracking data, which openhouse always keeps. Use it right after something goes wrong. It says **Saving recording...** until the report is saved
- **Record session**: records a session for a bug report. See [Reporting a bug](../README.md#reporting-a-bug)
- **Reset room**: forgets the learned room and starts learning it again (you need to do Room Setup again if you've done it)
- **Copy vrserver logs** (on Overview): copies SteamVR's `vrserver.txt` to your clipboard, so you can paste it into a bug report or a message

## Updates and broken installs
When a new version is out, a popup shows up once when the overlay starts, and an "available" note with **Update** and **Ignore** stays at the top left. Update opens the changelog and installs the new version (SteamVR is closed while it installs).

<img src="../images/overlay-update.png" alt="An update in the overlay" width="720">

When a SteamVR update replaced openhouse's driver, a red bar on top of every page offers **Fix**, **Uninstall openhouse** and **Ignore**, see [When a SteamVR update replaces openhouse](../README.md#when-a-steamvr-update-replaces-openhouse).

<img src="../images/overlay-broken.png" alt="A SteamVR update replaced openhouse" width="720">

## Other apps
These are in the package's `apps` folder too.

- **`doorman-dongle-manager`** manages Doorman dongles: pairing, slots, radio statistics, channels, repeaters and firmware. See [Doorman](doorman.md#the-dongle-manager)
- **`openhouse-updater`** updates Doorman dongles, their devices and their repeaters. See [Updating](doorman.md#updating)
- **`openhouse-basestations`** is what talks to your base stations over Bluetooth. openhouse starts it by itself, you don't need to open it
- **`openhouse-viewer`** shows the running driver's status and log in a window
- **`lhviz`** is a 3D viewer that runs its own tracking without SteamVR, mostly for development or testing. Needs `glfw` on Linux
- **`lhcapture`** and **`lhtool`** are command line tools for recordings, see [Development](development.md#tools)
