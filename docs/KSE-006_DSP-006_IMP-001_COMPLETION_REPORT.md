# KSE-006 DSP-006 IMP-001 — Completion Report

**Status:** Accepted by the user as part of formal DSP-006 acceptance on 2026-12-25.
**Base:** `3d9f0779a946ace3a18f83751c0d9f425f718479`
**Branch:** `feature/kse-006-dsp-006-imp001-routing-api`
**Worktree:** `D:\projects\Kestrel-Sampler-Engine-DSP006`

## Scope delivered

- Added API-only `AuxBusDefinition`, `SendTapPoint`, `AuxSendDefinition`, and `BusMixerConfig::aux_buses` / `aux_sends`. The manifest and JSON parser are unchanged.
- Split `BusRoutingPlan` source and aux index domains, with resolved source/aux configurations, resolved send indices, and an explicit `requires_aux_processing` marker.
- Added off-RT validation for total bus count, send-definition capacity, per-table send maximum, role-safe ID resolution, cross-role collisions, unique send IDs/routes, tap enums, send gain, and embedded aux DSP configuration.
- Preserved source precedence (`config.buses` > `manifest.buses` > synthesized `bus_1`) and rejected stale or wrong-role IDs without redirection.
- Kept neutral aux definitions and disabled sends compatible with the one-source-bus legacy fast path. Plans that need active aux processing fail closed with `AuxProcessingUnavailable`; IMP-001 does not perform aux DSP or send accumulation.
- Added focused bus mixer tests for API defaults, role separation, disabled-mixer rejection, stale overrides, capacity boundaries, duplicate routes, disabled-field validation, fast-path eligibility, and fail-closed execution.

## Verification

- GCC 15.2.0 Release: `cmake -S . -B build-wsl-gcc -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++`, `cmake --build build-wsl-gcc --parallel`, `ctest --test-dir build-wsl-gcc --output-on-failure` — **21/21 passed**.
- Clang 21.1.8 Release: `cmake -S . -B build-wsl-clang -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++`, `cmake --build build-wsl-clang --parallel`, `ctest --test-dir build-wsl-clang --output-on-failure` — **21/21 passed**.
- Windows MSVC configure was attempted but unavailable: CMake could not find a Visual Studio instance. WSL GCC and Clang verification completed successfully.
- Golden reference tests passed in both full CTest runs. `git diff --check` is recorded in the final task report.

## Limitations

Aux scratch/state allocation, send sample accumulation, pre/post-fader audio taps, aux SVF/EQ/compressor processing, and aux tail processing are not implemented in IMP-001. Active auxiliary plans return an explicit unavailable error before the existing mixer can emit incomplete audio. No benchmark or listening fixture was added.
