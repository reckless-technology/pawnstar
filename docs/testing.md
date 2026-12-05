# The test suites

What each suite checks, which expected values belong to the shipped net, and the gates a search or net change trips.

Tests are standalone executables in `test/`, each a single translation unit that pulls the header-only engine in through
its includes and supplies its own `main()` (no engine objects to link against). Build and run all tests with:

```bash
make check    # builds tests + tools + the engine, then runs all twenty-one suites; returns non-zero on any failure
```

Individual test executables:

```bash
./build/test_see              # 24 static exchange evaluation cases
./build/test_perft            # move generation regression (standard PERFT positions)
./build/test_bratko_kopec_nnue nnue/pawnstar-v20.bin   # 24 Bratko-Kopec positions searched with NNUE; reports moves solved
./build/test_nnue nnue/pawnstar-v20.bin test/nnue_reference.txt   # NNUE inference cross-check vs trainer
./build/test_nnue_incremental nnue/pawnstar-v20.bin              # incremental accumulator == full refresh
./build/test_opening_book     # opening book: loading (file, memory, comments, illegal moves), weighting, display, '?' moves
./build/test_chess_clock      # ChessClock std::chrono timing logic (deadline / elapsed / ponderhit / reset)
./build/test_primitives       # bitboards, the generated tables rebuilt at run time, castling text, material draws, TT
./build/test_uci_commands nnue/pawnstar-v20.bin   # the UCI command table and Game driven in process (run from the root)
./build/test_principal_variation nnue/pawnstar-v20.bin  # the published PV: every ply legal, replayable, evaluating from its FEN as from the position
```

