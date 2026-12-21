# Tundra SW3 wired sync

All Tundra SW radios use the standard **Tundra Receiver** firmware
(board 25, `firmwares/dongle/tundra.zip`). Use the normal Doorman installer
and updater. A receiver still running a NekoVR image (board 23 or 24)
will not gain wired sync through a normal NekoVR update.

For a local build run
`make -C doorman/dongle-fw build/zips/tundra.zip`.

## Detection

Only the Tundra build samples P0.02, P0.04 and P0.06 at startup. The three
active-low bits identify a radio within a receiver. They cannot identify
the manufacturer on their own. The firmware restores the pin configuration
after sampling. Unstable readings and IDs outside 1, 3 and 4 leave wired
sync unavailable, including when a setting was saved previously.

Dongle Manager offers the control for a single hub with exactly three
radios reporting those three distinct IDs. USB port numbers can differ
from the strap IDs. Only enable it on a verified SW3 with shared P1.05.
Each radio rechecks its own ID and saved group on startup. It cannot
check the other radios' straps over USB.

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
