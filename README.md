# Civitas

A deterministic, production-grade city simulation platform in C++20.

Civitas simulates a city as a discrete-event system: population, mobility,
economy, municipal services, environment and policy levers advance on integer
minute ticks. Every run is reproducible from *project file + engine version +
seed + recorded configuration* — no wall-clock time, no global state, no
floating-point-order surprises. Runs can be checkpointed, resumed, branched,
replayed and compared, executed headlessly via CLI, distributed across
compute workers, optionally accelerated with CUDA, and extended with plugins.

```
civitas validate my-town.json          # check a city project
civitas run --project my-town.json     # simulate headlessly
civitas-viewer --port 8080             # inspect runs in the browser
civitas replay <run-dir>               # verify bit-exact reproducibility
```

## Build

Requirements: CMake ≥ 3.20, a C++20 compiler (GCC 10+ / Clang 12+ / Apple
Clang 13+), zlib, pthreads. Optional: CUDA toolkit (nvcc) for the GPU backend.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
ctest --test-dir build --output-on-failure   # 6 suites, ~1200 checks
```

Build options:

| Option | Default | Purpose |
| --- | --- | --- |
| `CIVITAS_ENABLE_CUDA` | `OFF` | Build the CUDA compute backend (falls back to CPU with a warning if nvcc is absent) |
| `CIVITAS_BUILD_TESTS` | `ON` | Build the ctest suites |
| `CIVITAS_BUILD_BENCHMARKS` | `ON` | Build the three benchmark executables |
| `CIVITAS_BUILD_EXAMPLES` | `ON` | Build the example plugin (`build/plugins/libgreen_advisor.so`) |

Install (`cmake --install build`) places the `civitas` CLI, the
`civitas-viewer` binary with its web assets, and example plugins.

## Quickstart

```sh
# 1. Author or generate a city project
build/civitas template minimal > town.json
build/civitas validate town.json

# 2. Run headlessly (writes manifest + metrics/history/logs + checkpoints)
build/civitas run --project town.json --seed 7 --end-minute 720 --out runs/town

# 3. Verify reproducibility (re-simulates from the manifest and compares outputs)
build/civitas replay runs/town

# 4. Fork what-if branches from a checkpoint
build/civitas branch runs/town --out runs/town-green --at 360 --set-policy green_infrastructure=0.3

# 5. Compare two runs
build/civitas compare runs/town runs/town-green

# 6. Look at it
build/civitas-viewer --port 8080 --workspace runs
```

Scenario files overlay a project (policy presets, scheduled events, override
ops) and support parameter sweeps:

```sh
build/civitas scenario-template green-shift > scenario.json
build/civitas run --project town.json --scenario scenario.json --out runs/green
build/civitas sweep --project town.json --scenario scenario.json --out runs/sweep
```

## Repository layout

```
apps/
  civitas-cli/        # `civitas` command-line tool
  civitas-viewer/     # `civitas-viewer` HTTP server + SPA (no JS framework)
  common/             # shared host library (bundle loading, run/resume/replay)
engine/
  core/               # JSON, hashing, RNG streams, event kernel, Simulation, invariants
  world/              # compiled world: terrain, network, parcels, services, entities
  events/             # built-in domain event types and handlers
  agents/             # population: households, lifecycle, businesses, employment
  mobility/           # trips, mode choice, congestion, transit
  economy/            # GDP, budget, wages, shocks
  services/           # coverage, capacity, failures, waste
  environment/        # weather, AQI, flood/heat alerts
  policies/           # policy levers with bounds and validation
  persistence/        # run sinks, checkpoints, compare/replay support
  metrics/            # metric sample recording
  plugins/            # plugin ABI v1 and manager
compute/
  compute_backend.hpp # backend contract (EnvironmentBatch / AgentScoreBatch)
  cpu/                # CPU reference backend (correctness reference)
  cuda/               # optional CUDA backend + CPU stub fallback
distributed/
  partitioning/       # contiguous balanced row-band partitioning
  transport/          # length-prefixed JSON framing, worker client/server, backend
  recovery/           # worker failure handling
formats/
  city-schema/        # civitas.city/v1 (+ v0 migration, templates)
  scenario-schema/    # civitas.scenario/v1 (+ overrides, sweeps, templates)
  result-schema/      # civitas.result/v1 export
  io/                 # NDJSON/CSV helpers
tests/                # 6 ctest suites
benchmarks/           # throughput, determinism, distributed
docs/                 # architecture, determinism, schemas, plugins, ...
examples/             # city/scenario/plugin examples
```

## Documentation

- [Architecture](docs/architecture.md) — engine tree, subsystems, tick priorities
- [Determinism](docs/determinism.md) — virtual time, RNG streams, state hashes, replay/branch semantics
- [File formats](docs/schemas.md) — city/scenario/result/run/checkpoint schemas, overrides, sweeps, migrations
- [Plugin API](docs/plugins.md) — descriptor, hooks, loading, example
- [Distributed execution](docs/distributed.md) — partitioning, protocol, guarantees
- [Compute backends](docs/compute.md) — CPU/CUDA/hybrid contract and numeric tolerances
- [CLI reference](docs/cli.md) — every command and exit code
- [Viewer guide](docs/viewer.md) — server flags, API endpoints, web UI

## Testing & CI

`ctest --test-dir build` runs six suites: core (JSON/kernel/RNG/hash),
formats (schema validation, migrations, sweeps), simulation (end-to-end runs,
resume/branch/replay, invariants), compute (backend contract), distributed
(partitioning, protocol, worker failure), plugins (ABI, hooks, loading).

`.github/workflows/ci.yml` builds and tests on Ubuntu (GCC + Clang) and macOS
(Clang), runs the CLI smoke and both fast benchmarks, and exercises the
CUDA-enabled build path (CPU fallback when nvcc is absent).# CIVITRAS
# CIVITRAS
