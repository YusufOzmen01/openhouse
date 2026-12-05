# NekoVR receivers: Doorman over USB (test of 2026-12-04)

NekoVR sells multi-radio SteamVR receivers: one board, several nRF52840 radios behind a WCH USB hub,
each running Valve's bootloader and a NekoVR build of Valve's radio app. This records what one
controlled test on real hardware showed, so the integration (`nekovr-todo.md`) can be built on facts.

**Short version:** Valve's key is not needed. The bootloader accepts our init packet (the SDK 15.2
signature flaw, `index-radio.md`), and Doorman's Index build runs on the board. The installer's
v1.0.5 transfer stalls through NekoVR's hub, though; a transfer with a receipt per 256-byte write
works. SteamVR's "restore" puts Valve's Index app on, not NekoVR's; NekoVR's own app can't be
restored without their `.bin`.

## Hardware

Two receivers were on the test PC (`xpc`, Windows):

| Receiver | Hub | Radios (USB serial = chip id + `-<hub port>YX`) |
|---|---|---|
| 4-radio | `1A86:8091` | `41A64725E3-1YX`, `80B35AB0E0-2YX`, `03A54FC33C-3YX`, `C7B270B866-4YX` |
| 7-radio | `1A86:809E` | `C8721E2F1C-1YX`, `4F2971C39E-2YX`, `45284669CE-3YX`, `C2AE2470CE-4YX`, `C26D2C22E3-5YX`, `49B3D968F0-6YX`, `48C794238F-7YX` |

* **NekoVR app on USB:** `28DE:2102` "Valve VR Radio", **one HID interface only**. The suffix digit is the
  radio's hub port, so it most likely comes from the board's strap pins.
* **In its bootloader:** `28DE:2104`, CDC serial "USB Serial Device (COMn)", serial `<chip id>-RYB`
  (e.g. `03A54FC33C-RYB`).
* **Chip:** nRF52840, variant `AAD0`, 1 MB flash / 256 KB RAM, page `0x1000`. Bootloader MTU 2051.
* **Image table** (bootloader opcode `0x0B`):

| Index | Type | Version | Address | Length |
|---|---|---|---|---|
| 0 | bootloader | 1550036638 (same as SteamVR's `gravidongle_dfu.bin`) | `0xE0000` | `0x1E000` |
| 1 | SoftDevice | 6001001 (S140 6.1.1) | `0x1000` | `0x26000` |
| 2 | application | **1619830293** (2021-05-01) | `0x26000` | `0x2A280` (172672) |

* **NekoVR's app vs Valve's:**
  * Same length as Valve's newest Index radio app (`gd_1558748372_dfu.zip`,
    `temp_app_stamped.bin`, 172672 B, sha256 `81c91b7d…`), but a different version.
  * **It is a different build.** With Valve's app flashed, the same radio enumerates as
    `03A54FC33C-RYB`, a composite device with HID + CDC (COM6). NekoVR's app gives `-3YX`, HID only.
* **Pins in Valve's app** (disassembled from the SteamVR package, not NekoVR's build):
  * P0.24, P1.01–P1.04: strap inputs with pull-ups, read at boot. P0.24/P1.03/P1.04 match NekoVR's
    published strap pins.
  * P0.26 / P1.05: sync, tied to TIMER3; which way each pin drives depends on the straps.
  * P0.27: pulses from the radio's ADDRESS event to its PAYLOAD event (packet activity).
  * P0.00: input tied to a timer and USB start-of-frame.
  * No amplifier switching.
  * LED pin not found.
* **NekoVR's sync (inferred, not measured):** the radios on one board share a GPIO sync line. One
  chip pulses each 1.5 ms cycle and the others align to it, probably half of them 0.75 ms later so
  that replies don't land in a neighbour's receive window. This is what the Kotletka-Dongle-2.0 README
  calls "Tundra SW". Valve's app named itself `-RYB` on this board, so it likely doesn't recognise
  NekoVR's straps and may not join the board sync.
