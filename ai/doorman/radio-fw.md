# doorman radio firmware (`doorman/radio-fw`)

One source file (`src/main.c`) for two targets:
* default: Vive Tracker 1.0, nRF51822 (`radio.ld`: app at 0x400, 0x1570 RAM). Image is a raw `.bin`.
* `TARGET=idx` (`-DDML_IDX`): Valve's nRF52832 radio module (Index controller family; `radio_idx.ld`:
  app at 0x1000). Builds `radio.bin` plus `radio_idx.fw` (the SteamVR `.fw` container, made by
  `tools/radio_image.py container`).
* `DIAG=1` (dev only, never released): noinit staging counters, a 40-entry SPI trace, air `'D'` dump and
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
`[ sig`, `R` radio reset, `D` trace (DIAG). Used by `tools/air_update.py`.
`Z` answers `[status][staging offset u32]`: 0 taken, 2 nothing open (the radio restarted), 3 not its offset.
The driver's update (`DoormanDongle`) continues after a drop instead of starting over: it waits for the device
(up to 5 times), sends its next block, and on 3 goes on from the radio's offset (on 2, from a new `Y`). A Tracker
1.0 with a weak radio dropped every 10-20 s and never got a whole image through before. It also sends nothing
when the image is what the radio already runs (the Firmware Updater can ask from the version the dongle
remembers, before the device has said its own).

## Safety design (why it can't lock itself out)

* No interrupts at all (everything polled): nothing depends on how the stock bootloader forwards IRQs
  (an nRF51 RADIO interrupt reset HTC's chip into safe mode).
* The SPI slave and updater are serviced first in every loop iteration.
* The radio link starts 1 s after boot; **safe mode** (no link at all) after 3 quick watchdog/lockup
  resets in a row, or when the main MCU sends `O S`. A pin reset clears the count.
* Watchdog 8 s, fed right before every deliberate reset so the bootloader gets the full period.
* **Staging pre-clear** (Index): 10 s after boot, while idle, staging is erased one page per pass, and
  `Z` skips the erase when a page is already blank. Valve's main fw only waits ~120 ms per step; erasing
  inline was too slow in a busy loop. A committed but not yet installed image is kept (`staged_is_pending`).
* `tools/radio_emu.py` (unicorn) boots each image, runs the SPI and air updaters end to end with our image
  and the stock one, and fails on any flash write outside staging. `build-doorman.sh` runs it.

## Update routes (verified on hardware 2026-11-18/19)

| Route | Command | Verified |
|---|---|---|
| Index, USB (official) | `lighthouse_watchman_update -s <serial> --target=nrf52 radio_idx.fw` | stock→ours, ours→ours, ours→Valve 1562882729, back; 2026-12-12 with idle sleep + duty-cycled scan (the build before 0x6A000039, DIAG, Index controller pv right, on USB power: installs without a power-button press): old ours→Valve, Valve→new, new→Valve, Valve→new |
| Tracker 1.0, USB (official, undocumented) | `lighthouse_watchman_update -rnt radio.bin` (one tracker plugged in) | HTC 1466630404 ↔ ours both ways, stock LPC |
| Any device on our radio, air | `doorman/tools/air_update.py install SLOT IMAGE` | both families, ~3 s; 2026-12-12 idle sleep build before 0x6A000039 (test version 0x6A00F038) onto a VIVE Tracker 3.0 and the Index controller pv right, ~7 s |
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

## Idle sleep (WFE, still no interrupts)

The joined-state power saving is upstream's (see Power below: `rx_sleep`, `cpu_sleep`, air `W`). This section is how
the CPU sleep works and where it reaches beyond the joined state. The main loop ends in `idle_wait()`; with
`cpu_sleep` 3 (the default) the CPU sleeps in WFE only while the receiver is off:
* joined: while TIMER0 CC[3] waits to start it (`rx_sleep`, PPI channel 0), up to `IDLE_MAX_US` (200 us) at a time;
* unjoined: between scan windows (`scan_poll`, below), and while the link is off (the main MCU's sleep `S`, the
  first second before the link starts), up to `IDLE_OFF_MAX_US` (1 ms) at a time.

Never while listening: sleeping with the receiver on lost polls. The Tracker 1.0 (nRF51) build has no `rx_sleep`, so
there it sleeps only unjoined or with the link off. `W` `cpu_sleep` 1/2 sleep at every pass (2: constant latency);
0 never.

The wake sources have their peripheral INTEN set but stay disabled in the NVIC (`ICER` all at boot, PRIMASK set), and
`SCB->SCR.SEVONPEND` turns a pending IRQ into a WFE wakeup, so no vector is ever taken: RADIO ADDRESS and DISABLED
(set in `radio_setup`, after its INTENCLR), SPIS1 END and ACQUIRED, GPIOTE PORT on Index (erratum 109 below), and
TIMER0 COMPARE[2], set to the loop's next deadline: the late answer (`late_at`), the receiver's start (`rx_wake_at`),
top-up's batch close only while that testing switch is on (`DML_TST_TOPUP`), and with the receiver off the next scan
window and an ADC settle. A deadline under 20 us away skips the sleep. On Index, `spis_kick()` runs before sleeping
so a reply queued during the pass raises ATTN at once.

Before each WFE our pending bits are cleared, then SEV + WFE clears the event register, then every wake pending bit and
event flag is read again: one set skips the sleep (the next pass takes it), so nothing is slept through.

Never sleeps: in safe mode, on a safe request, and while the main MCU has staging open (the updater path keeps the
old busy poll, whatever sleep does on some chip); not on the Pro Micro test device (`DML_FAKE`: USB and RADIO
interrupts, USB powered; `DML_MULTI` without it is an `#error`). Nor for a whole boot that follows a crash (RESETREAS
DOG or LOCKUP: `no_sleep`, which also listens all the time while unjoined), so if sleep or the scan ever hangs a chip,
the watchdog's reset brings back the busy-poll firmware with the link up (on the Index family the link is the only
update path, and its safe mode keeps the link off). `rx_sleep` still runs on such a boot: it doesn't sleep the CPU.
A crash boot skips `idle_setup` entirely, and `no_sleep` sticks (a `.noinit` latch) across every later reset (the
main MCU's `\RESET`, an install, the update tool rebooting the device, a pin reset) until a power-on (RESETREAS 0): a
USB update after a hang never lands on a boot that sleeps again. Also `no_sleep` when the watchdog a bootloader
started pauses in sleep (a running one's CONFIG can't be changed): a sleep that never woke would never reset. Boot
also clears `ICER[1]` on nRF52, SysTick, TIMER0's other INTEN bits (CC[0]/CC[1] are captures, CC[3] the receiver's
start), and every PPI channel but 26 (channel 0 is set up by `arm_rx` later): a channel left on could capture into
TIMER0 CC[2], the wake compare (e.g. 27, RADIO END -> CAPTURE[2]).

