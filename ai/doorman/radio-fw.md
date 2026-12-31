# doorman radio firmware (`doorman/radio-fw`)

One source file (`src/main.c`) for two targets:
* default: Vive Tracker 1.0, nRF51822 (`radio.ld`: app at 0x400, 0x1570 RAM). Image is a raw `.bin`.
* `TARGET=idx` (`-DDML_IDX`): Valve's nRF52832 radio module (Index controller family; `radio_idx.ld`:
  app at 0x1000). Builds `radio.bin` plus `radio_idx.fw` (the SteamVR `.fw` container, made by
  `tools/radio_image.py container`).
* `DIAG=1` (dev only, never released): noinit staging counters, a 96-entry SPI trace, air `'D'` dump and
  extended `'X'` replies (`tools/air_update.py info|trace`).

The device's main MCU keeps its stock firmware and talks to this radio over SPI with the stock frame
protocol (IMU `p`, light `q`, buttons, feature `P` tunnelling, pairing, link state). The radio carries
those frames over the doorman air link (`protocol.md`).

## Flash layout

| Region | Tracker 1.0 (nRF51) | Index family (nRF52) |
|---|---|---|
| stock bootloader | 0x0–0x3FF (HTC, 1 KB, never touched) | 0x0–0xFFF (Valve, never touched) |
| app (this image) | 0x400– | 0x1000– |
| image header | +0x10 length, +0x18 version | +0x1C length, +0x24 version |
| staging bank | 0x10000–0x1F3FF (`STAGE_MAX` 0xF400) | 0x10000–0x1DFFF (`STAGE_MAX` 0xE000); 0x1F800 is Valve's record page (never written) |
| link key (`link-keys.md`) | 0xF800 and 0x1F400 | 0xF000 and 0x1E000 |

The running app is never erased by an update: images go to staging, get verified, and a commit marker is
written; the **stock bootloader** copies staging over the app at the next reset/power-on.

## The updater (stock protocol, kept exactly)

SPI frames from the main MCU (replies arrive with the next transfer):

