# broseat

[![CI](https://github.com/wlejon/broseat/actions/workflows/ci.yml/badge.svg)](https://github.com/wlejon/broseat/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

Seat, session, and process lifecycle library in C++20 for Linux desktop
environments: interfaces with `logind`, `libseat`, and the `systemd` user
manager for seat devices, VT switching, session lock state, user units,
inhibitors, idle aggregation, and XDG autostart.

Part of the **[bro ecosystem](https://github.com/wlejon/bro/blob/main/docs/ecosystem.md)**.
On Linux, `broseat` links [brodbus](https://github.com/wlejon/brodbus) for
D-Bus communication.

## Platform Support

| Area | Linux | Windows & macOS |
| :--- | :--- | :--- |
| **Seat & Devices** | `libseat` (`seatd`/`logind`) with direct `logind` fallback | Unavailable (`nullptr`) |
| **Session & Units** | `login1.Session` tracking; `systemd --user` env & units | Unavailable (`nullptr`/`false`) |
| **Inhibitors** | `login1.Manager.Inhibit` via RAII `InhibitorLock` | Unavailable (`nullptr`) |
| **Idle & Autostart** | `IdleAggregator`; XDG discovery + systemd/fork launch | `IdleAggregator`; discovery only |

Portable parsers, `EventQueue`, and `IdleAggregator` work everywhere. On
Windows and macOS, Linux-only entry points compile as honest refusal stubs
returning explicit errors — no mocks and no Linux dependencies required.

## Quick Start

```cpp
#include <broseat/broseat.h>
#include <iostream>

int main() {
    std::string err;
    if (auto seat = broseat::Seat::create({}, &err)) {
        auto card = seat->open_device("/dev/dri/card0", &err);
    }

    broseat::export_environment({{"WAYLAND_DISPLAY", "wayland-1"},
                                 {"XDG_CURRENT_DESKTOP", "BRO"}}, &err);
    broseat::start_unit(std::string(broseat::kGraphicalSessionTarget), "replace", &err);

    if (auto inhibit = broseat::InhibitManager::create(&err)) {
        auto lock = inhibit->inhibit("idle", "media-player", "Playing video",
                                     broseat::InhibitMode::Block, &err);
    }

    auto entries = broseat::AutostartManager::discover(
        broseat::AutostartManager::default_search_paths(), {.current_desktop = "BRO"});
    broseat::AutostartManager::launch_all(entries);
}
```

## Building

Requires CMake 3.24+ and a C++20 compiler. `brodbus` (Linux) and `bronze` (JS
API) are resolved automatically via `bro_dependency()` (`../<name>` or fetched
from GitHub at configure time).

```bash
# Linux (Debian/Ubuntu; Arch: systemd-libs seatd)
sudo apt install cmake ninja-build pkg-config libsystemd-dev libseat-dev
cmake -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --parallel 4
ctest --test-dir build-release --output-on-failure
```

```powershell
# Windows (MSVC 2022) — macOS uses the Ninja commands above without apt
cmake -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

### Consuming in CMake

```cmake
add_subdirectory(path/to/broseat)   # or bro_dependency(broseat)
target_link_libraries(my_app PRIVATE broseat::broseat)
```

Options: `BROSEAT_BUILD_TESTS`, `BROSEAT_COVERAGE`, `BROSEAT_ENABLE_API`.

## Documentation

- [Architecture & Platform Details](docs/architecture.md) — stub semantics,
  verified platforms, full header tree, `libseat`/`logind`/`systemd`/autostart
  details, dependency resolution, and test suite.

## License

[MIT](LICENSE)
