# Continuous integration and the match workflow

The jobs in `.github/workflows/ci.yml`, the pins, the reusable match workflow and its calibration.

`.github/workflows/ci.yml` runs on every push to `main`, every pull request to `main`, and on manual dispatch. **Every
job runs on a GitHub-hosted runner** (free for a public repository), on an image named by its version rather than a
`-latest` label: `ubuntu-24.04` for Linux, `windows-2025` for Windows. A hosted machine starts clean, so each job
installs what it needs with pinned versions. Four jobs gate the branch: **build-test** (`make -j WERROR=1 CXX=clang++-18
check` on `ubuntu-24.04`, clang-18 from apt — engine, tools and all twenty-one suites), **format** (the whole tree must
be clang-format-clean), **new-shape** (the same suite built at the shared NNUE shape, `KING_MIRRORING=1
OUTPUT_BUCKETS=8`, then `tools/new-shape-signature.sh` — see *The network shape* in [nnue.md](nnue.md)) and **coverage**
(`make WERROR=1 CXX=clang++-18 coverage` on the same image: every ctest on the instrumented build, red when `src/`'s
line coverage is under `PAWNSTAR_COVERAGE_MIN_LINES`, the per-file table in the job summary; it apt-installs `clang-18`
with `llvm-18`, whose `llvm-profdata-18` and `llvm-cov-18` match the compiler that instrumented the build). The Linux
build jobs open with a fail-fast AVX2/BMI2 check, which earns its place because a hosted runner's CPU model is not fixed
and the engine emits both; it is what stops a runner that lacks them reporting a green build it never really ran. There
is no separate `cmake-ctest` job: driving the build through the `make` wrapper exercises the CMake path anyway, and the
Windows artifact job runs CMake directly. The README carries a CI status badge. A seventh job, **CI**, `needs` every
other one and is green only when all six succeeded (`if: always()`, so it still runs when one failed, was skipped or was
canceled); it is the single context `main`'s ruleset requires, so the six job names are not pinned into the server-side
rule. **`main` takes pull requests only** (ruleset: pull request required, rebase the only allowed merge method, linear
history, no force pushes or deletion, `CI` required and `strict` — so a branch must be up to date with `main` before it
can merge).

**The compiler and the formatter are pinned to different majors, on purpose.** The build is clang-18 (`CXX=clang++-18`,
from apt). clang-format is **23.1.5**, installed from the PyPI wheel into a venv of the job's own — not apt, which
carries no `clang-format-23`. Since 2026-12-09 that version (22.1.8 from 2026-09-26) is the standard across the whole organization, so CI and a
developer's pre-commit hook agree; it was 18 here until that day, and moving cost two files of whitespace. Do not "tidy"
the mismatch by aligning them: a clang-format of the wrong major restyles code that is already correct, and the pin is
what stops that. See `reckless-technology/claude-skills`, skill `reckless-working-practice`.

Two additional **artifact jobs** (`artifact-linux` on `ubuntu-24.04`, `artifact-windows` on `windows-2025`) each build a
release binary, run the full suite on that platform, and on success upload the version-named executable for download.
The Windows job locates Visual Studio with `vswhere`, runs `vcvars64.bat` and exports its environment (the MSVC STL and
SDK for clang, and Visual Studio's Ninja; CMake is the image's own); `clang++` is the image's standalone LLVM
(`C:\Program Files\LLVM`, on its PATH), whose version the configure step prints, and the image's Git Bash runs the `uci`
suite. **There is no macOS job in CI**: the macOS arm64 binary is built and tested by `release.yml` on `macos-15` (in a
dry run too), with the release refusing to publish if it fails. That job `brew install bash`s a modern bash (the system
`/bin/bash` is 3.2 and lacks `coproc`, which `uci_test.sh` uses) and passes it via `make … BASH=…`.

