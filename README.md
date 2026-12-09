# Unleashed Dumper v2.5

Self-contained Windows x64 C++20 / DirectX 11 / Dear ImGui desktop tool and CLI for Overwatch 2 static offset analysis, DMA PE dumping, Day-0 CMF/TRG keytable extraction, and local CASC static asset synchronization.

## Features

- **Offset Analysis & 4-Layer Anchor Engine (`UnleashedDumperV2.exe`)**
  - Independent `CN`, `World`, and `Nexon` regional rule profiles (`data/rules.json`).
  - Capstone x64 disassembly, pattern + semantic skeleton + call topology + vtable + data-string-ref extraction, and cross-source static corroboration.
  - Read-only FPGA DMA acquisition via MemProcFS (`vmm.dll` / `leechcore.dll`) with scatter reads, identity stability checks, and memory-layout PE dump + `.coverage.json` export.
  - Structured local archiving under `output/<YYYYMMDD>/<version>/` (`forum.txt`, `UN_UPDATE.md`, `offsets.generated.hpp`, `result.json`, and `cmf_override.json`).
- **Local Static Asset Sync (`tools/asset-sync/UnleashedAssetSync.exe`)**
  - Incremental hero portrait (`avatar.png` / `avatar-overlay.png`), ability/perk icon PNG, C++ scaffold (`hero_scaffold.hpp` / `hero_scaffold.json`), and in-memory `.00C MSTU` -> `OWTR` v1 map collision (`.tri`) extraction directly from a local Overwatch CASC installation.
  - Day-0 build support via PE-extracted `cmf_override.json` (512-byte `.rdata` keytable + known-plaintext `auto` formula solver) and hot-loaded extra TACT keyrings.

## Prerequisites (Build from Source)

- Windows 10/11 x64
- Visual Studio 2022 or Visual Studio 2026 with **Desktop development with C++** and **CMake**
- .NET 10 SDK (for `asset_sync/UnleashedAssetSync.csproj`; skip with `-SkipAssetSync` if only building the C++ dumper)

## Quick Start

```powershell
# 1. Build Release binary + self-contained UnleashedAssetSync.exe
.\build-release.ps1

# 2. Launch GUI
.\start-v2.ps1

# 3. Build & package a verified portable Windows x64 release ZIP + SHA-256 (default: v2.5.0)
.\package-v2.ps1
# Or specify a custom release tag:
# .\package-v2.ps1 -Version v2.5.0
```

Optional build flags:

```powershell
# Build C++ only (without .NET asset sync tool)
.\build-release.ps1 -SkipAssetSync

# Also build the offline C++ regression test binary (build-tests/Release/dumper_v2_tests.exe)
.\build-release.ps1 -BuildTests

# Run standalone offline unit tests (no proprietary PE dumps required)
.\build-tests\Release\dumper_v2_tests.exe --unit .\build\Release "$env:TEMP\udv2-unit"

# Specify an explicit CMake generator
.\build-release.ps1 -Generator "Visual Studio 17 2022"
```

## CLI Usage

```powershell
# Offline PE / capture scan
.\UnleashedDumperV2.exe --scan <PE|capture_dir> --region CN|WORLD|NEXON --out <output_dir> [--version <ver>]

# Fetch official Battle.net version candidates
.\UnleashedDumperV2.exe --latest

# Live DMA scan or PE dump
.\UnleashedDumperV2.exe --dma --region CN|WORLD|NEXON --out <output_dir> [--version <ver>]
.\UnleashedDumperV2.exe --dump-pe --out <output_dir> [--region CN|WORLD|NEXON] [--version <ver>]

# Standalone static asset sync
.\tools\asset-sync\UnleashedAssetSync.exe scan --ow-dir "<OverwatchDir>" --assets-dir "<AssetsDir>"
.\tools\asset-sync\UnleashedAssetSync.exe sync --ow-dir "<OverwatchDir>" --assets-dir "<AssetsDir>" --heroes new --maps new --jsonl-progress
```

## Repository Layout

- `src/` — C++20 core scanner, DMA session, PE dump/coverage, CMF keytable extractor, report generators, and DX11/ImGui desktop UI
- `asset_sync/` — C# (.NET 10) Overwatch CASC static asset extractor (`UnleashedAssetSync`)
- `data/rules.json` — Regional static extraction rules
- `vendor/` — Self-contained vendored third-party libraries (`capstone`, `imgui`, `rapidjson`, `vmm`, and MIT `owlib` [`TACTLib` + `TankLib`])
- `runtime/` — Portable native runtime DLLs bundled into `build/Release` and release packages
- `packaging/` — Portable release README copied into release ZIP archives
- `tests/` — Offline C++ regression test suite (`dumper_v2_tests.cpp`)

## Third-Party Licenses

All bundled third-party licenses are copied into `licenses/` during build and packaging:

- Dear ImGui (`vendor/imgui/LICENSE.txt`)
- RapidJSON (`vendor/rapidjson/license.txt`)
- Capstone (`vendor/capstone/LICENSE.TXT`)
- MemProcFS / LeechCore (`vendor/vmm/LICENSE.txt`, `vendor/vmm/license_info_all.txt`)
- OWLib / TankLib & TACTLib (`vendor/owlib/LICENSE`, `vendor/owlib/TACTLib/LICENSE`, MIT)
