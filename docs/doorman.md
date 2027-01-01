# Doorman

[Back to the README](../README.md)

Doorman is openhouse's own wireless system. With Watchman (the one Valve and HTC use), you need one dongle per device. With Doorman, you can use **up to 10 devices** with one dongle, and the dongle is just a cheap nRF52840/nRF52833 board you can buy. It has two parts
- **The dongle firmware**, which you flash to one of the supported dongles
- **The radio firmware**, which you flash to the radio chip inside of your trackers and controllers

> [!IMPORTANT]
> **You need to flash both your dongle(s) and your devices!** Flash your dongle ([Flashing a dongle](#flashing-a-dongle)) **and** every tracker and controller you want to use with it ([Flashing your devices](#flashing-your-devices)). A device that still runs Valve/HTC's firmware won't connect to a Doorman dongle, and a device with Doorman firmware won't connect to a Watchman dongle!

> [!WARNING]
> **Check your region's radio regulations!** Doorman changes the way your device performs in the 2.4 GHz band. Your devices are certified with their original firmware, so that certification may not cover them after flashing Doorman
>
> In some countries, using a device like this can be against the law, even at home. Japan is one where this is a concern, and South Korea, Taiwan and China may have similar rules.
>
> Generally, this doesn't impose a problem for regular users. But do check your local radio regulatory laws about this if this is a concern you have!

Doorman switches between channels and skips the noisy ones, so you'll get a lot fewer dropouts if your 2.4 GHz environment is busy (WiFi, other dongles, other people's devices). If you have multiple dongles close to each other, they work together so they don't interfere with each other. You can also use a spare dongle as a [repeater](#repeaters) for the spots your main dongle can't reach, and see the signal and the loss of every device on the [dongle manager](#the-dongle-manager)

Doorman is completely optional. Valve and HTC dongles keep working the same way. You can also use both at the same time, though I do not recommend it. If you want to use Doorman, preferably only use Doorman. It also only works with openhouse, so if you want to go back to SteamVR's driver, restore the original radio firmware first ([Restoring](#restoring))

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
    - [NekoVR and Tundra receivers](#nekovr-and-tundra-receivers)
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
| **Holyiot 21017** | Nordic | Bring a magnet (it comes with one) close to its USB port while it's plugged in | Recommended. It's small, has a proper antenna and is the most tested one |
| Nordic nRF52840 Dongle (PCA10059) | Nordic | Press its RESET button | Nordic's own dongle |
| Pro Micro nRF52840 (nice!nano and clones) | Adafruit UF2 | Short RST and GND twice quickly | The antenna on the board is weak. Soldering an antenna to the board is highly recommended |
| Kuroshin | Nordic | Open it and briefly short pads 1 and 5 | Only the version with the anime character on the board is tested |
| nRF52840 MDK USB Dongle (Makerdiary, GeeekPi) | UF2 | Unplug it and hold its button while plugging it back in | Under **Other Dongles** in the installer |
| Generic nRF52840/nRF52833 dongles | Adafruit UF2 or Nordic | Depends on the dongle (usually its reset button, twice for UF2) | Under **Other Dongles** in the installer. Not every dongle is tested |
| SlimeVR nRF52840/nRF52833 based dongles | Adafruit UF2 | The installer does it for you | SlimeVR receivers: Butterfly P2/P5/DG1, FoxDongle (33, NEO), FoxProMicro RFEK, NekoNya Receiver, Dawn Tracker Receiver 2, SK Cheesecake Receiver 33, AeroRX R1, Estenova R1, Styria R1 and the etee Dongle |
| GE90 90dongle nRF52833 | Nordic | Depends on the dongle | Under **Other Dongles** in the installer |
| NekoVR receivers | Valve | The installer does it for you | Every radio in the receiver works as its own Doorman dongle with 10 slots. Works with both the Index HMD and the Valve VR Radio version |
| Tundra Labs SW receivers | Valve | The installer does it for you | Same as the NekoVR receivers |
| Valve Index | Valve | The installer does it for you, with the headset plugged in | **Only for the Valve Index.** One of its two radios gets flashed with Doorman firmware and the other one is kept original to make sure the microphone works |

> [!NOTE]
> **You can't flash Doorman to Vive Tracker dongles (or any other Watchman dongle)!** Their chip is too old to run it, so you need one of the dongles above. If you don't want to use Doorman, you can keep using your Vive dongles with openhouse without any change!

You only need to put the dongle into update mode for the first time (or if you need to rescue it). After that, it updates itself over USB ([Updating](#updating))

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

The installer checks which device you have and picks the right firmware for it. If it doesn't know the device, it asks you before flashing anything

## Flashing a dongle

1. Open `openhouse-installer` and go to **Flash Firmware > Doorman > Flash Receiver**
2. Pick your dongle under **Dongle**. If you have a Valve Index, NekoVR or Tundra receiver, go to **Other Receivers** instead
3. Plug it in. If it doesn't show up on its own, put it into update mode as shown in the table above
4. The installer will flash it and check that it works

<img src="../images/installer-doorman.png" alt="Flash Receiver and Flash Controller/Tracker" width="640">

<img src="../images/installer-receivers.png" alt="Dongles and other receivers" width="640">

<img src="../images/installer-dongle-boards.png" alt="Choosing the dongle" width="640">

On Linux, openhouse needs a udev rule to access the dongle, which the installer sets up for you. If you see "Needs the openhouse udev rule", run the installer once

### Holyiot 21017

Bring a magnet close to the USB port while it's plugged in. The dongle comes with one

<img src="../images/installer-holyiot.png" alt="The Holyiot in the installer" width="640">

### Nordic nRF52840 Dongle (PCA10059)

Press the RESET button. It's the square one at the end of the board, next to the round white one

<img src="../images/installer-nordic.png" alt="The PCA10059 in the installer" width="640">

### Pro Micro nRF52840

Short the RST and GND pins twice quickly. They're the third and fourth pins on the right when the USB port is at the top. If you only do it once, it just restarts

The antenna on the board doesn't reach far. You can solder a 31.2 mm wire to the end of the ceramic antenna at the bottom right. This is optional, but highly recommended

<img src="../images/installer-promicro.png" alt="The Pro Micro in the installer" width="640">

### Kuroshin

The Kuroshin has no button, so you have to open it once. Hold it with the chip side up and the USB plug at the bottom. Pads 1 and 5 are the first and the last ones of the row above the chip. Touch them together for a moment with tweezers or a wire and the dongle will go into update mode

<img src="../images/installer-kuroshin.png" alt="The Kuroshin's pads in the installer" width="640">

### Other Dongles

If your receiver runs SlimeVR firmware, open **SlimeVR Receivers** and plug it in. It will show up under **Detected receivers**. Check if the model and the port are right, then click **Install Doorman**. The installer puts it into DFU mode for you. If it's already in DFU mode, pick its board from the list yourself

If you have a generic nRF52840 or nRF52833 dongle, pick your board under **Other Dongles** and put it into DFU mode the way your dongle needs it. If you want to add support for another dongle, check out [ADDING_DEVICES.md](../doorman/boards/ADDING_DEVICES.md)!

### Valve Index

> [!CAUTION]
> **Only for the Valve Index. Don't use it on any other headset!** 
> If flashing fails, the headset will usually fall into bootloader mode. If that happens, you can flash it again or restore the original firmware through the installer

The Index has two radios inside. One of them gets flashed with Doorman, so your headset works as a Doorman dongle. The other one stays the same so the microphone can work. Plug the headset in, close SteamVR and pick **Valve Index**

After this, SteamVR can't turn your base stations on and off through the headset, so you need to have a bluetooth adapter on your computer and use openhouse's basestation management ([Base stations](basestations.md#turning-base-stations-on-and-off))

If you want to go back, use **Advanced > Restore Stock Firmware > Valve Index**

### NekoVR and Tundra receivers

These receivers have multiple radios inside of them. All of them get flashed with Doorman firmware

1. Go to **Flash Receiver > Other Receivers** and pick **NekoVR Receiver** or **Tundra Receiver**.
2. For NekoVR, pick the version you have (**Index HMD** or **Valve VR Radio**)
3. Plug the receiver in and close SteamVR
4. Click **Flash all**. You can also flash them one by one!

If the receiver's USB hub can't handle all of its radios, the installer turns on [Compatibility Mode](#troubleshooting) for you

You can use **Advanced > Restore Stock Firmware** to restore their original firmware!

## Flashing your devices

**Every tracker and controller you want to use with your Doorman dongle has to be flashed!**

Go to **Flash Firmware > Doorman > Flash Controller/Tracker**

<img src="../images/installer-radio.png" alt="Wired or wireless" width="640">

- **Wired** is the recommended one, and the only way for the first time. Plug your devices in with a USB cable, select them and flash. SteamVR has to be installed as its own update tool is used for flashing
- **Wireless** is for devices that already have Doorman firmware and are paired to a Doorman dongle. Turn them on and flash them without a cable

After flashing wirelessly, the device turns off. The new firmware gets installed the next time you turn it on

## Pairing

A Doorman dongle has 10 slots, and each device uses one. There are three ways to pair
- **SteamVR's pairing menu** (Devices > Pair Controller), which works while openhouse is running
- **The dongle manager**. Click **Pair a device**, or **Pair to this slot** if you want to replace the device on a slot
- **The `pair` command** on `lighthouse_console`

Then put the device into pairing mode the usual way (hold the system/power button until the LED blinks blue). If the buttons on your device don't work, you can still pair it from the dongle manager

Dongles can remember up to 64 devices. It will still connect to only 10 devices at a time, but you can turn off one device and turn on another one you've paired before, and it will connect!

## Repeaters

A repeater is a second dongle you place somewhere else in your room. When your main dongle misses the data of a device, the repeater sends it to the main dongle instead. It helps when a device keeps dropping in one part of your room, like when it's behind you or when you're lying down

**Repeaters do not require any setup!** Any Doorman dongle that has nothing connected to it becomes a repeater when it hears a dongle with devices. If you turn on one of its own devices or pair something to it, it goes back to being a normal dongle

If a repeater isn't plugged into a PC (like on a charger), it leaves its devices to the dongle on your PC. It only takes one if no other dongle does

The radios in NekoVR and Tundra receivers don't do this, as they're right next to each other and it wouldn't help. You can turn it on from the dongle manager if you want to

- A main dongle can use up to 2 repeaters (**R1** and **R2** in the dongle manager)
- Repeaters only work when a device is losing data. They stay on standby when everything is fine
- You don't have to plug it into your PC. You can plug it to the wall or to a powerbank. Put it somewhere away from the dongle, like next to your bed or on the other side of your desk!
- Repeaters get updated wirelessly together with their main dongle, see [Updating](#updating)

You can see what a dongle is doing from its LED (the Kuroshin and the Valve Index don't have one). If your dongle has a single color LED, it shows the same patterns in its own color

| LED | What it means |
|---|---|
| Blue | Main dongle on the PC |
| Cyan | Main dongle on a charger |
| Yellow | Repeater, helping the main dongle right now |
| Yellow, slow pulse every 2 seconds | Repeater on standby |
| Red, fast pulse | Repeater with a weak signal to the main dongle, move it closer |
| Purple, pulsing once a second | Repeater looking for a main dongle |

The LEDs turn off after a minute when nothing changes, so they don't light up your room all night. They turn on again for a minute when something changes, like when a device connects or disconnects, and they stay on while pairing. If you want to keep them on, enable **Keep LED always on** on the dongle manager's Repeater page

If you don't want a dongle to become a repeater (for example if there are two PCs in the same room with their own dongles), click **Disable repeater mode** on the dongle manager's Repeater page. The dongle remembers it

## The dongle manager

You can open the dongle manager with **Dongle Manager** on the installer, or from the package's `apps` folder (`doorman-dongle-manager`). It works with or without SteamVR running

<img src="../images/dongle-manager.png" alt="The dongle manager" width="720">

- **Overview** shows everything about your dongle and the devices on it, like their battery, signal and loss. You can click on a device's name to change it, and turn all of them off with **Turn off all devices**. **Health** compares your devices with each other and tells you which ones are doing worse than the others. You can hover over it to see the numbers. It only works while the dongle manager is open and needs at least 3 devices to be on
- **Slots** shows each slot on its own. You can pair a device to a slot, rename it or unpair it here. **Unpair all** unpairs everything, so you'd have to pair all of your devices again

<img src="../images/dongle-manager-slots.png" alt="The dongle manager's slots" width="720">

- **Paired devices** shows every device the dongle remembers, including the ones that don't have a slot. You can rename or unpair them here

<img src="../images/dongle-manager-paired.png" alt="The dongle manager's paired devices" width="720">

- **Radio** shows the details of the connection for each device, like how many packets were lost or corrupted. It's useful when a device keeps dropping out

<img src="../images/dongle-manager-radio.png" alt="The dongle manager's radio counters" width="720">

- **Channels** shows the loss on each channel. The dongle stops using bad channels for a while (they're shown in grey). You can block channels yourself, scan the 2.4 GHz band and change when the dongle should drop a channel
  - **Tolerate packet unreliability** skips lost packets instead of waiting for them. This keeps the latency low when you're losing a lot of packets, but tracking can be a bit rougher. Off by default
  - **Split channels four ways** gives each radio 4 channels of its own. Use this if you have a receiver with 4 or more radios in use, like NekoVR's

<img src="../images/dongle-manager-channels.png" alt="The dongle manager's channels" width="720">

- **Timing** changes how the dongle talks to your devices. **3 Adaptive** is the default and the one you should use. Generally, you don't have to touch this
- **Repeater** shows your repeaters, which devices they hear and how much they help. You can turn each repeater off and on to compare. **Placement and LED guide** shows you where to put a repeater and what its LED means, and **Disable repeater mode** stops a dongle from becoming one

<img src="../images/dongle-manager-repeater.png" alt="The dongle manager's repeater page" width="720">

- **Firmware** shows the firmware version of the dongle. You can restart it, update it manually and enable **Compatibility Mode** here (see [Troubleshooting](#troubleshooting)). Normally you don't need to update from here as dongles get updated for you
- **Testing** has the experimental options. **Enable experimental power saving** makes Index controllers and Vive Tracker 3.0s last a bit longer (about 4% on the battery tests). It turns off when the dongle restarts
- **About** shows the version

If you have more than one dongle, you can switch between them at the top left

## Updating

`openhouse-updater` (in the package's `apps` folder) updates your dongles, devices and repeaters
- If the firmware of a device is too old to work with your openhouse version, it gets updated automatically when SteamVR or Monado starts
- If the firmware is older but still works, SteamVR shows that the device needs an update. Click **More info** on it to start the update. On Monado, you get a desktop notification instead
- If the firmware of a dongle doesn't match your openhouse version, the updater opens when SteamVR or Monado starts and updates it

You can also open it with **Update Devices** on the installer's main page

<img src="../images/updater.png" alt="openhouse-updater" width="360">

The updater shows your dongles along with their devices and repeaters, and which ones need an update. If you have more than one dongle, pick it first

1. **Turn on every device paired to that dongle** so they get updated too. Devices that are off get skipped
2. Click **Update**

Each device restarts when it's done (except for 1.0 trackers and original HTC Vive controllers). If a device doesn't restart or doesn't work properly, turn it off and turn it back on. If the update fails and the device doesn't connect to the dongle anymore, plug it in with a cable and flash it from **Flash Firmware** (Wired)

Repeaters get updated wirelessly through their main dongle, so you don't have to plug them in. If a repeater has its own devices paired to it, it gets skipped as it could belong to another PC. You can update that one over USB instead

Dongles keep two copies of their firmware and only switch to the new one after it's fully written and checked, so your dongle won't break if the update gets interrupted

Devices only accept wireless updates from the dongle they're paired to, so nobody else can update them. If the **Key** column on the dongle manager says **other dongle**, pair the device again to be able to update it wirelessly. It will keep tracking without doing this too

## Restoring

<img src="../images/installer-restore.png" alt="Restoring the original firmware" width="640">

**Advanced > Restore Stock Firmware > Trackers & Controllers** puts the original radio firmware back on your devices with a cable. It uses the firmware from your SteamVR installation. Do this before going back to SteamVR's own driver. After that, you can pair your devices to your Valve/HTC dongles like before

You don't need to restore your dongle. If you want to use it for something else, flash it through its bootloader. For the Valve Index, NekoVR and Tundra receivers, you can restore them from the same page

## Troubleshooting

- **The dongle doesn't show up in update mode:** try another USB port or cable. For the Pro Micro, short RST and GND twice quickly as doing it once only restarts it
- **A device keeps dropping:** check the Radio and Channels pages of the dongle manager. Keep the dongle somewhere it can see your play space, a USB extension cable helps a lot with this. If it only drops in one part of the room, use a [repeater](#repeaters)
- **Two dongles next to each other:** keep them a bit apart if you can. The stronger ones (like the Holyiot) can interfere with each other when they're side by side
- **My devices don't connect to the Doorman dongle:** make sure you flashed your devices with Doorman firmware too, not only the dongle ([Flashing your devices](#flashing-your-devices)). Also check if they're paired to it ([Pairing](#pairing))
- **The dongle keeps disconnecting or says USB fail-safe:** the USB port or hub might not be keeping up. Try replugging the dongle. If that doesn't solve it, move it to another USB port. You can also enable **Compatibility Mode** on the dongle manager's Firmware page, which reduces the amount of devices a dongle can support from 10 to 4 so the USB controller isn't overloaded as much
- **A device doesn't connect after an update:** plug it in with a cable and flash it with **Wired**
- **SteamVR's pairing menu doesn't find the device:** make sure openhouse is installed, as this only works with it
