# Continuing NNUE development

The experiment playbook and state: what was tried, the open levers, and the gotchas that each cost a cycle.

Entry point for further NNUE work, including from a fresh/cloud checkout. The architecture and the full
train → verify → SPRT → ship recipe live in [nnue/README.md](../nnue/README.md) (§6 step-by-step, §7 shipped
nets + lineage + troubleshooting); this captures the durable *operational* context and experiment state
that isn't otherwise in the repo.

**Current shipped net:** `nnue/pawnstar-v20.bin` — 1024-wide with **8 horizontally mirrored king buckets
(file × board-half)** and **8 material output heads**, 6.14B Leela Chess Zero self-play positions.
Engine arch is `kHiddenSize=1024` / `kNumKingBuckets=8` / `kNumOutputBuckets=8` in [nnue.h](../src/nnue.h);
the trainer must match ([tools/bullet/pawnstar.rs](../tools/bullet/pawnstar.rs) + `pawnstar_eval.rs`, and the
32-entry half-board `kKingBucketMapHalf` in [nnue.h](../src/nnue.h), which `test_primitives` compares against
the trainer's copy). The 12.6 MB net needs the owning `Game`
heap-allocated (`std::make_unique<Game>()`) — at 8 buckets the inline `feature_weights_` array overflows the
8 MB stack otherwise.

**What's been tried (all SPRT-measured — don't repeat):**
- **Width sweep at 2.31B:** 256→512 = +55 depth / +71 tc (v4); **512→1024 = +31.9 @ 40/20 (v8)**;
  **1024→1536 = −17 @ 40/20 (REJECTED)**. So **1024 is the width sweet spot at this data scale** — wider
  costs more per move than its eval gain returns on the clock. On only 60M, 1024 lost −74 on the clock (v5):
  width needs data.
- **King buckets:** flat on 60M (data-starved); +47 depth / +17 clock on 818M (512-wide, v6); at
  **1024-wide they win at every data scale tested holding width fixed — +29 Elo at 750M, +11.4 ± 6.75 at
  ~2.25B for the 0→4 step (v9)**, and **doubling 4→8 (file-pair × board-half) at ~6B beat v11 by +17.29 ±
  8.68 @ 8+0.08 and +10.97 ± 6.57 @ 12+0.12 (v12, shipped)**. The earlier "v8 dropped
  buckets / width beats buckets" call was **width-vs-buckets confounded** (it compared 512+buckets v7 to
  1024-no-buckets v8); at equal width, buckets help. **Crucially, king buckets are NOT at diminishing
  returns** — the 4→8 step (+17/+11) is *bigger* than the 0→4 step (+11.4), because the own-half/advanced
  rank split captures real king-safety signal; this is the *opposite* of the old "bucket advantage shrinks
  with data" expectation (the data-scaling steps v9→v10→v11 still diminished, but adding *more buckets at
  fixed data* did not). **File-pair bucketing (`file/2`) is preferable to
  quadrant/rank-based** — king safety and the castled-king pawn shelter are file-dependent, and back-rank
  kings (where kings spend most of the game) exercise all four file banks, whereas a rank-based quadrant
  scheme leaves the upper banks nearly unused. Cost: 8× the FT rows (net 1.58→12.6 MB, so the `Game` is
  heap-allocated) and a small per-eval hit, already priced into the TC SPRT.
- **More data is the recurring lever** — **v10→v11: scaling 3.82B→6.05B (six more shards, same 1024 + 4-bucket arch)
  gave +9.28 ± 6.58 Elo at 8+0.08 (LOS 99.7%)**; the gain is diminishing as the base grows (v9→v10 was +16.3 for +1.5B;
  v10→v11 +9.3 for +2.2B), but v11's 6.05B was still a fraction of the pool available then. (v11→v12 then held the data
  fixed and won purely on architecture — the 4→8 bucket double; see the king-buckets bullet.)