| Frame | Effect | Reply |
|---|---|---|
| `Y` | open staging (offset 0) | `Y` 0 |
| `Z` + block | write the next block (48 B from Valve's main fw, ≤64 B from HTC's) | `Z` status |
| `[` + 16 B | check the 128-bit signature (`radio_image.radio_signature`, a 4-word LFSR over the padded image); on match write the commit marker | `[` 0 ok / 1 bad |
| `!` + 16 B | same check, other marker (stock's bootloader-reflash path) | `!` status |
| `0x20` | reboot into the bootloader when staging is closed and marked | |
| `\RESET` | reset | |

Replies **echo the command** (`Y 0`, `Z st`, `[ st`). Valve's main firmware counts 0x59/0x5a/0x5b/0x21 as
acks (all to one handler) and gives each step ~120 ms; HTC's LPC bootloader wants the echo. Valve's own
radio replies `Y 0` from a constant, so echo matches stock on both. An earlier 0x21-ack attempt broke USB
updates.

Over the air (downlink op `0xF0`, handled by the radio itself): `T` link timing (running totals: ADDRESS events,
seen >100 / >200 us late, answers skipped, codec frames and us, max lateness, max encode; the ADDRESS time is
captured by PPI channel 26 into TIMER0 CC[1]), `X` info, `Y` open, `Z [off u32][block]`,
`[ sig`, `R` radio reset, `s` standby (Tracker 1.0, below), `D` trace (DIAG). Used by `tools/air_update.py`.
`Z` answers `[status][staging offset u32]`: 0 taken, 2 nothing open (the radio restarted), 3 not its offset.

A restart of the radio alone (air `R`, a watchdog or lockup) isn't seen by Valve's main firmware: it sets the radio up
once, at its own start (`\RESET`, `X`, `l` 1, `f`, `c`, 0x81, then 0x83 pin setup on our 0x82 01), and leaves its
`l` 1 mode only on its own `\RESET`. With the radio back at lead0 0 it dropped the first byte of every reply, so no
feature read was answered and the radio-wired pairing buttons were never set up again, until the device was turned
off. So the radio keeps lead0 across those restarts (`lead_keep`, `.noinit`; not across a power-on, the reset pin or
the main MCU's `\RESET`) and then sends 0x82 01 by itself, which makes the main firmware send its 0x83 setup again.
`[` answers 0 again to a resend with the signature it committed while the install marker is there (its first answer
can be lost on the way back); any other `[` after the first is refused, and so is one after a new `Y`.
The driver's update (`DoormanDongle`) continues after a drop instead of starting over: it waits for the device
(up to 5 times), sends its next block, and on 3 goes on from the radio's offset (on 2, from a new `Y`). A Tracker
1.0 with a weak radio dropped every 10-20 s and never got a whole image through before. It also sends nothing
when the image is what the radio already runs (the Firmware Updater can ask from the version the dongle
remembers, before the device has said its own).
When the answer to `[` is lost (a 1 only after a resend, no answer at all, or in the driver the device gone before
it), the driver, the Firmware Updater and the installer can't tell whether it committed: a 2.0 device is restarted
as after a commit (an image without the install marker never installs) and its version decides; back on its old
radio with staging closed and empty means it hadn't committed. A 1.0 device fails as before.

## Safety design (why it can't lock itself out)

* No interrupts at all (everything polled): nothing depends on how the stock bootloader forwards IRQs
  (an nRF51 RADIO interrupt reset HTC's chip into safe mode).
* The SPI slave and updater are serviced first in every loop iteration.
* The radio link starts 1 s after boot; **safe mode** (no link at all) after 3 quick watchdog/lockup
  resets in a row, or when the main MCU sends `O S`. A pin reset clears the count.
  The nRF51 build counts every restart, so three air `R` within 5 s of each other do it too (a test script did):
  turn the tracker off and on. Waking from standby doesn't count.
* Watchdog 8 s, fed right before every deliberate reset so the bootloader gets the full period.
* **Staging pre-clear** (Index): 10 s after boot, while idle, staging is erased one page per pass, and
  `Z` skips the erase when a page is already blank. Valve's main fw only waits ~120 ms per step; erasing
  inline was too slow in a busy loop. A committed but not yet installed image is kept (`staged_is_pending`).
* `tools/radio_emu.py` (unicorn) boots each image, runs the SPI and air updaters end to end with our image
  and the stock one, and fails on any flash write outside staging. `build-doorman.sh` runs it.

## Update routes (verified on hardware 2026-11-18/19)

| Route | Command | Verified |
|---|---|---|
| Index, USB (official) | `lighthouse_watchman_update -s <serial> --target=nrf52 radio_idx.fw` | stock→ours, ours→ours, ours→Valve 1562882729, back |
| Tracker 1.0, USB (official, undocumented) | `lighthouse_watchman_update -rnt radio.bin` (one tracker plugged in) | HTC 1466630404 ↔ ours both ways, stock LPC |
| Any device on our radio, air | `doorman/tools/air_update.py install SLOT IMAGE` | both families, ~3 s |
| Over the air through a Watchman dongle | `doorman/tools/index_radio_ota.py` | stock and ours (Valve dongles only with the owner's OK) |

USB details:
* **Index**: the tool always goes "via application": the main firmware stores the image, then at each
  boot hands it to the radio over SPI (`Y` / `Z` 48-byte blocks / `[`). `RadioArgs` in SteamVR's
  indexcontroller `manifest.vrfirmware` is the same command.
* **Tracker 1.0**: `-r` radio, `n`+`t` = device type 6 (app 28de:2022, LPC bootloader 28de:2021). The
  tool reboots the tracker into its stock LPC bootloader, which relays 0x97/0x98/0x99 to radio `Y`/`Z`/`[`.
  **Nothing is written to the LPC.** `-s` is ignored (it opens by VID/PID). `-rn` alone targets the wand
  (0x2012), `-rv` 0x2010: wrong for a tracker.
* After an update, devices are powered off (`P 9f 04 off!`); the user turns them on and the bootloader
  installs. Restore = same command with SteamVR's stock radio file.

## Lessons

* nRF52832 page erase is ~3 ms in practice, not the 90 ms worst case: the pre-clear is for the busy loop.
* Diagnostics must not change behaviour: an op-history array broke the emulator, clearing RESETREAS in the
  diag boot hook broke the quick-boot counter. Keep `DIAG` additions passive.
* A failed USB update with our radio as the receiver once looked like "the USB route doesn't work"; it was
  our ack bytes. Always test the stock radio as receiver too.

### Answer timing (no interrupts)
The answer buffer must be swapped into PACKETPTR between a POLL's ADDRESS and the auto-TX start (~180 us
later). It's polled (`addr_check`), so nothing may block longer than that: the codec calls `DMC_YIELD()`
(= `addr_check`) before every coded field. Before that, a coded frame took ~400 us (max 1.15 ms) on the
Tracker 1.0's nRF51 and its loss was 16-25 % (83 % alone on a 2.15 ms cycle); after, 1.5-9 % and the
worst lateness is ~70 us. The bit writer also writes a byte at a time (output unchanged, checked bit for bit).

### Slow work right after a join (fixed in 0x0A00002F)
The nonce for the next session (`link-keys.md`) was made in the main loop right after a join: ~5 ms on the nRF51's
RNG, just when the first POLL came. The auto-TX shortcut then sent the POLL itself back, again and again, and each
one overwrote the ADDRESS time in CC[1]. The radio took the POLL as two cycles later than it was, hopped two channels
behind and heard nothing until it gave up after 1 s and joined again: 3.5-9 s to reconnect, now 1.4 s (4 of 4). The
nonce is made only while unjoined now. A join that hears one POLL and then none is this kind of problem: look for
something that holds up the loop. (Index family: same code, its RNG is faster; not measured.)

### Test load ('L', 0x6A000020 / 0x0A000011)
Air op `'L' [kB/s]` (reply `[F0]['L'][kB/s]`): the radio sends filler `'Z'` frames up at that rate, as if
the main MCU sent more, so a few devices load the radio cycle like many. 0 stops it; not kept across a
reboot. `doorman/tools/load.py radio SLOT KBPS`.

The budget is kept in thousandths of a byte (`kB/s x us`), so `L` is the rate queued at any main-loop
speed. Before this, each pass rounded its share down to whole bytes and lost the rest, which on a fast
loop is nearly all of it: a Tracker 3.0 sent ~0.4 kB/s of filler for `L` 14 and ~2.4 for `L` 54.


## Power (Index family, radio 0x6A000039)

Measured on an Index controller on battery (2026-12-13), the controller's own fuel gauge read over the air: its
console runs over feature 0x21 (get: the log, `[0x21][0][len][text]`; set: `[0x21][0][len]` + command + `\r`), through
our dongle (downlink `P` frames / tagged gets) and through a Valve receiver (plain feature get/set, retried while it
answers EPIPE). `battery` gives the average current, `tasks` the main MCU's load. Don't read feature 0x95: the
controller rebooted.

| radio, controller idle and connected | current |
|---|---|
| Valve's (2019-07-11), Vive receiver | 128.5 mA |
| ours 0x6A000038, ~0.7 ms cycle (alone on a dongle) | 139-140 mA |
| ours 0x6A000038, ~2.1 ms cycle | 141.6 mA |
| ours 0x6A000039 (receiver off between polls + CPU sleep then), ~2.1 ms cycle | 131.4 mA |

* The main MCU's load is the same with either radio (watchman task ~16 %); the extra current was the radio's.
* The receiver was on from each answer to the next poll: now off, started again by TIMER0 CC[3] -> RADIO RXEN over
  PPI channel 0, `rx_wake_us` (400) before the poll is due. Started from the main loop it needed more: 250 us lost
  1-3 %, 180 us half the polls.
* The CPU sleeps (WFE, SEVONPEND) only while the receiver is off: sleeping with it on lost 30-40 % of the polls.
  `idle_setup` clears bootloader leftovers (main.c). A Tracker 3.0 with sleep on reset (DOG/LOCKUP) before that;
  with it (0x6A00003B), a Tracker 3.0 and an Index controller on one dongle ran 2 h with rx sleep 1 / cpu sleep 3:
  no resets, 98.6-99.3 % of polls answered, ~10 mA saved. Anomaly 109 (SPIS + sleep) is still open.
* A short cycle left no room: so dongle 0x0055 never cycles faster than 2 ms (`MIN_CYCLE_US`, link.c). Alone on it, the
  controller: 141.6 -> 131.0 mA (497 polls/s). With three Tracker 1.0s beside it (~3.4 ms): 145 -> 133 mA. Loss 0.2-0.6 %.
  The Tracker 1.0 (nRF51) build doesn't sleep yet: not measured.
* Transmit power +4 -> -8 dBm saved ~2 mA for twice the loss: kept at +4.
* Air `W` switches all of it live (RAM only): `F0 'W' [tx dBm, 0x7F keeps][rx sleep 0/1][lead /10 us][cpu sleep 0-3]`.
  Then `[dc/dc 0/1]`, the same as testing switch `DML_TST_DCDC` (0x10, air `q`); the reply's [12] says whether DC/DC
  is on. The dongle's setting wins: it puts back its own (the 0x10 switch, or the slot's from dongle cmd 0x4C) when a
  radio changes it, and at every rejoin. DC/DC starts off at every boot and is refused for the boot after a watchdog
  or lockup reset (`crash_boot`); a reset of any kind is back on the LDO. Only a board known to have its inductors
  takes it (`board_dcdc`: Index controllers 0x11xxxx09, VIVE Tracker 3.0 0x84020109; others with this image, e.g.
  the VIVE Tracker 2018 or a Tundra, aren't known to): the radio asks its main MCU for feature 0x05 (hardware id at
  [41]) every second until it answers (every 10 s after 5 minutes), keeps that answer to itself, and once joined sends the
  dongle an unasked air `q` so it sends the switch again (one sent before the join is dropped when the link starts). Feature reads go unanswered after a radio-only restart
  (air `R`) while the radio has lost the main MCU's `l` 1 (lead0 0): then the converter stays off.
* On by default from 0x6A00003C (rx sleep 1, cpu sleep 3; nRF51 build off): 0x6A00003B ran 2 h 21 m with four dongles
  in step and ten radios, no drops (loss 6.1 % median vs 4.6 % sleep-off on another day, mostly one Wi-Fi channel).
  It was off by default in 0x6A00003A/3B (0x6A00003B: the CPU sleep fixes; a new number so radios on an earlier
  0x6A00003A build are offered it). On 0x6A000039, with four dongles in step (their cycle changing every few seconds),
  devices lost 30-55 % of their answers and kept dropping: a cycle that got shorter had its first poll come while the
  receiver slept, and the wake time was only ever learned from two polls in a row, so every other poll was missed for
  good. The gap is now measured across missed polls too (`doorman/test/poll_gap_check.py`), and the receiver wakes no
  later than the cycle each POLL announces; try it again with air `W` before turning it back on.
* `doorman/tools/wm3_power.py` samples the current, `wm3_console.py` runs console lines; both `--via doorman|watchman`.

## A light sensor gone bad (Index family, radio 0x6A000040)

One sensor of a Tundra sent up to 4900 pulses a second, 1-3 us wide and 5-25 us apart (seen on two devices, sensor 0
both times). Its queue filled: IMU p90 41 ms late against 13, and it kept losing tracking. The radio leaves such a
sensor out of the `q` frames before the queue and the codec (`doorman/common/doorman_flood.h`): over 200 pulses within
100 us of the sensor's previous one, in each of two 250 ms windows, and back after 10 calm seconds. Not when more than
two other sensors have as many: then it's the light.

* Over 110 recordings (339 devices in them) it takes out those sensors and no other, H mode's bursts included.
* Light the main MCU loses before the radio stays lost: most of what was missing in the report.
* Only LH1 light has records per sensor to take out. Not in the HTC radios: their RAM is nearly full.
* `make -C doorman/test check` runs `flood_test`.

## Standby (Tracker 1.0, radio 0x0A00002F)
The exchange with the dongle is in `protocol.md`. `standby_run()` never returns, it ends in a restart:
* SPI slave, radio, TIMER0 and the crystal off; RTC1 (on the LFCLK the watchdog already uses) wakes it every 2 s to feed
  the watchdog and listen (`standby_listen()`).
* No interrupts here either: the NVIC stays off and SEVONPEND lets a pending RTC1 or GPIOTE event end the WFE.
* The main MCU wakes it by pulling CSN low (GPIO sense). It wakes the main MCU by holding MISO low for 5 ms.
* `boot_stable()` before the restart, so sleeping often doesn't end in safe mode.
* The updater doesn't run in standby. The button, or turning the tracker off and on, gets it back.
