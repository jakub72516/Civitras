# Architecture

Civitas is a monolithic deterministic engine split into small subsystem
libraries that the engine core schedules. The engine never depends on the
viewer, the filesystem, wall-clock time or CUDA APIs; hosts (CLI, viewer,
tests, benchmarks) sit on top.

## Layering

```
┌─────────────────────────────────────────────────────────────┐
│ hosts: civitas CLI · civitas-viewer · tests · benchmarks    │
├─────────────────────────────────────────────────────────────┤
│ host library (apps/common): bundle loading, run/resume/     │
│ replay/branch helpers, run sinks wiring                     │
├──────────────────────────────┬──────────────────────────────┤
│ engine core (Simulation,     │ formats: city / scenario /   │
│ EventKernel, JSON, RNG,      │ result schemas + migrations  │
│ hashing, invariants)         │                              │
├──────────────────────────────┴──────────────────────────────┤
│ subsystems: world · agents · mobility · economy · services  │
│ environment · policies · metrics · events · plugins         │
├─────────────────────────────────────────────────────────────┤
│ compute backends: CPU reference · CUDA (optional) ·         │
│ distributed offload (transport + partitioning + recovery)   │
├─────────────────────────────────────────────────────────────┤
│ persistence: run sinks, NDJSON outputs, checkpoints         │
└─────────────────────────────────────────────────────────────┘
```

Rules that keep the layers honest:

- The **engine** (`engine/`, `compute/`) has no dependency on `apps/`, on any
  viewer code, or on CUDA headers unless `CIVITAS_WITH_CUDA` is set (the stub
  in `compute/cpu/cuda_stub.cpp` returns `nullptr` when CUDA is compiled out).
- The engine never reads the clock or the filesystem: simulation time is an
  integer number of minutes stored in the kernel, and all I/O happens through
  host-provided `IRunSink` implementations.
- Subsystems talk to each other only through the `Simulation` facade
  (`engine/core/engine.hpp`), never through globals.

## Subsystems and cadences

Each subsystem ticks on its own repeating event with a fixed priority.
Cadences are configurable per run (`run.cadence` in the project file, or
`--cadence`-style overrides); a non-positive cadence disables the subsystem.

| Subsystem | Default cadence (min) | Priority | Responsibility |
| --- | --- | --- | --- |
| environment | 60 | 10 | weather, AQI, flood/heat alerts |
| services | 30 | 20 | coverage, capacity, failures, waste |
| economy | 60 | 30 | GDP, budget, wages, shocks |
| mobility | 15 | 40 | trips, mode choice, congestion |
| policies | 1440 | 50 | policy lever updates (plugin hooks run here) |
| population | 1440 | 60 | households, lifecycle, businesses, employment |
| metrics marker | `metric_every_minutes` (30) | 900 | record a metric sample |
| snapshot marker | `snapshot_every_minutes` (60) | 1000 | write a checkpoint |

Within one minute, events are ordered by `(time, priority asc, seq asc)`.
User-scheduled domain events get priority 5, so they always precede subsystem
ticks at the same minute.

## Event flow

1. `Simulation::initialize` compiles the world, seeds the RNG from the run
   seed, registers plugin policy hooks once, and schedules all repeating
   markers plus every `scheduled_events` entry from the project/scenario.
2. `runTo(minute)` / `stepNextBatch()` drain the kernel batch by batch until
   the horizon (host state, not kernel state), enforcing invariants after
   each batch and calling `finalize()` at the end.
3. Handlers are pure state transitions: ticks call `subsystem.tick(sim)`,
   domain events mutate policies/entities and record a domain-event log entry
   (`policy.changed`, `environment.flood_started`, …), markers record metrics
   or emit checkpoints.
4. The metrics marker fires *before* the snapshot marker at the same minute,
   so every checkpoint contains the sample taken at its time.

## Domain events

Built-in event types (see `engine/events/domain_events.cpp`):

```
policy.change            infrastructure.closure    infrastructure.reopen
infrastructure.incident  transit.disruption        environment.weather_alert
environment.flood        environment.heatwave      economy.shock
landuse.rezone           service.failure           service.restore
```

Plugins may add `plugin.*` event types. Events carry JSON data validated by
the schema layer; unknown event types are rejected with a precise diagnostic
at compile time rather than at run time.

## State and serialization

`Simulation::stateBody()` produces the canonical state document
(`civitas.state/v1`): settings (minus host-planning fields), kernel, RNG,
world, and every subsystem's `toJson()`. Every subsystem round-trips through
`toJson`/`fromJson`, which is what makes checkpoint/resume and branching
exact. `stateHashFor()` canonicalizes the body (see
[Determinism](determinism.md)) before hashing with SHA-256.

## Compute offload

The engine delegates two hot loops to `compute::IComputeBackend`:

- `environmentUpdate(EnvironmentBatch&)` — per-cell float SoA update
- `scoreAgents(AgentScoreBatch&)` — integer mode-choice scoring

The CPU backend (`compute/cpu/`) is the correctness reference. The CUDA
backend and the distributed backend implement the same contract with
documented numeric policies; neither may change scheduling semantics. See
[Compute backends](compute.md) and [Distributed execution](distributed.md).