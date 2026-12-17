# NekoVR receivers: Doorman over USB

NekoVR sells multi-radio SteamVR receivers: several nRF52840 radios behind a USB hub (WCH `1A86:8091`/`809E`, or Terminus `1A40:0201`), each
running Valve's bootloader and NekoVR's build of Valve's radio app. Facts from hardware tests on `xpc` (Windows)
on 2026-12-04/05/06, plus checks against SteamVR's files and the installer code (2026-12-06). Work items:
`nekovr-todo.md`.

**Short version**

- Valve's signing key isn't needed: the bootloader accepts our init packet (SDK 15.2 signature flaw,
`index-radio.md`), and Doorman runs on these radios.
- Through NekoVR's hub the transfer must be paced (PRN 1, ≤256 B writes). The installer does this since #206.
- We have NekoVR's synced radio app (1619830293, `doorman/valve_radio/`), from NekoVR's creator, with permission to use it
for restoring only. Restore puts it back on a synced receiver's radios, and SteamVR's `gd_*_dfu.zip` on an Index HMD one's.
- All 8 radios read (the 7-radio board's 7, plus `03A54FC33C`) carried the same NekoVR app: version **1619830293**, 172672 B.
The 4-radio board's other 3 were overwritten on 12-05 without being read.

## Hardware


| Receiver | Hub         | Radios (USB serial = chip id + `-<hub port>YX`)                                                                              | State on 12-06 (unless dated)                     |
| -------- | ----------- | ---------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------- |
| 4-radio  | `1A86:8091` | `41A64725E3-1YX`, `80B35AB0E0-2YX`, `03A54FC33C-3YX`, `C7B270B866-4YX`                                                       | all 4 on Doorman (Index build), NekoVR's app gone |
| 7-radio  | `1A86:809E` | `C8721E2F1C-1YX`, `4F2971C39E-2YX`, `45284669CE-3YX`, `C2AE2470CE-4YX`, `C26D2C22E3-5YX`, `49B3D968F0-6YX`, `48C794238F-7YX` | all 7 on NekoVR's app, never written              |
| 7-radio  | `1A40:0201` | `4A11EF7036-1YX`, `4C70D54E83-2YX`, `8541FC6C3C-3YX`, `0C37B7B0E0-4YX`, `08BF30F170-5YX`, `0D2AB5278B-6YX`, `CEA7703C76-7YX` | 12-11: a user's, all 7 on NekoVR's app (from their USB device dump) |
| 1-radio  | none (root port) | `01EA4D563C-1YX`, HID only, parent `USB\ROOT_HUB30` | 12-17: a user's single dongle on NekoVR's app (probe); handled on the Valve Index page |


**On USB with NekoVR's app** (checked on all 7 radios of the 7-radio receiver, 12-06):

- `28DE:2102`, bcdDevice `0x0100`, "Valve Corporation" / "Valve VR Radio", **one HID interface**
(usage page `0xFF00`, usage 1), no CDC. Windows driver: `HidUsb` (`input.inf`).
- The serial suffix digit equals the radio's hub port (location path `…#USB(n)` ↔ `-nYX`, on every radio
of both boards).
- HID report descriptor: 2648 B, byte-identical on all 7.
  - Input reports: `0x23` (29 B), `0x24` (58 B), `0x26` (1 B).
  - Output report: `0x01` (63 B).
  - Feature reports: `0x01`–`0x7F` and `0xFF`, mostly 63 B.
  - Not compared with Valve's app (no radio running Valve's app was plugged in).
- `lighthouse_console` (build 11288052):
  - It lists and opens every radio and prints "Triggered keepalive (succeeded)".
  - It also prints "Unable to request config start from device".
  - `version` and `deviceinfo` print nothing.

**In the bootloader:** `28DE:2104`, CDC "USB Serial Device (COMn)", serial `<chip id>-RYB`. The installer
gets there with feature report `FF 90 04 "zot!"`. The bootloader has **no timeout** (it stayed 28 min); a
power cycle leaves it when the app is valid. After an abort (`0x0C`) the app is back in 2.5–3.2 s.

