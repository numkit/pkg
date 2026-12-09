# numkit/pkg

[![License: 0BSD](https://img.shields.io/badge/License-0BSD-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](https://en.wikipedia.org/wiki/C%2B%2B20)

Package manager and dynamic module loader for **[NumKit](https://github.com/numkit/numkit)**, built on `numkit_engine` and [`keel`](https://github.com/keelcpp/keel).

---

## SAST Tools

[![PVS-Studio](https://img.shields.io/badge/PVS--Studio-SAST%20Verified-01a8e5?style=for-the-badge)](https://pvs-studio.com/pvs-studio/?utm_source=website&utm_medium=github&utm_campaign=open_source)

[PVS-Studio](https://pvs-studio.com/pvs-studio/?utm_source=website&utm_medium=github&utm_campaign=open_source) - static code analyzer for Enterprise (C, C++, C#, Go, and Java) and Web (JS and TS) development.

---

## Features

- **Target Resolution (`include/numkit/pkg.hpp`)**: `PackageManager::resolveTarget` parses official toolbox names, `user/repo` slugs, Git URLs, and local filesystem paths into `PackageTarget` descriptors with remote tag/branch resolution (`resolveRemoteRef`).
- **Package Lifecycle**: `install`, `installMany`, `update`, `build`, `remove`, `list`, `avail`, and `scanInstalled` discover, clone, compile, and manage plugin shared libraries in the modules directory.
- **Dynamic Runtime Loading**: `PackageManager::load` loads compiled NumKit module plugins into an `Engine` instance (optionally under a target namespace), and `numkit::pkg::install(Engine&)` registers the `pkg` runtime command.

---

## Building & Testing

CMake targets: `numkit_pkg` (alias `numkit::pkg`, static) and `numkit_pkg_hook` (object), test binary: `numkit_pkg_test` (`tests/cpp_api_test.cpp`).

```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

---

## License

This software is released under the **[BSD Zero Clause License (0BSD)](LICENSE)**.
