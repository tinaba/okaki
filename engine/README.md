# okaki-engine

C++20 runtime core (design §2, §5.3). Built with CMake + vcpkg manifest mode;
the gRPC binary requires `grpc`, `protobuf` and `yaml-cpp` from the manifest.

## Build

```
cmake -S engine -B engine/build
cmake --build engine/build -j
ctest --test-dir engine/build
```

Without gRPC/yaml-cpp installed, the compat evaluator and the serving binary
are skipped at configure time (message-only core builds still work).

### CI build presets

CI configures the engine through `engine/CMakePresets.json` (`ci-windows`,
`ci-linux`, `ci-linux-tidy`): Ninja + `Release` + vcpkg manifest mode + the
`sccache` compile cache, with unity batches enabled via `OKAKI_UNITY_BUILD`
(generated protobuf/gRPC sources are excluded, and the clang-tidy preset turns
unity off so every translation unit keeps its own `compile_commands.json`
entry). Configure presets cannot point at another source directory, so the
file lives next to `engine/CMakeLists.txt` and CI runs
`cmake --preset <name>` from `engine/`. The presets read
`VCPKG_TOOLCHAIN_FILE` and `VCPKG_INSTALLED_DIR` from the environment; local
builds can keep using the plain commands above.

Because CI builds in unity batches and a plain local build does not, an
anonymous-namespace name that repeats across two sources of the same target is
a redefinition only in CI. Keep internal helpers unique per target, or configure
locally with `-DOKAKI_UNITY_BUILD=ON` to reproduce the CI shape.

## Supervisor contract (PR-016)

The engine is **not** a standalone daemon; `okakid` spawns exactly one
instance and supervises it (PB-04).

1. The supervisor starts the binary and writes two lines to its stdin:
   `TOKEN=<hex>` (per-instance auth token) and `MATRIX_PATH=<abs path>`
   (the machine-readable compatibility matrix). The engine blocks until both
   lines arrive. If stdin closes first, the engine exits **2** so the
   supervisor reports `OKK-ENG-START-FAILED`.
2. The engine binds gRPC to `127.0.0.1:0` (loopback, ephemeral port) and
   prints `OKAKI_BOUND_PORT=<n>` on stdout, flushed, once listening.
   The supervisor reads stdout line-by-line for this port.
3. Every RPC must carry the metadata header
   `x-okaki-instance-token: <token>`; missing/mismatched tokens fail with
   `UNAUTHENTICATED` and `OKK-SEC-0102`. The channel is loopback-only.
4. Startup handshake against `schema/compatibility.yaml` runs before the
   port is reported: any failure settles the engine into
   `ENGINE_STATE_COMPAT_FAIL_CLOSED` (it still serves Diagnostics so the
   decision text is observable — RT-COMP-004).
5. Graceful stop: the supervisor writes `SHUTDOWN` on stdin (or closes it);
   the server shuts down and the process exits **0**.
6. Model `Load`/`Unload` return `UNIMPLEMENTED` until M5; `Health`/`Snapshot`
   are the M2 surface. NVML is loaded dynamically and is the only GPU
   coupling in the codebase (PB-03); absence of a driver never crashes the
   engine — detections are empty and the matrix evaluation fails closed.

## Layout

- `proto/` — gRPC stub generation (optional, guarded).
- `core/` — handshake policy + compatibility evaluator (pure logic).
- `backend/` — vendor-neutral backend abstraction seam (`backend/include/okaki/backend/seam.h`, ARC-003/004) with the optional CUDA adapter (`backend/cuda/`, builds as a fail-closed stub without the toolkit).
- `testing/` — test-only support, including the mock backend that implements the seam on CPU memory.
- `gpu/` — dynamic NVML probe (sole NVML owner).
- `main/` — bootstrap, state machine, gRPC services.
