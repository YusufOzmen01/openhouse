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
      - [Finger Tracking](#finger-tracking)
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

- **Trackers**: your connected trackers. Move one and it lights up in the list, so you know which one it is. Pick its role (chest, waist, an elbow, hand, knee or foot) next to it. Roles are saved by the tracker's serial in `tracker_roles.json`, so they follow the tracker when you swap them and they work on SteamVR, Monado and WiVRn. A role another connected tracker has is greyed out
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

#### Finger Tracking

Under **Settings → Index controllers**, open **Finger Tracking** and enable experimental tracking. The hands show the free-hand skeleton sent to SteamVR. Games may adapt that pose to their avatars. The controller senses how close your fingers are. Sideways spread is an estimate.

1. Check the hand and serial. Choose **Calibrate** or **Recalibrate**. Use the other controller or a keyboard for the controls. Fit the strap securely, tap each finger in turn, then hold naturally. The preparation readings can help distinguish a missed reference pose from a restricted sensor range; they never set the calibration endpoints.
2. Wrap your fingers lightly around the controller. Avoid pulling the trigger or squeezing. The four meters show raw proximity. Rest helps check the fit and does not force a half-closed pose.
3. Open and relax your hand with the strap supporting the controller. Lift all four fingers clear of the grip and trigger. This measured open hold is the starting position for finger verification.
4. Relax your hand open, curl the highlighted finger naturally, then extend it and relax again. One verified excursion and return per finger is enough. The guide checks a stable, meaningful movement and return, not perfect isolation. The reference mapping remains unchanged. If a stable index return reveals a substantially lower open floor, the guide asks to remeasure the open reference rather than silently delaying the early splay cue. Neighbouring fingers can move naturally; a whole-fist curl does not identify a single finger.
5. Select **Preview** to try the mapping. Compatible games see this temporary change. **Save** stores it for this controller. **Cancel**, leaving the page, losing the connection or turning tracking off restores the last saved mapping. **Start over** discards the draft. **Reset** removes only the confirmed controller's saved profile.

Verification starts collecting as soon as the movement cue appears and waits for a stable window. A previously confirmed relaxed pose serves as the baseline; if a new baseline is needed, it must be confirmed by distinct stable readings. Transient pressure or trigger travel clears the verification window. If too few distinct readings arrive, choose **Retry** and repeat the highlighted movement; previously verified movements are retained. The progress animation shows collection rather than time until a failure. If a finger has too little range, adjust the strap and start over. Recalibrate after changing the fit. A dim hand means the frame is older than 250 ms. Check the controller connection and SteamVR hand assets if the skeleton is unavailable. For a file error, back up `index_fingers.json`, check file permissions and restore a valid version before restarting the driver.

If the receiver cannot confirm the controller’s identity, buttons can still work while the hand preview and calibration controls are unavailable. Turn the controller off and back on to reconnect it. Check the serial before starting calibration.

**Advanced sensor overrides** (per controller): leave these off unless a sensor is faulty. Ignore index proximity uses binary index curl (touch or pull); it also disables the proximity-based splay cue, while retaining trigger travel and contact. Ignore trigger, thumbstick or trackpad touch substitutes pull/click or click for the corresponding touch sensor; this deliberately affects the touch action and the hand, but not analog values or clicks. A custom thumb pose deadzone only affects the skeletal thumb, not joystick actions. Apply saves the overrides independently of calibration. Reset calibration keeps them; restore defaults in the Advanced section to remove them. They are inactive with experimental tracking off. The calibration guide still verifies all four raw finger channels; a broken proximity channel may prevent calibration, but the overrides do not require a saved calibration.

Use matching driver and overlay builds for this calibration guide. Older versions can still display live tracking and use saved profiles, but the new workflow requires a matching guide.

After connecting or reconnecting, press the trigger until it clicks and release it fully before calibrating. This confirms both trigger travel and click state. If the guide prompts you during setup, repeat this before choosing **Retry**.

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


### Live touch map (Index controllers)
Optional **Show live touch map** displays Godzilla's normalized 42-channel electrode layout (#297) inside the existing Advanced sensor overrides dropdown for each hand. Only one hand can stream at a time. The setting is off on a fresh install and remembered by the overlay. Only while the Fingers page and that dropdown are open and visible, a temporary lease requests normalized debug output through feature 0x21; it pauses during calibration. Closing, hiding, switching hands or unchecking stops the stream and discards the sample. A disconnected overlay's lease expires after 3.5 seconds, followed by stream shutdown. Only normalized mode is requested; the compatible parser accepts the original console headers. No raw ADC modes, firmware writes, profile changes or recordings are added. Live acquisition has extra USB/radio and CPU cost only when enabled; the shutdown handshake may take a short time. Actual device support and successful stop on hardware must be verified.

The original Biomech4 splay uses direct processed index proximity and fixed biomechanical curl inputs, independent of stored curl calibration. The one-cycle calibration and saved profiles continue to set joint curl.
