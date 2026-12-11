# Reproduce (host steps)

This page rebuilds and re-checks the **host simulation**. It needs no QNX licence and produces nothing about QNX. For the QNX 8.0 build and the QEMU guest, see [docs/BUILD_QNX.md](docs/BUILD_QNX.md).

All commands run from the repository root.

## What you need

- Python 3.10 or newer (3.13 was used), on Windows, Linux or macOS.
- No C compiler and no `make` are required: the build uses Zig's C compiler from the `ziglang` Python package. A `cc`, `gcc` or `clang` on the PATH also works (`tools/build.py` looks for `$CC`, then Zig, then those).
- Node 24 (optional), only for the 3D view check (step 4).

## 1. Make the virtual environment

```
python -m venv .venv
.venv/Scripts/python -m pip install ziglang==0.17.1
```

On Linux or macOS the interpreter is `.venv/bin/python`. Use the venv's Python for every step, because `tools/build.py` finds the compiler through it.

## 2. Build and run everything

```
.venv/Scripts/python -I tools/build.py all
```

Targets, to run one at a time: `host-test`, `sim`, `check`, `mutation`.

What `all` does, in order:

1. `host-test`: compiles and runs the C tests (envelope check and geometry, the held-pose rule, the ingress adapter, the seqlock mailbox stress test, stamp-width checks).
2. `sim`: runs the host simulation and writes the control, kill and hang rings and their stats into `results/hostsim/` (created if missing).
3. `check`: runs the independent checker (`host/check.py`) on those rings, the detector proof, scored host runs, checker negative tests and regression tests.
4. `mutation`: the keep-out mutation test (a deliberately weakened build against the normal build) and three ingress mutants. Each mutant is a deliberately broken copy, and the test passes only if the checks catch it.

At the end it prints a summary headed `SUMMARY (HOST SIMULATION, not QNX)`. The command exits 0 when everything it ran passed and 1 otherwise.

## 3. Look at a recorded run

Open `view/index.html` in a browser. No install, no server, no network request. Useful addresses, added after the file name:

- `?run=hostsim-kill`, `?run=hostsim-hang`, `?run=hostsim-control`
- `?view=split` for the split view
- `?renderer=2d` for the flat fallback
- `?film=0` for the replay details (by default the page opens in film mode, events only, no numbers on screen)
- `?run=fixture-kill` (or `fixture-control`, `fixture-hang`) for the synthetic VIEW FIXTURE runs: made only to test the viewer, not a simulation result, no checker was run on them

The `hostsim-*` runs are a copy of the host-simulation output (`view/hostsim/hostsim.js`). If you regenerate the files in `results/hostsim/`, refresh that copy, and rewrite the synthetic `view/fixtures/` data, with `.venv/Scripts/python -I tools/make_view_fixture.py`.

## 4. Check the 3D view against the ring

```
cd view
npm install --ignore-scripts
npx playwright install chromium
cd ..
node tools/t17_check.mjs
```

The check plays each recorded run in a headless browser. It is written to require that every drawn frame matches the ring sample it names, that the page makes no outside network request, and that the stale-data greying fires and clears. It exits non-zero on a mismatch.

## Notes

- **Windows Smart App Control** can refuse to start a freshly built, unsigned test program (WinError 4551). If `host-test` reports a program as blocked, the options are: allow-list the `build/` folder, run the same commands under WSL2 or Linux (`tools/qnx/hosttest.sh` does this under WSL2), or skip that program. Do not work around the block by renaming or repackaging the binary.
- **The `Makefile`** is a convenience for machines that have `make`; `tools/build.py` is the tested path. `tests/test_makefile_sync.py` checks that the `Makefile` links every source file the tests need.
- **Not covered here:** anything that runs on QNX. The plan the demo follows is scripted; no model is called.
