---
paths:
  - "src/search_state.h"
  - "src/game.h"
  - "src/move.h"
  - "src/chess_clock.h"
  - "src/history_table.h"
  - "src/transposition_table.h"
  - "src/static_exchange_evaluation.h"
  - "src/evaluation.h"
  - "src/input_handling.h"
  - "test/bench_golden_test.cpp"
---

# Rules for editing the search, the move ordering and the clock

The description of each piece is in [docs/search.md](../../docs/search.md) and
[docs/architecture.md](../../docs/architecture.md); the UCI front end is in
[docs/uci.md](../../docs/uci.md). What follows is what a change must not break.

- **A change to search, ordering, pruning, the transposition table or evaluation is owed to `pawnstar-rs` and
  `pawnstar-go`.** `test_bench_golden` fails first, by design; the method (port it, diff the `PAWNSTAR_BENCH_DEBUG`
  transcripts, re-bless the three goldens only for a deliberate, SPRT-passed change or a new net) is in
  `~/.claude/skills/reckless-chess-engines/SKILL.md`, "The three pawnstar ports are bit-exact".
- **Keep the determinism engineering.** `SortMoves` is a hand-written stable insertion sort (never `std::sort`: equal
  scores keep generation order), the Zobrist keys are a fixed-seed xorshift* draw, and the evaluation path is integer
  only. Any of these changing moves the bench signature and breaks parity.
- **Do not repeat a rejected experiment without a new idea** (SPRT-measured, 2026-11;
  [docs/search.md](../../docs/search.md), "Search experiments tried and REJECTED"): futility pruning, a log-based LMR
  table, the "improving" heuristic, staged
  move generation, pawn-keyed correction history, singular extensions, a lazy material-only eval, and folding the
  increment into the time budget. Aspiration windows gave no gain
  (`.claude/memory/project_tried_search_features.md`). The static-eval pruning suite is saturated; the headroom is
  move-ordering quality and the evaluation.
- **Choose the SPRT hypothesis before the run** and pin `Threads`, `Hash` and `OwnBook` on both engines
  (`~/.claude/skills/reckless-chess-engines/SKILL.md`, "Running an SPRT").
- **The draw tests at node entry run in this order: insufficient material, the fifty-move clock, repetition, and a
  mate on the hundredth ply is a mate, not a draw** (FIDE 5.1.1). Castling increments the half-move clock.
- **The depth-1 root ordering pass runs with the PV extension off** (`is_pv_extension_suppressed_`), and only
  there. The unbounded PV extension in ordinary iterations is recorded, not changed, because changing it changes the
  bench. A cancel inside an ordering pass must never decide the move: an interrupted move scores
  `kUnsearchedRootScore` and sorts last (`test_principal_variation` pins it).
- **A `Move`'s 23-bit score field is shared** between the ordering score and a stored TT entry's search score; the two
  never coexist. The TT is lockless (Hyatt's XOR check, relaxed atomics): do not add a lock or a stronger ordering.
- **The hard deadline is polled every 2048 nodes** (`& 0x7FF`); a coarser poll overran by 6 to 10 ms and forfeited on
  time. `ChessClock::increment` is parsed and deliberately not added to the budget.
- **Nothing allocates during the search.** `MoveList` is a stack list; `positions_`, `acc_stack_` and `hash_stack_`
  are reserved up front, because a `push_back` that reallocates invalidates `CurrentPosition()` and breaks the
  incremental NNUE update. `UndoMove` does no accumulator work: the update is lazy and bit-identical to eager
  (`test_nnue_incremental`).
- **History, countermove and continuation tables are per thread** (`SearchState`); the only shared mutable state is
  the transposition table and `is_cancel_pending_`, which only the thread that starts a search clears.
- **The include structure is load-bearing**: `search_state.h` is the hub and `game.h` includes it at its very bottom,
  so `#include "game.h"` alone gives a complete engine. Do not move `Game::SearchRootNode` or break the cycle's order.
- **Numeric UCI values go through `ParseInteger`**: the whole token must be a signed decimal within 64 bits, as Go's
  `strconv.Atoi` and Rust's `parse::<i64>` require; anything else is absent, never an exception.
- **`eval` and `nnue` are different commands** (the full value the search uses against the raw network output): do not
  merge them.
