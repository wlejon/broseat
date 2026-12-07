# broseat — Agent Guide

## Role & API Surface
- **Role**: C++20 Linux seat, logind session, systemd user unit, inhibitor lock, idle aggregation, and XDG autostart library. Compiles honest refusal stubs on Windows and macOS while keeping portable parsers, `EventQueue`, and `IdleAggregator` functional everywhere.
- **Namespace**: `broseat` (umbrella header `<broseat/broseat.h>`).
- **JS API status**: Ships optional `broseat_api` (`BROSEAT_ENABLE_API`, `ON` top-level / `OFF` embedded) via `<broseat/api.h>` and `src/api/`.
- **Consumers**: `bro` and Linux desktop session hosts.

## Build & Test
```bash
# Linux / macOS (Ninja)
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure

# Windows (MSVC / Visual Studio 2022)
cmake -B build
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure
```
- Portable tests (`test_types`, `test_event_queue`, `test_autostart`, `test_idle`) run everywhere; `test_unavailable` runs on Windows/macOS; `test_seat`, `test_session`, `test_inhibit`, `test_dbus` run on Linux (`test_session` and `test_autostart` share `RESOURCE_LOCK user_manager`).
- When `BROSEAT_ENABLE_API=ON` and `BRASS_HOST_BACKEND` is set, ctest runs `broseat_test_api` and `broseat_test_api_gc_stress`.

## CMake Targets & Options
- **Targets**: `broseat` (alias `broseat::broseat`, static library) and optional `broseat_api`.
- **Options**:
  - `BROSEAT_BUILD_TESTS` (`ON` top-level / `OFF` embedded) — build ctest suite.
  - `BROSEAT_ENABLE_API` (`ON` top-level / `OFF` embedded) — build `broseat_api`.
  - `BROSEAT_COVERAGE` (`OFF`) — atomic gcov instrumentation (GCC/Clang, top-level only).

## Dependencies
- Resolved via `cmake/bro_deps.cmake` (existing target → sibling `../<name>` → GitHub `main` head; no git submodules or commit pins):
  - `brodbus` (`GITHUB wlejon/brodbus`, `PUBLIC`) — Linux only.
  - `bronze` (`GITHUB wlejon/bronze`, pulling `brass`) — required when `BROSEAT_ENABLE_API=ON`.
- System: `Threads::Threads`; on Linux `libsystemd` and `libseat` (`PRIVATE`).

## Directory Map
- `include/broseat/` — public headers (`broseat.h`, `api.h`, `types.h`, `events.h`, `event_queue.h`, `seat.h`, `session.h`, `inhibit.h`, `autostart.h`).
- `src/` — `common/`, `autostart/`, `inhibit/`, `seat/`, `session/`, `dbus/`, `unavailable/` (non-Linux stubs), and `api/`.
- `tests/` — unit/integration tests and `test_seat_api.cpp`.
- `docs/architecture.md` — platform matrix, stub semantics, and test suite.

## Invariants
- Keep every source and documentation file strictly under 1,000 lines; decompose oversized files.
- Edit sibling dependencies in `../brodbus`, `../bronze`, or `../brass`, never inside `_deps/<name>-src`.
- Never introduce synthetic mock backends; unsupported OS entry points must return explicit refusal errors (`nullptr`, `false`, or failed `LaunchResult`).
- On Windows MSVC, keep the DLL CRT (`/MD`/`/MDd`) for `broseat_api` compatibility with `bronze_runtime_shared.dll`.