The twenty-one suites are `test_perft`, `test_see`, `test_bratko_kopec_nnue`, `test_nnue`, `test_nnue_incremental`,
`test_eval_symmetry` (the one net-independent check on what the engine *does* with a net's weights: 24 chosen positions
each against its color-flipped vertical mirror, which a perspective network must score **exactly** equally - the
White-relative `eval(P) == -eval(flip(P))` - so a defect in the king mirror, the bank selection, the perspective swap or
the color feature mapping is caught even though it leaves the training loss perfect whenever the trainer shares it. It
pins no expected score, which is what lets it gate the shipped net, a net finishing training and every future net
unchanged, where `test/nnue_reference.txt` cannot - those 250 evals are the shipped net's own. The positions cover all
eight input banks from both perspectives, every output head, kings on both sides of the d/e boundary and on opposite
sides of it, castling rights and an en-passant square; the flip is itself checked against hand-computed FENs, for
`flip(flip(P)) == P` and for the legal move count, and the suite fails if the set stops covering the map),
`test_opening_book`, `test_chess_clock` (this one a self-contained timing unit test — header-only `ChessClock`, no net
needed), `test_bench_golden` (the cross-engine bench signature, below), `test_primitives` (the building blocks the
search never calls at run time: the constexpr generators behind the attack tables, rebuilt at run time and compared with
the tables; `Bitboard::ToString`; castling text; `Position::IsDrawByMaterial` on every case; the TT's `UsageStats` and a
0 MB request), `test_uci_commands` (`test/uci_commands_test.cpp`, below), `test_principal_variation` (the principal
variation `Game::principal_variation_` publishes, which `tools/gen_data.cpp` harvests — below), `test_lichess_extract`
and `test_lc0_extract` (the extraction rules in `tools/lichess_extract.h` and `tools/lc0_extract.h`, driven in process
against PGN written by hand and against v6 records built from plane words copied out of a real Lc0 tar — the two tool
headers a test reaches into, which is why `tools/` goes on just those two tests' include paths), `test_net_header`
(`test/net_header_test.cpp`, the reader of the `RNNUE1` header that `print_net_header` wraps - below),
`test_no_search_moves` (`test/no_search_moves_test.cpp`: `tools/no_search_moves.h`, which `no_search_moves
<match.pgn>...` wraps, against the two games of `test/fixtures/no_search_moves.pgn` with their legal moves counted by
hand and by python-chess, a Black-to-move opening, `nps=0` that is not `n=0`, and a fixture of the games it must
refuse), `pool_matches` (`test/pool_matches_test.py`: `tools/pool_matches.py` against five completed matches' measured
Elo and 95% bar, the LOS of three of them, the chunk-scatter diagnostics, the two error-bar traps, and the
Clopper-Pearson limit on the cases solvable by hand), `opening_icc` (`test/opening_icc_test.py`: `tools/opening_icc.py`,
the opening-replay correction, against four hand-computed one-way ANOVA fixtures - perfect correlation, none at all,
exactly a third, and an unbalanced case where the familiar balanced-design shortcut understates the inflation - plus its
PGN reader against a fixture holding one of each way a round fails to be a color-reversed pair, its nominal figures
anchored to `pool_matches`' own match A so the two cannot drift apart, and the whole report against a sixteen-game match
in `test/fixtures/match_chunk_{a,b}.pgn` whose W/D/L, Elo, correction, balanced shortcut and cluster-robust interval are
all worked by hand in the check's docstring) and `match_core` (`test/match_core_test.py`: `tools/match_core.py`, the
engine-neutral plan and chunk of the reusable match workflow, against a fake engine and a fake fastchess - the matrix of
disjoint opening slices and its refusals, the opening set's SHA-256, the fastchess command pinned flag for flag to
`tools/pawnstar-match.sh`'s, the environment wrapper and the start-and-search probe), and `pgn_nps`
(`test/pgn_nps_test.py`: `tools/pgn_nps.py` against hand-summed node and time totals, a Black-to-move opening, a book
move with no node counts, an `n=0` move whose clock is not search time, and a game missing a comment altogether) - **the
four Python suites**, registered by `CMakeLists.txt` wherever a working Python interpreter is found, which is every
machine in the pool and both CI images - and `test/uci_test.sh` (a shell-driven UCI integration test run against the
freshly built `build/pawnstar`: the handshakes, seldepth, searchmoves, currmove, 200 `stop`s written straight after `go
infinite`, malformed `go` values and bench determinism over a coprocess, then 20 engines sent `go infinite` + `quit`
that must each exit, then the startup paths - the net and book found beside the executable from another directory, the
embedded book and net for a copy of the binary alone in an empty directory, `PAWNSTAR_EVALFILE` missing and present, and
a clean exit at the end of input).
- `test_net_header` (`test/net_header_test.cpp`) tests `tools/net_header_report.h`, which `print_net_header <net.bin>`
  wraps: the one reviewed reader of an `RNNUE1` header, decoding against the engine's own `nnue::NetHeader` and printing
  every field as `key=value` lines, with both CRCs and the payload length checked and the file's shape compared with
  this build's - **never refused for its shape**, so it describes a net this build could not load. Its fixtures are laid
  out byte by byte at the documented offsets with literal values, and their CRCs come from a separate Python CRC-64/XZ,
  not from `crc64.h`: an 8-bucket header, the 4-bucket header the old `od` script mislabeled, and one in which every
  field holds a value no other does. It then asserts the *failing* verdict for a flipped header byte, a flipped payload
  byte, a truncated file, bullet's tail padding, a wrong magic, a header whose CRC is right over fields that cannot make
  its payload size, and a file too short to hold a header. Handed the build's own net (the shipped v20 net, or the
  synthetic net at whichever shape the build is) it decodes that real file against its known literals, telling the two
  12,617,824-byte nets apart by their payload CRC and pinning the header CRC that goes with it. **Read a net with
  `build/print_net_header` rather than with `od`**; a decoder outside the tree has no test.
- `test_uci_commands` takes `<net.bin>` and drives `ProcessInput` (`src/input_handling.h`) on one `Game` in process -
  first, under a watchdog, every command that stops a search (`stop`, a new `go`, `ucinewgame`, `position`, and `stop`
  on a ponder and on three threads) sent the instant after `go`, hundreds of times each - with `std::cout` swapped for a
  locked string buffer so the search thread's `info` / `bestmove` lines are read too (each search is joined before the
  buffer is read for the last time): every `setoption` (Hash and its clamp, Threads and its clamps, Move Overhead,
  OwnBook, Clear Hash, EvalFile with a missing, an unstamped, an incompatible and a truncated net and then the shipped
  one, unknown and malformed lines), every form of `position` (startpos / fen / moves, a short FEN ended by `moves` or
  the line, moves with no source, an illegal move, garbage and kingless FENs, castling, en passant and promotion through
  `getboard`), the fifty-move clock (all four castlings counted, not reset, and their FENs read back; a pawn move and a
  capture resetting it; a castle as the hundredth ply evaluated and searched as a draw; a mate on the hundredth ply
  scored as mate and played, a check there that leaves a move and a quiet move there both drawn), `go` with depth,
  nodes, movetime, wtime/btime/winc/binc/movestogo for either side, infinite + stop, ponder + ponderhit, a finished
  ponder search held until `stop`, malformed and missing values (each ignored with its keyword), searchmoves (a keyword
  after the list, a single move, no legal move), an unknown token and three threads, the root ordering passes (on the
  2.2.0 no-search FEN, `go nodes 4096`, `go nodes 65536` and its 8+0.08 clock each print `info depth 1` before the
  bestmove, where 2.3.0 printed nothing, and `go depth 3` still prints nothing), the root's short cuts (a book move, a
  forced move, checkmate and stalemate at the root answered `bestmove 0000` under every `go` - ponder held until it is
  resolved, as the Go engine answers -, both mate scores, a stalemating move, insufficient material), `bookmoves` /
  `freebook` with a questionable move, `bench` and `PAWNSTAR_BENCH_DEBUG`, `PAWNSTAR_THREADS`, `help`, `license`, `dbg`,
  `eval`, `nnue` and `ucinewgame`. It asserts only what the protocol promises (a bestmove, legal, played into the game,
  from the restricted list), never a particular search result, so it holds on any machine and for any net.

