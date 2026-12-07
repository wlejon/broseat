# broseat Architecture & Platform Details

This document covers `broseat`'s platform support model, Linux seat/session/unit
integrations, header overview, dependency resolution, CMake options, and test
suite.

## Platform Support & Stub Semantics

`broseat` is a Linux library: the services it manages (seats, logind sessions,
inhibitors, systemd user units, XDG autostart launch) are native to Linux. It
compiles clean stubs on **Windows and macOS** without Linux packages so
cross-platform hosts can link it unconditionally:

- **Portable parts work everywhere**: Data types, thread-safe `EventQueue`,
  `.desktop` file parsing, autostart condition evaluation, `Exec=` expansion,
  desktop file discovery with XDG directory precedence, and `IdleAggregator`.
- **Honest refusal stubs**: Every entry point requiring Linux system services
  returns explicit errors rather than mock objects:
  - `Seat::create()`, `SessionManager::create()`, and
    `InhibitManager::create()` return `nullptr` and populate `*error`.
  - Environment and unit management functions return `false` with `*error`.
  - `AutostartManager::launch()` returns a failed `LaunchResult` explaining
    that process launching is unavailable on that platform.
- **No mock backends**: All public APIs operate against real system interfaces;
  there are no synthetic mock backends or dummy test setters.

| Area | Linux | Windows & macOS |
| :--- | :--- | :--- |
| **Seat & Devices** | `libseat` (`seatd` or `logind` backend), falling back to `logind` directly (`TakeControl`, `TakeDevice`, `PauseDevice`/`ResumeDevice`, `SwitchTo`) | Unavailable (`nullptr`) |
| **Session Tracking** | `org.freedesktop.login1.Session`: id, user, seat, VT, active state, `LockedHint`, `Lock`/`Unlock` signals | Unavailable (`nullptr`) |
| **User Manager** | `SetEnvironment`/`UnsetEnvironment` (falling back to `systemctl --user import-environment`), start/stop/restart/reset-failed units, `is_unit_active` | Unavailable (`false`) |
| **Inhibitors** | `org.freedesktop.login1.Manager.Inhibit` (block and delay) via RAII `InhibitorLock`, `ListInhibitors` | Unavailable (`nullptr`) |
| **Idle Aggregation** | `IdleAggregator` combining multiple idle timeouts | Same |
| **Autostart** | XDG discovery, conditions, launch as a transient service, `systemd-run --user --scope`, or fork/exec | Discovery and conditions; launch unavailable |

### Verified Configurations

- **Linux**: Ubuntu 24.04 LTS (x86_64), GCC 14, Clang 18, with
  `libsystemd-dev`, `libseat-dev`, and `brodbus`.
- **Windows**: Windows Server 2022 (x64), MSVC 2022 (v143), compiling portable
  models and unavailable stubs.
- **macOS**: macOS 15 Sequoia (arm64), Apple Clang 16, compiling portable
  models and unavailable stubs.

## Header Tree

```
include/broseat/
  broseat.h       Umbrella header
  api.h           Bronze JavaScript API registration entry point (broseat_api)
  types.h         Enums, InhibitorInfo, AutostartEntry, LaunchResult, SessionInfo
  events.h        Event variant: SeatActiveChanged, SeatDevicePaused/Resumed,
                  SessionLockedChanged, SessionStateChanged, VtSwitched,
                  IdleStateChanged, InhibitorAdded/Removed, AutostartEntryLaunched
  event_queue.h   MessageQueue<T> / EventQueue (push, drain, wait_for, wake hook)
  seat.h          Seat (create, open_device, switch_vt, dispatch), SeatDevice (RAII fd)
  session.h       export_environment, unset_environment, start/stop/restart/reset_failed_unit,
                  is_unit_active, SessionManager
  inhibit.h       InhibitManager, InhibitorLock (RAII), IdleAggregator
  autostart.h     AutostartManager: search paths, parse, discover, should_autostart, launch
```

## Dependencies & CMake Options

On Linux, `broseat` links [brodbus](https://github.com/wlejon/brodbus) for
D-Bus messaging with `logind` and `systemd` user services. There are no
submodules: `brodbus` (and `bronze` for the JavaScript API) is declared via
`bro_dependency()` in `CMakeLists.txt` and resolved through
`cmake/bro_deps.cmake` in this order:
1. An existing `brodbus` target in the CMake project;
2. A working tree beside the top-level project (`../brodbus`), or
   `-DFETCHCONTENT_SOURCE_DIR_BRODBUS=<path>`;
3. The head of its `main` branch, fetched from GitHub at configure time.

### Build Options

- `-DBROSEAT_BUILD_TESTS=ON|OFF` (default `ON` when top-level): build test
  suites.
- `-DBROSEAT_COVERAGE=ON|OFF` (default `OFF`): instrument GCC/Clang with `gcov`
  for code coverage.
- `-DBROSEAT_ENABLE_API=ON|OFF` (default `ON` when top-level): build the
  standalone Bronze JavaScript API (`broseat_api`; `bronze` from `../bronze` or
  the head of its `main` branch).

## Test Suite

The test suite runs real system operations without test mocks. Failures are
reported across all build types (no `assert()` reliance):

| Test | Platforms | Oracle & Coverage |
| :--- | :--- | :--- |
| `test_types` | Everywhere | Pure type transformations and enum stringification |
| `test_event_queue` | Everywhere | Thread-safe `MessageQueue` push, drain, timeout, and wake hooks |
| `test_autostart` | Everywhere (launches on Linux) | Desktop file parsing and conditions against temporary files; on Linux checks fork/exec exit code, transient systemd service, and `systemd-run --scope` execution |
| `test_idle` | Everywhere | `IdleAggregator` tick-based aggregation and state transitions |
| `test_unavailable` | Windows, macOS | Verifies that every Linux-specific entry point cleanly refuses with an explanatory error |
| `test_session` | Linux | Validates `systemctl --user show-environment`, checks active unit state, and queries `SessionManager` |
| `test_inhibit` | Linux | Queries `systemd-inhibit --list`, creates an inhibitor lock, verifies it appears in the system list, and verifies removal on release |
| `test_dbus` | Linux | Runs a private `dbus-daemon` session, matches D-Bus signals, and reads properties via `brodbus` |
| `test_seat` | Linux | Takes the seat when running from a session with seat access (a free VT or running `seatd`); verifies backend refusal reporting otherwise |
| `broseat_test_api`, `broseat_test_api_gc_stress` | Everywhere (with Bronze) | Standalone Bronze JavaScript API bindings and GC stress/poison pass (`BRONZE_GC_STRESS=1;BRONZE_GC_POISON=1`) |

### What Skips on CI and Why

- **`test_seat`**: Controlling a seat (`Seat::create`) requires either an
  active VT not already managed by another display server or access to a
  `seatd` socket. In headless CI containers or shared graphical sessions,
  `test_seat` verifies the refusal reason is reported honestly and exits `77`
  (Skip).
- **`test_session` / `test_inhibit`**: In minimal CI containers without an
  active `systemd --user` instance or `dbus-daemon`, session and inhibitor
  tests skip when the user session bus cannot be contacted.
