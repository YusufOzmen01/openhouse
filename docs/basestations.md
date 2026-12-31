# Base stations

[Back to the README](../README.md)

- [Base stations](#base-stations)
  - [Turning base stations on and off](#turning-base-stations-on-and-off)
  - [lhbs: up to 4 Lighthouse 1.0 base stations](#lhbs-up-to-4-lighthouse-10-base-stations)
    - [Flashing](#flashing)
    - [Setting the channels](#setting-the-channels)
  - [Mixed 1.0 and 2.0 base stations (experimental)](#mixed-10-and-20-base-stations-experimental)

## Turning base stations on and off

You can turn your basestations on and off over bluetooth using the openhouse overlay, and change the channels of your 2.0 lighthouses! **A bluetooth adapter is required to use this feature!**

<img src="../images/overlay-base-stations.png" alt="Base stations in openhouse-overlay" width="720">

1. Open openhouse-overlay's **Base stations** page and tick **Manage base stations**
2. openhouse will find your base stations and match them with the ones in your room. Your devices need to see a base station at least once for this to work
3. Tick **Turn on and off with openhouse** if you want them to turn on when SteamVR or Monado starts and turn off when it closes

For 2.0 base stations, you can pick between **Standby** (they wake up faster) and **Off**, and you can change their channels from the **Channel** box. Two 2.0 base stations can't work on the same channel, so give each of them a different one

You can turn on your base stations from the overlay even if your devices don't see them yet. **All on** and **All off** work on all of them at once

If you don't want a base station to turn on with openhouse, untick **Turn on automatically** on it. You can still turn it on yourself, and it will still turn off when SteamVR or Monado closes. Resetting the room doesn't change this setting

If openhouse can't find a base station when it starts, it keeps looking for it for up to a minute. 2.0 base stations can't tell if they're on or off over Bluetooth, so you might see **sent, not confirmed** until one of your devices sees them

## lhbs: up to 4 Lighthouse 1.0 base stations

> [!CAUTION]
> **Only for Lighthouse 1.0 base stations** (the ones that came with the original HTC Vive). It will brick 2.0 base stations!

lhbs is a custom open source firmware for HTC 1.0 basestations. It does everything the original firmware does, like using the A/b/c channels, and lets you **use more than 2 basestations together with the multi-station mode**

### Flashing

In the installer, go to **Flash Firmware > lhbs (1.0 Base Stations)**. You need a micro USB cable for this

<img src="../images/installer-base-station.png" alt="Flashing lhbs" width="640">

1. Confirm that it's a 1.0 base station
2. Unplug the base station's power cable
3. Hold the button on the back, plug the micro USB cable into your PC, then plug the power cable in and let go of the button
4. The installer will find it and flash the firmware
5. When it asks, hold the button again and plug the power back in so it can check if everything is written properly

You can't brick a 1.0 base station by doing this. If you want the original firmware back, go to **Advanced > Restore Stock Firmware > 1.0 Base Stations**

### Setting the channels
Press the button on the back of the base station to change its channel. With lhbs, it goes `A` -> `b` -> `c` -> `1` -> `2` -> `3` -> `4` and back to `A`. The channel is saved, so you only need to do this once

- `A`, `b` and `c` are the normal channels. They work the same way as the original firmware (for 1 or 2 base stations)
- `1` to `4` are the multi-station channels (for 2 to 4 base stations)
  - Set **one** base station to `1`. This one is the master
  - Give every other base station a different number (`2`, `3`, `4`). Two base stations on the same number won't work
  - Every base station has to see the master's light as that's how they stay in sync (sync cables don't work in this mode)
  - You don't have to use every number. If you have 3 base stations, `1` `2` `3` is fine
- Don't mix the normal and the multi-station channels in one room. All of them should be on `A`/`b`/`c`, or all of them should be on `1`-`4`

openhouse detects the multi-station mode automatically, so you don't need to change any settings. SteamVR's own driver can't use the multi-station channels, so switch back to `A`/`b`/`c` if you go back to it

## Mixed 1.0 and 2.0 base stations (experimental)

With openhouse, you can use 1.0 and 2.0 base stations together in one room! To turn it on, go to **Mixed basestations > Enabled** on openhouse-overlay's Settings page, or set `"mixedLight": true` in `settings.json`. There are a few things you should know

- **You can't use devices that don't work with 2.0 base stations.** These are the original HTC Vive headset, the Vive wands and the 2017 Vive trackers (the ones with a grey power button instead of a blue one)
- **The headset always stays in 2.0 mode.** With **Headset times the 2.0 stations**, it helps your other devices with the timing of the 2.0 base stations so they don't have to switch as often. If you turn this off, your headset's view will go blank every time a switch happens
- **The headset also removes some of the wobble from your other devices** with **Rotor reference** (on by default). The rotor in a 2.0 base station doesn't spin perfectly evenly, which shows up as a small wobble on your controllers and trackers in this mode. The headset can measure that and fix it for the others while it sees the same base station
- **1.0 as fallback only** is a test and it's off by default. With this, your devices use 2.0 light as long as they can (it's more stable) and only use the 1.0 base stations when the 2.0 ones can't see them
- **You can turn this off for controllers or trackers separately** if you only want to use it on one of them
- **The first few minutes might be a bit rough**, as openhouse has to figure out if you're in a mixed room
- **Learning the room takes longer** than it does with one kind of base station. This is normal, so give it some time
- If you have a problem with the room or the tracking, click **Reset room** in openhouse-overlay or delete `roommap.json` ([Configuration](configuration.md#files))