**Chip** (bootloader opcode `0x0A`, the same on the 8 radios read): nRF52840, variant `AAD0`, 1 MB flash, 256 KB
RAM, `0x1000` pages. Bootloader MTU 2051.

**Image table** (opcode `0x0B`): identical on the 8 radios read, before any write: the 7-radio board's 7 (12-06)
and `03A54FC33C` (12-04).


| #   | Type        | Version                                  | Address   | Length (as reported) |
| --- | ----------- | ---------------------------------------- | --------- | -------------------- |
| 0   | bootloader  | 1550036638 (2019-02-13)                  | `0xE0000` | `0x1E000`            |
| 1   | SoftDevice  | 6001001 (S140 6.1.1)                     | `0x1000`  | `0x26000`            |
| 2   | application | **1619830293** (2021-05-01 00:51:33 UTC) | `0x26000` | `0x2A280` (172672 B) |
| 3   | —           | type 255 (empty)                         |           |                      |


**Compared with SteamVR's radio packages** (`SteamVR/drivers/indexhmd/resources/firmware/radio/`; versions decoded
from the init packets, 12-06):


| Package                 | Bootloader          | SoftDevice        | App version             | App size, sha256           |
| ----------------------- | ------------------- | ----------------- | ----------------------- | -------------------------- |
| `gd_1553895605_dfu.zip` | 1550036638, 52508 B | 6001001, 151016 B | 1553895605 (2019-03-29) | 172560 B                   |
| `gd_1558748372_dfu.zip` | 1550036638, 52508 B | 6001001, 151016 B | 1558748372 (2019-05-25) | 172672 B, `81c91b7d…04329` |


- NekoVR's bootloader and SoftDevice report the same versions as Valve's (not byte-compared).
- Their app is the same size as Valve's newest app but has a newer version number.
- **It's a separate build:** flashed with Valve's 1558748372 app, the same radio enumerates as `-RYB` with
HID + CDC (composite device). With NekoVR's app it's `-3YX`, HID only.
- All init packets carry hw_version `0x2102`.
- **The version is only a label:** it's what NekoVR declared when they flashed the app. The bootloader can't
check the code behind it.

**Strap pins**

- NekoVR's open-hardware single-radio dongle ([oshwhub.com/NekoVR/nrf52840_dongle](https://oshwhub.com/NekoVR/nrf52840_dongle), 2021-12-18):
"使用Index的固件需修改配置电阻为P0.24/P1.3/P1.4（Index固件短接三个里面的任意一个即可）（默认板载的是P0.02，P0.04和P0.06）".
Index firmware needs any one of P0.24/P1.3/P1.4 strapped; the board ships strapped on P0.02/P0.04/P0.06.
- It also says the config resistors are broken out "to make changing the serial number easy" (引出配置电阻，方便序列号修改),
which supports the straps setting the `-nYX` suffix.
- Guess: NekoVR's app reads different strap pins from Valve's app. That would explain why Valve's app names
itself `-RYB` on this board.

**Pins in Valve's app** (from an earlier disassembly of `temp_app_stamped.bin`, not NekoVR's build). A quick
literal scan on 12-06 didn't reproduce these, so treat them as unconfirmed:

- P0.24 and P1.01–P1.04: strap inputs with pull-ups, read at boot.
- P0.26 / P1.05: sync, tied to TIMER3; the straps decide which way each pin drives.
- P0.27: pulses from the radio's ADDRESS event to its PAYLOAD event.
- P0.00: input tied to a timer and USB start-of-frame.
- No amplifier switching; LED pin not found.

**Board sync (inferred, not measured):**

- Probably the radios on one board share a GPIO sync line.
- Kotletka-Dongle-2.0's README ([https://github.com/Kot-Kotletka/Kotletka-Dongle-2.0](https://github.com/Kot-Kotletka/Kotletka-Dongle-2.0)) describes Tundra's SW3/SW4 dongles
("Tundra SW"): "the radio chips of one board are synchronized through a GPIO pin"; some chips start their tick with
the main chip, the others 0.75 ms later; a tracker sends DATA every 1.5 ms. Kotletka's own dongles instead sync to
USB SOF (1 ms), with no wire.
- That README doesn't name NekoVR, and nothing has been measured on NekoVR's board.

