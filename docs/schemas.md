# File formats

All formats are versioned, declarative JSON (no arbitrary code), validated at
load time with field-level diagnostics (`/overrides/2/path`-style paths), and
migrated forward from older versions. Machine-readable JSON Schemas for the
three authoring formats live in [`formats/schema/`](../formats/schema/).

| Format | Schema id | Purpose |
| --- | --- | --- |
| City project | `civitas.city/v1` | the city definition (world, terrain, network, parcels, services, policies, events, run defaults) |
| Scenario | `civitas.scenario/v1` | overlay: policy presets, scheduled events, override ops, sweeps |
| Result | `civitas.result/v1` | export format for run outputs |
| Run manifest | `civitas.run/v1` | what was run, with what config, and the outcome |
| Checkpoint | `civitas.checkpoint/v1` | resumable full state |

## City project (`civitas.city/v1`)

```jsonc
{
  "schema": "civitas.city/v1",
  "name": "Minimal Town",
  "description": "…",
  "seed": 7,
  "world": {
    "width_m": 1200, "height_m": 600,
    "car_ownership_rate": 0.5, "vacancy_rate": 0.05,
    "climate": { "base_temperature_c": 15.0, "base_rainfall_mm_per_day": 2.0,
                 "base_wind_mps": 3.0, "base_cloud_cover": 0.25, "seasonal_offset_c": 0.0 }
  },
  "terrain": {
    "cols": 12, "rows": 6, "cell_size_m": 100.0,
    "elevation": { "base_m": 8.0, "slope_x": 0.0, "slope_y": 0.0,
                   "hill_amplitude": 0.0, "hill_wavelength_m": 0.0,
                   "noise_amplitude": 0.3, "water_level_m": 0.0 },
    "land_cover_default": "grass",
    "water_rects": [ [x, y, w_m, h_m], … ],
    "land_cover_overrides": [ { "rect": [x, y, w, h], "cover": "forest" }, … ]
  },
  "network": {
    "nodes": [ { "id": "a", "x": 150.0, "y": 300.0, "signalized": false }, … ],
    "edges": [ { "id": "ab-0", "from": "a", "to": "b", "kind": "road", "speed_kph": 40.0 }, … ],
    "transit_lines": [ … ]
  },
  "parcels": [
    { "id": "homes", "name": "Homes", "zone": "residential",
      "rect": [x, y, w_m, h_m], "density": 1.4, "floors": 2, "units": 30,
      "green_ratio": 0.4, "jobs": { "office": 35, "retail": 45, "industrial": 40 } }, …
  ],
  "services": [
    { "id": "clinic", "name": "Clinic", "type": "health", "x": 300.0, "y": 300.0,
      "capacity": 4000, "radius_m": 900.0, "operating_cost": 180.0 }, …
  ],
  "policies": { "policy_name": value, … },
  "scheduled_events": [ { "at_minute": 300, "type": "policy.change", "data": { … } }, … ],
  "plugins": [ { "name": "green_advisor", "path": "…", "optional": false, "config": { … } } ],
  "run": {
    "duration_minutes": 720, "metric_every_minutes": 30, "snapshot_every_minutes": 60,
    "backend": "cpu",
    "cadence": { "environment": 60, "services": 30, "economy": 60,
                 "mobility": 15, "policies": 1440, "population": 1440 }
  }
}
```

Validation rules worth knowing:

- Missing `parcels` is a **warning** (defaults to an empty parcel set); missing
  `schema` is an error at `/schema`.
- Built-in policy levers carry bounds (e.g. `congestion_charge` ∈ [0, 50],
  `green_infrastructure` ∈ [0, 1], `service_funding` ∈ [0.3, 2.0]); values
  outside bounds fail validation with the field path.
- Edge `kind`: `road`, `pedestrian`, …; node `signalized` defaults to false.
- Zone vocabulary: `residential`, `commercial`, `industrial`, `mixed`, `civic`,
  `park` (plus plugin-declared types).
- Templates: `civitas template <name>` — `minimal` (aliases `minimal-town`),
  `gridtown` (`grid`), `riverside` (`river`).
- Migration: `civitas migrate <file> [--type city|scenario] [--check]` upgrades
  v0 documents (e.g. legacy `size: [w, h]` → `world.width_m/height_m`).

## Scenario (`civitas.scenario/v1`)

A scenario is an overlay applied on top of a project:

```jsonc
{
  "schema": "civitas.scenario/v1",
  "name": "Green shift",
  "description": "…",
  "policies": { "congestion_charge": 8.0, "transit_fare": 1.5,
                "green_infrastructure": 0.25, "transit_subsidy": 0.8 },
  "scheduled_events": [
    { "at_minute": 360, "type": "policy.change",
      "data": { "name": "congestion_charge", "value": 10.0 } },
    { "at_minute": 720, "type": "economy.shock", "data": { … } }
  ],
  "overrides": [                       // RFC 6901-style ops, evaluated in order
    { "op": "set",     "path": "/run/duration_minutes", "value": 1440 },
    { "op": "add",     "path": "/parcels/-", "value": { … } },
    { "op": "replace", "path": "/world/car_ownership_rate", "value": 0.4 },
    { "op": "remove",  "path": "/services/2" },
    { "op": "append",  "path": "/plugins", "value": { … } },
    { "op": "merge",   "path": "/run/cadence", "value": { "mobility": 10 } }
  ],
  "sweep": {                           // optional; see below
    "parameters": { "green_infrastructure": [0.1, 0.25, 0.5] },
    "include_base": false
  }
}
```

- Override ops: `set`, `add`, `replace`, `remove`, `append`, `merge`. Paths are
  JSON-Pointer-like with `~0`/`~1` escaping. Typed fields (e.g.
  `"policies": { … }`) are converted to ops automatically.
- Diagnostics point at the offending op: `/overrides/<i>/op`,
  `/overrides/<i>/path`, `/overrides/<i>/value`.
- **Sweeps**: either `parameters` (cartesian product over lists, max 10000
  combinations, `include_base` default `false`) or explicit `variants`. Base
  variant is named `"<scenario> [base]"`, swept variants
  `"<scenario> [<name>=<value>, …]"`. `civitas sweep --project p --scenario s
  --out DIR` runs every variant into `DIR/variant-NNN-<slug>/`.
- Templates: `civitas scenario-template <name>` — `baseline`, `green-shift`,
  `flood-response`, `heatwave`, `austerity`, `transit-push`, `policy-sweep`.

## Result (`civitas.result/v1`)

`civitas export <run-dir> --format result|csv|history` produces:

- `result`: the full manifest-shaped document (config, compute info, plugin
  metadata, invariant counters, final state hash, latest metrics);
- `csv`: metric samples as CSV (select columns with `--fields a,b,c`);
- `history`: domain-event NDJSON (`--include-logs` adds logs).

## Run manifest (`civitas.run/v1`)

`manifest.json` (written atomically) records everything needed to reproduce a
run: engine + state format versions, the embedded project/scenario documents,
effective run settings, seed, compute device info, plugin metadata, lineage
(`branch_from_time`, `generation` for branches), result block
(`final_state_hash`, `invariant_checks`, `invariant_violations`), and the
`run_id` (`run-<sha256[:16]>`, `branch-…` for branches). Append-only siblings:
`metrics.ndjson`, `history.ndjson`, `logs.ndjson`, `checkpoints/`.