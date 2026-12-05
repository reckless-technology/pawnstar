# The search

Iterative deepening, the alpha-beta search, move ordering, quiescence, Lazy SMP, and every experiment that was tried and
rejected.

The search functions were consolidated onto the classes that own their state: `Game::SearchRootNode` is declared in
`class Game` and defined inline at the **bottom of [game.h](../src/game.h)** — after the `#include "search_state.h"`
that completes `SearchState` (see [building.md](building.md)) — and
`Search`/`SearchSingleMove`/`SearchQuiescent`/`IterativeDeepen` are `SearchState` members defined inline in
[search_state.h](../src/search_state.h). The old standalone `search.h`, `search_alphabeta.cpp`, `search_quiescent.cpp`
and `search_root_node.cpp` no longer exist.

**Iterative deepening** — `Game::SearchRootNode` (defined at the bottom of [game.h](../src/game.h)) drives iterative
deepening from `kStartDepth` (3) upwards, maintaining a principal variation. The per-iteration loop is
`SearchState::IterativeDeepen`, which every Lazy SMP thread runs. It runs on a dedicated worker thread started by
`Game::StartThinking`; the UCI `stop` command sets `game.is_cancel_pending_`. Time management lives in `ChessClock`
([chess_clock.h](../src/chess_clock.h)) — a `std::chrono` clock on the monotonic `steady_clock`: per-move soft/hard
budgets are `Duration`s and the hard stop is an absolute `TimePoint` deadline (`HasReachedHardDeadline`, polled every
~2k nodes in `Search`); the soft budget bounds how many iterations the main thread starts. `SearchRootNode` arms it with
`StartSearch`/`StartPonderSearch` (a non-positive hard budget = no deadline, i.e. fixed-depth/infinite/pondering).

**Root ordering passes** — before iterative deepening, `SearchRootNode` searches every root move to `kStartDepth` with
the full window (the depth-3 pass) and sorts the list by those scores; iterative deepening starts at depth 4. **Under a
hard limit** - a positive hard budget (`max_search_time`, after Move Overhead) or a `go nodes` limit - a **depth-1
pass** (`kLimitedOrderingDepth`) runs first, **with the PV extension off** (`SearchState::is_pv_extension_suppressed_`:
a table hit on a `kPv` entry does not add a ply while it runs, and only then): it sorts the list, prints `info depth 1`,
and is kept whole if the depth-3 pass is then cut, so a completed search decides the move. The depth-3 pass can outlast
a small budget: on the 67 positions where 2.2.0 answered with no `info` line at 8+0.08 (80 ms hard budgets), it took up
to 369,123 nodes from a cold table (median 11,265), against roughly 115k nodes that fit in 80 ms at the self-hosted
machine's in-match speed; the depth-1 pass took at most 1,982, about 2% of the depth-3 pass on 600 sampled match
positions (a development machine, 2026-11-08). The PV extension is off in it because on a table warm from the game's
earlier, deeper searches every `kPv` hit gives back the ply the move took, so along the stored lines the depth never
falls: with the extension on, a warm depth-1 pass reached seldepth 57 and took up to 663k nodes and 497 ms; with it off,
at most seldepth 12 and 5.4 ms, and none of 201 warm 8+0.08 replays was left without an `info` line, against 45 for
2.3.0 (self-hosted Linux machine, 2026-11-08). The same unbounded extension inflates ordinary iterations too (2.3.0's
first depth-4 line reaches seldepth 62 on a warm table); that is recorded, not changed, since changing it changes the
bench. Without a hard limit (fixed depth, `go infinite`, `bench`) the depth-3 pass runs alone and prints nothing,
exactly as before, so the bench is unchanged. When a pass is cut, the move is the root TT move if it is in the list and
deeper than `kStartDepth`, else the completed depth-1 pass's best, else the best completed move of the cut pass, else
the TT move at any depth or the first generated (the 2.3.0 fallbacks, `test_principal_variation` below).

**Alpha-beta** — `SearchState::Search` ([search_state.h](../src/search_state.h)) is a fail-soft negamax with:
- Transposition table probe/store (exact PV, lower-bound CUT, upper-bound ALL).
- Internal iterative reduction (IIR): at a node with no usable TT move and `depth >= kNoTTReduceMinDepth` (4), reduce
  `depth` by 1. Without a TT move the move ordering is a guess, so the full-depth search is wasteful; the reduced search
  still fills the TT with a best move, recouped by better ordering on revisit. SPRT-tested **+31.8 ± 16.2 Elo at
  8+0.08** (H1, 898 games). Applied after the TT cutoff and before the qsearch drop, so qsearch is unaffected (`depth`
  stays `>= kNoTTReduceMinDepth-1`).
- Principal variation search (PVS): full window on the first move, null-window scout on the rest, re-search on a
  fail-high.