## Doorman on these radios (installer code, `NekoVR-Hub-Addition` 0a443e3)

- **Three Doorman builds** (`doorman_boards.hpp`) use the Valve two-bank layout: a stub at `0x26000`
(`ld/stub_valve.ld`), banks at `0x41000`/`0x89000`. None drives GPIO: no `led` and no `fem` in the board JSON, so
`BOARD_HAS_LED` and `BOARD_HAS_FEM` are 0. They can't fight the sync lines, and they ignore them.
  - Board 4 `idx`, "Doorman Valve Index Radio". This is what the 4-radio board ran on 12-06.
  - Board 23 `nekovr` (`doorman/boards/nekovr.json`), "Doorman NekoVR Radio", for an Index HMD receiver.
  - Board 24 `nekovr_sync` (`doorman/boards/nekovr_sync.json`), "Doorman NekoVR Sync Radio", for a synced receiver.
  - The installer's NekoVR Flash uses `NekoImage(sync)`: 24 on a synced receiver, 23 on an Index HMD one. It moves
  radios on another build onto it.
- **DFU** (`lh::dfu::Flash`, `src/common/nordic_dfu.cpp`):
  - With an init packet (every Valve-bootloader flash), it uses PRN 1 and writes of at most 256 B, waiting
  for each CRC receipt.
  - Without one (Nordic DFU dongles), it uses PRN 0 and writes of `max(16, (mtu-1)/2-1)` B.
- **Detection** (`FindNekoVrRadios`, `radio.cpp`):
  - `-<digit>YX` means NekoVR's app, and `-RYB` means Valve's app or the bootloader.
  - A Doorman radio counts when it's an Index or NekoVR build, or when it answered nothing but its product
  string matches one of them (shown as Busy).
  - A hub counts as a receiver if it has at least 3 radios, or has been seen as one before and a radio behind it
  keeps a serial seen there.
- **NekoVR page** (`ui.cpp`, `FlashNekoVrRadios`):
  - One radio at a time, each verified on its hub port (≤20 s) before the next.
  - Flash checks the firmware version, the build (23 or 24), `NekoSync() == sync` and `Banked()`. Restore flashes
  `valve-vr-radio-sync.bin` on a synced receiver and SteamVR's newest `gd_*_dfu.zip` on an Index HMD one, and
  accepts the radio back as `-nYX` or `-RYB`. It fails up front if the sync image is missing (`ui.cpp:926`).
  - It stops at the first failure, and also when a flashed radio stays Busy.
- **Reach:** Flash reaches every radio not on the right build. Restore reaches every Doorman radio; bootloader
radios only through their own button (Restore all skips them).

## Synced is per receiver, not per radio (12-07)

