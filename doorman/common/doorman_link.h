/* openhouse link v1: tracker radio (nRF51822) <-> dongle (nRF52840). Shared by both firmwares.
 *
 * Air: Nordic proprietary 2 Mbit, 8-bit preamble, 4+1 byte address, 8-bit length, CRC16 (0x11021,
 * init 0xFFFF), no whitening.
 *
 * Network: the dongle leads. A cycle = one POLL per active slot (each answered by that tracker's RESP),
 * all on one channel; every 20 ms the dongle also sends a JOIN beacon on the join channel. Cycles hop
 * over 16 channels: channel = hop_ch[allowed[cycle % n_allowed]], allowed = set bits of the mask the
 * previous POLL announced. Each slot has its own address (BASE1 = per-dongle network base, prefix
 * DML_SLOT_PREFIX + slot), so a tracker's radio only ever hears polls for its own slot and can answer
 * with a hardware turnaround (END->DISABLE->TXEN shortcut, ~150 us) using a RESP prepared beforehand.
 *
 * Timing: fixed cycle period P; the k-th scheduled slot is polled at cycle_start + k * slot_time, so a
 * tracker that misses polls keeps hopping on its own clock (cycle = last heard + round(dt / P)).
 *
 * POLL  [type][slot][flags][cycle][mask lo][mask hi][period/50us][max resp len][downlink frames...]
 *        flags: bits 0-2 ack (last in-order RESP seq received), bit 3 dseq, bit 4 has downlink
 *        mask: allowed hop channels for the NEXT cycle
 * RESP  [type][slot][flags][rssi][missed][crc_err][uplink frames...]
 *        flags: bits 0-2 seq (go-back-N, window 2), bit 3 dack (last downlink dseq received), bit 4 more
 *        (frames still queued after this answer: the dongle's saturation measure, radios 0x6A000025 / 0x0A000016+)
 *        rssi: -dBm of a recent poll; missed/crc_err: tracker counters mod 256
 * JOIN  [type][net base x4][flags][assign id x8][assign slot][mask lo][mask hi][cycle][period/50us]
 *        [us since the assigned slot's poll, u16]           (join address, join channel)
 *        flags bit0: pairing open; assign id = tracker DEVICEID the slot is handed to (0 = none)
 *        the hop fields let a new tracker follow the hops at once (the first hop channel may be off)
 *        flags bit1: the assigned tracker's coded frames carry the codec's CRC-8 (it asked, JREQ bit1);
 *        bit2: it sends batches (it asked, JREQ bit2)
 * JREQ  [type][tracker id x8][flags]                               (answer to JOIN)
 *        flags bit0: pairing mode; bit1: can add the codec's CRC-8 (doorman_codec.h `check`); bit2: can send
 *        batches (doorman_lh2p.h: every frame queued for an answer coded together, LH2 light predicted)
 * frames = repeated [len][len bytes]: exactly the frames the tracker MCU and its radio exchange over SPI.
 *
 * Repeater dongles (called satellites in the code), dongle firmware 0x0031. These go only between dongles;
 * device radios never receive them, because their address base, DML_SAT_BASE(net base), is no slot or join
 * address. Slot masks are u16, bit = slot.
 * NEED  [06][sat id][next cycle][mask lo][mask hi][period/50us][us from this ADDRESS to the next cycle's
 *        start, u16][listen u16][wanted u16][max SREP len][flags][expected seq of each wanted slot, in slot
 *        order]                                                (main -> repeater, prefix 0xC0 + sat id)
 *        The main sends one to each repeater in use after the device slots (to an absent repeater only every
 *        16th cycle; none in a cycle without room). wanted: the slots whose next answer the main is missing
 *        (lost this cycle, or held behind a lost one, see DML_F_SACK); 0 means no reply is expected. listen:
 *        the slots the repeater listens to in the next cycle (at most 7: the radio has 8 addresses, one is the
 *        NEED's). Right after a NEED, the repeater moves to the next cycle's channel. flags bit 0: the next
 *        start is unknown (the cycle overran).
 * SREP  [07][sat id][cycle][heard u16][-dBm of each heard slot, in slot order][records: [slot][n][n bytes of
 *        the RESP as heard]...]   (repeater -> main: the reply to a NEED with wanted != 0, same address,
 *                                  at most max SREP len bytes)
 *        heard: the slots whose RESP the repeater received with a good CRC this cycle. For each wanted slot,
 *        the repeater keeps the RESPs it heard in this cycle and the one before and sends the one with the
 *        expected seq, then the one after it (seq + 1) if it has that too, or only that one: the main takes the
 *        first and keeps the second as a selective ack would. Records that don't fit are left out.
 */
#pragma once
#include <stdint.h>

