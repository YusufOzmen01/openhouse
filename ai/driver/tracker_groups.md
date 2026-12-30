# Tracker group occlusion failover

A is the registered primary, B the secondary. Classify at each monotonic
host poll. One carrier supplies pose, sample date, velocity, acceleration,
gyro, state and result. The host sees the primary identity and head mount.
A fresh dispute alone never starts a handoff. Apply I6 before the table.
When confirmation is missing, treat B as unavailable even in K. If A
can carry, use H to close any remaining display error.

## Decision table

| A down / B across | F fresh | C stale | D beyond fade | X invalid | R first fresh | U unlearned |
|---|---|---|---|---|---|---|
| F steady fresh | A | A | A | A | A | A |
| C stale | P* | P | P | P | P* | P |
| D beyond fade | B | P | P | P | B | P |
| X invalid | B | L† | L† | L† | B | L† |
| R first fresh without B carrying | H | H | H | H | H | A |
| U unlearned | A | A | A | A | A | A |
| T primary returning after B carried | K | H | H | H | H | A |

- F means connected, enabled, valid Tracking, finite date at most 2 ms
  ahead and accepted light age plus nonnegative report delay <=30 ms.
  R marks the first fresh poll after interruption. T takes precedence over
  R or F on A when B carried the preceding poll, including while waiting.
- C means valid but no longer fresh. Report delay or a future date alone
  keeps a Tracking A in C until the date is 1 s old (X below). D starts beyond 170 ms
  light age at the sample, or after more than 50 ms in a valid state
  other than Tracking. The filter itself leaves Tracking only after
  250 ms without light. X includes disconnected, missing, disabled,
  invalid or non-finite reports, and a date at least 1 s from the poll,
  the delivery timeout that every stall reaches. A finite future A in C
  gives the zero-lead fallback. It cannot train.
- † A valid A dated at least 1 s from the poll is X only for starting
  B. Without a qualified B it reads P, not L: the group publishes that
  valid A, stopped.
- \* B keeps carrying through C once it carries (below). C never starts
  a failover.
- U means no learned pair offset. Either U blocks B, including when A
  is dark. Use A if valid, L otherwise. Learn only on settled fresh pairs.
  Explicit relearn retains the old estimate, subject to I6. A large change
  needs 2 s of stable evidence. Never learn a separation over 0.8 m. With
  no earlier estimate, both members must also turn at least 10 degrees
  inside the stable window. Relearns need no turn.
- A forwards the entire primary. Log disputes over 30 mm or 5 degrees.
  P is the valid A fallback with prediction limited to 50 ms. A coasting
  A waits 50 ms in C before D. The wait applies to entering failover.
  Once B carries, keep it through C, including brief A sweep gaps, until
  A is fresh enough to qualify. X and light age beyond 170 ms skip it.
- B supplies motion through the learned rigid offset and lever arm. Never
  use a nonfresh B. L is loss, with raw hold and zero prediction on visible
  hosts and hidden invalid pose on SteamVR by default. Preserve the hold, disconnect
  and reanchor rules. A valid held pose resets hidden time and supplies the glide origin.
  After >=500 ms continuously hidden, two agreeing fresh poses over
  450 mm away may begin a new segment.
- K keeps B carrying until 60 ms of continuous agreement at the host
  time through the learned offset (<=30 mm AND <=5 degrees). A dispute
  ends K immediately. Loss of A freshness or a host gap >50 ms breaks
  continuous agreement. Start T's clock on A's first fresh poll. A new actual outage (X or D)
  starts another acquisition. Brief A gaps break agreement only.
- Release to H on the agreeing poll, on the first poll B stops qualifying
  or at the cap, whichever comes first. Log a forced timeout once. If A
  is itself unavailable use the dark/lost row. No later B return can
  resume K without new failover. H takes motion from A immediately and
  glides from the display until caught up. Skip the glide if already
  aligned. While gliding keep the same correction limit even past the cap.

## Measurements and bounds

Fresh poll gaps on the 100 Hz twins have
p99 25.42-28.16 ms. Keep two rounded intervals (60 ms). The original cap analysis
uses the full-precision host clocks and the learned-offset conflict
bit, independent of the scored reference. For every fresh A immediately
following B carry, time to sustained agreement while B remains available.
Include A relapses in elapsed time. Censor at B loss, since the wait must
end there. Results on 14 hip and 27 chest starts
give nearest-rank p99 2926.417 ms for this restricted convergence time.
Round up to the next whole second for **T = 3.0 s**. 25 completed before
B loss (p99 492.416 ms), 16 were interrupted. With 41 starts p99 is the
maximum. This is a bench bound. Following across B outages
instead gives 7782.032 ms and includes time when B cannot carry.