nRF52832 errata (Index family only):
* 109, a DMA peripheral starting as the system enters idle can send a wrong first byte: SPIS CSN (P0.11) has pin
  SENSE low, so a transfer's start wakes the CPU through GPIOTE PORT (no GPIOTE channel, no IRQ), and it never
  sleeps while CSN is low. If the main MCU ever holds CSN low (powered off with the radio still up?), the radio just
  doesn't sleep.
* Low power or constant latency is `cpu_sleep`'s (`W`): boot leaves low power, as measured. (Valve's stock radio app
  sets `TASKS_CONSTLAT`.)
* 220: four NOPs after WFE (IRQs are already masked).
* 108 (RAM after System ON idle, Rev 1): no workaround, as in Valve's stock app (it doesn't write 0x40000EE4).

`tools/radio_emu.py` checks every WFE (PRIMASK set, the TIMER0 CC[2] wake at most 1 ms ahead), jumps time to the
compare (a WFE right after SEV returns at once), and fails a run that never sleeps. Stock radio apps (HTC and Valve)
also idle in WFE; none enables DCDC.

## Scanning while unjoined (duty cycle)

Unjoined, the radio used to listen on the join channel all the time (~13 mA RX plus the HFXO) for as long as the
device was on without its dongle (PC off, out of range). `scan_poll` (unjoined, called from `radio_poll`) now works
in tiers (constants `SCAN_*` in `main.c`):

| When | Radio |
|---|---|
| first 10 s after every `go_unjoined` (link start, link lost, link back after safe/sleep/staging), and all of pairing | listening all the time, as before |
| then, for the first minute unjoined | a 60 ms window every 200-300 ms (mean 250) |
| after that | a 60 ms window every 0.9-1.1 s (mean 1 s) |
| after a crash boot (`no_sleep`) | listening all the time |

Why these numbers (dongle side, `dongle-fw/src/link.c`):
* 10 s covers `LAST_DONGLE_US` (5 s) and the dongle's kick (the device gives up after 1 s without polls, `KICK_MS`
  1.3 s) and a lent slot coming back (`GUEST_MAX_MS` 8 s).
