# Compute backends

The engine delegates two hot loops to `compute::IComputeBackend`
(`compute/compute_backend.hpp`). Backends may change *how* numbers are
computed, never *when* or *in what order* the simulation advances.

## The contract

```cpp
struct IComputeBackend {
  virtual std::string name() const = 0;
  virtual void environmentUpdate(EnvironmentBatch& batch) = 0;   // in-place float SoA
  virtual compute::AgentScoreResult scoreAgents(const AgentScoreBatch& batch) = 0;
  virtual compute::DeviceInfo deviceInfo() const = 0;
};
```

- `EnvironmentBatch`: `cols × rows` row-major float arrays (temperature,
  pollution, noise, flood risk, built density, green cover) updated in place;
  the remaining arrays (pollution source, noise target, flood source) are
  read-only inputs. `dt_minutes` drives the update step.
- `AgentScoreBatch`: rectangular `(request × mode)` integer matrix. One row is
  one (request, mode) pair; 4 modes per request by default (car, transit,
  walk, freight). Invalid rows carry `time_decimin = INT32_MIN`.

### Integer scoring (bit-exact on every backend)

```
u = kScoreBase(10000) − 3·time_decimin/10 − 2·cost_cents + preference_bp
  + 120 if (flags & 1)   // transit bonus
  − 40  if (flags & 2)   // car penalty
```

All integer arithmetic (`kScoreBase = 10000`, `kScoreTimeWeight = 3`,
`kScoreCostWeight = 2`, `kScoreTransitBonus = 120`, `kScoreCarPenalty = -40`),
so every backend produces identical scores; `DeviceInfo::agent_scores_exact`
is `true`.

### Environment update (documented tolerance)

Float fields are compared with `DeviceInfo::environment_abs_tolerance`
(default **1e-4** per field value) between CPU and CUDA. The CPU backend is
the correctness reference: CUDA results must land within tolerance, and the
test suite enforces it.

## Backends

| Backend | `name()` | Selection | Numeric policy |
| --- | --- | --- | --- |
| CPU reference | `cpu` | default / `--backend cpu` | exact reference |
| CUDA | `cuda` | `--backend cuda` (requires CUDA build) | env tolerance 1e-4; scores bit-exact |
| Hybrid | `hybrid` | `--backend hybrid` | CUDA environment + CPU scoring |

`DeviceInfo` also reports `cuda_compiled`, `fallback_used`, `fallback_reason`,
`device_name`, `compute_capability` and memory figures — all of it recorded in
the run manifest, so a run always says which backend actually executed.

## CUDA build and fallback

- `-DCIVITAS_ENABLE_CUDA=ON` makes CMake probe for `nvcc`
  (`check_language(CUDA)`). If no CUDA compiler is found, CMake **warns** and
  builds the CPU-only path — the build never fails because of a missing GPU
  toolkit.
- When CUDA is compiled out, `compute/cpu/cuda_stub.cpp` provides
  `createCudaBackend()` returning `nullptr`; the host then reports the
  fallback in `DeviceInfo` (`fallback_used`, `fallback_reason`) instead of
  throwing.
- Selecting an unknown backend string throws `std::invalid_argument` with a
  descriptive message; `availableBackends()` reports `"cpu"` or
  `"cpu, cuda, hybrid"` depending on the build.
- CUDA sources (`compute/cuda/cuda_backend.cu`, `cuda_kernels.{hpp,cu}`)
  compile under `CUDA_STANDARD 17` with `-O2` for device code.

## Distributed backends

The distributed backend (`distributed/transport/`) implements the same
contract by shipping batches to workers; see
[Distributed execution](distributed.md). Worker backends may themselves be
`cpu` or `cuda`, and the run metadata records which combination was used.