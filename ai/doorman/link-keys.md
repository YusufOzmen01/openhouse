# Link keys: only a device's own dongle changes it over the air

A device radio and the dongle it's paired to share a 128-bit key (`doorman/common/ohauth.h`). Once a device has
one, what changes it for good (opening, writing and committing a radio update `Y`/`Z`/`[`, the bootloader `U`) must
come in a POLL tagged with that key. Everyday downlink (feature reports and commands for its main MCU, `n`, `X`...)
needs no tag, so a device that's only tracking never checks one: SipHash in the radio interrupt is slow on the
Tracker 1.0's nRF51. So nobody else can update a device or put it in its bootloader over the air: not a second
dongle, not a stray nRF. Over USB nothing changes. Radio updates aren't signed: whoever has the dongle can flash any
build to the devices paired to it.

<!-- SECURITY (openhouse review #5 - plaintext pairing key): the 128-bit link key is sent in the clear at
     pairing, so a radio capture of the ~1s exchange can obtain it and then forge valid key-tagged commands to
     that device. X25519 was too slow for the Tracker 1.0 nRF51, but newer nRF52 devices (Index controllers,
     Tracker 2.0/3.0) could do the exchange, with plaintext fallback limited to nRF51. -->
<!-- SECURITY (openhouse review #6 - untagged downlink, question): everyday downlink to the main MCU is not
     key-tagged. Permanent-change radio ops (Y/Z/[ updates, U bootloader, k) are in the tagged protected set
     and look covered; open question is whether any untagged command can cause a persistent change
     (flash-stored settings, pairing info, config surviving a reboot). If all transient, minor. -->
The key is handed over plainly (`w`). Someone recording the air at the moment a device gets its key could learn it;
that was judged unlikely enough. X25519 (an exchange nobody listening learns from) held the nRF51 radio for most of
a second, and the Tracker 1.0's main MCU took the silent radio for dead: red light, off.

## Keys
* The dongle has one secret (32 bytes, after the pairing list in the pairing page, `KMAGIC`), made once from the RNG.
  A device's key is BLAKE2s(secret, "ohdk" id epoch); the epoch (pairing entry `key` and `ep_hi`) goes up with every
  handout and is never reused (reserved 16 at a time in flash), so a handout to an impostor only yields a key the
  real device never gets.
* The device keeps its key twice (gen + key + its dongle's base + check, magic written last, then a confirm word):
  the top of the app area and the top of staging (Tracker 1.0: 0xF800 and 0x1F400, `STAGE_MAX` 0xF400; Index
  family: 0xF000 and 0x1E000, `STAGE_MAX` 0xE000, which also keeps staging off the page with Valve's record at
  0x1F800). At boot the newer whole copy wins and both are rewritten.

## Handing a key out
A device takes a key while it has none, while its key isn't locked yet, or for 60 s after it paired. The dongle
hands one out to a device that says it has none (at most every 30 s once it had one), and keeps it pending until the
device's tagged `N` shows it has it: a fake "no key" changes nothing.

1. Device `N` (no key, flags 2 + 4) -> dongle `w` key[16], a new epoch's key, pending (`au_pend`, and per entry in RAM
   `au_pe`, so a rejoin right after still confirms it).
2. Once `w` is acked the dongle tags every POLL under the new key and sends `n`. The device takes the key only from a
   POLL tagged with it (a bare `w` from anyone stays pending), saves it (flash), and says `N` keyed.
3. The dongle checks the `N` tag, keeps the epoch (pairing page), and sends a tagged `k`. The device locks the key: it
   marks both flash copies confirmed (one word to 0, no erase) and takes no new key outside pairing.

Until step 3 the device still takes a new key, so a dongle that lost the handout (the device rejoined while saving
the key: the page erases stall its radio) just runs another.

| Frame (air updater, `0xF0`) | Direction | |
|---|---|---|
| `N` nonce[8] flags [tag8] | device | at every join, on `n`, a second after a refused POLL. Flags: 1 keyed (tag = SipHash(key, "ohN1" nonce flags)), 2 takes a key, 4 (set with 2; older radios: an exchange key ready), 8 refused a POLL |
| `n` | dongle | say `N` |
| `w` key[16] | dongle | a key (pending until the device's tagged `N`) |
| `k` | dongle | tagged, nothing else: the dongle kept the key; also proves to a keyed device that this is its dongle |

## One dongle at a time
A device with a key belongs to the dongle it's from: it keeps that dongle's network base with the key and answers
only its beacons (`join_mine`), and stays only once that dongle proves it has the key: a tagged frame within 3 s of
joining (the dongle sends a tagged `k` when the device's `N` checks out). Otherwise it leaves and keeps looking for
its own. So another dongle that still lists it can't take it, and if its dongle is gone the user pairs it again
(pairing lets it join any dongle with pairing open, and takes that dongle's key). A device without a key joins any
dongle that lists it, and gets that dongle's key there.

Updates: a wireless radio update keeps the key (two copies, outside what an install writes); a device that comes back
without one gets a new key from its dongle on its own. Dongle updates keep the secret (pairing page). A dongle
downgraded to firmware without link keys and back loses it: its devices then pair again.

## Tagged POLLs
First frame `[13][0xF1][ctr u32][tag8]`, tag = SipHash-2-4(key, "ohD1" nonce ctr slot frames-after-it). The nonce
is the device's, new at every join; ctr counts up from 1 per session, a resend keeps its ctr. The dongle tags a POLL
whose downlink holds a protected frame (`au_prot_frame`), and every POLL while a new key waits for the device's `N`.
A keyed device takes an untagged POLL only if it holds none of `Y`/`Z`/`[`/`U`/`k`, and `w` only while it takes a
key; anything else (an empty one too) isn't taken or acked. A tagged one must check out, whatever it holds. While a
keyed device's `N` doesn't check out the dongle holds protected frames back and sends the rest. The dongle holds
downlink for 600 ms after a join until the device's `N` (radios without link keys never send one: untagged after
that).

## Tests
* `doorman/test/auth_pentest.py`: the radio firmware in Unicorn (both families) against a reference dongle written
  from this spec: the first key and its lock, everyday frames untagged and updates refused untagged, replays,
  counters, every bit flipped, frames added, other slots and keys, keys outside the window or once locked, only its
  own dongle, key copies at boot, 4000 random POLLs, stack use, and the longest step under 1 ms.
* `doorman/test/auth_host_test.py`: SipHash (the paper's vectors), BLAKE2s (hashlib, RFC 7693), under ASan/UBSan.
* `doorman/test/hop_test.c` `test_link_keys`: the dongle's side (link.c), impostor `N`s, a rejoin mid-handout.
