# CLAUDE.md

Pawnstar is a UCI chess engine in header-only C++23: bitboards, magic-bitboard sliders, Lazy SMP alpha-beta search and
an NNUE evaluation that is the only evaluator. It is **public (GPLv3 only)**: nothing private goes into a file, a commit
message or an issue here. Two **bit-exact ports** follow it, `pawnstar-rs` (Rust) and `pawnstar-go` (Go).

The working rules every session loads are in `~/.claude/CLAUDE.md`; this file holds what is specific to this
repository, and where it differs, it wins. Skills that apply: `reckless-working-practice` (load it before committing,
formatting or testing), `reckless-chess-engines`, `reckless-nnue` and `reckless-releases`
(`~/.claude/skills/<skill>/SKILL.md`). Decisions and rejected approaches are in `.claude/memory/`, read on demand
(start with `MEMORY.md`). The description of the engine is in `docs/`, listed in the table at the end; rules that
matter only when editing the search, the net or the match tooling load by themselves from `.claude/rules/`.

## Build, test, format

`tools/setup-dev.sh` (Linux, macOS) and `tools/setup-dev.ps1` (Windows) install what building, testing, formatting and
the git hooks need and are safe to run again (`--check` / `-Check` only reports; `--docs` and `--training` add
Doxygen and the NNUE trainer's tools). Set `git config core.hooksPath .githooks` in each clone.

```bash
make            # engine -> build/pawnstar_<major>_<minor>_<build>, plus the build/pawnstar alias
make check      # everything (engine, tools, tests) and all 21 ctest suites; CTEST_ARGS=--output-on-failure is terse
make coverage   # instrumented build, every ctest, fails under the gate (below)
make doc        # Doxygen HTML into doc/html
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=clang++    # the same through CMake directly
cmake --build build && ctest --test-dir build --output-on-failure
```

Windows: `tools\build.ps1 check` (also `-Release`, `-Debug`, `-Coverage`). Knobs: `RELEASE=1`, `DEBUG=1` (ASan and
UBSan), `WERROR=1`, `COVERAGE=1`, `CXX=...`, `BASH=...` (macOS needs a bash 4 or newer for the UCI suite).
Run `make clean` after switching `CXX`, or if a build ever looks stale. The version comes from git alone (the
nearest annotated `vMAJOR.MINOR` tag and the commits since); nothing is edited to release. Full account:
`docs/building.md`.

Format with the pinned **clang-format 23.1.5** (Microsoft base style, 120 columns, `.clang-format`); the CI `format`
job checks the **whole tree**, not just the files you edited.

## This repository's rules

- **The three pawnstar ports are bit-exact: a change to search, ordering, pruning, the transposition table or
  evaluation is owed to `pawnstar-rs` and `pawnstar-go`.** The single-threaded depth-13 `bench` gives the same node
  count in all three (5,617,906 with net v20, 2026-11); `test_bench_golden` fails first, by design. Re-bless a golden
  only for a deliberate, SPRT-passed change or a new net. The method is
  `~/.claude/skills/reckless-chess-engines/SKILL.md`, "The three pawnstar ports are bit-exact"; the gate, and the equal
  `Hash` it needs, are `~/.claude/skills/reckless-nnue/SKILL.md`, "The bit-exactness gate". The determinism engineering
  that makes it possible is in `.claude/rules/search.md`.
- **`main` takes pull requests only** (2026-10-26): rebase merge, linear history, the single aggregate check `CI` green
  on a branch up to date with `main`. Push policy for every repository:
  `~/.claude/skills/reckless-working-practice/references/repo-policies.md`.
- **The compiler and the formatter are pinned to different majors on purpose** (2026-09-26): CI builds with clang-18
  from apt and formats with clang-format 23.1.5 from the PyPI wheel. Do not align them: the wrong major restyles code
  that is already correct.
- **CMake is the one build system of record on every platform**, `Makefile` and `tools/build.ps1` being wrappers over
  it, and **the engine is header-only**: the only compiled engine translation unit is `main.cpp`, and each test and tool
  is one translation unit that includes the headers. There is no LTO and no code-generation step (the lookup tables in
  `src/generated_data.h` are computed at startup).
- **Keep new code portable**: standard facilities (`<bit>`, not `__builtin_*`), and any OS or compiler specific need
  goes through `src/platform.h`. MSVC `cl` is not a build path but the source stays `cl`-compatible; the engine links
  its C and C++ runtimes statically on Windows and imports `KERNEL32.dll` alone, which `tools/windows-dependents.ps1`
  checks.
- **Sliding attacks are magic bitboards, not `pext`**, so no fast-`pext` CPU is assumed; the magics are baked-in
  constants, and `build/dump_magics` regenerates them only if the occupancy-mask or attack generators change.
- **Coverage of `src/` is gated at `PAWNSTAR_COVERAGE_MIN_LINES`** (95, the one number, in `CMakeLists.txt`). `src/` is
  the engine and its UCI front end; `tools/` and `test/` are outside it.
- **NNUE is the only evaluator and a net is mandatory.** The NNUE ctest cases register only when the shipped net is
  present, and their expected values (`test_nnue`'s references, the Bratko-Kopec accepted moves, the bench golden, the
  net's two CRCs in `test_net_header`) belong to that net and are re-blessed when a new net ships
  (`.claude/rules/nnue.md`, "Shipping a new net").
- **Long strength matches run through `.github/workflows/match.yml` on GitHub-hosted runners**, because a match on
  the self-hosted Linux machine blocks private repositories' Linux CI; that machine is for confirming a result
  that decides something (a ship, a revert), pending calibration (2026-11-22).
  Pool chunks with `tools/pool_matches.py` and correct for opening replay with `tools/opening_icc.py`, never a
  one-off script (`.claude/rules/matches.md`).
- **A release is a pushed annotated `vMAJOR.MINOR` tag on `main`**, or `release.yml` run by hand on `main`; `-f
  dry_run=true` proves a change to it without publishing. **No source archive is published** (2026-10-30). The release
  steps are `~/.claude/skills/reckless-releases/references/chess-engines.md`.
- **A distributed copy of Pawnstar owes the shipped net's ODbL data notice**: the engine prints it itself (the UCI
  `license` command), so a release binary carries it. Do not drop it; `docs/releases.md` has the whole obligation.
- **Do not hand-edit the net or the book**: the net is stamped by `build/stamp_net`, the book is built by
  `tools/make_book.cpp`, and both are embedded with `.incbin`, so replacing either needs a rebuild.

## Before you...

| Before you... | Read |
|---|---|
| change search, move ordering, quiescence, Lazy SMP or the clock | `docs/search.md` (its rules load themselves) |
| change the board, moves, attacks, per-thread state, the TT, evaluation, book or tables | `docs/architecture.md` |
| add or change a UCI command, option or `info` line | `docs/uci.md` |
| touch the net, its loader, the `RNNUE1` container or the shape knob | `docs/nnue.md`, `reckless-nnue` skill |
| train, verify or ship a net, or plan an NNUE experiment | `docs/nnue-playbook.md`, `nnue/README.md` 6 and 7 |
| add a test, or learn what a suite or the bench gate checks | `docs/testing.md` |
| change the build, coverage, the Windows or cross-compile path, or the version rule | `docs/building.md` |
| change a workflow, the CI jobs or the match workflow | `docs/ci.md`, `docs/match-core.md` |
| run an SPRT or a match, or judge a bench | `reckless-chess-engines` skill, `docs/nnue-playbook.md` "Gotchas" |
| port a change to the sibling engines | `docs/ports.md`, `reckless-chess-engines` skill |
| cut a release, or change the notices | `docs/releases.md`, `reckless-releases` skill |
| redesign or "improve" something | `.claude/memory/MEMORY.md`: rejected approaches are recorded with their numbers |
