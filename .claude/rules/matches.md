---
paths:
  - "tools/pawnstar-match.sh"
  - "tools/run_sprt.sh"
  - "tools/rate.sh"
  - "tools/match_core.py"
  - "tools/pool_matches.py"
  - "tools/opening_icc.py"
  - "tools/pgn_nps.py"
  - "tools/no_search_moves.*"
  - ".github/workflows/match*.yml"
  - "docs/match-core.md"
---

# Rules for the match tooling

The workflow's inputs are in [docs/match-core.md](../../docs/match-core.md), its jobs and calibration in
[docs/ci.md](../../docs/ci.md), the traps in [docs/nnue-playbook.md](../../docs/nnue-playbook.md) ("Gotchas"). The
method is `~/.claude/skills/reckless-chess-engines/SKILL.md`.

- **Pool match chunks with `tools/pool_matches.py` and correct a pooled bar for opening replay with
  `tools/opening_icc.py`**, never a one-off script: re-implemented pooling applied the 1.96 factor twice and read
  fastchess's `+-` (a 95% bar) as one sigma. Every bar the tools print says `95%` or `1 sigma`. Correct by the ICC and
  report residual over-dispersion separately; do not multiply the two corrections.
- **A match harness proves each (binary, net) pair before a game** and refuses on anything the engine prints about the
  net. Grep for what the engine actually prints (`NNUE: refusing net`, `NNUE: keeping the net already loaded`, `FATAL`,
  `NNUE: no net file at`), nothing else.
- **Install a changed `pawnstar-match.sh` on a runner with an atomic `mv`**: a running bash re-reads its script by
  offset, so editing it in place corrupts a match in flight.
- **`shape_matches_build` is a verdict on the decoder's build, not on the match.** The gate is `integrity=ok` plus the
  depth-4 probe.
- **A match built from two release tags is not necessarily a strength gap**; check a harness with a gap made on
  purpose (`--baseline-time-control`). A hosted runner's CPU model varies, so a time-control result is fair only within
  a chunk, and `pawnstar-match.sh` needs `--allow-busy-runner` there.
- **`fastchess` must be built `build=release`** (`-march=x86-64`); the default `-march=native` binary dies with SIGILL
  on another hosted CPU model.
