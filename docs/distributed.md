# Distributed execution

Civitas can offload the two compute-contract hot loops (environment batch
update, agent scoring) to a set of worker processes while the coordinator
keeps full ownership of scheduling, state and outputs. The result is verified
bit-identical to a local CPU run when the workers run the CPU backend.

## Topology

```
coordinator (Simulation + DistributedBackend)
   │  length-prefixed JSON frames over TCP
   ├── worker 0  (WorkerServer, backend "cpu"|"cuda")
   ├── worker 1
   └── worker N
```

Start workers with:

```sh
build/civitas worker --listen 9000 --backend cpu --name w0
build/civitas worker --listen 9001 --backend cpu --name w1
build/civitas distributed-run --project town.json --workers 127.0.0.1:9000,127.0.0.1:9001 --out runs/dist
```

`DistributedBackend` connects to **all** workers up front (constructor); a
worker that is down at construction fails the run immediately rather than
silently degrading.

## Partitioning

- The environment grid is split into **contiguous, balanced row bands**
  (worker *i* gets rows `[i*R/N, (i+1)*R/N)`).
- Each slice carries a **one-row halo** above and below its band, so a worker
  sees exactly the same neighbours as the serial reference for every cell it
  owns.
- Agent-score requests are split by contiguous request ranges.
- The coordinator snapshots `original = batch` before dispatch so halo rows
  observe **pre-update** values: reductions combine each worker's slice with
  the untouched original, avoiding halo contamination.
- Slices are reduced back **in ascending partition order**, which makes the
  floating-point reduction order identical to a serial pass.

## Protocol

TCP framing: 4-byte big-endian length prefix + UTF-8 JSON body (max frame
512 MiB). Message types cover environment tasks (`EnvironmentBatch` ⇄ JSON),
score tasks (`AgentScoreBatch`/`AgentScoreResult` ⇄ JSON), and worker
hello/status. `WorkerClient::rpc` semantics:

- **transport failures** (connect/send/recv errors) are retried per the
  `RetryPolicy`;
- **application errors** (`ok:false` payloads, e.g. unknown message type)
  return `false` immediately with the worker's error text — no retry.

## Recovery and failure handling

`distributed/recovery/` classifies worker failures: a task failure names the
failing worker and surfaces in the run error. The coordinator does not
migrate state between workers mid-run — a failed run is simply re-run (or
resumed from its last checkpoint), which keeps the determinism guarantees
intact.

## Guarantees recorded in run metadata

The distributed backend writes `metadataJson()` into the manifest:

- worker count, specs and backends;
- `cpu_workers_bit_exact_with_reference: true` when all workers ran the CPU
  backend (the distributed test suite asserts hash equality against a local
  run);
- task counters (`envTasks`, `scoreTasks`).

State hashes exclude host-planning fields (planned horizon, requested backend
string), so a distributed run and a straight local run of the same logical
configuration produce identical `final_state_hash` values.

## What distribution does *not* change

- Scheduling: the kernel, priorities and cadences live entirely in the
  coordinator; workers only compute.
- Outputs: metrics, history, logs and checkpoints are written by the
  coordinator exactly as in a local run.
- Numeric policy: with CPU workers, results are bit-exact. With CUDA workers,
  the documented environment tolerance ([Compute backends](compute.md))
  applies; integer agent scoring stays bit-exact.