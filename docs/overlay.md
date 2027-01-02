# openhouse-overlay and the apps

[Back to the README](../README.md)

`openhouse-overlay` is the main overlay/manager for openhouse. It starts with SteamVR and you can open it with the openhouse button on the SteamVR dashboard. If you're on Monado/WiVRn or SteamVR isn't running, you can open it as a normal window from the package's `apps` folder

- [openhouse-overlay and the apps](#openhouse-overlay-and-the-apps)
  - [Pages](#pages)
    - [Overview](#overview)
    - [Devices](#devices)
    - [Tracker estimation](#tracker-estimation)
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

This page shows all of your devices and base stations. Base stations can be in one of these states
- **Learning** means that openhouse is still figuring out where the base station is
- **Locked** means that it's learned well. It only gets moved if you bump or move the base station
- **Origin** is the base station the room is built around

### Devices
Shows the details of each device, like its battery, position, speed and which base stations it sees. You can vibrate a device, turn it off or disable it here. If you disable a device, openhouse will ignore it completely. If your device has a broken IMU, you can use **Disable IMU** to track it with only the light sensors

You can also name your trackers with **Rename tracker** (like _Waist_ or _Left foot_). openhouse remembers the name even after you restart it. **Clear name** removes it. The name only shows up on openhouse, SteamVR will still show the serial of the tracker

**Keep when covered** controls the hold for one device. The option is greyed out while its group's **Keep covered** setting is off. A held device shows _Estimated (covered)_ until tracking returns or the device disconnects. See [Configuration](configuration.md#settingsjson).

You can set the body roles on the [Tracker estimation](#tracker-estimation) page

<img src="../images/overlay-devices.png" alt="Devices" width="720">

### Tracker estimation
Keeps your trackers when they lose tracking (like when you're under a blanket or lying on them) and moves them with your body. Click **Enable** to turn it on. It will walk you through setting your tracker roles and your height

<img src="../images/overlay-estimation.png" alt="Tracker estimation" width="720">

Keep in mind that this is only an estimation, so your trackers will drift more the longer they're covered. They will go back to their correct place once the base stations see them again

- **Trackers** shows each connected tracker's role and [assignment source](configuration.md#tracker-roles). Move a tracker to highlight its row. Pick a role to override any source, **No role** to exclude it, or **Automatic** to remove the override.
- **Setup** works without VRChat. Check your height, wear your headset and stand still facing forward with your feet apart. Openhouse looks for about a second of stable tracking within five seconds. Keep trackers visible to the base stations. Use **Detect again** for uncertain matches or after swapping trackers. Manual choices survive a retry. If a retry cannot confirm a detected role, the tracker keeps it and the overlay shows that some roles are uncertain. A new match, an override, **No role**, disabling the tracker or disconnecting it clears the old guess.
- **Measure my legs** resolves missing roles before measuring. Stand straight with your waist and both foot trackers visible. **Roles from VRChat** optionally uses confirmed FBT calibration with IK Debug Logging enabled.

- **Body** shows which parts of your body have a tracker and what's still missing. Trackers light up here when you move them, and turn yellow while they're covered
- **Move covered body** moves a covered chest, waist, knee or foot tracker with the rest of your body
- **Move covered arms** does the same for elbow and wrist trackers, and controllers
- **Keep covered controllers** keeps your controllers when they're covered too
- **Roles from VRChat** uses your confirmed calibration for roles, height and leg measurement. Enable **Settings > Tracking & IK > IK Debug Logging** in VRChat. If nothing happens, restart VRChat and calibrate again
- **Your height** is used for estimating your neck, shoulders and arms. It's measured when you stand up straight in VR
- **Run the setup again** starts the setup from the beginning

To read about how each one works, see [Configuration](configuration.md#settingsjson)

### Base stations
Shows where each base station is, how accurate its position is, if it has any faults and which devices see it

<img src="../images/overlay-base-stations.png" alt="Base stations" width="720">

#### Power and channels over Bluetooth
openhouse can turn your base stations on and off and change the channels of your 2.0 base stations using your PC's Bluetooth! This works on both Windows and Linux, and you don't need to keep the overlay open

- **Manage base stations** enables this. openhouse will look for your base stations over Bluetooth and match them with the ones in your room. You'll only see this if your PC has a Bluetooth adapter
- **Turn on and off with openhouse** turns your base stations on when SteamVR or Monado starts and off when it closes. You can pick what your 2.0 base stations do with **2.0 stations**. **Standby** makes them wake up faster, and **Off** turns them off completely
- **All on** and **All off** turn all of the base stations in your room on or off
- **Scan again** looks for your base stations again. Use this if you plugged in a new one
- You can also turn each base station on and off on its own, and change its **Channel** if it's a 2.0 one

You'll get a notification while your base stations are waking up. See [Base stations](basestations.md#turning-base-stations-on-and-off) for more detail

### Dongles
Shows your dongles and the devices paired to them, along with their signal and loss. You can also put a dongle into pairing mode here. If you have repeaters, you can see which dongle they're helping and what they're doing at the top. Hover over a repeater or a device to see more detail. If you want to manage your Doorman dongles, use the [dongle manager](doorman.md#the-dongle-manager)

<img src="../images/overlay-dongles.png" alt="Dongles" width="720">

### Room map
Shows your room, base stations and devices in 3D, along with the progress of learning the room

<img src="../images/overlay-room-map.png" alt="Room map" width="720">

On Monado/WiVRn, you can also set the floor level with **Calibrate floor**. Put your controllers on the floor and wait for 7 seconds. **You don't need this on SteamVR as Room Setup already does it**

If your floor looks tilted, you can use **Level the view** to fix it right away. This is useful after you move or bump a base station. You can use it once the room is learned (and on Monado/WiVRn, only if you're using SteamVR's Room Setup)

### Settings

<img src="../images/overlay-settings.png" alt="Settings" width="720">

- **Position / Rotation smoothing** smooths out the tracking corrections. It's 60 ms by default. Lowering it reduces the delay, but you might see tiny jumps. 0 turns it off
- **Acceleration prediction** helps SteamVR guess where your controllers will be when you're moving fast. On by default
- **Hide lost controllers and trackers** hides a device when it loses tracking. If you turn it off, the device stays where it was last seen. On by default. You can use **Hide after** to wait a bit before hiding it, so it doesn't blink when it loses tracking for a moment
- **Show repeaters in SteamVR** shows your Doorman repeaters on SteamVR's device list. You need to restart SteamVR after changing it
- **Experimental Index finger tracking** makes your fingers smoother on Index controllers and lets them spread apart. Off by default
- **Mixed basestations** lets you use 1.0 and 2.0 base stations in the same room. This is experimental and off by default, see [Base stations](basestations.md#mixed-10-and-20-base-stations-experimental)
- **Use SteamVR's rooms** uses the rooms you already have on SteamVR, so it doesn't ask you to do Room Setup every time. You need to restart SteamVR after changing it. See [Configuration](configuration.md#use-steamvrs-rooms)
- **Disable openhouse updates** stops openhouse from checking for new versions

These are saved to `settings.json`. All of them apply right away except for the ones that need a SteamVR restart

### Debug
Shows detailed information about the tracking along with the driver's log. It's mostly useful when something goes wrong

### About
Shows the versions of the overlay and the driver, and checks for updates

## Left Panel Buttons
- **Save last 5 minutes** saves a bug report with the last 5 minutes of tracking data. openhouse always keeps this, so click it right after something goes wrong. It will say **Saving recording...** until it's saved
- **Record session** records a session for a bug report. See [Reporting a bug](../README.md#reporting-a-bug)
- **Reset room** deletes the learned room and starts learning it again (you need to do Room Setup again if you've done it)

There are also two buttons that are not on the left panel
- **Open openhouse installer** (at the bottom right) opens the installer so you can flash or update your devices
- **Copy vrserver logs** (on the Overview page) copies SteamVR's `vrserver.txt` to your clipboard, so you can paste it into a bug report or a message

When you save the last five minutes or stop recording, the report's `info.txt` captures **Tracker assignments** at that moment. It lists each connected, enabled tracker by serial number, including covered trackers, and shows the role, source and detection status. **Unassigned** means no role was found, **No role** means you excluded it, and **Conflict** names the tracker that won a duplicate role. The standalone viewer uses the latest driver data for the same section and flags missing or stale data.

## Updates and broken installs
When a new version is out, you'll see a popup when the overlay starts. If you don't update, it stays at the top left with **Update** and **Ignore** buttons. **Update** opens the changelog and installs the new version (SteamVR gets closed while it installs)

<img src="../images/overlay-update.png" alt="An update in the overlay" width="720">

If a SteamVR update replaces openhouse's driver, you'll see a red bar at the top with **Fix**, **Uninstall openhouse** and **Ignore** buttons. See [When a SteamVR update replaces openhouse](../README.md#when-a-steamvr-update-replaces-openhouse)

<img src="../images/overlay-broken.png" alt="A SteamVR update replaced openhouse" width="720">

## Other apps
These are also in the package's `apps` folder

- **`doorman-dongle-manager`** manages your Doorman dongles. See [Doorman](doorman.md#the-dongle-manager)
- **`openhouse-updater`** updates your Doorman dongles, devices and repeaters. See [Updating](doorman.md#updating)
- **`openhouse-basestations`** talks to your base stations over Bluetooth. openhouse starts it when it needs to, so you don't need to open it
- **`openhouse-viewer`** shows the status and the log of the driver in a window
- **`lhviz`** is a 3D viewer that does its own tracking without SteamVR. It's mostly for development and testing. It needs `glfw` on Linux
- **`lhcapture`** and **`lhtool`** are command line tools for recordings. See [Development](development.md#tools)
