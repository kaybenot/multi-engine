# Crowd replication: measurements

From `tests/engine_tests.cpp` (`crowd replication`, `replication fingerprint`), Release build, Linux container (4 cores),
2026-12-21. The tests print these numbers on every run.

## A crowd around a player

300 NPCs walking in circles at 5 to 110 m from a player who stands still (view distance 120 m), one client, 50 ms latency,
20 Hz, 8 seconds, a budget big enough for everything (60000 bytes).

| Configuration | Unreliable bytes | vs. full | Server tick |
|---|---|---|---|
| everything in full (`deltaCompression` off, `farSendInterval` 1) | 812 975 | 100 % | 0.24 ms |
| differences (45 900 fields sent as differences) | 637 631 | 78 % | 0.26 ms |
| differences + send interval by distance (`fullRateDistance` 40 m, `farSendInterval` 3; 18 488 updates deferred) | 385 882 | 47 % | 0.18 ms |

In all three the client ends with exactly the server's positions and rotations, and an NPC 95+ m away never stood still on the
client while it walked (0 % of frames): the longer gaps are interpolated, not held.

One component with an Int, a 64-bit UInt, a 16-bit float, a 24-bit angle crossing ±π, a 24-bit Vec3 and a raw float: 213 bits in
full, 138 as differences.

## Priorities

The same crowd with counters (half the NPCs `T.CrowdHot`, half `T.CrowdCold`, +1 every tick) and a budget of 1500 bytes, so
not everything fits. Average ticks a counter is behind on the client:

| | Hot | Cold |
|---|---|---|
| equal priority | 2.2 | 2.2 |
| `T.CrowdHot` priority 4 | 1.6 | 4.7 |

## The demo (`replication fingerprint`)

The native demo (NPCs, three clients, budget 800 bytes): unreliable bytes from 120 857 to 60 473 (-50 %); reliable bytes,
snapshot counts and what clients see are unchanged.

## Simplified far crowds

`far crowds` in `tests/engine_tests.cpp`, 2026-12-24 (Linux container, 4 cores, `-O1`): NPCs walking at 1.4 m/s, a budget big enough for
everything, 20 Hz, 50 ms latency, differences and the send interval on in both columns.

| Crowd | Without `CrowdMember` | With | Server tick |
|---|---|---|---|
| 2000 at 70 to 115 m, 3 s | 637 910 bytes (208 KB/s) | 56 171 bytes (18 KB/s): 9 % | 2.97 → 1.21 ms |
| 1000 at 5 to 115 m (about 700 beyond 60 m), 6 s | 902 775 bytes | 477 913 bytes: 53 % (the near ones are most of it) | 1.53 → 0.96 ms |

A place costs 4.6 to 5.0 bytes, sheet headers included (denser crowds: less). On the client a member 100 m away never stood still while it walked,
moved at most 0.025 m a frame (0.023 is its speed) and was shown at most 0.9 m from where the server had it at that moment
(0.35 m without: it is shown 0.45 s further back).

## A budget that follows the connection

`adaptive budget`: 700 walking NPCs without `CrowdMember`, far more than fits, start 1200 bytes a tick; the simulated connection queues up to 300 ms, then
drops. After 20 s, over 10 s:

| Connection | Budget | Sent | Newest state late by (beside the latency) | Packets lost |
|---|---|---|---|---|
| no limit | adaptive | 102.7 KB/s (all there is) | 10 ms | 0 |
| no limit, 2 % loss | adaptive | 102.8 KB/s | 11 ms | 9 (the simulated ones) |
| 50 KB/s | adaptive | 44.4 KB/s | 79 ms | 0 |
| 50 KB/s, 60 Hz | adaptive | 47.9 KB/s | 83 ms | 0 |
| 12 KB/s | adaptive | 10.9 KB/s | 106 ms | 0 |
| 12 KB/s | fixed 1200 bytes | 23.4 KB/s | 405 ms | 97 of 200 |

## Spawns over several ticks

`many entities coming into view` in `tests/engine_tests.cpp`, 2026-12-24 (Linux container, 4 cores, a Debug build with `ME_FAST_DEBUG`): a player far away is moved into the middle
of 3060 small entities (38 bytes each; ones with models and names are several times bigger), 20 Hz, 40 ms latency.

| Connection | Spawns | All there after | Most in one tick | Newest state at most |
|---|---|---|---|---|
| no limit | in one tick | 0.08 s | 3061 entities, 116 KB | 50 ms old |
| no limit | over ticks | 0.48 s | 688 entities, 26 KB | 50 ms old |
| 40 KB/s | in one tick | 2.92 s | 3061 entities, 116 KB | **2900 ms** old |
| 40 KB/s | over ticks | 3.52 s | 109 entities, 4 KB | **350 ms** old |

On the slow connection the closest entities are there after two ticks and everything keeps moving meanwhile; in one tick the
player sees a frozen world for three seconds. The server's longest tick went from about 23 to 14 ms in this build.