- Reverse futility pruning (a.k.a. static null move): at a non-PV node that is not in check, with `depth <=
  kRfpMaxDepth` (7) and outside the mate zone, if `static_eval - kRfpMargin (80) * depth >= beta` the node is cut and
  `static_eval` returned. The static eval is computed **once** per node (in `Search`) and reused by both RFP and
  null-move pruning. SPRT-tested **+114.8 ± 22.5 Elo at 8+0.08** — the single biggest search win to date (pawnstar
  previously lacked the static-eval pruning suite). Costs a little shallow-depth tactical sharpness (Bratko-Kopec 20/24
  at depth 8, recovering to 24/24 by deeper search) but the depth it buys at fixed time wins decisively.
- Null-move pruning.
- Draws at node entry, in order: insufficient material, the fifty-move clock (100 plies), repetition. **Checkmate takes
  precedence over the fifty-move draw** (FIDE 5.1.1; 9.6.2 says it of the 75-move rule): at a clock of 100 or more a
  side to move in check with no legal move is mated, `kCheckmatedScore + ply`, and only otherwise is the node a draw -
  so a mate delivered on the hundredth ply is found and played. The static eval's own fifty-move test decides no mate:
  every position it scores in the search has passed `Search`'s tests or is a capture's child, with the clock at 0.
- Late-move reduction (LMR): reduces any late move (after the 4th) outside a check sequence at depth > 2, with an extra
  reduction after the 7th (depth > 3), and a third reduction past the 12th move (a pure lateness ladder since the
  butterfly history table, 2026-07 — pooled counts are rarely zero, so the old zero-history gate lost meaning; that
  original gate SPRT-tested ~neutral at fast 8+0.08, +11 Elo at 40 moves/min). (Each thread searches its tree
  sequentially — there is no in-tree split.)
- Late-move (move-count) pruning (LMP): at a non-PV node not in check with `depth <= kLmpMaxDepth` (8), once `move_index
  >= kLmpBase (3) + depth*depth`, the remaining **quiet, non-checking** moves are skipped entirely
  (captures/promotions/checks are never pruned). Where LMR *reduces* late quiets, LMP *drops* them — a big
  effective-branching-factor cut at the frontier. SPRT-tested **+18.6 ± 9.0 Elo at 8+0.08** on top of RFP. Like RFP it
  costs a little shallow-depth tactical sharpness that deeper search recovers (the Bratko-Kopec accepted sets were
  regenerated for it).
- Killer move heuristic (2 killers per ply): a quiet move that causes a beta cutoff is stored via
  `SearchState::RecordKiller`.
- History heuristic (`HistoryTable`) for move ordering — **per-thread** (owned by `SearchState`), so there is no
  cross-thread contention on its counters.