**Match workflow (`match.yml`, manual, and `match-core.yml`, reusable).** `match.yml` is `workflow_dispatch` only: it
plays an engine-versus-engine match on GitHub-hosted `ubuntu-24.04` runners, so a long match no longer ties up the
self-hosted machine. **It is the first caller of `.github/workflows/match-core.yml`, a `workflow_call` workflow that
holds everything not specific to Pawnstar, so the other engine repositories (pawnstar-go, pawnstar-rs, trebuchet,
stoopid-chess, nnue-training; #93) can call it pinned to a commit - [docs/match-core.md](match-core.md) is the caller's
guide: the inputs, the manifest format, an example.** `match.yml` keeps three things: a `refs` job (the candidate and
baseline refs, the baseline defaulting to the newest `vX.Y.Z` tag, resolved to commits), a `build` job (both engines,
clang-18 release, the AVX2/BMI2 check, optional net URLs with SHA-256s; it uploads the binaries, both nets,
`nnue/openings.epd` and a **`manifest.json`** describing the two engines - command, UCI options, environment - as the
one artifact `match-inputs`) and a `match` job, `uses: ./.github/workflows/match-core.yml`, which also passes Pawnstar's
own RNNUE1 preflight (`tools/pawnstar-match.sh --dry-run`: both nets' headers decoded by the candidate build's
`print_net_header`, and a depth-4 load probe) as the core's `preflight` input. The core's jobs: `fastchess` (built from
source at the pinned commit `f618e34`, v1.8.2-alpha, the release Stoopid Chess pins, **with `build=release`, which is
`-march=x86-64`, because the default `-march=native` binary died with SIGILL on a different hosted CPU**; callers never
build it), `plan` (unpacks the artifact, verifies the opening set's SHA-256, writes a chunk matrix), `chunk` (a matrix;
each plays `tools/match_core.py chunk` - the generic path, which calls fastchess directly with the flags
`tools/pawnstar-match.sh` uses, `test/match_core_test.py` pinning the list - and uploads its PGN, log and CPU model) and
`pool` (`tools/opening_icc.py --expect-games`, `tools/pool_matches.py`, `tools/pgn_nps.py`, each chunk's CPU model with
its nps, time forfeits; all in the job summary; **it fails when the game count is short**). **The tools are checked out
at the ref the core was called at, not at `main`**: in a reusable workflow `github.sha` and `github.workflow_sha` are
the caller's, so the core reads `job.workflow_repository` and `job.workflow_sha` (the called file's own commit, even
when the caller wrote a branch or a tag) and the `plan` job refuses to run if they are empty and hands the pair to
`chunk` and `pool`; a caller pinned to a commit gets that commit's tools. **Each `chunk` takes a disjoint slice of the
opening set** (`order=sequential start=S`, one position per color-reversed pair), so a match of up to 6,433 pairs
(12,866 games) of `nnue/openings.epd` replays no opening; the plan refuses a match that would. `max-parallel` is 40: the
organization is on GitHub's Team plan and every public repository's CI shares about 60 hosted jobs. A variant build at
another network shape is not supported (there is no `build-variant.sh` here); use the self-hosted machine for that. **A
hosted runner is 4 vCPUs, 2 physical cores with SMT, 16 GB, and its CPU model is not fixed** (seen 2026-11-23: Xeon
6975P-C, Xeon Platinum 8573C, EPYC 9V45, EPYC 7763), so a time-control match is fair within a chunk (both engines on one
machine) but its nps varies between chunks: read the per-chunk table in the summary.

**Hosted-runner calibration, 2026-11-23** (`match.yml`, ubuntu-24.04 runners, 20 chunks x 200 games, 2 games at once per
chunk, 8+0.08, Hash 64, Threads 1, OwnBook off, the script's adjudication, fastchess v1.8.2-alpha `f618e34`, openings
1..2000 of `nnue/openings.epd`; every CPU model that landed is in the job summary). **Pawnstar 2.3.1 (`e1af78fd`)
against 2.3.0 (`269e2adf`), 4,000 games: -1.91 Elo, 95% -8.51..+4.69 (nominal and opening-corrected alike; the openings
were replayed in 14 of 2,000 pairs, ICC floored to 0), 0 time forfeits, 1.47 M nps per engine, chunk scatter ordinary (p
= 0.60).** The self-hosted machine's figure for the same pair, 2026-11-08 (README, *Root ordering passes*): +1.74
(-11.65..+15.13); the two agree. **A known gap, made by time odds** (candidate `main` at 8+0.08 against the same commit
at 4+0.04, `--baseline-time-control`): **+108.3 Elo, 95% +101.25..+115.45, 4,000 games (+1562 =2084 -354), 1 time
forfeit, 1.44 M nps per engine, 31 minutes wall clock, 7,700 games an hour**; this has no self-hosted figure yet. The
hosted speed is **not** the self-hosted machine's: 1.41 to 1.47 M nps per engine on 8+0.08 matches, against 1.22 to 1.23
M on the self-hosted machine (2026-11-08, 7 games at once, Hash 64), with the CPU mix (Xeon 6975P-C about 1.5 M, EPYC
9V45 1.8 to 1.9 M, EPYC 7763 and Xeon 8370C 1.1 to 1.2 M) varying between chunks and between runs. **Games at once: 2**
(one per physical core). Single-job nps at 8+0.08 on a 4-vCPU runner (40 games each, Hash 16, 2026-11-23): 1 game 1.22
to 1.25 M, 2 games 1.15 to 1.50 M, 3 games 0.94 to 1.19 M, 4 games 1.00 to 1.03 M; the 2 vCPU siblings share a core, so
past 2 games at once each engine slows and the games per hour barely rise. The same 400-game depth-8 match twice was
identical move for move.

**Scaling the time control per chunk to a reference speed (fishtest style) - assessed 2026-11-23, not built.**
Straightforward, because nothing in fastchess or the script stands in the way: `--time-control` takes any string,
fastchess accepts fractional seconds (`tc=8.8+0.088`), and the chunk job could time `bench` (or a fixed-depth search)
with as many copies running as it will play games, divide the reference machine's nps by that, and scale base and
increment. What is not straightforward is the reference: a bench rate is not the in-match rate (hash pressure, the
second engine, SMT sharing, a noisy neighbor part-way through), so the factor wants calibrating once against
`tools/pgn_nps.py`'s in-match figure on the self-hosted machine and checking per chunk afterwards, and a chunk whose
machine slows mid-match is not corrected by a start-of-job factor. It also changes the clock the PGN names per chunk, so
the pool would be of chunks at equal effective speed and not equal nominal time. Worth building only if the self-hosted
replay shows a speed-sensitive result (a change like 2.3.1's, which is about running out of clock); for strength
differences between like engines the chunks already agree (the 2.3.1 chunk scatter above, p = 0.60, across 1.14 to 1.94
M nps).
