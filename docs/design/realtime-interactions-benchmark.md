# Fast networked interactions: measurements

Results of the `realtime_bench` benchmark (Release) and the `realtime_tests` scenario tests for
[realtime-interactions.md](realtime-interactions.md). Each stage adds its own sections.

Running:

```bat
build.bat release
build\Release\bin\realtime_bench.exe            :: all sections
build\Release\bin\realtime_bench.exe baseline   :: one section
```

Environment: the server and clients in one process (`PlaySession`), an in-memory network; the server's tick time is
`MapInstance::stats().tickMs` (the whole tick: game, package systems, replication), bytes are everything the server sent
to clients, divided by the number of clients and seconds.

## Goals

| Goal | Target value |
|---|---|
| recording history, 500 entities in groups | < 0.1 ms per tick |
| 1000 interaction resolutions per second | < 0.5 ms per tick (without the cost of the project's resolvers) |
| 2000 active ballistic projectiles | zero network traffic per tick apart from launch, trajectory change and end |
| the target's prediction agrees with the server (ping 20/80/150 ms, jitter ±15 ms, 2% loss) | ≥ 99% |
| a watcher in `Engaged`: the result before the end of the elastic hit-stop | ≥ 95% |

## Stage 0: baseline

An instance with 500 moving entities and 4 clients (40 ms latency), without the new systems. Later stages compare
their systems against this cost. Release results: the "Stage 1" section (the first measurement in Release).

## Results (Release, all stages)

Hardware: AMD Ryzen 7 5800X (8 cores, 16 threads), 32 GB RAM, Windows 11, MSVC, Release. Instances tick on one
thread (`instanceThreads = 1`), so the numbers are the cost of one instance. Measured on 26.11.2026, after stage 9.

### Goals

| Goal | Required | Measured | Where |
|---|---|---|---|
| recording history, 500 entities in groups | < 0.1 ms / tick | **0.050 ms** (60 Hz), 0.056 ms (20 Hz) | `groups` |
| 1000 resolutions / s | < 0.5 ms / tick | **0.028 ms** of the queue (0.093 ms for the instance's whole tick); 4000 / s: 0.19 ms | `interactions` |
| 2000 ballistic projectiles | 0 B per tick in flight | **0 B** in 3 s of flight (cost 0.24 ms / tick; 10,000: 1.33 ms) | `projectiles` |
| the judge's prediction agrees (20–160 ms, jitter ±15 ms, 2% loss) | ≥ 99% | **100%** (230 / 230; `TargetView` test: 133 / 133 at each of the pings 20, 80, 150 ms) | `client`, `realtime_tests` |
| Engaged watcher: result before the end of the hit-stop | ≥ 95% | **100%** (267 contacts; Observing 98.9%) | `testWatchersSeeResults` |

### Client-side cost and traffic

| What | Result |
|---|---|
| a client in combat (8 players, groups, 200 arrows, judge prediction) | **0.018 ms / frame** (worst frame 0.079 ms) |
| traffic to the client in that combat | 8.8 kB/s |
| the input stream, always on | 1.7 kB/s up, 0.35 kB/s down (acknowledgements), +0.001 ms / tick with 16 players |
| starting an action | 141 B once, 0 B during it (`realtime_tests`) |
| `Actions.IsInWindow` | 7–13 ns per query |
| groups (167 groups, 500 members) | 0.19 ms / tick of building groups + 0.05 ms of history |
| a game without the new features | 0 groups, 0 history, 0 extra B (the "0 in groups" row: the same traffic as the baseline) |

### Changes after the first Release measurement

* **Projectiles: 2.74 → 0.24 ms / tick (2000 in flight).** Hit checking did, for every (projectile, player) pair,
  a hash map lookup and a linear walk over the view-delay reports, and the distance test skipped
  players; `castWorld` looked components up by name on every ray. Now: targets with their timeline and delay once
  per tick, a distance test for every pair (for a player: the part of the trajectory from the last 1.2 s), the map only for close pairs,
  component ids once.
* **Prediction in the benchmark 97.4% → 100%:** the measurement counted predictions whose result had not arrived yet at
  the end of the measurement; comparing the judge's inputs on both sides for every resolution found no difference.

### Full output of `realtime_bench all`

| section | entities | tick rate | clients | ms / server tick | B/s per client |
|---|---|---|---|---|---|
| baseline | 500 | 20 Hz | 4 | 1.379 | 131400 |
| baseline | 500 | 60 Hz | 4 | 1.505 | 394200 |

| section | clients | ms / server tick | B/s up per client | B/s down per client | events read |
|---|---|---|---|---|---|
| input stream off | 16 | 0.042 | 0 | 0 | 0 |
| input stream on | 16 | 0.043 | 1676 | 353 | 2480 |
| input stream off | 64 | 0.454 | 0 | 0 | 0 |
| input stream on | 64 | 0.532 | 1676 | 353 | 9920 |

| section | clients | ms / server tick | ms of steps / tick | steps / s | corrections |
|---|---|---|---|---|---|
| predicted steps | 16 | 0.157 | 0.0018 | 960 | 16 |
| predicted steps | 64 | 2.434 | 0.0099 | 3840 | 64 |

| section | entities | cost | |
|---|---|---|---|
| actions: IsInWindow | 1000 | 0.0069 ms / frame (6.9 ns each) | 13 in a window |
| actions: IsInWindow | 10000 | 0.1341 ms / frame (13.4 ns each) | 131 in a window |

| entities | tick rate | groups | ms / server tick | ms groups | ms history | B/s per client |
|---|---|---|---|---|---|---|
| 0 in groups + 500 outside | 60 Hz | 0 groups, 0 members, 0 recorded | 1.380 | 0.0000 | 0.0000 | 394200 |
| 500 in groups + 0 outside | 60 Hz | 167 groups, 500 members, 500 recorded | 1.957 | 0.1887 | 0.0504 | 394416 |
| 500 in groups + 500 outside | 20 Hz | 167 groups, 500 members, 500 recorded | 3.666 | 0.2002 | 0.0562 | 265236 |
| 500 in groups + 500 outside | 60 Hz | 167 groups, 500 members, 500 recorded | 3.786 | 0.1969 | 0.0637 | 795636 |

| section | load | resolved | ms of the queue / tick | ms / server tick | |
|---|---|---|---|---|---|
| interactions | 1000 / s requested | 999 / s resolved | 0.0281 | 0.093 | waiting 122 |
| interactions | 4000 / s requested | 3998 / s resolved | 0.1925 | 0.328 | waiting 485 |

| section | count | ms of projectiles / tick | ms / server tick | traffic |
|---|---|---|---|---|
| projectiles | 2000 flying | 0.2406 | 0.255 | 0 bytes in 3 s of flight |
| projectiles | 10000 flying | 1.3277 | 1.387 | 0 bytes in 3 s of flight |

| section | load | client ms / frame | B/s per client | judges' predictions matched |
|---|---|---|---|---|
| client | 8 players, 16 in groups, 200 arrows | 0.018 (worst 0.079) | 8785 | 100.0 % (230 of 230) |

### Scenario tests (`realtime_tests`, Debug and Release: 263 checks, 0 failures)

Results of each stage: `realtime-interactions.md` §12. The most important: the clock has an average error of 2–3 ms; the watermark is
exact with 10% loss and reordering; prediction without corrections caused by jitter; actions: the same answers on the server
and 3 clients; `TargetView` agrees with the player's screen 100% of the time; a lag switch gives no advantage; 1v1v1 is causally correct;
2000 projectiles without network traffic, trajectories identical to the bit; a bounce without a jump; watchers never see corrected results;
security (inflated D, rewound inputs, fast clock, limits, validator); determinism 1 vs 4 threads.