`make check` builds the whole project — engine, the helper tools (`gen_data`, `gen_openings`, `lichess_extract`,
`lc0_extract`, `make_book`, `stamp_net`, `print_net_header`, `no_search_moves`, `nnue_quant_study`, `dump_magics`) and
the test binaries — and runs the suites via `ctest`, so a broken tool or a broken engine fails the check rather than
rotting unnoticed; the UCI integration test drives the freshly built engine.

`make check` runs the NNUE tests against the shipped `nnue/pawnstar-v20.bin` (the NNUE ctest cases are registered only
when the shipped net is present, so a checkout without the `.bin` still configures and those checks simply don't run).
The three whose expected values are that net's own - `test_nnue`'s reference evals, `test_bratko_kopec_nnue`'s accepted
moves and `test_bench_golden`'s node counts - are re-blessed whenever a new net ships, and so are the shipped net's two
CRCs in `test_net_header`:
- `test_nnue` (`test/nnue_test.cpp`) takes `<net.bin> <reference.txt>` and checks two things per position: (1) the
  **exact int16 reference** (`Network::EvaluateExact`) matches the trainer's reference evals within ±2 cp (the
  checked-in `test/nnue_reference.txt` is 250 evals for `pawnstar-v20.bin`, generated by the bullet `pawnstar_eval`
  example — regenerate it if you ship a new net); and (2) the **shipped int8 output layer** (`Network::Evaluate`) stays
  within 40 cp of that reference (measured max 40 cp over v20's 250 positions, 2026-10-30 — the SCReLU-into-8-bits
  requant; it was 26-28 cp with single-head v12, and the rise is the shape, one int8 scale being shared across all eight
  heads). With no arguments it is a no-op.
- `test_nnue_incremental` (`test/nnue_incremental_test.cpp`) takes `<net.bin>` and asserts the incrementally-maintained
  accumulator evaluates bit-identically to a full refresh over random move sequences (no-op without a net).
- `test_bratko_kopec_nnue` (`test/bratko_kopec_nnue_test.cpp`) takes `<net.bin> [depth]` and searches the 24 BK
  positions (single-threaded, deterministic) with NNUE. It is a **hard gate: it must solve all 24** — each position's
  best move must be in that position's accepted-move set in the `kCases` array in `test/bratko_kopec_nnue_test.cpp`
  (returns non-zero otherwise); no-op without a net. The accepted moves are net-specific (the union of the engine's
  deterministic best moves over depths 8–11), so **regenerate them when shipping a new net** — see
  [nnue/README.md](../nnue/README.md) §7 step 7.