- **Speed** (lets a wider net win on the clock): incremental accumulator (+80), AVX2 (+180), eval cache
  (~5%; 8→32 MB gave nothing — exhausted), single-pass `Update`, color-XOR move-driven `Update` (~3% at
  1024), **int8 output layer (+31.8 ± 10.3 at 8+0.08, shipped)** — 1.86× faster output dot. **int8 *feature*
  weights (lossless scale=1 retrain): −8 Elo, rejected** (FT `Update` not memory-bound at 1024×1). Aspiration
  windows: no gain (tried). **Quiescence TT removal + SEE sorted early-exit: +38.65 ± 13.8 at 8+0.08, shipped.**
  **Hand-written inline asm for the forward kernels (output dot + FT add/sub, 4 dot accumulators): −3% nps
  vs clang intrinsics, REJECTED** — bit-identical (bench node count unchanged) but the materialize-then-dot
  buffer overhead beat the multi-accumulator gain; clang's `-O3` codegen already wins. (Gotcha: in inline asm
  `{vex}` must be escaped `%{vex%}`, else clang emits EVEX `vpdpbusd` → SIGILL on non-AVX-512 CPUs.)
- **Head depth — a hidden layer in the head (`concat 2048 → 16 → 1`, SCReLU): REJECTED, −11.3 ± 12.9 Elo at
  fixed depth 8, H0 (1908 games).** Single-variable A/B: a control (current `2048 → 1` head) and the candidate
  trained on the *same* shuffled 200M-position set from the PlentyChess dataset + same schedule, then
  head-to-head SPRT. Fixed depth is
  pure eval quality (speed-independent) and it's already negative there, so no time-control follow-up was run
  (a slower head that doesn't improve the evaluator at equal nodes only loses more on the clock); conservative,
  since the control used its int8 head (~24 cp deviation) vs the candidate's exact float head and still won.
  Kept the FT int16 + incremental and ran the **float** head (f32-saved weights). Branch `nnue-hidden-layer`
  (pushed, not merged). **Caveat:** reused the 2-layer LR schedule/epochs — a deeper head may want tuned
  hyperparameters and/or more data; this rejects "hidden layer with the *same recipe*", not all possible heads.
  **Gotcha:** bullet stores affine weights **input-major** (`w[input*out+output]`); the `O=1` output layer
  hides this, so reading the `2048→16` layer output-major gives a dead near-constant head — and a 0 cp
  `test_nnue` cross-check *passes while broken* (engine and reference misread identically), so **sanity-check
  that evals track material (up-a-queen → ~+1200) before trusting a new arch.**
- **Output buckets — 8 piece-count banks on the v11 head (`concat 2048 → 8`, `select` by `MaterialCount<8>`):
  REJECTED at scale.** Single-variable A/B (control = v11 arch, candidate = v11 + buckets, same pool + recipe).
  Weak **+6.1 ± 9.5 fixed-depth at 500M (H0, inconclusive)**, but at **6B (v11's ~6.36B pool, SBS=300) it
  REGRESSES at both time controls: −22.96 ± 15.71 @ 8+0.08 and −14.70 ± 13.27 @ 12+0.12 (both H0)**. The slower
  TC is less negative (−23 → −15, classic TC-dependence — the 8× output table's per-move speed cost weighs less)
  but never positive. Two causes: **bucket gains shrink with data** (the king-bucket precedent — +29 @ 750M →
  +11 @ 2.31B — applies to output buckets too) and a **small TC speed penalty** (int8 output table 8× larger,
  16 KB vs 2 KB; the 500M test was fixed-depth so never paid it). FT unchanged; output saved bucket-major via
  bullet `.transpose()`, so the int8/int16 kernels are reused on the selected bank (no float path). Branch
  `nnue-output-buckets` (not merged); trainer `tools/bullet/pawnstar_ob.rs`, ref `pawnstar_eval_ob.rs`.

**Open levers / candidate next experiments:**
- **More king buckets / a better bucket map** — v20 ships 8 mirrored buckets (file × board-half). The 4→8
  double was a clear win (+17/+11), so buckets are clearly *not* saturated, and mirroring (which halved the
  king-placement space) is already in: untested next steps are still more banks (e.g. a finer file+rank
  map). (File-based beats quadrant/
  rank-based — see the king-buckets note above.)
- **More data** — historically the recurring lever, but the PlentyChess dataset the nets up to v12 drew on
  has been withdrawn and is no longer used; the shipped v20 net is trained entirely on Leela Chess Zero
  self-play data, and a further scale-up comes from the three sources below.
  **Three are built, and they are different kinds of data.** `tools/lichess_extract` reads the
  Lichess open database (CC0): human games, about 10 % of them carrying inline Stockfish `[%eval]`
  comments, so the labels are strong but the results are human and the decisive positions scarce.
  `tools/lc0_extract` reads Leela's `test80` v6 archive (ODbL, share-alike on the database and not on
  a net trained from it): engine self-play with engine results and an MCTS value estimate from a much
  stronger net, no resignations. Both write the same `<fen> | <score> | <wdl>` shards and a `.meta`
  provenance sidecar, so a pool can be blended — mind the scale, `tools/lc0_extract.h` measured
  Lc0's mapped scores running about 1.5× hotter than this engine's own search.
  The self-play tooling is the third (`tools/gen_data.cpp`, nnue/README §6): the engine's
  *search* is the teacher, not its net, so the levers are the label budget, how many of the played
  positions get a deep label, and how much of each label's principal variation is harvested. **The v1
  bootstrap's lesson applies directly** — ~3.6M positions at a flat depth 6 lost to the handcrafted eval by
  67 Elo, and the lever was label quality, not volume. A net is only shippable here once it is **two or more
  generations removed from the shipped net**, so gen-0 and gen-1 nets are throwaway rungs whose only job is
  to label better than their predecessor.
- **int8 *output* layer — DONE, shipped** (+31.8 Elo at 8+0.08; runs on plain AVX2 via `pmaddubsw`). The
  bit-identical AVX-VNNI `vpdpbusd` kernel is selected at **runtime by cpuid** (~+1.3% nps on capable CPUs),
  compiled behind a function-level target attribute so the single `-mavx2` binary still runs on AVX2-only
  CPUs — no `VNNI=1` build flag. See [nnue/int8_quant_study.md](../nnue/int8_quant_study.md).
- **int8 *feature* weights — DONE, REJECTED (−8 Elo), code removed.** Was implemented behind `INT8_FT=1`.
  The quantization-aware retrain (FT weights clipped to ±127/QA → `scale=1`, lossless, no reconstruct
  `mullo`) was trained and SPRT'd as a pure speed test (bit-identical evals, same net, TC 8+0.08): **H0
  accepted, −8.04 ± 6.85 Elo over 5314 games**. The FT `Update` isn't memory-bound at 1024×1, so halving
  the weight bytes doesn't pay for the int8→int16 widening — even the best case loses. The engine `INT8_FT`
  support, the `INT8_FT=1` build flag, and the trainer FT-weight clipping were all **deleted** afterwards
  (the FT is unconditionally int16 again); the analysis lives in the study doc. *Don't reintroduce it.*
- **More data / king buckets on 1024** remain the eval-quality levers; int8 was the speed lever and the
  output half is now banked.

**Gotchas (each cost a cycle):**
- **Not version-controlled:** the training data, the `bullet` checkout, and baseline engine binaries are
  NOT in the repo — a fresh/cloud env must (re)create them: `tools/setup_bullet.sh` (pinned bullet commit),
  then assemble + concat + shuffle the pool per nnue/README §7 (`tools/lc0_extract` for Leela Chess Zero
  self-play data, which is what the shipped net was trained on; **not** the withdrawn PlentyChess dataset
  the retired nets used). GPU needs CUDA ≥ 12.3; set
  `BULLET_FEATURES=""` to train on CPU.
- **Cross-arch SPRT:** a new-arch candidate engine's default *and embedded* nets are the old (shipped) arch,
  so it fatal-exits at startup before fastchess can send `setoption EvalFile`. Give it a net at startup:
  `CAND_STARTUP_NET=<cand net> BIN_A=<cand engine> BIN_B=<baseline engine> BASELINE_NET=<old net> TC=40/20
  tools/run_sprt.sh <cand net> <openings> <rounds>`
  (run_sprt.sh wraps the candidate when `CAND_STARTUP_NET` is set).
- **A long match runs through `tools/pawnstar-match.sh`**, which wraps every engine so it gets its net at
  *startup* through `PAWNSTAR_EVALFILE` (so a variant binary survives the handshake) and then **proves each
  (binary, net) pair before a single game** by running the exact command fastchess will run and making it
  search. It refuses the run on anything the engine says about the net: `NNUE: refusing net '<path>'`
  (`nnue::RefuseNet`, on **both** streams), `NNUE: keeping the net already loaded` (a net refused through
  `setoption EvalFile` leaves the previous one playing — the match would credit every game to a net that
  never moved), `main.cpp`'s `FATAL: the NNUE net …` startup exit, and `NNUE: no net file at …; using the
  embedded net`, the one fallback left. **Grep for what the engine prints, nothing else:** the script spent
  a while grepping `is incompatible`, `is not a stamped` and `falling back to the embedded net`, none of
  which the engine emits — and the last of those matched the *fatal* message's "Not falling back to the
  embedded net", so a refused startup net was reported as a fallback, the opposite of the truth. It reads
  headers with a `print_net_header` (the candidate build's own where there is one - two bullets down) and
  decodes nothing itself; `--print-header <net>` is that alone, and the `new-shape` CI job asserts every
  field of it against the synthetic net (`king_buckets=8` among them, which the script's own retired `od`
  decoder read as 64). It lives on the self-hosted Linux runners, installed outside the checkout: **install it with an
  atomic `mv`** — a running bash re-reads its script by byte offset, so editing one mid-match corrupts the
  run, while `mv` leaves the running process on its old inode.
- **Long matches now run through `.github/workflows/match.yml` on GitHub-hosted runners; the self-hosted Linux machine
  is for final confirmation only, pending calibration** (2026-11-22; that machine's half of the calibration is still to
  be run, so until it agrees with the hosted figure for the same match, a result that decides something - a ship, a
  revert - is confirmed there). Why: a match on it blocks the organization's other private repositories' Linux CI for
  the match's whole length, and a hosted match costs it nothing. See "Match workflow" in [ci.md](ci.md); `gh workflow
  run match.yml -f candidate_ref=… -f baseline_ref=… -f games=4000 -f chunks=20`. **Four things measured on it,
  2026-11-23, on the hosted `ubuntu-24.04` runner (4 vCPUs = 2 physical cores x SMT, 16 GB):** (1) a fixed-depth match
  is **deterministic across hosted machines**: the same 400 games at depth 8 run twice (two runs, four chunks each, on
  whatever CPUs came) agreed in every move, score, depth and node count, times and nps aside; (2) at a time control
  **the CPU model is not fixed and the speed varies by up to 1.7x between chunks** (1.14 to 1.94 M nodes per second per
  engine across 20 chunks, 2026-11-23), so a time-control result is fair inside a chunk and only approximately
  comparable with the self-hosted machine's; read the per-chunk table in the summary; (3) **a match built from two
  release tags is not necessarily a strength gap**: v2.0.0 to v2.3.1 are the same engine strength (main against v2.0.0,
  4,000 games, 0.0 Elo), so a harness check needs a gap made on purpose - `--baseline-time-control` (time odds); (4)
  **fastchess must be built `build=release`** (`-march=x86-64`): the default `-march=native` build dies with SIGILL
  (exit 132) on another hosted CPU model. **Also: a hosted job runs `Runner.Worker` itself, so `pawnstar-match.sh` needs
  `--allow-busy-runner` there.** And `workflow_dispatch` cannot be dispatched until the file is on `main`, but once it
  is, `--ref <branch>` runs a branch's own copy.
- **Pool match chunks with `tools/pool_matches.py`, never with a scratchpad script.** It takes the
  `Ptnml(0-2)` vectors (arguments, or `--log` a fastchess log per chunk) and reports the pooled score, Elo,
  **95%** bar, LOS and the chunk-scatter diagnostics; `test/pool_matches_test.py` (ctest `pool_matches`) pins
  it to five completed matches. Two things it exists to stop, both of which happened on 2026-10-28 when the
  pooling was re-implemented four times in throwaway scripts: an error bar that applies the 1.959964 factor
  **twice** (every bar then 1.96x too large, and plausible-looking), and **fastchess's `±` being read as 1σ
  when it is a 95% bar** - a chunk-scatter ratio of 0.44 was called "2.3x under-dispersed, something is
  suppressing variance" when the same numbers at 1σ were an entirely ordinary 0.86. Every bar the tool prints
  says `95%` or `1 sigma` on its own line for that reason.
- **Correct a POOLED bar for opening replay with `tools/opening_icc.py`.** `pool_matches.py` is right about
  what it claims - the standard error of a mean over *independent* pairs - but `nnue/openings.epd` is finite,
  so a match with more pairs than it has openings replays some of them and replayed pairs are not
  independent. **Every figure in this bullet was measured when that file held 306 positions**, which it did
  until 2026-10-30: at 306 a long match replayed each opening about 13 times over 4,000 pairs and about 20
  times over 6,000. It now holds **6,433**, the opening book behind it having been replaced (see the
  Opening book in architecture.md), so the replay factor - and the correction - is far smaller. The tool reads the real
  count out of the PGN either way. The tool measures the
  intraclass correlation of pair scores grouped by opening (one-way random-effects ANOVA, written for the
  unequal group sizes `order=random` produces) and widens the standard error by `sqrt(1 + (m_eff - 1) * ICC)`.
  It imports `pool_matches.py` rather than carrying a second pentanomial formula, so its `nominal` lines
  reproduce that tool exactly. **Measured on the v20-vs-v12 campaign (two self-hosted Linux machines, 2026-10-30): ICC
  0.075 pooled over the 12 chunks of the 12+0.12 arm, design effect 2.47, bar inflation x1.57** - which took
  the 12,000-game interval from +1.13 (95% -3.17..+5.43) to +1.13 (95% -5.63..+7.89). Per machine the ICC is
  0.061 (the first machine) and 0.140 (the second). **The source is verbatim game repeats, not a stable opening
  preference:**
  the engine is near-deterministic at a fixed budget with its book off, 5.4% of the second machine's arm's games were
  exact repeats of another game in the same arm (one line 13 times) against 0.5% on the first, and the two arms'
  per-opening means correlate at only r = +0.07. So the floor it implies is a floor for a run on one machine,
  and the lever against it is **more openings** (or random plies), not more games.
- **`tools/opening_icc.py` is also the whole recount of a fixed-games match, so a match directory needs no
  analysis script of its own.** `python3 tools/opening_icc.py --candidate NAME --expect-games N chunk-*.pgn` prints
  W/D/L from the `Result` tags, overall and per color, how the games ended, which binaries played, each chunk's
  figures and `pool_matches.py`'s scatter, then the correction with two cross-checks under it; `--expect-games`
  refuses a partial or malformed run with `REFUSED` and no figure to quote, and past 97% either way it adds a
  Clopper-Pearson limit on the win rate. It took in `analyze.py` from the Trebuchet 1.0 strength matches and the
  earlier `opening_icc.py` kept beside the net-swap games. **Those two carried the balanced-design shortcut, the
  first version of this tool's defect, and the figures of 2026-11-07 were pre-registered and quoted from it.** So
  the tool's corrected line differs from them, and they are its `balanced shortcut` cross-check, kept so that a
  quoted figure stays checkable: Trebuchet vs Pawnstar 2.2.0, quoted +134.37 .. +154.24 (Deff 1.895), corrected
  +134.35 .. +154.49 (1.947), cluster-robust +134.36 .. +154.25; runF vs cap2, quoted +1.27 .. +18.36 (1.758),
  corrected +1.18 .. +18.47 (1.798), cluster-robust +1.22 .. +18.41. Say which a figure is when quoting it.
- **`build/no_search_moves <match.pgn>...` says which moves were played with no search and whether each was
  forced**, replaying every game with the engine's own move generator and `tools/lichess_extract.h`'s SAN reader,
  so it needs no Python package and is no third copy of the rules. On those strength matches Pawnstar 2.2.0 made
  1,309 such moves in 4,000 games, 1,242 the only legal move and 67 not, and Trebuchet none. The 67 are reported
  and not explained; the cause was not established when this was written.
- **ICC and the chunk-scatter diagnostics must not be multiplied together.** They correct the same pooled
  variance, and a Birge factor's baseline is not ICC-aware. Opening reuse in fact predicts a scatter ratio of
  **0.975** - slightly *under* one, because reuse makes the chunks resemble each other at the same time as it
  widens each one - so an observed over-dispersion is evidence of conditions, load or drift, never of reuse.
  On this campaign the 12+0.12 chunks were mildly over-dispersed (chi-square 21.65 on 11 df, p = 0.027,
  ratio 1.40) while the 8+0.08 chunks were ordinary (7.14 on 7 df, p = 0.414). Taking both at face value and
  multiplying gives x2.21 and a bar of +-9.48, which is wrong; combining them as a variance decomposition -
  the design effect on the opening component, a heterogeneity factor on the within-opening component - gives
  x1.87 and +-8.03. **Correct by the ICC, and report residual over-dispersion separately.**
- **`tools/pgn_nps.py` reports each engine's ABSOLUTE nodes per second from a match's own PGN comments**,
  aggregating nodes and seconds separately rather than averaging the per-move `nps`. An idle `bench`
  overstates match speed - the self-hosted machine's "16 cores" are 16 threads on 8 physical cores, so at the harness
  default
  concurrency of 14 each engine runs at well under half its idle rate - and a percentage of one machine's
  idle rate is not comparable with another's. Moves are attributed by alternating from the side to move in
  the game's `[FEN]`, so a Black-to-move opening is handled; the alternation advances on **every** move
  comment, not only the ones carrying `n=`, because advancing only on those swapped the two engines for the
  rest of any game containing a book move. A move with `n=0` is counted under `no search` and its clock is left out of
  the rate, because time on a reply that searched nothing is not search time.
- **`shape_matches_build` is a verdict on the DECODER's build, not on the match.** `print_net_header` compares
  a net against its own compile-time constants, so the stock `print_net_header` installed on the
  runners (old architecture: `format_version` 1, `output_buckets` 1, map CRC `0xCC6DDB5DAF0AB18D`) says
  `shape_matches_build=no` for every new-shape net - correct, and about nothing in the match. The harness
  therefore prefers a `print_net_header` **from the same directory as `--candidate-binary`** when one is there
  and no decoder was named, and the preflight says in one line whose build the verdict is about. The gate is
  `integrity=ok` plus the depth-4 probe, which makes each binary load its own net for real; it has never been
  the shape verdict. The tool's own note says this too, rather than the old wording ("this build would refuse
  it"), which read as a refusal of a sound net and stopped a 4000-game setup while a human checked.
- **`pawnstar_eval` is NOT header-aware** → feed it the **raw** (unstamped) net. But `test_nnue` /
  `test_nnue_incremental` now load through the engine, which **only accepts a stamped net** (the raw path
  was removed), so they must be given a stamped net. `tools/verify_net.sh` handles this: it runs
  `pawnstar_eval` on the raw net and stamps a scratch copy for the engine-side tests. Rebuild
  `pawnstar_eval` when the arch changes.
- **Shipping a new net** must: stamp it (`build/stamp_net`), regenerate `test/nnue_reference.txt` (from the
  raw net) and the Bratko-Kopec accepted moves (`test/bratko_kopec_nnue_test.cpp`, verify 24/24 at depths
  8–11), point `EMBED_NET` / `main.cpp` at it, retire the old net (size+header gated, not cross-loadable),
  and update docs — full checklist in nnue/README §7.
- **Re-embedding a new net needs a rebuild.** `make check` does build the engine, but the shipped net is
  `.incbin`'d at CMake's `EMBED_NET` path, so after you replace the net file or repoint `EMBED_NET`
  (in `CMakeLists.txt`) / `main.cpp` you must rebuild (`make` or `cmake --build build`) to relink the new
  embedded copy into `build/pawnstar` before testing the engine binary or running a same-cwd SPRT.
- **Trainer edits don't take effect until re-synced + rebuilt (cost a full ~3h cycle once).** The repo's
  `tools/bullet/pawnstar.rs` is *copied* into the bullet checkout (`~/pawnstar_nnue/bullet/examples/pawnstar.rs`)
  by `tools/setup_bullet.sh`; training compiles **that copy**. Editing the repo file alone changes nothing.
  After editing, `cp tools/bullet/pawnstar.rs <bullet>/examples/` (or re-run `setup_bullet.sh`), rebuild
  (`cargo build --release --features cuda --example pawnstar`), and confirm the example binary is newer than
  the source. A 750M run was wasted once because a clipped trainer was edited but never synced — the stale
  unclipped binary trained.
- **Spot-check a quantization-aware retrain at SB1 before sinking full GPU time.** Set `PAWNSTAR_SAVE_RATE=1`
  (env, added to the trainer) to checkpoint every superbatch, then inspect the first `quantised.bin` (~5 min):
  e.g. for FT-weight clipping, `max|FT weight|` must be ≤127 (`scale=1`) — read it straight from the raw net
  with numpy (`np.fromfile(...,dtype=np.int16)[:768*1024]`). The *unclipped* run saturates to `max=505`
  almost immediately, so SB1 is already a conclusive discriminator. Abort in minutes if the clipping/quant
  didn't take, instead of discovering it after the full run.