- Countermove heuristic + 1-ply continuation history (both **per-thread**, owned by `SearchState`, keyed by the previous
  move's (piece, to-square)): the countermove is the best quiet refutation to the previous move; the continuation
  history grades how often a quiet move was good as a follow-up to the previous move. The previous move is threaded into
  `Search`/`ScoreAndSortMoves` as a `prev_move` parameter (Move::None at the root and after a null move).

**Move ordering** — `SearchState::ScoreAndSortMoves` assigns each move a 23-bit ordering score stored in the `Move`
itself, in descending bands: winning/equal captures and promotions (`kWinningCaptureBase` + SEE score), the two killer
moves for the ply (just below winning captures), the countermove (just below the killers), quiet moves (main history
count — a butterfly table [side to move][from/to] pooling statistics across plies (2026-07; was per-ply) — + 1-ply
continuation history, clamped below the countermove), and finally losing captures (their negative SEE, sorting below
quiet moves). The TT move is searched first, before the list is generated and sorted.

**Quiescence search** — `SearchState::SearchQuiescent` ([search_state.h](../src/search_state.h)) searches captures only
(no transposition table — it does not probe or store). It applies SEE pruning: because the move list is SEE-sorted by
`ScoreAndSortMoves`, the loop reads each move's precomputed ordering score and **exits on the first losing capture**
(`move.score() < 0`) — every remaining move is also a losing capture, so none are searched (no per-move SEE recompute).
Removing the q-table and switching to this sorted early-exit was SPRT-tested **+38.65 ± 13.78 Elo at 8+0.08** (1318
games, LLR-accepted [-5, 0]).

**Search experiments tried and REJECTED/shelved (don't repeat without a new idea).** Once RFP + LMP were in, the
static-eval pruning suite is **saturated** — further pruning/reduction tweaks gave nothing:
- **Futility pruning** (skip quiet moves at frontier depth when `static_eval + margin ≤ alpha`): **−16.5 ± 9.3 Elo at
  8+0.08** (H0). RFP + LMP already cover this space; a third static-eval pruner just over-prunes.
- **Log-based LMR reduction table** (replace the fixed 1/2/3-ladder with `R = base + ln(depth)·ln(moveCount)/div`):
  aggressive (0.75/2.25) **−16** at 8+0.08; gentle (0.50/3.00) **~0 (neutral)**. A pure table swap doesn't beat the
  tuned ladder; beating it needs the full modulation suite. Branch `lmr-table`.
- **"Improving" heuristic** (is `static_eval` > 2 plies ago? → modulate RFP/LMP/LMR): gentle (±1 ply) **~0 at 8+0.08**;
  stronger (RFP −50cp, LMP ×⅔ when not improving) **−8 at 8+0.08 and −50 at 40/20** — over-prunes, and worse with depth.
  Branch `improving` (keeps the per-ply static-eval stack infra). Conclusion: improving doesn't help this engine's
  already-saturated pruning.
- **Staged move generation — shelved, not worth it (not SPRT'd; rejected on analysis).** Two reasons: (1) the search is
  NNUE-eval-bound — movegen is only ~1–2% of a node's cost, so even eliminating it is negligible; (2)
  `GenerateLegalMoves` is a *fast fully-legal* generator (computes checkers + pin masks and filters to the legal set up
  front), and staging only pays off with pseudo-legal generation + legality-on-make. Retrofitting stages onto the legal
  generator means either re-running the pin/legality work per stage (paying it repeatedly) or generating everything
  anyway (saving nothing). Spend movegen-area effort on node-count reduction (move ordering) instead.
- **Correction history (pawn-keyed) — REJECTED, neutral (H0).** A per-color 16384-entry table keyed by a hash of the
  pawn bitboards, holding a depth-weighted EMA of (search score − raw static eval); the static eval fed to RFP/null-move
  was corrected by it, updated at the three non-PV resolution points (gated on quiet move + one-sided bound direction).
  Binary-vs-binary vs the IIR baseline (same v10 net, TC 8+0.08): **H0 accepted, −3.26 ± 7.80 Elo over 3726 games**.
  Clean implementation; it just doesn't help an already SPRT-tuned static-eval suite. Reverted. (A tuned/multi-table
  version — material + non-pawn — might differ, but the basic single table is a no-go.)
- **Singular extensions — REJECTED, time-control-dependent but never a win.** Excluded-move verification search (reduced
  depth `(depth−1)/2`, window `tt_score − 2·depth`) extending the TT move +1 ply when singular; gated to depth ≥ 8, a
  cut/PV TT entry. Confirmed firing (243–747/position at d12). Binary-vs-binary vs the IIR baseline, same v10 net:
  **8+0.08 → H0, −16.96 ± 13.60 (1230 games)**; retested at **40/20 → hovered ~−3 to −5, drifting to H0**. The sign
  improved with slower TC (−17 → ~−4) but it never became a win — likely over-extending (margin too small) and/or the
  verification overhead not paying at these TCs. Reverted. If revisited it needs real margin/depth tuning and probably
  longer TC.
- **Lazy material eval short-circuit — REJECTED, big loss.** `EvaluatePosition` took the caller's `(alpha, beta)`
  window; if a cheap material-only score (SEE piece values, rule50-scaled) was outside the window by a margin it
  returned material and skipped the NNUE forward pass *and* the accumulator catch-up. **The speedup is real** — at
  margin 300 it fired on **59% of eval calls** (forward passes −70%, +38% nps, ~21% faster to a fixed bench depth) — but
  quality collapsed: Bratko-Kopec **24→22/24 at d8, *worsening* to 21/24 at d12** (not the recoverable shallow-depth
  sharpness RFP/LMP cost), and head-to-head vs baseline (same v12 net, TC 10+0.1) **H0 accepted at 256 games, −118.4 ±
  28.2 Elo (33.6%)**. A wider 600cp margin still failed BK 22/24 while cutting the firing rate to 27% (speedup mostly
  gone). Root cause: **NNUE diverges from raw material by ≫ any margin that still fires often enough to help**
  (positional pressure, king safety, compensation for a sacrifice), so the lazy path returns evals that are simply wrong
  and wreck RFP/null-move/qsearch move selection. The "cheap proxy" would need to *be* the net (e.g. an FT-only
  estimate), which isn't cheap. Don't repeat with raw material. Reverted.

The headroom is on **move-ordering quality** (history/SEE refinements) and the **eval** (more data, finer bucket maps).
Search-speed wins this round: **IIR shipped (+31.8)**; pruning/reduction tweaks remain saturated.

**Parallel search (Lazy SMP)** — `Game::SearchRootNode` spawns `Game::thread_count_` threads (clamped to
`kMaxSearchThreads`, 256), each running a complete independent `SearchState::IterativeDeepen` search of the root. There
is no tree splitting and no work queue — threads cooperate only through the shared lockless transposition table, where
one thread's entries prefill another's probes. Each thread has its own `SearchState` (including its own history table),
so the only shared mutable state is the transposition tables and `is_cancel_pending_`. The thread count is
`Game::thread_count_`, set by the UCI `Threads` option; its default is computed once at construction
(`Game::ComputeDefaultThreads`): the `PAWNSTAR_THREADS` environment variable if set (>0), else `hardware_concurrency()`,
clamped to `[1, kMaxSearchThreads]` (`PAWNSTAR_THREADS=1` gives a deterministic single-threaded search — used to
regenerate BK reference data). To stop helpers recomputing the same tree in lockstep, the main thread (thread 0)
searches every depth while each helper follows a Stockfish-style iteration-skip schedule (`kSkipSize`/`kSkipPhase`
tables in `search_state.h`) that skips selected depths. Only the main thread prints `info`, applies time management and
returns the authoritative move; because helpers race ahead through the table, the result (move and exact score) is
non-deterministic between runs.