1. **I1.** Outside dark/invalid and return (K or H), fresh A equals
   primary alone in every DriverPose field and physical callback cadence.
   A steady fresh A jump passes through. B cannot steer it.
2. **I2.** Only an actual failover can start K. Once A returns fresh,
   A carries on the first poll at or beyond T, even between sweeps. T
   bounds B ownership. Any residual display correction uses A exclusively.
   Calibration, conflict, duplicate dates, report delay or a future date
   on a Tracking A, and host rewinds cannot extend T.
3. **I3.** Predict the previous display by <=50 ms of physical motion.
   During continuous failover and return, limit correction to 1.5 m/s
   and 300 degrees/s times min(host delta,10 ms), at most 15 mm and
   3 degrees. No new budget on duplicate polls. Approach a fixed target
   monotonically. Never snap to meet a timer.
4. **I4.** Preserve sample ages even on a carrier date reversal. Measure
   elapsed time only on the monotonic poll clock. No freeze over 100 ms
   with a moving usable fresh carrier. Exclude stationary poses, disconnect
   and an unlearned peer with unavailable A.
5. **I5.** Shadow and groups-off physical frame indices and bytes are
   identical in steady Shadow. The separate Shadow candidate follows
   this table. A mode switch is an H transition under I3 in both directions,
   starting from the last actual publication. On entry to Shadow, resume
   physical bytes and cadence as soon as the glide finishes.
6. **I6.** B may carry only with a learned offset currently confirmed by
   the three latest both-fresh pairs. Both sample dates must advance for a
   new observation. Align A to B's date, express A in B's frame, and test
   every observation against the current offset after adaptation. Require
   <=30 mm AND <=5 degrees. Also check the host-time projections. Any
   fresh conflict at either comparison clears confirmation on that poll,
   including on repeated reports, in K and while settlement is pending.
   The fitted value can remain for diagnostics and relearning. Only a
   new agreeing window permits failover. Darkness cannot refill a window.
   Status reports the saved estimate as learned and eligibility as confirmed.

   The last confirmed window can span an A outage while B tracks.
   Missing, disabled, disconnected, invalid, ill-dated, coasting, acquiring
   or lost B clears the window immediately. A filter reset or a drop in
   optical update count clears it even when B already reports Tracking.
   Require three new independent pairs. Returning B alone cannot carry.
   A Tracking sample just over the freshness limit still yields that poll.
   Every room revision in the pose batch clears it before carrier selection,
   including solver glide steps, even between room snapshots. This is
   conservative for unrelated revisions. A snapshot may additionally
   invalidate the calibration. When leaving paired tracking within 50 ms,
   reject a fresh B that differs from its own predicted motion by more
   than the same bounds. This also protects unversioned replay inputs
   against a sudden step. A silent gradual geometry change during darkness
   cannot be inferred from poses alone. Supply the batch revision.

### Evidence behind the failover trigger

On a recorded chest pair session, A crossed the old 50 ms dark threshold
2,071 times, 2,051 of them while still Tracking. For report-delay and
light-age spans A's own pose, stopped at its 50 ms projection, was
0.39 mm / 0.10 degrees p50 from A's retrospective path. B through the
installed mount was 42-50 mm / 15-18 degrees. All 12 real carries were
such spans: report delay, and in one burst reports dated 20-45 ms ahead.
A Tracking A there reached 195.8 ms light age and report delays up to
1,002 ms, the delivery timeout. Leads reached 196 ms.

The 0.39 mm p50 hides a tail of report delay on a Tracking A. The chest
had 5 events over 200 ms and 2 over 500 ms, the hip 6 and 2. Every event
over 500 ms ran to about the 1 s timeout: an IMU stall of 1.187 s on the
chest (37 mm / 22.7 degrees at resume), a spurious primary-offline stall
on the hip (25 mm) and both shutdowns. Of the 7 events from 200 to 500 ms
(longest 345 ms), 6 resumed within 12 mm / 2.4 degrees. One hip event
stepped 72 mm. The truth path is interpolated across missing samples, so
errors near 1 s are approximate. Accepted: through such a stall A freezes
and steps on resume even with a fresh confirmed B, exactly as the primary
alone would. This is bounded by the 1 s timeout, after which B may carry,
and is never worse than the primary alone
(`PrimaryDateFaultsBelowTheTimeoutAreNeverWorseThanPrimaryAlone`).

