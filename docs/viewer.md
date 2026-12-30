# Viewer guide

`civitas-viewer` is a dependency-free HTTP server (POSIX sockets) plus a
small single-page app (vanilla JS, no framework) for inspecting runs:
create/validate projects, launch runs, watch metrics, fork branches, replay
and compare.

## Running

```sh
build/civitas-viewer [--bind ADDR] [--port N] [--workspace DIR]
                     [--web-dir DIR] [--plugin-dir DIR] [--quiet]
```

| Flag | Default | Purpose |
| --- | --- | --- |
| `--bind` | `127.0.0.1` | listen address |
| `--port` | `8080` | listen port (`0` = ephemeral; the chosen port is printed) |
| `--workspace` | `./runs` | directory scanned for run manifests |
| `--web-dir` | compile-time source dir | static assets (`index.html`, `style.css`, `app.js`) |
| `--plugin-dir` | — | extra plugin search directories for runs launched from the UI |
| `--quiet` | off | suppress request logging |

When started with `CIVITAS_VIEWER_READY_FILE=<path>`, the server writes the
bound port to that file once listening (used by scripts and tests).

Static files are served with a path-traversal guard; the SPA is the directory
index.

## API

| Method & path | Purpose |
| --- | --- |
| `GET /api/health` | liveness + version |
| `GET /api/runs` | list run directories in the workspace |
| `GET /api/templates/cities`, `GET /api/templates/city/<name>` | city templates |
| `GET /api/templates/scenarios`, `GET /api/templates/scenario/<name>` | scenario templates |
| `POST /api/validate` | validate a project (+scenario) body; field-level diagnostics |
| `POST /api/run` | create and run a project body; returns the run id |
| `GET /api/run/<id>` | run state: manifest, metrics, history, logs, checkpoints |
| `GET /api/run/<id>/scene` | reconstructible scene geometry (parcels, nodes, edges, services) |
| `GET /api/run/<id>/entities[?at=N]` | entities restored from a checkpoint (default latest) |
| `POST /api/run/<id>/resume` | resume/extend a run |
| `POST /api/run/<id>/branch` | fork with policy changes / scheduled events |
| `POST /api/run/<id>/replay` | replay verification (same semantics as the CLI) |
| `GET /api/run/<id>/compare?with=<id>` | compare two runs |

API errors return JSON with a human-readable `error` string; run-scoped
endpoints 404 for unknown ids and 422 when a manifest cannot be reconstructed.

## Web UI

The SPA (`apps/civitas-viewer/web/`) offers:

- **Projects**: pick a template or paste JSON, validate, tweak run options
  (seed, horizon, backend, plugin dirs), launch.
- **Runs**: browse workspace runs, inspect metrics (time series), domain
  events and logs, view the scene map with parcels/nodes/services.
- **Actions**: resume, branch (policy sliders + scheduled events), replay,
  compare side by side.

Everything the UI does goes through the same host library as the CLI, so a
run started in the browser is exactly as reproducible as one started from the
command line (the manifest embeds the project, scenario, seed and config).