# Doorman

[Back to the README](../README.md)

Doorman is openhouse's own wireless system. Instead of one Valve/HTC Watchman dongle per device, a Doorman dongle carries **up to 10 devices**, and it's a cheap off-the-shelf nRF52840/nRF52833 board. It has two parts:
- **The dongle firmware**, flashed onto one of the supported nRF52840/nRF52833 dongles
- **The radio firmware**, flashed onto the radio chip inside your trackers and controllers

> [!IMPORTANT]
> **You need to flash both your dongle(s) and your devices!** Flash your dongle ([Flashing a dongle](#flashing-a-dongle)) **and** every tracker and controller you want to use with it ([Flashing your devices](#flashing-your-devices)). A device that still runs Valve/HTC's firmware won't connect to a Doorman dongle, and a device with Doorman firmware won't connect to a Watchman dongle!

Compared to Watchman, Doorman hops between channels and skips the ones that are noisy, so a busy 2.4 GHz environment (WiFi, other dongles, other people's devices) causes a lot fewer dropouts. Dongles that are close to each other also work in step so they don't drown each other out, and a spare dongle can be used as a [repeater](#repeaters) for the spots your main dongle can't reach. You can see the signal and the loss of every device in the [dongle manager](#the-dongle-manager)

Doorman is completely optional. Valve and HTC dongles keep working the same way, and you can use both at the same time (some devices on Watchman dongles, others on a Doorman dongle, though I do not recommend this setup. If you want to use Doorman, preferably only use Doorman). Doorman only works with the openhouse driver, so if you go back to SteamVR's driver, restore the original radio firmware first ([Restoring](#restoring)).

- [Doorman](#doorman)
  - [Supported hardware](#supported-hardware)
    - [Dongles](#dongles)
    - [Devices](#devices)
  - [Flashing a dongle](#flashing-a-dongle)
    - [Holyiot 21017](#holyiot-21017)
    - [Nordic nRF52840 Dongle (PCA10059)](#nordic-nrf52840-dongle-pca10059)
    - [Pro Micro nRF52840](#pro-micro-nrf52840)
    - [Kuroshin](#kuroshin)
    - [Other Dongles](#other-dongles)
    - [Valve Index](#valve-index)
  - [Flashing your devices](#flashing-your-devices)
  - [Pairing](#pairing)
  - [Repeaters](#repeaters)
  - [The dongle manager](#the-dongle-manager)
  - [Updating](#updating)
  - [Restoring](#restoring)
  - [Troubleshooting](#troubleshooting)

## Supported hardware

### Dongles

| Dongle | Bootloader | How it gets into update mode | Notes |
|---|---|---|---|
| **Holyiot 21017** | Nordic | Bring a magnet (it comes with one) close to its USB port while it's plugged in | Recommended. Small, has a proper antenna and is the most tested |
| Nordic nRF52840 Dongle (PCA10059) | Nordic | Press its RESET button | Nordic's own dongle |
| Pro Micro nRF52840 (nice!nano and clones) | Adafruit UF2 | Short RST and GND twice quickly | The PCB antenna is weak. Soldering an antenna to the board is highly recommended |
| Kuroshin | Nordic | Open it and briefly short pads 1 and 5 | Only the version with the anime character on the board is tested |
| Generic nRF52840/nRF52833 dongles | Adafruit UF2 or Nordic | Depends on the dongle (usually its reset button, twice for UF2) | Under **Other Dongles** in the installer. Not every dongle is tested |
| SlimeVR nRF52840/nRF52833 based dongles | Adafruit UF2 | The installer does it for you | SlimeVR receivers: Butterfly P2/P5/DG1, FoxDongle (33, NEO), FoxProMicro RFEK, NekoNya Receiver, Dawn Tracker Receiver 2, SK Cheesecake Receiver 33, AeroRX R1, Estenova R1, Styria R1 and the etee Dongle |
| Valve Index | Valve | The installer does it for you, with the headset plugged in | **Only for the Valve Index.** One of its two radios gets flashed with Doorman firmware and other is kept original to make sure the microphone works |

> [!NOTE]
> **You can't flash Doorman to Vive Tracker dongles (or any other Watchman dongle)!** Their chip is too old to run it, so you need one of the dongles above. If you don't want to use Doorman, you can keep using your Vive dongles with openhouse without any change!

Update mode is only needed the first time (or to rescue a dongle). After that, the dongle updates itself over USB without manually triggering a DFU mode ([Updating](#updating)).

### Devices

| Device | Radio | Doorman firmware |
|---|---|---|
| Valve Index controllers (every revision, including EV2) | nRF52 | Supported |
| Vive Tracker (2018) | nRF52 | Supported |
| Vive Tracker 3.0 | nRF52 | Supported |
| Tundra Tracker | nRF52 | Supported |
| Shiftall FlipVR controllers | nRF52 | Supported |
| EOZ gloves | nRF52 | Supported |
| Vive Tracker 1.0 (2017) | nRF51 | Supported |
| Vive controllers (wands) | nRF51 | Supported |

The installer reads each device's hardware id and picks the right image. A device it has never seen isn't flashed unless you confirm it.

## Flashing a dongle

1. Open `openhouse-installer` and go to **Flash Firmware > Doorman > Dongle**.
2. Pick your dongle.
3. Plug it in. If it doesn't show up by itself, put it into update mode as shown in the table above.
4. The installer writes the firmware and checks that the dongle answers.

<img src="../images/installer-dongle-boards.png" alt="Choosing the dongle" width="640">

On Linux, the installer sets up the udev rule that lets openhouse talk to the dongle. If you see "Needs the openhouse udev rule", run the installer once.

### Holyiot 21017

Bring a magnet close to the USB port while it's plugged in. The dongle comes with one.

<img src="../images/installer-holyiot.png" alt="The Holyiot in the installer" width="640">

### Nordic nRF52840 Dongle (PCA10059)

Press the RESET button, the square one at the end of the board next to the round white one.

<img src="../images/installer-nordic.png" alt="The PCA10059 in the installer" width="640">

### Pro Micro nRF52840

Short the RST and GND pins (third and fourth on the right, with the USB port at the top) twice quickly. Once only restarts it.

The board's own antenna doesn't reach far. Soldering a 31.2 mm wire to the end of the ceramic antenna at the bottom right is optional, but highly recommended.

<img src="../images/installer-promicro.png" alt="The Pro Micro in the installer" width="640">

### Kuroshin

The Kuroshin has no button, so it has to be opened once. With the chip side up and the USB plug at the bottom, pads 1 and 5 are the first and the last of the row above the chip. Touch them together for a moment with tweezers or a wire, and the dongle shows up in update mode.

<img src="../images/installer-kuroshin.png" alt="The Kuroshin's pads in the installer" width="640">

### Other Dongles

For a receiver running SlimeVR firmware, open **SlimeVR Receivers** and plug it in. Under **Detected receivers**, check the model and port, then click **Install Doorman** on the receiver you want to flash. The installer puts it into DFU mode for you. If it's already in DFU mode, select its board manually.

For a generic nRF52840 or nRF52833 dongle, pick your board under **Other Dongles** and put it into DFU mode following the instructions for your dongle. To add a dongle or a device to the list of supported dongles for Doorman, check out [ADDING_DEVICES.md](../doorman/boards/ADDING_DEVICES.md).

### Valve Index

> [!CAUTION]
> **Only for the Valve Index. Don't use it on any other headset!** 
> If flashing fails, the headset will usually fall into bootloader mode, which then you can either reflash or restore the firmware through the installer

The Index has two radios inside. One of them gets Doorman, so the headset itself works as a Doorman dongle, and the other one stays the same so the microphone can work. Plug the headset in, close SteamVR and pick **Valve Index**. After this, SteamVR can't turn base stations on and off through the headset, so you need to have a bluetooth adapter on your computer and use openhouse's basestation management features ([Base stations](basestations.md#turning-base-stations-on-and-off)).

**Advanced > Restore Stock Firmware > Valve Index** puts SteamVR's firmware back on that radio

## Flashing your devices

**Every tracker and controller you want to use with your Doorman dongle has to be flashed!**

Go to **Flash Firmware > Doorman > Trackers & Controllers**.

<img src="../images/installer-radio.png" alt="Wired or wireless" width="640">

- **Wired** (recommended, and the only way for the first time): plug your devices in with a USB cable, select them and flash. SteamVR's own update tool is used to write the image, so SteamVR has to be installed.
- **Wireless**: for devices that already run Doorman firmware and are paired to a Doorman dongle. Turn them on and flash them without a cable.

After a wireless flash, the device turns off. It installs the new firmware the next time you turn it on.

## Pairing

A Doorman dongle has 10 slots, one device each. You can pair in three ways:
- **SteamVR's pairing menu** (Devices > Pair Controller) works while the openhouse driver is running
- **The dongle manager**: click **Pair a device**, or **Pair to this slot** on a slot to replace the device in it
- **`lighthouse_console`'s `pair` command** works too

Then put the device into pairing mode the usual way (hold the system/power button until the LED blinks blue). Devices without working buttons can still be paired from the dongle manager.

Pairing a device that is also plugged in by USB is fine: openhouse uses the cable while it's plugged in, and the radio when it isn't.

## Repeaters

A repeater is a second dongle placed somewhere else in the room. It listens to your devices, and when your main dongle misses an answer from a device, the repeater hands that answer over. It helps when a device keeps dropping in one part of the room, like behind you or when you're lying down.

**Repeaters do not require any setup.** Any Doorman dongle that has nothing connected to it becomes a repeater by itself as soon as it hears a dongle with devices. A dongle with no pairings at all starts looking for one right after you plug it in. Once one of its own devices turns on, or you pair something to it, it goes back to being a normal dongle.

- A main dongle can use up to 2 repeaters (**R1** and **R2** in the dongle manager)
- The repeater only works while some device is losing answers. When nothing is lost it stays on standby
- It doesn't have to be plugged into the PC. You can plug it to the wall or to a powerbank. Put it somewhere away from the dongle, like next to your bed or on the other side of your desk!
- Repeaters update wirelessly together with their main dongle, see [Updating](#updating)

The LED shows what the dongle is doing (on the Kuroshin and the Valve Index there's no LED). Dongles with a single color LED show the same patterns in their own color:

| LED | What it means |
|---|---|
| Blue | Main dongle on the PC |
| Cyan | Main dongle on a charger |
| Yellow | Repeater, helping the main dongle right now |
| Yellow, slow pulse every 2 seconds | Repeater on standby |
| Red, fast pulse | Repeater with a weak signal to the main dongle, move it closer |
| Purple, pulsing once a second | Repeater looking for a main dongle |

Dongle and repeater LEDs turn off by themselves after a minute when nothing changes, so they don't light up your room all night. They light up again for a minute when a device connects or disconnects or the repeater's state changes, and stay on while pairing. To keep it on, tick **Keep LED always on** on the dongle manager's Repeater page.

If you don't want a dongle to ever become a repeater (for example two PCs in the same room with their own dongles), click **Disable repeater mode** on the dongle manager's Repeater page. It's saved on the dongle.

## The dongle manager

`doorman-dongle-manager` is in the package's `apps` folder, and the installer opens it from **Dongle Manager**. It works with or without the driver running.

<img src="../images/dongle-manager.png" alt="The dongle manager" width="720">

- **Overview**: how many devices are connected, which slots are paired, the data rate and the radio loss, with a row per slot. Click a device's name to change it (it's kept on the dongle). **Health** compares each device with the others on the dongle and names the ones doing worse: a weak signal, losing data, often worse, or dropping out. Hover over it for the numbers. It only measures while the dongle manager is open and needs at least 3 devices on
- **Slots**: a card per slot. Pair to a slot, identify the device in it (read its name), rename it, or unpair it. **Unpair all** clears every slot, and every device then has to be paired again

<img src="../images/dongle-manager-slots.png" alt="The dongle manager's slots" width="720">

- **Radio**: the radio's counters. Corrupted answers, polls the device missed and frames dropped on either side, per device. Useful when a device drops out

<img src="../images/dongle-manager-radio.png" alt="The dongle manager's radio counters" width="720">

- **Channels**: loss per channel. The dongle skips bad channels for a while (shown grey), the blue ones are in use. You can block channels yourself, scan the 2.4 GHz band from the dongle and tune when the dongle drops a channel

<img src="../images/dongle-manager-channels.png" alt="The dongle manager's channels" width="720">

- **Timing**: how the dongle schedules its calls to the devices. **3 Adaptive** is the default and the one to use. Pin a mode to have it set again whenever the dongle connects. Generally, you don't have to touch this
- **Repeater**: your dongles, their repeaters and a map of which device is heard where, with the loss with and without the repeater. Each repeater can be switched off and on to compare. **Placement** shows where to put a repeater, and **Disable repeater mode** stops a dongle from ever becoming one

<img src="../images/dongle-manager-repeater.png" alt="The dongle manager's repeater page" width="720">

- **Firmware**: the dongle's firmware version and bank, a restart, and a manual update from a file. Normally you don't need it, dongles are updated for you
- **About**: the version

If you have more than one dongle, pick it at the top left.

## Updating

Dongles, devices and repeaters are updated by `openhouse-updater` (in the package's `apps` folder).
- When a device's radio is too old to work with your openhouse version, openhouse updates it automatically when SteamVR or Monado starts
- When a device's radio is older but still works, SteamVR shows it as needing an update. Click **More info** on it in SteamVR and the update starts. Under Monado you get a desktop notification instead
- When a release has newer dongle firmware, **Update Devices** on the installer's main page lights up and opens the updater

<img src="../images/updater.png" alt="openhouse-updater" width="360">

The updater shows each dongle with its paired devices and its repeaters, and what needs an update. If you have more than one dongle, pick it first.

1. **Turn on every device paired to that dongle**, so their radios are updated too. A device that's off shows up as **Off** and is skipped.
2. Click **Update**.

Each device restarts when it's done (except for 1.0 trackers and original HTC Vive controllers). If a device does not restart automatically or does not work properly, turn it off and turn it back on. Repeaters are updated over the air through their main dongle, so they don't have to be plugged in. If a device update fails and does not connect to the dongle anymore, plug it in with a cable and flash it from **Flash Firmware** (Wired).

Dongles keep two copies of their firmware and switch to the new one only after it has been fully written and checked, so an interrupted update doesn't break the dongle

## Restoring

**Advanced > Restore Stock Firmware > Trackers & Controllers** puts the original radio firmware back (taken from your SteamVR installation), through a cable. Do this before going back to SteamVR's own driver. The devices then pair to Valve/HTC dongles like before.

A dongle doesn't need to be restored, it's a separate board. To use it for something else, flash it through its bootloader. The Valve Index radio is restored with **Advanced > Restore Stock Firmware > Valve Index**.

## Troubleshooting

- **The dongle doesn't show up in update mode**: try another USB port or cable, and for the Pro Micro, short RST and GND twice quickly (once only restarts it)
- **A device keeps dropping**: check the Radio and Channels pages of the dongle manager. Keep the dongle in sight of your play space, a USB extension cable helps a lot. If it only drops in one part of the room, a [repeater](#repeaters) helps
- **Two dongles next to each other**: keep them a bit apart if you can, the stronger ones (like the Holyiot) can drown each other out when they're side by side
- **My devices don't connect to the Doorman dongle**: make sure the devices are flashed with Doorman firmware too, not only the dongle ([Flashing your devices](#flashing-your-devices)), and that they're paired to it ([Pairing](#pairing))
- **A device doesn't connect after an update**: plug it in with a cable and flash it with **Wired**
- **SteamVR's pairing menu doesn't find the device**: make sure the openhouse driver is installed. Pairing through SteamVR only works with it
