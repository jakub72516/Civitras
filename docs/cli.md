# CLI reference

`civitas` (target `civitas-cli`) drives every engine capability headlessly.

Exit codes (all commands):

| Code | Meaning |
| --- | --- |
| 0 | success |
| 1 | simulation / replay / validation failure |
| 2 | usage, I/O or output-directory conflict |

Most commands accept `--json` for machine-readable output and `--quiet` to
suppress progress lines.

## Core commands

### validate

```
civitas validate <project.json> [--scenario s.json] [--json] [--strict]
```

Compiles the project (and optional scenario), reporting field-level
diagnostics. `--strict` promotes warnings (e.g. missing `parcels`) to errors.

### run

```
civitas run --project p.json [--scenario s.json] [--out DIR]
            [--seed N] [--end-minute N] [--backend cpu|cuda|hybrid]
            [--metric-every N] [--snapshot-every N] [--plugin-dir DIR]
            [--no-checkpoints] [--no-events] [--force] [--quiet] [--json]
```

Runs headlessly into `--out` (default derived from the project name), writing
`manifest.json`, `metrics.ndjson`, `history.ndjson`, `logs.ndjson` and
`checkpoints/`. `--force` allows an existing output directory.

### resume

```
civitas resume <run-dir> [--out DIR] [--end-minute N] [--backend B]
               [--checkpoint FILE] [--plugin-dir DIR] [--force] [--quiet] [--json]
```

Restores the latest checkpoint (or `--checkpoint FILE`) and continues. With
`--out` the resumed lineage goes to a new directory; otherwise the run
directory is updated in place. Resuming with an `--end-minute` earlier than
the latest checkpoint fails (exit 2) with an explicit error.

### replay

```
civitas replay <run-dir> [--from-checkpoint [FILE]] [--json]
```

Re-simulates from the recorded project + scenario + seed + configuration and
compares every metric sample and domain event; reports the first divergence
(stream, record index, JSON path, both hashes). `--from-checkpoint` validates
the checkpoint path instead (replay from a checkpoint to the recorded end).

### branch

```
civitas branch <run-dir> --out DIR [--at MINUTE | --checkpoint FILE]
               [--end-minute N | --extend-minutes N] [--scenario s.json]
               [--set-policy name=value]... [--schedule-event JSON]...
               [--plugin-dir DIR] [--force] [--quiet] [--json]
```

Forks a checkpoint into a new run with runtime policy changes
(`--set-policy congestion_charge=12`) and/or scheduled events
(`--schedule-event '{"at_minute":420,"type":"policy.change","data":{…}}'`).
The manifest records lineage (`branch_from_time`, `generation`) and embeds
the source checkpoint. Branch run ids use the `branch-` prefix.

### compare

```
civitas compare <run-dir-a> <run-dir-b> [--no-history] [--json]
```

Compares two runs (metrics first, then history with `--no-history` off) and
reports the first divergence or the state hashes. Identical runs report
`identical: true` and `"no divergence in metrics"`.

### inspect

```
civitas inspect <run-dir> [--entity ID] [--location x,y] [--at MINUTE]
               [--metrics] [--events] [--logs] [--json]
```

Restores state from the latest checkpoint (or `--at MINUTE`) and prints the
world/entities/metrics without running anything new.

### export

```
civitas export <run-dir> [--format result|csv|history] [--out FILE]
            [--include-logs] [--fields a,b,c]
```

`result` → `civitas.result/v1` JSON; `csv` → metric samples (column selection
via `--fields`); `history` → domain-event NDJSON (`--include-logs` adds logs).

### verify-determinism

```
civitas verify-determinism --project p.json [--scenario s.json] [--runs N]
                          [--out-dir DIR] [--seed N] [--end-minute N]
                          [--backend B] [--json]
```

Re-runs the project N times (default 2) and asserts identical metrics and
history, printing the shared `state_hash`.

### sweep

```
civitas sweep --project p.json --scenario s.json --out DIR [--force] [--json]
```

Expands the scenario's `sweep` block (cartesian `parameters`, max 10000
combinations, or explicit `variants`) and runs every variant into
`DIR/variant-NNN-<slug>/`.

## Authoring commands

```
civitas template <name|minimal|gridtown|riverside> [--out FILE]   # city project
civitas template --list
civitas scenario-template <name|baseline|green-shift|flood-response|heatwave|austerity|transit-push|policy-sweep> [--out FILE]
civitas scenario-template --list
civitas migrate <file> [--type city|scenario] [--out FILE] [--check]
```

`migrate --check` reports whether a file needs migration without writing.

## Distributed commands

```
civitas worker --listen PORT [--bind ADDR] [--backend cpu|cuda] [--name NAME]
civitas distributed-run --project p.json [--scenario s.json] --workers h:p[,h:p]
                        [--out DIR] [--seed N] [--end-minute N] [--plugin-dir DIR]
                        [--visible] [--force] [--quiet] [--json]
```

`worker` serves the compute contract; `distributed-run` coordinates them (see
[Distributed execution](distributed.md)). `--visible` prints per-task
dispatch info.

## Other

```
civitas version [--json]   # version, state format, schema ids, available backends
civitas help
```