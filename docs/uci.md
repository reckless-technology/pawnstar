# The UCI front end

The commands, options, time management, `info` output, pondering and number parsing in `src/input_handling.h`.

[input_handling.h](../src/input_handling.h) parses all UCI commands plus engine-specific diagnostics: `eval`, `nnue`,
`getboard` (print board), `bookmoves` (list opening-book moves for the current position), `dbg` (dump debug counters),
`bench` (search a fixed position set — `kBenchFens`, the Bratko-Kopec positions — to a fixed depth `kBenchDepth` (13, or
`bench <depth>`) single-threaded with the book off and hash cleared, printing `<nodes> nodes <nps> nps`; the node total
is a determinism signature and the nps a speed-regression check). **`eval` vs `nnue` are *not* duplicates:** `eval`
prints `EvaluatePosition` — the **full** value the search uses (draw short-circuit → eval-cache probe → NNUE forward
pass → `ScaleByRule50` fifty-move scaling); `nnue` prints `Network::Evaluate(position)` — the **raw** network output
with none of that wrapping. They print the same number in a plain position but diverge on a draw (`eval` → 0) or once
the fifty-move clock passes 20 plies (`eval` scaled toward 0, `nnue` unscaled). `setoption` handles `EvalFile` (string,
path to a net), `Hash` (spin, transposition-table size in MB, 1–4096 → `TranspositionTable::Resize`), `Threads` (spin,
Lazy SMP search threads, 1–`kMaxSearchThreads` → `Game::thread_count_`), `Clear Hash` (button →
`TranspositionTable::Clear`, empties the table), `Move Overhead` (spin, ms reserved from each hard deadline for
GUI/network lag, 0–5000, default 30 → `Game::move_overhead_`) and `OwnBook` (check, default true →
`Game::use_own_book_`, gates the built-in opening-book lookup in `SearchRootNode`); these plus `Ponder` (check) are
advertised in the `uci` response. **`Ponder` is advertised for discovery but its value is a no-op** — `handle_setoption`
ignores it; pondering is purely reactive to `go ponder` (per the UCI spec the option only signals that pondering is
*allowed*, e.g. to adjust time management, which Pawnstar does not do). (There is no `UseNNUE` option — NNUE is the only
evaluator.)

**`go` time controls** — `handle_go` parses the flags `infinite`/`ponder` and the value keywords
`wtime`/`btime`/`winc`/`binc`/`movetime`/`depth`/`movestogo`/`nodes` (only the side-to-move's
`wtime`/`btime`/`winc`/`binc` are kept; the opponent's are ignored, as is `searchmoves`). `go nodes <n>` runs with no
clock (`kInfinite`) and stops at the node budget (`ChessClock::max_nodes_`, checked per-thread in `Search` alongside the
deadline — exact at `Threads=1`, approximate above). Time planning in `SearchRootNode`: the soft budget is
`remaining_time / moves_to_go` and the configured `Move Overhead` (default 30 ms) is subtracted from the hard deadline
(movetime included; fixed-depth/infinite have no deadline). The hard deadline is polled every ~2k nodes (`& 0x7FF` in
`Search`); a coarser ~64k poll let the engine overrun by 6–10 ms and forfeit once it actually spent time near the
deadline. **`ChessClock::increment` is parsed (cleared at each `go`, set from `winc`/`binc`) but deliberately NOT folded
into the budget**: doing so (`+ increment / 2`) was SPRT-tested and was neutral-to-slightly-negative — **−14.5 ± 21 at
8+0.08 (480 games)** and **−2.5 ± 7.9 at 10+0.1 (3562 games)**, zero forfeits — so it was reverted (it may pay off at
much slower increment TCs, untested).

**`info` output** — each time the root best move improves the main thread prints `info depth … score … time … nodes …
nps … hashfull … pv …`. The score is `score mate <±moves>` when a forced mate is found (`|score| ≥ kWinThreshold`;
positive = we mate, negative = we get mated), else `score cp <centipawns>`. `nps` is nodes·1000/elapsed-ms (this
thread's `node_count_`) and `hashfull` is `TranspositionTable::HashfullPermille` (a 1000-cell sample, per mille).

**Pondering** — `go ponder` searches the (already-set-up) position on the opponent's clock: `handle_go` sets
`Game::is_pondering_`, and `SearchRootNode` calls `ChessClock::StartPonderSearch` (records the soft/hard budgets but
arms **no** hard deadline) so the search never times out, with the soft-time stop in `IterativeDeepen` gated off while
pondering. The main thread publishes the predicted reply (PV[1]) to `Game::ponder_move_`, emitted as `bestmove <m>
ponder <reply>`. On `ponderhit` the budget starts *from that moment* (budget-from-ponderhit): `handle_ponderhit` calls
`ChessClock::OnPonderhit` (reset the search-start instant, arm the hard deadline) and clears `is_pondering_`, so the
running search keeps its work (warm TT, current depth) and converts to a timed search. On `stop` (ponder miss) the
search is canceled and the bestmove emitted (the GUI ignores it). The clock's per-search instants (`search_start_time_`,
`hard_deadline_`) are `std::atomic<ChessClock::TimePoint>` so `ponderhit` on the UCI thread can retarget the search the
workers read every node. If a ponder search ends on its own before `ponderhit`/`stop`, `SearchThreadEntry` waits (UCI
forbids `bestmove` mid-ponder), released by `ponderhit` or by `is_stop_requested_`, which only the UCI thread writes.
The cancel flag `is_cancel_pending_` is cleared only by the thread that starts a search, before it starts it
(`StartThinking` before it launches the worker; `SetPosition` for `bench` and the tools, which call `SearchRootNode`
directly) and never by a search thread: when `SearchRootNode` cleared it as it began, a `stop` or `quit` that reached
`StopThinking` before the worker got that far was lost, and `go infinite` + `stop` hung for ever. The Go and Rust
engines share this design. Every command that rewrites what a running search reads - `go`, `position`, `ucinewgame`,
`bench` - stops it first (`StopThinking`), as the Go and Rust engines do; `go` once parsed its clock into the live
`Game` while the previous search still read it.

**No legal move at the root** (checkmate or stalemate) — `SearchRootNode` returns `Move::None()` before any search, so
no `info` line is printed, and `SearchThreadEntry` answers `bestmove 0000` and plays nothing into the game, exactly as
the Go engine does: at once under every `go` including `go infinite` (there is nothing for `stop` to end), and under `go
ponder` only once `ponderhit` or `stop` resolves it, like any other answer. Until 2026-11-07 it answered nothing at all,
so a host that analyzed a finished game's final position waited for ever, through `stop` and `isready`.

**Numeric UCI values** (`go` values, `setoption` numbers, `bench <depth>`) are read by `ParseInteger`
(`src/input_handling.h`): the whole token must be an optional sign and decimal digits within 64 bits, as Go's
`strconv.Atoi` and Rust's `str::parse::<i64>` require. Anything else is treated as absent - a `go` keyword is ignored
with its value (`go depth abc` is a plain `go`), an option is left as it was, `bench` keeps its default depth - where
`std::stoi` threw and ended the engine.
