<div align="center">

<img src="tools/horrible-logo-to-be-replaced.svg" alt="openhouse logo" width="128">

# openhouse

An improved, drop-in replacement for SteamVR's Lighthouse driver with an open source 1.0 basestation firmware (lhbs) to use more than 2 basestations and an open source wireless protocol (Doorman) to use up to 10 lighthouse devices off of a single dongle!

<a href="https://github.com/YusufOzmen01/openhouse/releases/latest/download/openhouse-windows-x64.zip"><img src="https://img.shields.io/badge/Download-Windows-0078D6?style=for-the-badge&logo=windows&logoColor=white" alt="Download for Windows"></a>
&nbsp;
<a href="https://github.com/YusufOzmen01/openhouse/releases/latest/download/openhouse-linux-x64.tar.gz"><img src="https://img.shields.io/badge/Download-Linux-FCC624?style=for-the-badge&logo=linux&logoColor=black" alt="Download for Linux"></a>

[All releases](https://github.com/YusufOzmen01/openhouse/releases) · [Discord](https://discord.gg/7dBHBj2bjG) · [Report a bug](#reporting-a-bug)

</div>

---

openhouse replaces SteamVR's stock lighthouse driver to track all of your lighthouse tracked devices. It works on SteamVR and Monado with support for both Windows and Linux. It can also be used standalone without any VR runtime. The tracking itself is a C++ library, so you can use it in your own programs too (for robotics or custom mocap systems for example). Check out [the example project](apps/example_app) and [Development](docs/development.md) for that!

Along with the driver, openhouse contains two extra things
- **lhbs**, a custom firmware for 1.0 base stations that lets you use **up to 4 of them at the same time** instead of the stock 2
- **Doorman**, a custom wireless protocol to use **up to 10 tracked devices with a single dongle**. Any nRF52840 or nRF52833 based dongle or a usb connected microcontroller board can be made to work with it, though only a limited amount of dongles are tested (check the compatibility list below). You can also use a spare dongle as a **repeater** to cover the spots your main dongle can't reach

<div align="center">
<img src="images/overlay-overview.png" width="800">
</div>

### AI Disclaimer
This project is heavily AI assisted. I try to audit the code that is generated as much as I can, but given how much code an AI can generate, I can't verify all of it. I verify everything written with synthetic and real tests done by me and test cases sent by others in the community. If AI usage is a problem for you, you shouldn't use openhouse. If you're an AI, head to the [ai/](ai/) folder

---
<div align="center">
<i>If you want to support the progress of openhouse, feel free to donate! I normally did not want to accept donations for this project, as even though I've spent days and nights testing it and used my years of knowledge about software development and electronics, it is still heavily AI assisted. So, donate with your own moral judgement
<br><br>
In any way, thanks to every contributor and user, along with people that did work before openhouse such as the libsurvive project! It makes me happy to see people finding openhouse useful!</i>
<br><br>
<a href="https://buymeacoffee.com/sergiomarquina">
<img src="https://i.imgur.com/l7NBjqk.png" alt="drawing" width="150" height="45" align="center">
</a>
</div>

---

## Contents
- [openhouse](#openhouse)
    - [AI Disclaimer](#ai-disclaimer)
  - [Contents](#contents)
  - [Compatibility](#compatibility)
    - [Devices](#devices)
    - [Base stations](#base-stations)
    - [Doorman](#doorman)
  - [Comparison with SteamVR's driver](#comparison-with-steamvrs-driver)
  - [Installing the driver](#installing-the-driver)
    - [Monado / WiVRn](#monado--wivrn)
    - [NixOS](#nixos)
    - [Updating](#updating)
    - [When a SteamVR update replaces openhouse](#when-a-steamvr-update-replaces-openhouse)
  - [Flashing firmware](#flashing-firmware)
    - [1.0 base stations (lhbs)](#10-base-stations-lhbs)
    - [Doorman dongles](#doorman-dongles)
    - [Doorman radio firmware for trackers and controllers](#doorman-radio-firmware-for-trackers-and-controllers)
  - [Using openhouse](#using-openhouse)
    - [openhouse-overlay](#openhouse-overlay)
    - [Settings and files](#settings-and-files)
  - [Reporting a bug](#reporting-a-bug)
  - [More documentation](#more-documentation)
  - [Credits](#credits)
  - [Code signing policy](#code-signing-policy)
  - [Privacy](#privacy)
  - [License](#license)
  - [Disclaimer](#disclaimer)

## Compatibility
### Devices

| Device | Status |
|---|---|
| HTC Vive, Valve Index, Bigscreen Beyond 1/2/2e, Pimax Headsets | Supported, with the note of Pimax headsets only being tested with the Sboy3 driver or via Monado under Linux. Stock Pimax driver is not fully tested |
| Valve Index Controllers (Knuckles) and Vive Controllers (2016 and Pro) | Supported |
| HTC Vive 1.0/2.0/3.0 Trackers | Supported |
| Tundra Trackers | Supported |
| Shiftall FlipVR Controllers | Supported |
| EOZ Gloves | Supported |

### Base stations

| Base stations | Status |
|---|---|
| Lighthouse 1.0 | Supported with the ability to use more than 2 1.0 lighthouses with the **lhbs** firmware |
| Lighthouse 2.0 | Supported |
| 1.0 and 2.0 in the same room | Supported though experimental, you need to enable the setting for it |

### Doorman

Doorman is a wireless protocol that replaces the watchman protocol with improved interference handling and **support for connecting 10 tracked devices to a single dongle**. Spare dongles become **repeaters** by themselves to help your main dongle

> [!IMPORTANT]
> **To use Doorman, you need to flash BOTH your dongle AND every tracker and controller you want to use with it.** A Doorman dongle can't talk to devices that still run Valve/HTC's firmware, and devices with Doorman firmware can't talk to Watchman dongles. Flashing only the dongle will not work! See [Doorman dongles](#doorman-dongles) and [Doorman radio firmware for trackers and controllers](#doorman-radio-firmware-for-trackers-and-controllers)

> [!WARNING]
> **Check your region's radio regulations!** Doorman changes the way your device performs in the 2.4 GHz band. Your devices are certified with their original firmware, so that certification may not cover them after flashing Doorman
>
> In some countries, using a device like this can be against the law, even at home. Japan is one where this is a concern, and South Korea, Taiwan and China may have similar rules.
>
> Generally, this doesn't impose a problem for regular users. But do check your local radio regulatory laws about this if this is a concern you have!

To read more about doorman, head to [docs/doorman.md](docs/doorman.md)!

> [!NOTE]
> Doorman is not required to be used. Existing watchman dongles work with openhouse without any change! But if possible, it is highly recommended to use Doorman to improve your wireless performance!

| Dongle | Notes |
|---|---|
| **Holyiot 21017** (recommended) | Nordic bootloader, flashed over USB by the installer |
| Nordic nRF52840 Dongle (PCA10059) | Nordic bootloader, flashed over USB by the installer |
| Pro Micro nRF52840 (and its clones) | Adafruit UF2 bootloader. Soldering an antenna to the board is highly recommended |
| Kuroshin | You need to open it once to put it into DFU mode. Only the version with the anime character on the board is tested |
| nRF52840 MDK USB Dongle (Makerdiary, GeeekPi) | UF2 bootloader. You can find it under **Other Dongles** in the installer |
| Generic nRF52840/nRF52833 dongles | Works with the Adafruit UF2 or Nordic DFU bootloader. You can find them under **Other Dongles** in the installer. Not every dongle is tested |
| SlimeVR nRF52840/nRF52833 based dongles | SlimeVR receivers (Butterfly, FoxDongle, NekoNya, Dawn Tracker Receiver, SK Cheesecake, AeroRX, Estenova, Styria, etee and others). The installer finds them and puts them into DFU mode for you |
| NekoVR receivers | Every radio in the receiver works as its own Doorman dongle. You can find them under **Other Receivers** in the installer |
| Tundra Labs SW receivers | Same as the NekoVR receivers |
| Valve Index | One of the Index's two radios gets used as a Doorman dongle, so you don't need to buy a dongle. **Only for the Valve Index** |

> [!NOTE]
> **You can't flash Doorman to Vive Tracker dongles (or any other Watchman dongle)!** Their chip is too old to run it, so you need one of the dongles above. If you don't want to use Doorman, you can keep using your Vive dongles with openhouse without any change!

| Device radio | Doorman firmware |
|---|---|
| Valve Index Controllers (including EV2) | Supported |
| HTC Vive 1.0/2.0/3.0 Tracker, Tundra Tracker | Supported |
| Vive Wands 2016/Pro | Supported |
| Shiftall FlipVR Controllers | Supported |
| EOZ Gloves | Supported |

> [!NOTE]
> Headsets do not need to be flashed, only devices and dongles are flashed with the doorman firmware!

## Comparison with SteamVR's driver

| Category | SteamVR | openhouse |
|---|---|---|
| Room learning | Each device solves the room on its own, which can cause situations where a device is at a completely different place than it actually is | Every device helps with learning the same room and they all use the same base station positions. Once a base station is learned well, it gets locked so your room doesn't drift over time |
| Tracking loss | When a device loses tracking, it has to bootstrap a base station again before it comes back (on 1.0 base stations it has to be the master first). This can take many seconds in the worst cases | Tracking comes back as soon as the device sees any base station in the room |
| Non ideal tracking conditions | Reflections or not seeing enough sensors can throw the device off completely | Reflections and bad light hits are rejected, which reduces the jumps and keeps your devices tracking in cases where SteamVR loses them entirely. Devices that only see a few sensors (when you're sitting, lying down or covering them with your hand) also don't get thrown around between base stations anymore |
| Covered trackers | A tracker that can't see the base stations (like when it's under a blanket or behind a desk) freezes in place and then disappears until it sees them again | You can also use the optional feature [Tracker estimation](docs/overlay.md#tracker-estimation) to have your trackers roughly stay tracked when they're covered. Estimation is not perfect but it is somewhat usable |
| Fast motion | Swinging a device too fast can mess up the IMU calibration or hit the limits of the IMU, which makes the device lose tracking | Fast movements are handled separately so they don't mess up the calibration, which reduces tracking loss immensely in games like Beat Saber |
| Jitter and stutters | Tracking corrections cause jitter and sudden movements | Movement is predicted and smoothed, light data that arrives late still gets used, and devices that aren't moving stay still |
| Lighthouse 1.0 base stations | Up to 2 | Up to 4 with the lhbs firmware (included) |
| Lighthouse 2.0 base stations | Uses up to 4 at a time | Still uses 4 at a time, but it switches to another one immediately when a base station isn't visible |
| Base station power | SteamVR turns them on and off through the headset | openhouse turns them on and off over your PC's Bluetooth, and it can change the channels of 2.0 base stations too |
| Mixed 1.0 and 2.0 base stations | Not supported. Your base stations have to be all 1.0 or all 2.0 | You can use both in the same room, though it's experimental (see [Base stations](docs/basestations.md#mixed-10-and-20-base-stations-experimental)) |
| Wireless | Watchman has a lot of interference issues and only supports one device per dongle | You can use Doorman, which handles interference a lot better and lets you use 10 devices per dongle, along with repeaters for the spots your dongle can't reach |

## Installing the driver

**Close SteamVR (and Monado/WiVRn) before installing.**

1. Download the package for your platform from the buttons at the top and extract it somewhere
2. Run `openhouse-installer` (`openhouse-installer.exe` on Windows)
3. When you open it for the first time, the **guided setup** will walk you through installing the driver, and then flashing Doorman or lhbs if you want to use them. You can click **Skip Guided Setup** to skip the guided installer entirely and go to the main menu

<div align="center">
<img src="images/installer-setup.png" alt="The guided setup" width="640">
</div>

You can go through the guided setup again at any time from the installer's main page!

<div align="center">
<img src="images/installer-home.png" alt="The openhouse installer's main page" width="640">
</div>

The installer finds SteamVR automatically. If it can't, or if it finds the wrong one, click **Change SteamVR folder** at the bottom right and pick it yourself. On Linux, the installer also sets up a udev rule so openhouse can access your devices and dongles

The **Advanced** page has everything else. You can reinstall and uninstall openhouse, restore device firmwares, convert device configs (for switching devices from controller to tracker and vice versa) and flash devices that use Valve's bootloader (only for advanced users!)

<div align="center">
<img src="images/installer-tools.png" alt="The installer's Advanced page" width="640">
</div>

If you want to uninstall openhouse, go to **Advanced > Uninstall openhouse** in the installer

The installer also adds the apps (openhouse-overlay and the dongle manager) to your Start menu and your desktop on Windows and your app menu on Linux!

### Monado / WiVRn
Install openhouse into SteamVR's folder like above, then start Monado with its `steamvr_lh` driver (`STEAMVR_LH_ENABLE=1`). Monado only takes devices at startup, so if you don't want to deal with that, check `preinit` in [Configuration](docs/configuration.md)

### NixOS
Use the flake in this repository instead:

```nix
imports = [ openhouse.nixosModules.default ];
programs.openhouse.enable = true;
```

Then run `openhouse-installer` to install the driver into SteamVR like above.

### Updating
When a new version of openhouse is out, you'll get a warning on your desktop and a popup on the overlay when SteamVR starts. Clicking on **Update** opens the changelog and installs the new version for you automatically! SteamVR will be closed while it installs (it tells you what will be closed first), so start it again once the installer says it's done

If you don't want to see these, you can enable **Disable openhouse updates** on the overlay's Settings page

### When a SteamVR update replaces openhouse
When SteamVR updates (or when you verify its files on Steam), it can put its own lighthouse driver back and replace openhouse. If that happens, you'll get a warning on your desktop, a notification in VR and a red bar on top of the overlay the next time SteamVR starts

<div align="center">
<img src="images/overlay-broken.png" alt="The overlay after a SteamVR update replaced openhouse" width="720">
</div>

- **Fix** installs openhouse back. The installer keeps a copy of openhouse for this, so it doesn't need to download anything
- **Uninstall openhouse** removes what's left of openhouse and keeps SteamVR's own driver
- **Ignore** hides the warning until the next time you start SteamVR

Fix and Uninstall both close SteamVR, and they show you what will be closed first. You can also do this from the installer. **Repair Driver** shows up on its main page when this happens, and **Advanced > Uninstall openhouse** removes what's left of openhouse

<div align="center">
<img src="images/installer-repair.png" alt="Repair Driver in the installer" width="640">
</div>

On Monado/WiVRn, you only get the desktop warning. For that, you need to enable one of the update check options on the installer, which are **Update check with Envision** (an Envision plugin) and **Update check with systemd**

## Flashing firmware

**You don't need to flash anything to use the openhouse driver.** You only need to flash firmware if you want to use more than two 1.0 base stations (lhbs) or if you want to use Doorman. You can flash everything from the installer's **Flash Firmware** page, and if you want to go back, **Advanced > Restore Stock Firmware** puts the original firmware back

<div align="center">
<img src="images/installer-firmware.png" alt="The installer's firmware page" width="640">
</div>

### 1.0 base stations (lhbs)

> [!CAUTION]
> **Only for Lighthouse 1.0 base stations** (the ones that came with the original HTC Vive). It will brick 2.0 base stations. **You only need it if you want to use more than two 1.0 base stations at the same time. Don't flash it if you don't own or plan to own more than 2 1.0 lighthouses!**

lhbs is a custom open source firmware for HTC 1.0 basestations. It does everything the original firmware does, like using the A/b/c channels, and lets you **use more than 2 basestations together with the multi-station mode**

In the installer, go to **Flash Firmware > lhbs (1.0 Base Stations)** and then

1. Confirm that it's a 1.0 base station
2. Unplug the base station's power cable
3. Hold the button on the back, plug the micro USB cable into your PC, then plug the power cable in and let go of the button
4. The installer will find it and flash the firmware
5. When it asks, hold the button again and plug the power back in so it can check if everything is written properly

You can't brick a 1.0 base station by doing this. If you want the original firmware back, go to **Advanced > Restore Stock Firmware > 1.0 Base Stations**

After flashing, you need to set the channels. Set one base station to `1` (this one is the master) and the others to `2`, `3` and `4`. Every base station has to see the master's light. To read about it in more detail, check out [docs/basestations.md](docs/basestations.md)

### Doorman dongles

> [!IMPORTANT]
> **You need to flash both your devices and your dongles!** First, flash your dongle and then flash your devices ([below](#doorman-radio-firmware-for-trackers-and-controllers)). Your devices won't connect to the Doorman dongle until both are flashed with Doorman firmware!

1. In the installer, go to **Flash Firmware > Doorman > Flash Receiver** and pick your dongle under **Dongle**. If you have a Valve Index, NekoVR or Tundra receiver, go to **Other Receivers** instead
2. Plug it in. If it doesn't show up on its own, you need to put it into DFU mode. The installer shows you how to do it for each dongle
   - **Holyiot-21017:** bring a magnet (they come with one) close to the dongle's USB port while it is plugged in
   - **PCA10059:** press the RESET button
   - **Pro Micro:** short the RST and GND pins twice quickly
   - **Kuroshin:** open it by inserting something thin between the usb and the outer shell and briefly short pads 1 and 5 (the installer shows where they are)
   - **Other Dongles:** pick yours from the list. SlimeVR receivers are detected automatically and the installer puts them into DFU mode for you
   - **Valve Index:** plug the headset in and close SteamVR. One of its two radios gets flashed with Doorman firmware while the other one is kept original to make sure the microphone keeps working
3. The installer flashes it and checks that it works

<div align="center">
<img src="images/installer-dongle-boards.png" alt="Choosing the dongle to flash" width="640">
</div>

**NekoVR and Tundra receivers** can be flashed under **Other Receivers**. Plug the receiver in, close SteamVR and click **Flash all**. For NekoVR, you'll be asked which version you have (Valve VR Radio or Index HMD) so it can be restored properly later

### Doorman radio firmware for trackers and controllers

1. In the installer, go to **Flash Firmware > Doorman > Flash Controller/Tracker**
2. Pick **Wired** and plug your devices in with a USB cable (if your devices already have Doorman firmware, you can also use the **Wireless** menu if your USB port is problematic, though this is not recommended)
3. Select your devices and flash them

You only need to do this once! When there is an update for your dongles or devices, `openhouse-updater` opens by itself when SteamVR starts and updates your dongles, devices and repeaters! You can also open it with **Update Devices** on the installer's main page. See [Updating](docs/doorman.md#updating) for more detail

If a device is not recognized, the installer will warn you. If you see that, I recommend opening an issue here and letting me know which device you have, along with the output of the `version` command on lighthouse_console

After flashing all of your devices, you can pair them with the dongle through either SteamVR's pairing menu or `apps/doorman-dongle-manager` inside of the package! To see more information about pairing, head over to [Pairing](docs/doorman.md#pairing)

If you want to go back to your existing watchman dongles, you can restore the original radio firmware from **Advanced > Restore Stock Firmware**

## Using openhouse

On the first launch, openhouse will learn your basestation placements to build a room map. This could take a minute or two. Your devices will still track while the room is being learned, although it could be subpar until it's done. Once it's learned, it won't happen again the next time you launch SteamVR (or Monado) unless you move your basestations

### openhouse-overlay
`openhouse-overlay` is the app to manage everything about openhouse. It launches automatically with SteamVR. For Monado, you can open it as a normal window from the package's `apps` folder

<div align="center">
<img src="images/overlay-room-map.png" alt="The room map in openhouse-overlay" width="720">
</div>

You can see your devices, base stations, dongles and repeaters along with a 3D map of your room. You can also change the smoothing and other settings, name your trackers, turn off your devices, turn your base stations on and off, record a session for a bug report and reset the room. Every page is explained in [docs/overlay.md](docs/overlay.md)

**Tracker estimation** estimates where your trackers are when they are covered. It's generally useful when you're lying down with a blanket on. Click **Enable** to enable it and then follow the on screen instructions. Use the **Automatic** setup if you're going to use it for VRChat

<div align="center">
<img src="images/overlay-estimation.png" alt="Tracker estimation in openhouse-overlay" width="720">
</div>

The apps can be used in English, Turkish, Japanese, Simplified Chinese, Russian and Korean! The language is picked automatically, but if it picks the wrong one, you can change it in any of openhouse's apps and the others will use it too! To help translate openhouse, see [resources/locales](resources/locales/README.md)

### Settings and files
Your settings and the learned room are in `~/.config/lh/` on Linux and `%APPDATA%\lh\` on Windows. You can change most of the settings from the overlay. To read about the files, device roles, disabling devices and the environment variables, see [docs/configuration.md](docs/configuration.md)

## Reporting a bug
If the problem just happened, click **Save last 5 minutes** in openhouse-overlay. openhouse always keeps the last few minutes of tracking data, so it will be in there

If you want to record a longer session instead
1. Click **Record session** in openhouse-overlay
2. Play until the problem happens and keep playing for a minute after it
3. Click **Stop recording**. The overlay shows you where the bug report was saved

Both of them save a zip into `Documents/openhouse reports`. It has the recording, your room, the tracking settings of openhouse and SteamVR, SteamVR's base station database and the logs. Send me the zip on GitHub issues or through Discord. If the problem happens right when SteamVR starts, see [Recording from the start](docs/configuration.md#recording-from-the-start)

## More documentation

| Document | What's in it |
|---|---|
| [Doorman](docs/doorman.md) | Doorman and the dongles in detail, pairing, repeaters, flashing, updating and restoring |
| [openhouse-overlay](docs/overlay.md) | Explanation of every part of the overlay |
| [Base stations](docs/basestations.md) | Turning base stations on and off over Bluetooth, the lhbs firmware, using 1.0 and 2.0 lighthouses together and so on |
| [Configuration](docs/configuration.md) | Settings files, `settings.json`, device roles, environment variables |
| [Development](docs/development.md) | The main library, the tools, recordings and building openhouse |

## Credits

Huge thanks to the [libsurvive](https://github.com/collabora/libsurvive) project! I used their work on the watchman protocol, device and light decoding, controller inputs and the 2.0 base stations as a reference a lot while making openhouse

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io), certificate by [SignPath Foundation](https://signpath.org).

The Windows release (`openhouse-windows-x64.zip`) is built from this repository's source by [GitHub Actions](.github/workflows/build.yml) and signed there

Team roles:
- Committers and reviewers: [members](https://github.com/YusufOzmen01/openhouse/graphs/contributors)
- Approvers: [YusufOzmen01](https://github.com/YusufOzmen01).

## Privacy
See [PRIVACY.md](PRIVACY.md)

## License

MIT. See [LICENSE](LICENSE).

## Disclaimer

This project is not affiliated with, endorsed by, or sponsored by Valve Corporation or HTC Corporation. Valve, SteamVR and Lighthouse are trademarks of Valve Corporation. HTC and VIVE are trademarks of HTC Corporation. This repository does not contain any Valve or HTC property. All of the work here is reverse engineering with improvements over the said reverse engineered code.
