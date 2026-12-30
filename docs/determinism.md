# Determinism

Civitas runs are reproducible bit-for-bit from four inputs:

```
project file + scenario file + engine version + seed (+ recorded run config)
```

The run manifest embeds all of them, which is why `civitas replay <run-dir>`
can re-simulate from the manifest alone and compare every metric sample and
domain event against the recorded outputs.

## Virtual time

Simulation time is an integer number of **minutes** (`SimTime = int64_t`).
There is no wall-clock involvement anywhere in the engine: the kernel stores
`current_time`, subsystems compute day/minute-of-day from it, and outputs are
keyed by it. Two runs with identical inputs advance identically regardless of
how fast the host machine is.

## Event ordering

The kernel is a binary heap ordered by:

1. `time` (ascending)
2. `priority` (ascending) — user events 5, subsystem ticks 10–60, metric
   marker 900, snapshot marker 1000
3. `seq` (ascending) — a monotonically increasing insertion counter, so
   events scheduled at the same time in the same order always process in the
   same order

Cancellation removes an event without renumbering others, so tie-breaks stay
stable. Batches are processed whole (`processNextBatch`): all events at the
current time drain before time advances.

## Randomness

`RngStreams` (`engine/core/random.hpp`) derives **named, independent**
generators from `(root_seed, key)`. Stream keys in use:

```
population.households   population.lifecycle   economy.businesses
economy.employment      mobility.vehicle_ownership
environment.initial     environment.weather
```

Because each stream's seed depends only on its key, adding a new stream never
shifts the existing ones — old runs stay reproducible when the engine grows.
There is no global RNG state. Streams serialize into the state body as hex
strings, so checkpoint/resume preserves the exact random trajectory.

## Floating point

- Engine state uses `double`; metric samples are serialized with
  `max_digits10` precision so round-trips are exact.
- Integer quantities (agent scores, counters) are computed in `int64_t`.
- The compute contract pins numeric behaviour across backends: the
  environment float update has a documented per-field tolerance (1e-4 CPU vs
  CUDA), while integer agent scoring is **bit-exact** on every backend
  (see [Compute backends](compute.md)). Distributed CPU runs are verified
  bit-identical to the CPU reference (`cpu_workers_bit_exact_with_reference`
  in run metadata).

## State hashes

`stateHashFor()` canonicalizes the state body before SHA-256:

- **Excluded** (host planning fields recorded elsewhere): `settings.end_minute`,
  `settings.backend` — so a resumed/extended run and a straight run to the
  same horizon hash identically, and CPU vs distributed runs hash identically.
- **Excluded** (kernel bookkeeping): `next_seq`, `next_id`, `processed`,
  `cancelled`, and per-event `seq`/`id` — opaque counters must not affect the
  logical state.
- **Excluded** (scheduler-generated events): `kernel.tick.*`,
  `kernel.metrics_due`, `kernel.snapshot_due` — these are a deterministic
  function of the hashed settings (cadence, metric/snapshot intervals), and
  including them would make a metric sample's hash depend on how far the batch
  had consumed them. **Domain events are kept**, so two runs with different
  scenario schedules hash differently even at identical subsystem state.

Consequences you can rely on:

- the last metric sample's `state_hash` equals the manifest's
  `final_state_hash`;
- checkpoint → resume → extend produces the same hashes as a straight run;
- `civitas verify-determinism` re-runs a project N times and asserts identical
  metrics/history.

## Checkpoint / resume / branch / replay

- **Checkpoint** (`civitas.checkpoint/v1`, gzip `ckpt-%012lld.json.gz`):
  full state body + outputs (metrics/history/logs so far) + plugin metadata +
  compute info + horizon. The header carries `state_hash` over the body;
  `restore` verifies it and fails loudly on corruption.
- **Resume**: restores the latest (or a named) checkpoint, rebuilds policy
  definitions from the restored world, and re-schedules the marker grid
  aligned to the restored time. Resuming with an `end_minute` earlier than the
  latest checkpoint fails with exit code 2.
- **Branch**: restores a checkpoint and continues into a *new* run directory
  with runtime policy changes and/or newly scheduled events. The manifest
  records the lineage (`branch_from_time`, `generation`) and embeds the source
  checkpoint reference.
- **Replay**: re-simulates from the manifest's project + scenario + seed +
  configuration (never from checkpoints) and reports the first divergence in
  metrics or history, with the JSON path and both hashes.

## Invariants

`checkInvariants(const Simulation&)` (`engine/core/invariants.cpp`) is a pure
read-only check (no mutation, no I/O) covering population/service/environment
sanity (e.g. noise within [25, 120], non-negative budgets, valid mode shares).
It runs at `initialize`, after every batch in `stepNextBatch`/`runTo`, and
after `restore`. Violations are counted in the manifest
(`result.invariant_checks` / `result.invariant_violations`) and logged.

## What determinism does *not* promise

- Backends with documented float tolerance (CUDA) may differ within the
  stated tolerance in environment fields; integer results stay bit-exact.
- Distributed runs with **non-CPU** workers inherit that backend's tolerance.
- Host-side fields (planned horizon, requested backend string) are excluded
  from state hashes by design; they are recorded in the manifest instead.