- `test_principal_variation` (`test/principal_variation_test.cpp`) takes `<net.bin>` and gates the principal variation
  `Game` publishes (`principal_variation_`, written by `IterativeDeepen` alongside `ponder_move_`), which
  `tools/gen_data.cpp` harvests as extra training positions: over five positions searched at depth 8 it checks that the
  PV starts with the best move and that `ponder_move_` is its second move, that **every ply of the line is legal in the
  position it is reached at** (a PV can be spliced from a TT move, and nothing re-checks such a move), that replaying it
  leaves the game history untouched (the replay runs on `Position` copies), and that **a harvested position evaluates
  from its FEN exactly as from the position** (`Network::Evaluate(Position::FromString(pos.ToString())) ==
  Network::Evaluate(pos)`, plus the same Zobrist hash) — if `ToString`/`FromString` disagreed anywhere NNUE reads, every
  harvested record would carry a label belonging to a different position. It also pins the two contracts the generator's
  own loop depends on: a root that short-cuts without searching (a forced move) publishes no PV and reports no nodes,
  and a second `SearchRootNode` through the same `Game` is a real search once the caller clears `is_cancel_pending_` (it
  asserts only that it searched, not what it found — the table is warm, so the ordering differs). It also pins the
  root's **ordering-pass cancel**: a cancel (deadline, `stop`, node limit) landing inside the depth-3 pass that orders
  the root moves never decides the move. The interrupted move carries the negated cancel sentinel, which the 23-bit
  score field truncates to about +3957070, so 2.2.0 sorted it first and played it, unscored and with no `info` line (67
  times in 4,000 games at 8+0.08, ten of them into mate; `3k3b/3P1KP1/8/5B2/7p/7P/1p6/8 b - - 0 92` at `go nodes 2048`
  played `b2b1q`, mate in 5). Now that move and every one after it scores `kUnsearchedRootScore` (`kAlpha - 1`) and
  sorts last (when the cut pass is the only one or the depth-1 pass; since 2.3.1 a cut depth-3 pass after a completed
  depth-1 pass is set aside and the depth-1 order stands). The root's TT move is played if it is in the root list and
  its entry is deeper than the pass (`depth() > kStartDepth`: the pass can re-enter the root through a repetition and
  store it, but such an entry is shallower than `kStartDepth`, so the test never prefers it; it can, though, overwrite a
  deeper entry from an earlier search, and the rule then falls back to the best completed move. Found by the pawnstar-go
  port: bench position 2 after `f2f3 f7f6`, warmed by `go depth 6`, a 4096-node pass replaced a depth-4 `f4f5` root
  entry with its own depth-1 CUT entry and the rule fell back to `c3c2`); otherwise (2.3.1: the depth-1 pass of a
  hard-limited search having completed, the cut depth-3 pass is set aside whole) the completed depth-1 pass's best move,
  else the best completed move of the cut pass, or, when none completed, the root's TT move at any depth if it is in the
  root list and the first generated move otherwise. (Why the TT preference: the moves that finish first are the cheap
  ones, and their depth-3 scores miss the tactic. On the self-hosted Linux machine, 2026-11-08, a warm-table replay of
  67 real positions judged at depth 13 counted moves losing 200 cp or more / into mate at 8/0 with the preference, 26/3
  for the best completed move alone (#76) and 11/8 for 2.2.0; at 1+0.01, 2000 games each, it scored +6.1 (-5.3..+17.5)
  against 2.2.0 and +4.2 (-7.0..+15.3) against #76, and in those games' no-search moves lost 200 cp or more in 6 of 58
  and was mated 0 times, against 17 of 62 and 2 for #76 and 16 of 34 and 5 for 2.2.0. The cold-table replay and the node
  sweep are identical to #76's, as they must be with no deep root entry.) The test replays the passes by hand on that
  FEN at node limits doubling from 2048 until the depth-3 pass completes (a node limit is a hard limit, so the depth-1
  pass runs first and its best move is the answer when the depth-3 pass is cut), checks a deep TT move is preferred
  there even when the pass never reached it and that one only as deep as the pass, or illegal, is not, and checks the
  canceled-before-start fallbacks, four threads included. No-op without a net.
- `test_bench_golden` (`test/bench_golden_test.cpp`) takes `<net.bin>` and runs the `bench` recipe through `RunBench`
  (`src/input_handling.h`, the very code the `bench` command runs: the 16 `kBenchFens` at `kBenchDepth` 13, one thread,
  book off, hash and eval cache cleared), checking **each position's best move and node count and the 5,617,906 total**
  against its `kGolden` table — the cross-engine signature ([ports.md](ports.md)), held in that one file (a
  `static_assert` ties the total to the per-position sum); ctest runs it with `PAWNSTAR_THREADS=1`. It is the gate that
  a search, ordering, pruning, TT or eval change trips at once; `test/uci_test.sh` still checks that two `bench` runs
  agree. No-op without a net.

NNUE is the only evaluator (the handcrafted eval was removed), so the Bratko-Kopec suite is the **move-based**
`test_bratko_kopec_nnue` only — there is no score-based BK test, because NNUE scores are non-deterministic under Lazy
SMP and on a different scale. The 24 positions and their reference best moves live in the `kCases` array in
`test/bratko_kopec_nnue_test.cpp`. The former score-based `test_bratko_kopec` and the `test_pawn_structure` suite tested
the removed handcrafted evaluation and were deleted with it.