- **Seen:** a flash left one receiver 2/2: 2 radios on board 24 (synced), 2 on board 23 (Index HMD). Restore picked per
radio too, so those 2 would have got SteamVR's Index firmware.
- **Root cause:** a complete install keeps the held version (signed at it, since e9df848). The one path that
changes it is an interrupted transfer: Valve's update is single-bank, so the radio is left without a valid app,
`ValveBootloaderInfo` then reads version 0, and `ValveInitPacket` signs at the reference's (`if (!version)
version = refVersion`, SteamVR's 1558748372). With no valid app the bootloader skips its version check (see
Safety), so that radio holds 1558748372 for good and reads as Index HMD. 12-04 on `03A54FC33C` shows it (14:22
type 255, 14:24 Restore "accepted the lower version"); which event hit the 2/2 receiver isn't recorded.
- **Rule** (`NekoVrReceiverSynced`, `lh::valve_radio::NekoSignVersion`): a receiver is synced when any radio on its
hub runs board 24 (it goes on any radio of a receiver judged synced, signed at ≥1619830293) or its bootloader holds 1619830293. The
installer reads each reachable radio's bootloader once before Flash/Restore (an image of `"-"`: nothing written),
one already in its bootloader too (an interrupted install leaves exactly that), and stops at the first synced one. A
busy radio (SteamVR, the dongle manager) counts as board 24 by its product string "Doorman NekoVR Sync Radio". With
no synced answer, a busy radio, a failed read or a picked radio missing from the scan (restarting) fails the job
before anything is written: deciding on part of the receiver could mix builds again. The answer is decided once; the
flash loop never changes it, and looks each radio up again (the read took it out of its bootloader, into its app). A synced receiver's radios are signed at `max(held, 1619830293)`, so a radio
that lost its label gets it back. Index HMD radios keep their held version.
- **No radio saying synced:** Flash and Restore write nothing and ask which the receiver came with, Valve VR Radio
(synced) or Index HMD, as NekoVR's order lists it. Names, hub PID, radio count and serials don't tell the two
apart, and the 12-05 Restore all (1.0.5-fafb6c4) signed all 4 of the 4-radio board's radios at 1558748372, so its
label is gone. Valve VR Radio signs them at 1619830293 again, so the next flash reads it.
- The NekoVR page offers Flash again to a board-23 radio on a hub with a board-24 one. With none, a Flash the job decides
synced (bootloader or the user's answer) also takes the hub's board-23 Doorman radios the page left out. The updater (which can't read
the driver's radios' bootloaders) and the installer's dongle update take board 24 on the hub as synced too.
The dongle manager's receiver title uses board 24's name if any radio runs it.
- **Not checked on hardware:** that the bootloader takes 1619830293 over a stored 1558748372 while the app is
valid (the version rule says it does).

## Test log

Raw logs: 12-04/05 in `~/nekoprobe/logs` (Linux, some UTF-16), 12-06 in `%TEMP%\nekoprobe\logs` (`xpc`).
PnP `LastArrivalDate` / `LastRemovalDate` gave the timeline; the Kernel-PnP event log had nothing useful.

**12-04, target `03A54FC33C-3YX`, SteamVR closed:**


| Time    | Step                                                                | Result                                                                                                            |
| ------- | ------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------- |
| 13:45   | Baseline                                                            | 11 radios `28DE:2102`; `lighthouse_console` attaches all; `version` prints nothing                                |
| 13:46   | `probe.py --stay`                                                   | Bootloader on COM5 in \~1 s; image table as above; stayed 28 min (no timeout)                                     |
| 14:14   | Replug                                                              | Back as `-3YX`: a power cycle leaves the bootloader when the app is valid                                         |
| 14:16   | `probe.py --stay` again (`2b-stay-again.txt`)                       | Bootloader, same table                                                                                            |
| \~14:18 | Installer v1.0.5, Doorman > Index radio                             | "the dongle went away". COM5 wedged: writes time out (v1.0.5 wrote unpaced 1 KB chunks)                            |
| 14:22   | Replug                                                              | Still in the bootloader, **image 2 = type 255**: init packet accepted, app invalidated. The signature trick works |
| \~14:24 | Installer v1.0.5, Restore                                           | 2 % (one 4 KB object), then wedged again. The bootloader accepted the lower version 1558748372                    |
| 14:28   | `flash.py … stock --version 1619830293` (PRN 1, 256 B)              | **OK**, 172672 B in 44 s. Boots `-RYB`, HID + CDC                                                                 |
| 14:32   | `flash.py … idx-image.bin` (v1.0.5 `idx.zip`, 43432 B, fw `0x0038`) | **OK** in 12 s → `6767:0727` "Doorman Valve Index Radio" `E2433BE7DBAA4D2A`, 5 HID interfaces                     |
| \~14:44 | Dongle Manager                                                      | "Valve Index", firmware 56, 16/16 channels; nothing to pair, so tracking untested                                 |
| 19:56   | Installer 1.0.5-cd30f9c (#206 paced DFU), Restore                   | **OK**, \~8 s transfer → `-RYB`                                                                                   |
| 19:58   | Same build, Install Doorman                                         | **OK** → `E2433BE7DBAA4D2A` on hub port 3. Capture: `~/nekoprobe/logs/nekotest-194453`                             |


**12-05, installer 1.0.5-fafb6c4 (`nekovr-receiver`), 4-radio board:**


| Time  | Step                           | Result                                                                                                                      |
| ----- | ------------------------------ | --------------------------------------------------------------------------------------------------------------------------- |
| 09:12 | Doorman > Dongle > Valve Index | No receiver radio listed; it points to the NekoVR receiver page                                                             |
| 09:12 | NekoVR receiver page           | Warning, then 4 radios: 1, 2, 4 on NekoVR's firmware, 3 on Doorman 0038                                                     |
| 09:13 | Flash all                      | **OK** in 27 s. Ports 1 `6A68DFF46A0A59DA`, 2 `8806BD1DCFD07A83`, 4 `6B177D81BBDE60BC`. **NekoVR's app is gone from all 4** |
| 09:14 | Restore all (`gd_1558748372`)  | **OK** in 56 s, all 4 on Valve's app (`-RYB`)                                                                               |
| 09:15 | Flash all                      | **OK** in 27 s, same Doorman serials. Capture: `~/nekoprobe/logs/nekotest-091118`                                           |


**12-06, 7-radio board, read-only** (nothing written):

- PnP snapshots before/after, HID descriptors, `lighthouse_console`, `probe.py` (no `--stay`) on all 7. Results in
Hardware above; all 7 came back as `-nYX` on the same ports.
- Logs: `140643-neko7-before`, `141455-neko7-after`, `*-neko7-hid`, `*-neko7-lhc`, `neko7-probe-1…7`.

## Safety

- **Only the app region (`0x26000`) is ever written.** The bootloader and SoftDevice never are.
- **An interrupted transfer** leaves the radio in its bootloader. A replug makes it answer again, and a flash
or restore then works. Nothing bricked in 2 stalls.
- **The version rule** didn't block anything:
  - The bootloader took the stored version for both images.
  - With the app invalid, it also took the lower 1558748372.
- **Restore is the original** on a synced receiver: it writes NekoVR's own app (`valve-vr-radio-sync.bin`).

## Tools (outside the repo)

They live in `~/nekoprobe/` (Linux) and `%USERPROFILE%\nekoprobe\` (`xpc`). On Windows, run them with
`uv run --no-project --with hidapi --with pyserial python …`.

- `probe.py SERIAL [--stay] [--log F]`
  - Only bootloader opcodes `09/07/0A/0B/0C` are allowed (ping, MTU, hw version, image table, abort);
  anything else fails an assert.
  - Without `--stay` it aborts back to the app and watches for 45 s.
- `flash.py SERIAL PACKAGE.zip [IMAGE.bin|stock] [--version N] [--chunk 256] [--log F]`
  - Python port of `FlashIndexRadio`, PRN 1, with a timestamped log.
  - It needs the radio already in its bootloader (run `probe.py SERIAL --stay` first), and refuses a radio
  whose image 1 isn't the SoftDevice at `0x1000` (Index layout).
- `swd.ps1 probe|lock|dump NAME` + `nrfswd.tcl`
  - Read-only SWD (Pico debugprobe, xPack OpenOCD 0.12.0-7). Never run yet.
  - `dump` refuses a locked chip, reads flash ×3, UICR and FICR, and checks that the hashes match.
  - It never recovers or erases (that would wipe the app).
- `snap.ps1 NAME`: PnP snapshot with parent and location path.
- `lhc.ps1 NAME a,b,c`: `lighthouse_console` list, plus `version`/`deviceinfo` per serial.
- `doorman/tools/dongle.py` reaches the radio builds (info, `sync`, pairing). Only `flash`, `bank-update`,
  `dfu` and `crash-test` filter on "Doorman Dongle" (asked for a radio, they say so); radios update through
  the installer. Use the repo copy: xpc's
  `nekoprobe\dongle.py` is the 12-04 one and can't see radios.

## Open questions

- **NekoVR's app:** what exactly did they change (strap pins, single HID interface, sync)? Diff their `.bin`
(`doorman/valve_radio/`) against Valve's `gd` build.

