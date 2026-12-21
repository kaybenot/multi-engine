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