* A JOIN is planned for the first cycle that starts 20 ms (+1 ms tick) after the last one and goes out at its end:
  20 ms plus up to two cycles, 46 ms at the longest cycle (12.75 ms). With repeaters a due beacon can give way to
  NEEDs until 40 ms (`join_force`): 40 ms plus two cycles, within 60 ms up to 9.5 ms cycles. So a 60 ms window hears
  a dongle's beacon, except with repeaters at longer cycles or dongles in step: then a window can miss, and the next
  one (at a new phase) tries again.
* After each beacon of a dongle it could join (`join_mine`), the window stays open 120 ms more (up to 500 ms in all):
  the JREQ goes to half the beacons, and the assignment comes in the next `assign_left` = 5 beacons (100 ms at 20 ms).
  120 ms also bridges the 100 ms between an auto repeater's own JOINs (`AUTO_OWN_JOIN_MS`).
* A dongle that got 4 of our JREQs without assigning us (it doesn't have this device paired: the user's other dongle,
  a neighbour's; or its own dongle with no slot free, a lent slot, JREQs lost at the edge of range) keeps no window
  open, so a dongle nearby doesn't keep the radio on; forgotten every 15 s. It still gets one JREQ a window.
* A window never closes within 70 ms of a JREQ we sent (`SCAN_JREQ_HOLD_US`), whoever it went to: a dongle that takes
  a JREQ polls the slot for 1 s (`slot_reset`), and a closed window would leave it polling a device that isn't there
  (shown connected at 100% loss, every cycle longer). Each JREQ answers one decoded JOIN (a packet that isn't one, e.g. a bad-CRC beacon, gets none), and
  past the 500 ms cap none are decided, so the hold ends it (a window runs to ~620 ms at most).
  When tier 0 or pairing ends, the window clock restarts then (it doesn't close at once on the old start).
* The period has a random part of 100-200 ms: beacons further apart than the window (a repeater's own JOIN every
  100 ms, dongles in step beacon once every 8 cycles) would otherwise sit at the same phase to every window.

Between windows the radio is DISABLED (`radio_stop`). On the Index family the HFXO is stopped too
(`TASKS_HFCLKSTOP`, started again and HFCLKSTARTED polled, at least every 1 ms, before the next window): TIMER0, SPIS1, NVMC,
SAADC and the WDT run without it, only the RADIO needs it. On the Tracker 1.0 the HFXO stays on: TIMER0 and the CPU
keep HFCLK running anyway, and the nRF51's 16 MHz RC draws more than its crystal (~750 against ~470 uA, PS v3). The
link going off (safe, Index sleep `S`, SPI staging) also disables the radio (and stops the HFXO on Index). Pairing
(`T`) brings the radio back at once: `scan_full` is checked every pass, and a closed window opens straight away. Between
windows the CPU sleeps too (`idle_wait`, to the next window's start). The tiers are latched (`sc_tier`), since `now_us` wraps every 71.6 min.
Not on the Pro Micro test device (`DML_FAKE`). `tools/radio_emu.py` checks a window closing after 10 s (the radio disabled and, on Index,
the HFXO stopped) and the next one opening, with the SPI updater answering between them, and that a boot after a
watchdog reset never sleeps.

Reconnect after a long absence: the dongle is found in the next window (mean ~125 ms in the first minute, ~0.5 s
after), then the JREQ and the assignment take one or two beacons more.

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
* A short cycle left no room: so dongle 0x0055 never cycles faster than 2 ms (`MIN_CYCLE_US`, link.c). Alone on it, the
  controller: 141.6 -> 131.0 mA (497 polls/s). With three Tracker 1.0s beside it (~3.4 ms): 145 -> 133 mA. Loss 0.2-0.6 %.
  The Tracker 1.0 (nRF51) build has no `rx_sleep` (its CPU sleeps only unjoined or with the link off): not measured.
* Bench, 2026-12-13, Index controllers connected and idle: 0x6A000039 ~117-120 mA; the idle-sleep branch's own
  joined-state sleep (WFE at every pass, the receiver on, 1 ms wake) ~125-128 mA; the build before both ~127-130 mA.
  So the joined state is this section's; that branch kept only its unjoined scanning and recovery (above).
* Transmit power +4 -> -8 dBm saved ~2 mA for twice the loss: kept at +4.
* Air `W` switches all of it live (RAM only): `F0 'W' [tx dBm, 0x7F keeps][rx sleep 0/1][lead /10 us][cpu sleep 0-3]`.