#include "doorman_versions.h"
#ifdef DML_IDX
#define DML_VERSION        DML_VERSION_IDX
#else
#define DML_VERSION        DML_VERSION_HTC
#endif        /* radio fw version reported for 'X' (HTC: 0x576B0104) */
#define DML_AIR_UPD        0xF0u              /* downlink/uplink frame op: radio's own updater */
/* Link keys are on (again from dongle 0x0057 / radios 0x6A00003D, 0x0A00002C): a device takes its dongle's key at
   once, and only that dongle may update it over the air; tracking and joining never depend on the key. AU_NO_KX=1
   builds them out (radios ignore a stored key, dongles hand out none); dongle images stay signed (ohsign.h). */
/* Testing switches (dongle cmd 0x4B, air 'q'; RAM only, off after a restart). Changes made after dongle 0x0038 /
   radio 0x6A00002B that testers' setups lost packets with are off by default since 0x0054 / 0x6A000038 (as in
   1.0.5); each switch turns one back on, to find which one costs a setup its packets. */
#define DML_TST_KEYS_OFF   0x01u              /* link keys: no new keys, a radio's own key ignored until it restarts */
#define DML_TST_LONG_PRE   0x02u              /* 16-bit preamble both ways for the Index family (8, as in 1.0.5) */
#define DML_TST_TOPUP      0x04u              /* radios top up an armed answer just before the poll */
#define DML_TST_CH_NEW     0x08u              /* dongle drops a channel at 4 points over typical (8, as in 1.0.5) */
#define DML_TST_DCDC       0x10u              /* experimental: Index-family radios on their DC/DC converter, not the LDO
                                                 (Valve's radios never use it; ~8 mA less on an Index controller) */
#define DML_TST_RADIO      0x17u              /* the switches the radios take (each radio says which: air 'q' [3]) */
#define DML_JOIN_CHANNEL   80                 /* 2480 MHz */
#define DML_JOIN_BASE      0x4F484A4Eu        /* "OHJN" */
#define DML_JOIN_PREFIX    0x5Au
#define DML_SLOT_PREFIX    0xA0u
#define DML_MAXLEN         250
#define DML_SLOTS          10                 /* radios before 0x6A000026 / 0x0A000017 take slots 0-7 only */
#define DML_SPARE          0xFE               /* JOIN slot: paired as a spare (no slot free): pairing over, device off */
#define DML_NHOP           16
static const uint8_t dml_hop_ch[DML_NHOP] = { 4, 9, 14, 19, 24, 29, 34, 39, 44, 49, 54, 59, 64, 69, 74, 79 };

enum { DML_POLL = 0x01, DML_RESP = 0x02, DML_JOIN = 0x03, DML_JREQ = 0x04 };
#define DML_POLL_HDR       8
#define DML_RESP_HDR       6
#define DML_JOIN_LEN       21
/* From dongle 0x0032 the beacon is 2 bytes longer (radios take >= DML_JOIN_LEN): [21] the worst device loss
   %, as the main alone (0-100); [22] repeaters in use (bits 0-1) | 0x80 relaying now. Repeaters pick a main by them. */
#define DML_JOIN_LEN_X     28
/* [23] a repeater it took on its own: id | 0x80 (0: none) and [24..27] that repeater's net base. The main
   names each such repeater in turn, so they know they still have their place. */
/* From dongle 0x0035, dongles that hear each other run in step (DML_SYNC_*): [28] the slot length it needs / 8 us,
   [29] its devices, [30] DML_SYNC_F_*, [31] the shared slot length / 8 us and [32] slot count (the leader's), [33]
   its last beacon's start after its due time, us, [34] the repeater room it needs / 8 us, [35] the shared repeater
   room / 8 us (the leader's). */
#define DML_JOIN_LEN_S     36
/* Up to 8 in step from dongle 0x0040: a beacon turn every cycle (rank r on cycle r). The flags moved so a dongle
   from before (0x01 follow, 0x02 lead: turns on even cycles, at most 4) never follows or leads one of these: they
   only see each other as dongles on their own. */
#define DML_SYNC_F_FOLLOW  0x04               /* in step with another dongle's beacon */
#define DML_SYNC_F_LEAD    0x08               /* others follow it: [31] [32] are the shared cycle */
/* Channels shared out between dongles in step, on any PC (each PC's driver only knows its own dongles). SPLIT: this
   dongle has devices and no channels set by its host. With LEAD, bits 4-5: how many share, less one (0: nobody). */
#define DML_SYNC_F_SPLIT   0x80
#define DML_SYNC_N_SHIFT   4
#define DML_SPLIT_MAX      4                  /* shares, 4 channels each; with more dongles two take the same one */
/* Tagged feature reads: the host sends [0xC5][tag][report id]; the radio asks the main MCU with
   ['P'][report id] and sends the answer back as [0xC4][tag][answer without the 'P']. The main MCU's
   answers carry no id, so without the tag a late answer was taken for the next request. */
#define DML_TAGGED_GET     0xC5
#define DML_TAGGED_REPLY   0xC4
#define DML_JREQ_LEN       10
#define DML_F_SEQ_MASK     0x07
#define DML_F_DSEQ         0x08
#define DML_F_DOWN         0x10
#define DML_F_SACK         0x20               /* POLL: the dongle already holds the answer after the one it acks (seq ack+2);
                                                 resend only the missing one */
#define DML_F_SACK2        0x40               /* POLL, with DML_F_SACK: it holds the one after that too (seq ack+3); radios
                                                 0x6A000035 / 0x0A000028+ don't resend it, older ones do (a dup). Only
                                                 dongle 0x0051 sets it (protocol.md) */
#define DML_F_MORE         0x10               /* RESP: more queued than this answer held */
#define DML_JF_PAIR        0x01               /* JOIN: pairing open; JREQ: pairing mode */
#define DML_JF_CHECK       0x02               /* JREQ: can add the codec CRC-8; JOIN: do (for the assigned id) */
#define DML_JF_BATCH       0x04               /* JREQ: can send batches (doorman_lh2p.h); JOIN: do (for the assigned id) */
#define DML_JF_BATCH32      0x08               /* with BATCH: wide batches, up to 32 frames (doorman_lh2p.h DMC_BATCH_W) */
#define DML_JF_STANDBY     0x10               /* JREQ: in standby; JOIN: wake the slots in [6..7] (u16 mask, no assignment) */
/* Repeater dongles: NEED / SREP (see above). */
enum { DML_NEED = 0x06, DML_SREP = 0x07, DML_SREQ = 0x08, DML_SBYE = 0x09 };
/* SBYE [type][repeater net base x4][main net base x4][sat id | 0x80 if set by hand, else 0]: a repeater leaving its
   main (it became a dongle again, or its repeater mode was turned off), in reply to that main's JOIN. The main
   drops it at once instead of asking an absent repeater until it times out. (0x0035+; older mains ignore it.) */
#define DML_SBYE_LEN       10
/* SREQ [type][repeater net base x4][main net base x4]: a repeater without a set main asks for a place, in reply
   to that main's JOIN (as a JREQ, same address), and again every few seconds to keep it. */
#define DML_SREQ_LEN       9
/* From 0x0032 it goes on with the repeater's status, for the host to show (a repeater on a charger has no USB):
   [9..16] its device id (FICR DEVICEID[1], [0]: the USB serial), [17] board (cmd 0x30 byte 57), [18..19]
   firmware, [20] -dBm it hears the main at, [21] its LED state (link_led). From 0x0060 [22]: DML_SREQ_*, whether
   devices are paired to it (then it's somebody's dongle, and no main updates it). */
#define DML_SREQ_LEN_X     22
#define DML_SREQ_LEN_P     23
#define DML_SREQ_UNPAIRED  1                  /* (0: older firmware, not known) */
#define DML_SREQ_PAIRED    2
#define DML_SAT_PREFIX     0xC0u              /* + repeater id */
#define DML_SAT_MAX        2
#define DML_SAT_LISTEN     7                  /* slots a repeater listens to (radio addresses 1-7) */
#define DML_NEED_HDR       14
#define DML_SREP_HDR       5
#define DML_NEED_F_NOSTART 0x01               /* NEED flag: no valid next start (the cycle overran) */
/* NEED flag (0x0035+): a command for the repeater follows the expected seqs: [seq][n][n bytes, a USB command as
   [cmd][seq][args]]. The repeater runs it in its main loop and answers it in an SREP record [DML_SREP_CMD][n+1]
   [seq][n bytes, its USB reply] to a later NEED (one runs at a time; a NEED with the same seq is a resend).
   Only the repeater's info and self-update commands (0x01, 0x40-0x42) are taken this way. */
#define DML_NEED_F_CMD     0x02
#define DML_SREP_CMD       0x7E               /* SREP record "slot" of a command reply (older mains skip it) */
#define DML_CMD_MAX        64
#define DML_SREP_TURN_US   60                 /* NEED end -> repeater TXEN (main receives from ~45 us) */
/* Top bit set in every byte: never a network base (they have it clear) or the join base. */
#define DML_SAT_BASE(net)  ((net) ^ 0x80808080u)

/* Share i of n: every n-th channel, not a block of them. Wi-Fi covers 4 or 5 neighbours, so each gets clean ones. */
static inline uint16_t dml_share(int n, int i)
{
  uint16_t m = 0;
  for (int k = i; k < DML_NHOP; k += n) m |= (uint16_t)(1u << k);
  return m;
}
/* channel for a cycle: the (cycle % n)-th allowed hop channel */
static inline uint8_t dml_channel(uint8_t cycle, uint16_t mask)
{
  int n = 0;
  for (int i = 0; i < DML_NHOP; i++) n += (mask >> i) & 1;
  if (n == 0) return dml_hop_ch[0];
  int k = cycle % n;
  for (int i = 0; i < DML_NHOP; i++)
    if ((mask >> i) & 1) { if (k == 0) return dml_hop_ch[i]; k--; }
  return dml_hop_ch[0];
}
