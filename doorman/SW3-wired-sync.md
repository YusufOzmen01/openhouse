# Tundra SW3 wired sync

This experimental build targets the SW3 with hardware IDs 1, 3 and 4 and a shared
P1.05 line. USB radio numbers can differ from those IDs. Board number 24 alone
doesn't identify this wiring. Don't install these images on NekoVR receivers or
other hardware with unverified wiring.

## Install from Doorman Firmware Updater

This path is for an SW3 already running the two-bank Doorman **Multi Receiver
(Valve VR Radio)** firmware (board 24). It does not convert factory firmware.
The tested SW3 uses a 1A40:0101 hub with radios on USB ports 1, 2 and 4.
The hub and ports help narrow down the choice but cannot prove the wiring.

1. Use a package that includes the updated Doorman Firmware Updater,
   Dongle Manager, driver and `firmwares/dongle/sw3.zip`.
2. Open the updater manually and select the receiver. With all three main
   radios connected, choose **Install Tundra SW3 firmware...** under **Radios**.
3. Check the receiver and radio serials. Only confirm **Install on this SW3**
   on a Tundra SW3. This writes the inactive banks and leaves paired device
   firmware alone. Wait for all three radios to return as **Tundra SW3**.
   If interrupted, reconnect the receiver and repeat to finish the remaining radios.
4. Use **Update** for future releases. The updater selects `sw3.zip` by board
   ID 25. Normal updates on board 24 continue to use `nekovr_sync.zip`.

For a local build run `make -C doorman/dongle-fw sw3`. The package is
`doorman/dongle-fw/build/zips/sw3.zip`. It also builds with the other boards.

## Enable wired sync

In Dongle Manager, on the receiver page, select **Wired sync** with all three radios in their
normal main role. The setting defaults to off and is saved on each radio.
Check all three cards after a restart. If a write fails, reconnect all three
radios and retry. Clear the checkbox to return to standard RF sync.

## Timing

Hardware ID 1 drives the open-drain line. IDs 3 and 4 capture its transitions.
RF JOINs still carry the schedule. Followers use qualified edges for phase
correction, ignore errors within ±2 µs and fall back to RF timing when edges
are missing or disagree with a fresh RF reference.

After 1.2 seconds without the primary's JOINs, ID 3 can lead over RF.
ID 4 follows it. Two primary JOINs within 400 ms restore the original leader.
Failover keeps the remaining radios in step. Devices paired to a failed radio
still need that radio to reconnect.

## Channels

When the three radios report the same hybrid group and are the only Doorman
dongles open, the driver assigns channels as slots become active and holds a
radio's share for 12 seconds after the last slot goes idle.

**Keep SW3 channel groups fixed** under **Channels** reserves all three shares
even when idle and stops automatic boundary changes. This host setting
(`doormanChannels.stableMultiReceiver`) defaults to off. With the default
channel rules the shares contain 5, 5 and 6 channels. Each radio can still
skip noisy channels within its share. Reserving idle shares leaves fewer
channels for active radios. Incomplete groups, mixed setups and standard
RF sync use the usual channel planner.
