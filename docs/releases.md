# Releases and third-party notices

How a release is cut, and the notices a distributed copy owes.

[`.github/workflows/release.yml`](../.github/workflows/release.yml) cuts a release, from nothing: a pushed version mark
(an annotated `vMAJOR.MINOR` tag on a commit of `main`) releases `MAJOR.MINOR.0`, and running it by hand on `main` (`gh
workflow run release.yml --ref main`) releases `main`'s head as `MAJOR.MINOR.BUILD`; `-f dry_run=true`, from any branch,
builds, tests and signs the macOS binary and publishes nothing. The `verify` job works out the version
(`cmake/version.cmake`'s rule), refuses a mark that is not `vMAJOR.MINOR`, a commit not on `main` and a version already
released, and opens a draft release; the `build` matrix builds and runs every suite (the bench signature among them) on
GitHub-hosted runners — `ubuntu-24.04` through the `make` wrapper with clang-18, `windows-2025` through CMake with the
image's LLVM, `macos-15` (Apple silicon) through the wrapper with Homebrew's bash — checks each shipped binary reports
the version, signs (Authenticode through SSL.com's eSigner on Windows, in a publishing run only; Developer ID and
notarization on macOS, in a dry run too) and uploads onto the draft; the `publish` job adds the Doxygen HTML, checks all
four files are on the draft, pushes the three-component tag and takes the release public. **No source archive is
published** (2026-10-30: users can clone or fork the repository for the source) - the `git archive` the job used to make
is gone, and `pawnstar-2.0.0-source.tar.gz` was deleted from the live 2.0.0 release. The README's Releases section lists
the files. [.gitattributes](../.gitattributes) still marks `.claude/ export-ignore`, which now reaches only a `git
archive` run by hand and GitHub's automatic source archives, which don't honor export-ignore anyway.

**Third-party notices, and the one the shipped net obliges.** [THIRD-PARTY-NOTICES.md](../THIRD-PARTY-NOTICES.md)
carries both notices a distributed copy of Pawnstar owes. The second is bullet's MIT text, for the two trainer files
under `tools/bullet/`. **The first is the Open Database License attribution for the shipped net's training data**, and
it is the one that is easy to drop: `nnue/pawnstar-v20.bin` was trained entirely on the Leela Chess Zero self-play
training data (<https://storage.lczero.org/files/training_data/>, runs `test91` 62.83% and `test60` 37.17%), a database
under **ODbL-1.0** with its contents under **DbCL-1.0**, and a trained net is an ODbL *Produced Work* - so
**distributing it obliges a notice naming that source**. The obligation is the notice and nothing else: ODbL does
**not** make the net ODbL-licensed, and the net is not GPL merely because this project's GPLv3 code trained it
(`tools/lc0_extract.h` records the reasoning, `tools/lc0_extract.cpp` the constants the notice is written from). Because
a user who downloads only a release binary gets no file from this repository, **the engine prints the notice itself**:
the UCI `license` command (`handle_license` in `src/input_handling.h`, asserted by `test_uci_commands`), which writes
text and touches no engine state, so it cannot move a node count. **Its text is shared with the sibling ports** -
`kLicenseNotice` is line for line `pawnstar-rs`'s `LICENSE_NOTICE` (its `src/input_handling.rs`), so a user reads the
same words whichever engine they ran; the one deliberate difference is the last paragraph, because this repository
redistributes the two bullet-adapted trainer sources under `tools/bullet/` and the Rust port carries none. A change to
the notice is a change owed to every port. Keep the command, THIRD-PARTY-NOTICES.md and the README's two notices in step
with one another when a net ships from a new source.