* **Doorman's Index build (board id 4) drives no GPIO** (`BOARD_HAS_LED` off, no FEM). It can't fight
  the sync lines, and it ignores them.

## Test log (2026-12-04, target `03A54FC33C-3YX`, SteamVR closed)

Raw logs: `~/nekoprobe/logs` on the Linux dev machine, `%TEMP%\nekoprobe\logs` on `xpc` (named `HHMMSS-step`).
Tools are next to them (below). The Kernel-PnP event log had nothing useful. PnP arrival and removal
times (`DEVPKEY_Device_LastArrivalDate` / `LastRemovalDate`) gave the timeline instead.

| Time | Step | Result |
|---|---|---|
| 13:45 | Baseline | 11 radios `28DE:2102`, both hubs OK. `lighthouse_console` (build 11288052) attaches all 11; `version` prints nothing for a radio; no paired device connected |
| 13:46:11 | `probe.py --stay` (feature report `FF 90 04 "zot!"`) | Bootloader on COM5 in ~1 s, image table as above. **No timeout:** it stayed until 14:14:42 (28 min), when the receiver was replugged |
| 14:14–14:15 | User unplugged the 7-radio receiver and replugged the 4-radio one | **A power cycle leaves the bootloader for a valid app:** the target came back as `-3YX` |
| 14:16:50 | `probe.py --stay` again | Bootloader, same table |
| ~14:18 | **Installer v1.0.5:** Doorman > Dongle > Valve Index > "Index radio in its bootloader 03A54FC33C-RYB" | `Failed: the dongle went away` (Firmware: openhouse-idx-image.bin). The device stayed enumerated, but COM5 stopped taking writes (the read-only probe hung on write at 14:19) |
| 14:22:57 | Replug | **Stayed in the bootloader. Image 2 now `type 255`:** the init packet had been accepted and the app invalidated, so the signature trick works on NekoVR |
| ~14:24 | **Installer v1.0.5:** "Restore SteamVR's radio firmware on 03A54FC33C-RYB" | Reached **2 %** (one 4 KB object executed), then `Failed: the dongle went away`. The port was wedged again (ping: write timeout at 14:26:45). The installer declared the reference version 1558748372 (no app to read) and the bootloader accepted it |
| 14:28 | Replug, then `flash.py … stock --version 1619830293` (PRN 1, 256 B writes) | **OK:** init execute 202 ms, data executes 50 ms, 172672 B in **44 s**. Boots as `03A54FC33C-RYB`: HID + CDC, `lighthouse_console` connects ("Triggered keepalive (succeeded)") |
| 14:32:53 | `probe.py 03A54FC33C-RYB --stay` from Valve's app | Bootloader; app version 1619830293 stored (what we declared) |
| 14:32:57 | `flash.py … idx-image.bin --version 1619830293` (v1.0.5 `firmwares/dongle/idx.zip`, 43432 B, sha256 `c6260473…`, fw `0x0038`) | **OK in 12 s** |
| 14:33:16 | Check | `6767:0727` "Doorman Valve Index Radio", serial `E2433BE7DBAA4D2A`, 5 HID interfaces. The other 3 radios unchanged |
| ~14:44 | Dongle Manager (v1.0.5) | "Valve Index", `OHDG-E2433BE7DBAA4D2A`, firmware 56, 16 of 16 channels, up 10 min 40 s, 0/10 devices. No Doorman device was available to pair, so tracking is **untested** |
| 19:56 | **Installer 1.0.5-cd30f9c** (test build: #206 paced DFU + #207 wording), Restore Firmware > Valve Index | **OK:** popup shows the NekoVR line and no Index-only line; Doorman left 19:56:01, bootloader COM5, transfer ~8 s, back 19:56:13 as `03A54FC33C-RYB` (HID + COM6). "Flashed – The radio is back on SteamVR's firmware" |
| 19:58 | Same build, Install > Doorman > Valve Index on `03A54FC33C-RYB` | **OK:** bootloader 19:58:48, Doorman `E2433BE7DBAA4D2A` back 19:58:52 on hub port 3. No stderr, no crash. Capture (PnP log, snapshots, 550 screenshots): `~/nekoprobe/logs/nekotest-194453` |
| 12-05 09:12 | **Installer 1.0.5-fafb6c4** (`nekovr-receiver`), Install > Doorman > Dongle > Valve Index | **OK:** "Waiting for the headset…", no receiver radio listed, muted line pointing to the NekoVR receiver page |
| 09:12:34 | Doorman > Dongle > NekoVR receiver | Warning (3 points, "I understand"), then "NekoVR receiver, 4 radios": 1, 2, 4 "NekoVR's firmware", 3 "Doorman (firmware 0038)" |
| 09:13:05 | Flash all ("Doorman goes on 3 radios") | **OK in 27 s:** each `-nYX` → `28DE:2104 <chip>-RYB` → Doorman on its port: 1 `6A68DFF46A0A59DA` (09:13:11), 2 `8806BD1DCFD07A83` (09:13:18), 4 `6B177D81BBDE60BC` (09:13:27, re-enumerated once at 09:13:30). Radio 3 skipped (already on 0x0038). **Radios 1, 2, 4 no longer have NekoVR's firmware** |
| 09:13:37 | Dongle Manager opened (left open through the restore) | Lists the Index radios (count not readable in the screenshots; the user saw 4) |
| 09:14:31 | Restore Firmware > NekoVR receiver > Restore all (gd_1558748372_dfu.zip) | **OK in 56 s:** each Doorman → bootloader → `28DE:2102 <chip>-RYB` on its port (1 09:14:46, 2 09:15:01, 3 09:15:15, 4 09:15:27); list shows 4 × "Valve's Index firmware" |
| 09:15:51 | NekoVR receiver > Flash all (4 radios) | **OK in 27 s:** all 4 back on Doorman with the same serials (3 = `E2433BE7DBAA4D2A`). No stderr, no crash dump. Capture (PnP log, snapshots, 197 screenshots): `~/nekoprobe/logs/nekotest-091118` |

| 14:59:16 | PnP snapshot (`145916-now.txt`) | Both hubs OK, 10 radios `28DE:2102` (the 7-radio receiver replugged, all 7 back), target still `6767:0727` under `1A86:8091` port 3 |

**State at the end:**
* `03A54FC33C` runs Doorman (`6767:0727`), left there on purpose: a restore can only put Valve's
  app on (NekoVR's original is gone, see Safety), and a Doorman radio on the board is what the
  tracking test in Open questions needs. To restore anyway: `flash.py 03A54FC33C-RYB
  gd_1558748372_dfu.zip stock --version 1619830293` after `probe.py --stay`.
* The other 10 radios are on NekoVR's app, unchanged.

**Raw output behind the table** (trimmed):

```
# 2-stay.txt, 13:46:11: probe.py --stay on the untouched radio
bootloader: COM5 VID:PID 28DE:2104 serial=03A54FC33C-RYB
hw version: part 52840 variant 41414430 rom 0x100000 ram 0x40000 page 0x1000
  type 2 (bootloader)  version 1550036638 addr 0xe0000 len 0x1e000
  type 0 (softdevice)  version 6001001    addr 0x1000  len 0x26000
  type 1 (application) version 1619830293 addr 0x26000 len 0x2a280 (172672)

# 4b-after-replug-readout.txt, 14:23:24: after the installer's failed flash
fw image 2: type 255 (unknown) version 0      <- app invalidated: init packet accepted

# 5b-restore-py.txt, 14:28:40: flash.py stock, PRN 1, 256 B writes
14:28:40 +   0.21s PRN = 1
14:29:24 +  44.06s   execute @172032 ok (50 ms) 172672/172672 (100%)
14:29:24 +  44.06s DONE: image written; the bootloader activates it and resets
```

## Why the installer stalls

`lh::dfu::Flash` (`src/common/nordic_dfu.cpp`) is used for every Nordic and Valve DFU:
* It sets PRN 0 (no receipts) and streams writes of `(mtu-1)/2-1` = 1024 bytes. Windows
  `WriteTotalTimeoutConstant` is 2000 ms.
* Through NekoVR's WCH hub the bootloader's USB stops taking data: the write times out, `Write`
  returns false, and the installer reports "went away".
* After that the bootloader is wedged until a power cycle.
* The same code works on a real Index (the radio sits on the headset's own hub).

**What worked:** PRN 1 and 256-byte writes, waiting for each receipt (opcode `0x03` notification).
That's ~4 KB/s. The cause on the radio's side isn't known (flash erase/write stalls versus USB
buffering through the hub). It's enough that pacing avoids it.

## Safety: what we now know

* **Never written:** the bootloader and SoftDevice. Only the app region at `0x26000` is.
* **An interrupted or wedged transfer** leaves the radio in its bootloader. A replug brings it back
  answering, and a flash or restore then works. Nothing bricked in 2 stalls.
* **The version rule** didn't get in the way:
  * The bootloader took the stored version (1619830293) for both images.
  * With the app invalid, it also took the lower reference version 1558748372.
* **Restore ≠ original:** SteamVR's package holds Valve's app. NekoVR's needs their `.bin`, or an SWD
  read of another radio (only if it isn't read-protected).
* **Pairing:** not checked. Nothing was paired to the target before the test.
* **Board sync with a Doorman radio on the board:** not observed. Nothing was paired to the 3 stock
  neighbours.

## Tools (outside the repo)

`~/nekoprobe/` on the Linux dev machine (and `%USERPROFILE%\nekoprobe\` on `xpc`). Run them on Windows with
`uv run --no-project --with hidapi --with pyserial python …`.

* `probe.py SERIAL [--stay] [--log F]`
  * Puts a stock radio in its bootloader and reads ping, MTU, hw version and the image table.
    It also accepts a serial that is already in its bootloader.
  * Without `--stay` it aborts back to the app and watches for 45 s.
  * Its opcodes are read-only.
* `flash.py SERIAL PACKAGE.zip [IMAGE.bin|stock] [--version N] [--chunk 256] [--log F]`
  * A Python port of `FlashIndexRadio` + `ValveInitPacket` with PRN 1 and a timestamped log of
    every object.
  * It refuses anything without the SoftDevice at `0x1000`.
  * **This is the restore path for NekoVR until the installer is fixed.** Use
    `gd_1558748372_dfu.zip` from `SteamVR/drivers/indexhmd/resources/firmware/radio/`.
* `swd.ps1 probe|lock|dump NAME [-Speed 1000]` + `nrfswd.tcl`: read-only SWD through a Pico
  `debugprobe` (CMSIS-DAP) and xPack OpenOCD 0.12.0-7 (`%USERPROFILE%\tools\openocd`, target
  script `target/nordic/nrf52.cfg`).
  * `lock` prints APPROTECTSTATUS, FICR part/variant and UICR APPROTECT.
  * `dump` refuses a locked chip, then reads flash ×3, UICR and FICR to `%TEMP%\nekoprobe\dumps\NAME`
    without halting, and checks that the 3 flash hashes match.
  * It never recovers or erases (`nrf52_recover` / `nrf5 mass_erase` would wipe the app).
* `snap.ps1 NAME`: PnP snapshot of radios, bootloaders, Doorman, hubs, with parent and location.
  `lhc.ps1 NAME a,b,c`: `lighthouse_console` list + `version`/`deviceinfo` per serial.
* `doorman/tools/dongle.py` doesn't find an Index-build Doorman radio (the name filter), see
  `nekovr-todo.md`.

## Open questions

* **Tracking:** does a Doorman device pair and track through a NekoVR radio? Two Doorman radios on
  one board?
* **NekoVR's app:** what exactly did NekoVR change (straps → serial suffix, single HID interface,
  sync)? Asking them for the `.bin` answers it and gives a true restore.
* **Valve's app on this board:** does it still track stock trackers, and does it hurt its
  neighbours' sync?