The 170 ms light-age bound keeps the one verified case where B helps,
the hip coast in `tests/runtime/hip_coast.txt`. A was still Tracking at
172 and 180 ms light age on the first two incident polls and coasted from
the third. Against the raw sweep angles A's coast was off by 158 mrad and
B by 3.7 mrad. Coasting > 50 ms alone would start B later and lose at
least 6 of the 90 carries. The 1 s date bound is the existing delivery
timeout. One earlier recording had a valid report 5 s ahead. No recording
has a Tracking A dated between 196 ms ahead and 1 s, so that range is
untested. Between 170 and 196 ms light age the chest A stayed accurate
while the hip A did not.

### Evidence behind the learn plausibility gate

In a recorded session a still pair learned 176.9 cm after 0.5 s while the
spare was not on the same body. The chest pair measured 352-443 mm
apart and the session's largest relearn was 47.2 cm. Requiring a turn
on every relearn cut the chest's learned time from 90.5% to 69.8%, so
only the first learn needs one.

### Evidence behind I6

On the learned sections of the long and short sessions, respectively, median
both-fresh poll intervals were 10.54 and 10.55 ms, p99 21.49 and 21.45 ms.
Three independent pairs cover two intervals, typically 21 ms and about
43 ms for two p99 intervals, within the 50 ms entry grace period. A
single good reading cannot clear a dispute. Count observations instead
of expiring them during darkness. The last paired poll preceded the
verified primary coast by 148 ms.

Translation and rotation both use 5 s adaptation inside the gate. The
250 ms angular fit absorbed 2.53 degrees of a 4 degree, 250 ms transient.
On the full session replay, restoring 5 s removes carry on all 90 fresh B
polls during that coast. The short fixture learns a different starting mount
and still carries 90. Neither result is a Fused release gate.

### Measured scope and cases outside it

Use the joint exposure of the reproducer. Marginal speed, lag and angle
extremes occurred on different polls. The old source rows were sampled
at up to 100 Hz. We reconstructed world angular rates from pose dates,
aligned A to B with the signed date difference and ran the station settling
gate with a learned mount. No raw gyros or applied transforms were saved
in those rows. Outside this measured envelope does not imply safe.

- **Inside.** Of 247 scorable spare spells in the longer session, 32 first fresh
  returns exceeded 120 mm with the 5 s fit. Repeated dark spells can share
  a return. Cover disconnect, joint coast and long loss in the tests.
- **Known outside.** A 120 mm single station correction, three
  agreeing pairs via the previous station and then a switch to the
  changed contributor can still escape. So can pre-correction samples
  arriving with the new revision. The largest logged worst-station
  solve delta was 105.4 mm among 2,942 solves. This is a proposal delta.
  Accepted corrections and contributor histories remain unknown.
- **Known outside.** At -500 deg/s a 1.9 ms lead hides a 5.85 degree
  date-aligned conflict when prediction lags are clamped. Neither member
  exceeded 300 deg/s on any of the 22 learned future-dated pairs across
  both recordings. Fast rotation with a >5 degree disagreement occurred.
- **Known outside.** With A at -490 deg/s, B stationary and both
  dates 20 ms old, an initially permitted 4.9 degree host disagreement
  can cross the gate after adaptation. The two fast pairs with both lags
  >=19 ms had at most 218.41 deg/s relative rate. The pre-fit host check
  remains unchanged. No measured escape establishes a safety bound.

### Record Session diagnostics

Group rows are queued with the other host records and written on the
driver's writer thread. Rows are dropped once 64 MB wait for the disk.
The startup capture samples each pair at most every 10 ms. Record Session
requests detailed rows on every poll while groups are configured.
Each poll row has the batch revision. The first poll and each revision
include the complete known station map in world coordinates. Empty maps
clear previous stations. Physical source rows include the filter epoch,
state, primary base, update count, cumulative accepted optical frame
counts per station in light, world v (m/s), world w (rad/s) and position
covariance trace in m^2. Difference the counts within a tracker lifetime.
Shadow rows record eligibility, readiness and the learned primary IMU
pose in secondary coordinates (metres and wxyz) when available. A callback
pose row represents one actual primary host delivery. Its angular velocity
is in the IMU frame. Use poll boundaries even when timestamps repeat.

### Directed test coverage

Enumerate 42 labels and 42 x 42 directed cases per host including loops.
Use real interruption, return, release, learning and reset polls for
history-dependent transitions. T/R and T/U are boundary requests. B's
interruption or loss of the mount ends T before that endpoint. Exercise
the fallback, never fabricate a still-carrying B. Check setup, endpoints
and recovery, and separately probe thresholds, interrupted agreement,
sparse clocks, persistent conflict, logging and release.
