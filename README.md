# Dragon Riding Overhaul

SKSE plugin for Skyrim SE/AE (`DragonFlight.dll`). Direct control of dragon flight.

Nexus page: https://www.nexusmods.com/skyrimspecialedition/mods/200881

This repository holds the DLL source only. Meshes and other files in the Nexus download are not covered by this
license. The `main` branch can be ahead of the latest Nexus release.

## Build

Requirements: Visual Studio 2022 (C++ desktop workload), CMake 3.25+, Ninja, vcpkg packages for the
`x64-windows-static-md` triplet: `spdlog`, `fmt`, `directxtk`, `directxmath`, `rapidcsv`.

1. Clone [CommonLibSSE-NG](https://github.com/alandtse/CommonLibSSE-NG) v16.7.0 into `extern/CommonLibSSE-NG`
   (or pass `-DDF_COMMONLIB_DIR=<path>`).
2. From a VS x64 developer prompt:

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows-static-md
cmake --build build --target DragonFlight
```

Output: `build/DragonFlight.dll`.

## License

Copyright (C) 2026 Saruzoru

GPL-3.0-or-later. See [LICENSE](LICENSE). This program is distributed without any warranty.
Statically links CommonLibSSE-NG (GPL-3.0-or-later).
`src/hdtsmp/` holds the plugin API headers of [hdtSMP64](https://github.com/DaymareOn/hdtSMP64), unchanged
(GPL-3.0 with its modding exception, see `src/hdtsmp/README.md` and `src/hdtsmp/EXCEPTIONS`).
