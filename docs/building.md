# Building Pawnstar

The build system, the `make` and CMake commands, the version naming, coverage and the cross-platform paths.
The commands every task needs are in `CLAUDE.md`; this is the full account.

**Setting up a machine.** `tools/setup-dev.ps1` (Windows) and `tools/setup-dev.sh` (Linux, macOS) install what
building, testing, debugging and formatting need - clang, CMake and Ninja (Visual Studio's on Windows, its C++ tools
added behind a UAC prompt, and its clang component unless a standalone LLVM for the MSVC ABI is there to build with
instead - the report says which clang the build will use; apt's `clang-18` on Linux; Xcode's clang and Homebrew's
CMake and Ninja on macOS), a bash >= 4 for the UCI suite (Git Bash on Windows, Homebrew's on macOS) and clang-format
22.1.8 through uv - plus the git hooks, checking each first, so they are safe to run again; `-Check` / `--check` only
reports. `-Docs` / `--docs` adds Doxygen and Graphviz (on Windows into the user's profile from their zips at pinned
SHA-256s, `%LOCALAPPDATA%\Programs\doxygen-1.14.0` and `%LOCALAPPDATA%\Programs\graphviz`, no administrator), and
`-Training` / `--training` what NNUE training needs: Rust's
stable toolchain, a check for an NVIDIA GPU and the CUDA toolkit (which the scripts never install), and bullet at the
pinned commit in `~/pawnstar_nnue/bullet` (`%USERPROFILE%\pawnstar_nnue\bullet` on Windows). In VS Code they are the
`setup environment` and `check environment` tasks.

Requires `clang++` and **CMake ≥ 3.20** with a generator (Ninja preferred, Unix Makefiles otherwise). **CMake
([CMakeLists.txt](../CMakeLists.txt)) is the single build system of record** on every platform; a thin **`Makefile`
wrapper** preserves the historical `make …` UX by invoking CMake, so `make` and `cmake` are interchangeable on Unix-y
shells; on Windows **`tools/build.ps1`** is the same wrapper in PowerShell (`tools\build.ps1 check`, `-Release`,
`-Debug`, `-Coverage` / `coverage`), entering Visual Studio's developer environment and picking a clang itself - Visual
Studio's own when it has the Clang component, else a standalone LLVM that targets the MSVC ABI (`C:\Program
Files\LLVM\bin\clang++.exe`, or `clang++` on the PATH), which is what CI's Windows runners have (their Build Tools lack
the component). There is no code-generation build step; the precomputed bitboard lookup tables in `src/generated_data.h`
are `inline const` globals computed once at program startup.

The engine is **header-only**: every engine class/function lives in `src/*.h` as `inline` definitions, so there are no
per-class engine `.cpp` files. The only compiled engine translation unit is `main.cpp` (the UCI entry point); each test
and tool compiles as a single TU that pulls the whole engine in through its headers and links on its own. Because `game`
↔ `search_state` ↔ `evaluation` form an include cycle, `search_state.h` is the **hub**: it defines `class SearchState`
(which needs only a forward-declared `Game` for its `Game &game_` member), *then* includes `game.h` and holds the inline
definitions of the `SearchState` methods and `EvaluatePosition` (which need `Game` complete). `game.h` defines `class
Game`, pulls the hub in at its very bottom (after `class Game` is fully defined), and then defines
`Game::SearchRootNode` there — where `SearchState` is now complete. So `#include "game.h"` alone yields a complete,
searchable engine in either include order (guarded by `#pragma once`).

The `make` targets are a thin wrapper over CMake (each `make X` runs a `cmake --build`):

```bash
make          # engine → build/pawnstar_<major>_<minor>_<build> (+ the build/pawnstar alias)
make check    # build everything and run all test suites via ctest
make tools    # build helper tools (gen_data, gen_openings, lichess_extract, lc0_extract, make_book, stamp_net, print_net_header, no_search_moves, nnue_quant_study, dump_magics)
make doc      # generate Doxygen HTML into doc/html
make clean    # remove the build/ tree
```

Equivalently — and as Windows builds — drive CMake directly:

```bash
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=clang++   # configure
cmake --build build                                         # engine + tools + tests
ctest --test-dir build --output-on-failure                  # run the suites
```

Wrapper knobs map to CMake cache vars: `RELEASE=1`→`-DPAWNSTAR_DEBUGX=OFF`, `DEBUG=1`→`-DCMAKE_BUILD_TYPE=Debug
-DPAWNSTAR_SANITIZE=ON` (ASan+UBSan), `WERROR=1`→`-DWERROR=ON`, `COVERAGE=1`→`-DPAWNSTAR_COVERAGE=ON` (below),
`CXX=…`→`-DCMAKE_CXX_COMPILER=…`, `BASH=…`→`-DBASH_EXE=…` (the shell for the UCI ctest; needed on macOS, whose
`/bin/bash` 3.2 lacks `coproc`). `make check` runs `ctest -V`, streaming each suite's own output (the `[PASS]`/`[FAIL]`
lines, perft/bench numbers); pass `CTEST_ARGS=--output-on-failure` for a terse summary.

The engine binary is **version-named** `pawnstar_<major>_<minor>_<build>` (+ `.exe` on Windows). The version comes from
git alone ([cmake/version.cmake](../cmake/version.cmake)): `MAJOR.MINOR` is the nearest annotated `vMAJOR.MINOR` tag,
`BUILD` the number of commits since it; 0.0.0 with no such tag reachable. Nothing in the tree is edited to release.
CMake derives it at configure time (and configures again when `HEAD` moves), force-includes a generated header defining
`PAWNSTAR_VERSION_STRING` into `main.cpp` (rewritten only when the version changes), and names the binary from it.
`handle_uci` reports it as `id name Pawnstar <major>.<minor>.<build>` (`VersionString()`). Each build also maintains a
stable **`build/pawnstar`** alias (a `POST_BUILD` symlink on Linux/macOS, a copy on Windows where symlinks need
privilege) pointing at the newest version-named binary, so tooling/scripts/docs (`.vscode/launch.json`,
`tools/run_sprt.sh`, `tools/rate.sh`, `test/uci_test.sh`) can use that fixed path. `make clean` removes the `build/`
tree. CI checks out full history and the tags (`fetch-depth: 0`). **Releases** (README, "Versions" and "Releases"):
pushing a mark (`v1.1`) runs `.github/workflows/release.yml` - built and tested on Linux, Windows and Apple silicon, the
Windows binary eSigner-signed (publishing runs only - each signing spends the allowance), the macOS one Developer
ID-signed and notarized in a zip, published as `v1.1.0`; `gh workflow run release.yml --ref <branch> -f dry_run=true`
proves a change to it without publishing or spending a Windows signing.

Compiler flags include `-mbmi2` and `-mavx2` (AVX2 for the NNUE kernels; `-mbmi2` lets the compiler emit BMI1
`tzcnt`/`blsr` instructions for the `std::countr_zero` bit iteration; both present on Intel Haswell / AMD Zen 1+),
`-std=c++23`, and `-I src`. Sliding-piece attacks use **magic bitboards** (a portable 64-bit multiply), not BMI2 `pext`,
so no fast-`pext` CPU is assumed (BMI2's only hard requirement, `_pext_u64`, was removed with the pext path). Debug
builds (`DEBUG=1` → CMake `Debug` + `PAWNSTAR_SANITIZE`) add `-fsanitize=undefined,address`; on Windows (clang for the
MSVC ABI, which links ASan dynamically) the build copies `clang_rt.asan_dynamic-x86_64.dll` from the compiler's
`-print-resource-dir`/lib/windows beside the executables (one `asan_runtime` rule every executable depends on), so
ctest, a debugger and a hand-run binary need no PATH change. **Coverage** (`COVERAGE=1` / `tools\build.ps1 -Coverage` →
`-DPAWNSTAR_COVERAGE=ON`) adds clang's `-fprofile-instr-generate -fcoverage-mapping` to compile and link; the `coverage`
target (`make coverage`, `tools\build.ps1 coverage`, [cmake/run_coverage.cmake](../cmake/run_coverage.cmake)) runs every
ctest with `LLVM_PROFILE_FILE=<build>/prof/%p-%m.profraw`, merges with `llvm-profdata` and reports `src/` with
`llvm-cov` over the engine and the test binaries (`<build>/coverage/coverage.lcov`, `<build>/coverage/html/`), the LLVM
tools taken from beside the compiler first, and **fails when `src/`'s line coverage is under
`PAWNSTAR_COVERAGE_MIN_LINES`** (95, the one number, a cache variable in `CMakeLists.txt`; `make coverage
COVERAGE_MIN_LINES=…`, `tools\build.ps1 coverage -CoverageMinLines …`, 0 reports only), read from `llvm-cov export
-summary-only`. **What is measured is `src/` - the engine and its UCI front end, every header and `main.cpp`.** The
developer tools under `tools/` (`gen_data`, `gen_openings`, `lichess_extract`, `lc0_extract`, `make_book`, `stamp_net`,
`print_net_header`, `no_search_moves`, `nnue_quant_study`, `dump_magics`: no release ships them, and no ctest runs one
of those binaries - the two extractors' rules, the net-header reader's and the no-search scan's are tested through their
headers, which are not `src/` either) and the tests themselves are outside it. On Windows with VS 2026's clang 22 the
suites cover 98.0 % of `src/`'s lines, and 95.2 % in CI's coverage job on Linux with clang 18 (3478 of 3654 lines,
measured 2026-10-31), whose instrumentation counts a few headers' lines differently (it was 80.9 % before
`test_uci_commands`, `test_primitives`, the opening-book cases and the startup checks in `test/uci_test.sh`). What stays
uncovered is unreachable or machine-dependent: `main.cpp`'s fallbacks for a failed `GetModuleFileNameW` and for a
corrupt embedded book or net; the AVX-VNNI output kernel on a CPU without AVX-VNNI; the scalar `SCReLU`, which the AVX2
build never calls; a read error after a successful open in `Network::Load`; switch defaults and a `continue` the data
never reach; the search's max-ply guards; and two timing-dependent lines (a quiescence cancellation, one soft-time
stop). Diagnostic counters (`DEBUGX`) are compiled in by default; `RELEASE=1` (`-DPAWNSTAR_DEBUGX=OFF`) omits them.
There is **no LTO**: with the whole engine header-only, each translation unit already inlines across former `.cpp`
boundaries at `-O3`, so ThinLTO bought nothing and was removed (perft is on par or faster without it). Warnings are on
(`-Wall -Wextra -Wpedantic`) but not fatal by default; `WERROR=1` (`-DWERROR=ON`) adds `-Werror` (for CI).

The `make` wrapper reconfigures on every invocation, so branch/knob changes are picked up automatically; if a build ever
looks stale, `make clean` (removes `build/`) and rebuild. Switching `CXX` for an existing tree needs `make clean` first
— CMake caches the compiler.

**Cross-platform build (Windows).** CMake is the single build system across Linux, macOS and Windows; the `Makefile`
wrapper is just a Unix-shell convenience over it (it works in Git Bash too if `cmake`+`ninja` are installed, but on
Windows CMake-direct is the norm). `cmake/mingw-clang-toolchain.cmake` cross-compiles a self-contained statically-linked
`pawnstar.exe` from Linux (clang → `x86_64-w64-windows-gnu`), with `wine` as the ctest emulator; the Windows build is
bit-identical (same `bench` node count). On Windows the **CI-validated path is CMake + Ninja with a clang for the MSVC
ABI** (targets the MSVC ABI/STL, `x86_64-pc-windows-msvc`; Visual Studio's bundled clang on a development machine, a
standalone LLVM on CI's runners, whose Build Tools lack the Clang component): `cmake -S . -B build -G Ninja
-DCMAKE_CXX_COMPILER=clang++`. The C and C++ runtimes are linked statically there (`CMAKE_MSVC_RUNTIME_LIBRARY`
`MultiThreaded`, /MT; the DLL runtime only under the sanitizers, which need it), so the engine imports `KERNEL32.dll`
alone and runs on a Windows with no Visual C++ redistributable; `tools/windows-dependents.ps1` reads its import and
delay-load tables from the PE file itself (what `dumpbin /dependents` lists, with no tool needed) and CI's Windows
artifact job and the release's Windows build fail on any other DLL, a runtime DLL above all. `CMakeLists.txt` defines
`_CRT_SECURE_NO_WARNINGS` on `WIN32` (silencing MSVC's UCRT `getenv`/`setbuf` deprecation warnings) so `-DWERROR=ON`
stays clean. **MSVC (`cl.exe`) is not a wired-up build path, but the engine *source* is `cl`-compatible**: under `cl
/std:c++latest /arch:AVX2 /EHsc /Zc:preprocessor` the whole engine compiles, links and runs **bit-identically** (same
`bench` node count, measured) — the `[[gnu::target(...)]]` attributes are harmlessly ignored (the VNNI `vpdpbusd` kernel
stays runtime-gated by `kCpuHasAvxVnni`, and `_mm256_dpbusd_avx_epi32` is available under `/arch:AVX2`), and there are
no GCC builtins or inline asm in the tree. The one real gap is embedding the net/book: the `.incbin` `.S` files
([nnue.md](nnue.md), *Loading*) can't be assembled by `cl`, so a pure-`cl` build needs a different embed mechanism (e.g.
a generated byte-array `.cpp`). Clang stays primary anyway: it's CI-validated and ~5–15% faster nps (MSVC's SIMD codegen
trails it). The only OS-specific code is `src/platform.h` (CPU-feature cpuid: `<cpuid.h>` vs `<intrin.h>`) and
`main.cpp`'s `ExecutablePath` (`/proc/self/exe` vs `GetModuleFileNameW`); the embedded-data `.S` files guard their
ELF-only directives behind `__ELF__`. Keep new code portable: prefer C++ standard facilities (e.g. `<bit>` over
`__builtin_*`) and route any new OS/compiler-specific need through `platform.h`.
