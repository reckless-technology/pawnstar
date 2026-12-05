# Architecture

Pawnstar is a UCI chess engine using bitboard board representation and parallel alpha-beta search. The search is in
[search.md](search.md), the net in [nnue.md](nnue.md), the UCI front end in [uci.md](uci.md).

## Board representation

`Position` ([position.h](../src/position.h)) is the central state class. It stores:
- A public `pieces_[7]` array of per-piece-type bitboards (indexed by `Piece`; index 0 / `kNone` holds the
  occupied-squares set) and a public `colors_[2]` array of per-color bitboards.
- A `squares_[64]` array for O(1) square→piece lookup.
- Zobrist hash, castling rights (`CastlingRights`), en passant square, half-move clock, and a checkers bitboard (squares
  giving check to the side to move).
- The half-move clock (`reversible_move_count_`) is the fifty-move rule's (FIDE 9.3) and FEN's: plies since the last
  pawn move or capture (en passant and promotions included). **Castling increments it like any other piece move** - it
  is irreversible for repetition, but that needs no reset: the castling rights it gives up are in the hash, so
  `IsDrawByRepetition`'s walk back past it finds no match. The walk stops at a position whose clock is 0.
- A public `bool is_null_move_` (null-move marker) and a public `Color color_to_move_` (side to move), the latter
  declared last so it occupies what was otherwise a trailing padding byte (`sizeof(Position) == 160`).

`Position` is immutable after construction. `MakeMove` and `MakeNullMove` return a new `Position` by value.
`GenerateLegalMoves` / `GenerateLegalCaptures` dispatch to the templated `GenMoves<Color, bool>()`, which uses `Pins` to
filter pseudo-legal moves. `pieces_`/`colors_`/`is_null_move_`/`color_to_move_` are public data members read directly
(no getters); UCI does not declare game results, so there are no `IsGameOver`/`IsCheckmate`/`IsStalemate` helpers.

`Bitboard` ([bitboard.h](../src/bitboard.h)) wraps a `uint64_t` with bitwise operations and a range-based iterator over
set bits (`Square` values).

## Move encoding

`Move` ([move.h](../src/move.h)) packs all move information into 64 bits:
- Bits 0–5: to square; 6–11: from square; 12–14: moving piece; 15–17: captured piece; 18–21: move type; 22: is-checking
  flag.
- Bits 23–24: TT node type; 25–32: TT depth (int8_t); 33–40: TT age (uint8_t); 41–63: score (signed 23-bit).

The score field (bits 41–63) is shared: during move ordering it holds the sort score, and in a stored TT entry it holds
the search score. The two never coexist — a move being ordered in a move list is never simultaneously a TT entry. The TT
metadata bits (23–63) let a transposition entry be just `{hash, move}` (128 bits); see the transposition table section.
`Move::WithTTData`/`SetTTAge` pack the metadata and `Bits`/`FromBits` round-trip the raw 64-bit value for the lockless
TT.

Move types: `kNonCapture`, `kCapture`, `kPawnDoublePush`, `kEpCapture`, `kCastling`, and promotion variants
`kPromotionKnight/Bishop/Rook/Queen`.

`MoveList` is a `StackList`: a fixed-capacity, stack-allocated container, so move generation does no heap allocation.
(The search's principal-variation lists (`Variation`) and the per-thread position stack are `std::vector`s — the
position stack is reserved up front in the `SearchState` constructor; see Per-thread state.)

## Attack generation

`Attacks` ([attacks.h](../src/attacks.h)) uses **magic bitboards** for sliding-piece attacks: for each square the
relevant occupancy is masked, multiplied by a precomputed magic and shifted down to a hash slot (`hash = (occupancy &
mask) * magic >> shift`). This is a plain 64-bit multiply — portable and fast on every x86-64 CPU, including AMD Zen 1/2
where the BMI2 `pext` instruction is microcoded/slow (pext was the previous implementation; replaced for portability).
As with the former pext tables, the hash does **not** index the attack sets directly: it indexes
`MagicBitboard::indices_` (one `uint8_t` per hash slot), which indexes `MagicBitboard::attacks_` (the de-duplicated
8-byte attack sets). Many occupancies share an attack set (a rook square has 4096 occupancies but ~100 distinct attack
sets), so the 1-byte indirection shrinks the tables ~5× — **~155 KB** total vs ~841 KB for a direct layout (<256
distinct sets per square, so a `uint8_t` index fits). The magic multipliers are baked-in constants
(`kBishopMagicNumbers` / `kRookMagicNumbers` in `generated_data.h`, found offline by `tools/dump_magics` via a
fixed-seed randomized search); only the `attacks_`/`indices_` tables are filled at program startup from those magics —
no per-launch magic search. Regenerate the constants with `./build/dump_magics` only if the occupancy-mask or attack
generators change (the `assert` in `BuildMagicTable` fires on a stale magic). All other lookup tables live in
`src/generated_data.h` as `inline const` globals computed once at startup (no build-time codegen).

Knight, king, and pawn attack tables are plain 64-entry arrays in `generated_data.h`.

`Pins` ([pins.h](../src/pins.h)) computes absolute pins and allowed move masks before move generation by scanning enemy
sliding pieces that see the king through exactly one friendly piece.

## Per-thread state

`SearchState` ([search_state.h](../src/search_state.h)) owns:
- A reference to the shared `Game` (TT, clock, cancellation).
- `history_` — the **per-thread** `HistoryTable` (no cross-thread sharing).
- `killers_` (a `KillerArray` = `std::array<std::array<Move, 2>, kMaxPly>`) — killer moves.
- `countermoves_` and `continuation_history_` — the **per-thread** countermove table and 1-ply continuation-history
  table (keyed by the previous move's (piece, to-square); `continuation_history_` is heap-allocated, ~0.4 MB).
- `node_count_` — nodes searched by this thread.
- `positions_` (`std::vector<Position>`, reserved to `kMaxPly + 4` in the constructor) — per-thread copy-make position
  stack for the search tree. Reserved once up front so no `push_back` during search reallocates (which would invalidate
  the `CurrentPosition()` reference and break incremental NNUE updates).
- `acc_stack_` (`std::vector<nnue::Accumulator>`, reserved to `kMaxPly + 4`) plus `acc_valid_` — the per-ply NNUE
  accumulators, **copy-make** and maintained **lazily**: `PlayMove`/`MakeNullMove` only mark this ply's slot stale;
  `SearchState::CurrentAccumulator()` walks back to the deepest valid ancestor and, for each ply forward, copies the
  parent and applies that move's feature delta — only when an evaluation actually reads it, and only on an eval-cache
  **miss**, so nodes that cut off before evaluating (TT cutoffs, RFP/LMP/null-move returns) pay zero accumulator cost.
  `UndoMove` does **no** accumulator work: every ancestor's accumulator stays valid for the next sibling, and this ply's
  slot is re-invalidated by the next `PlayMove` into it, so returning to a sibling after a deep sub-search costs one
  copy and one delta rather than a replay. Bit-identical to eager maintenance (same deltas, same order;
  `test_nnue_incremental` gate) — SPRT-measured **+20.66 ± 9.04 Elo at 8+0.08** (+13.6% nps). A net is always loaded
  wherever a `SearchState` exists (the engine loads one at startup; the NNUE tests load one before searching;
  perft/SEE/book tests never build a `Game`), so the accumulator is maintained unconditionally.
- `hash_stack_` (`std::vector<HashEntry>`, reserved in the constructor to game length + `kMaxPly` + 4) — Zobrist hash
  history for 50-move/repetition detection. One reservation per search, so the per-node hot path still allocates
  nothing.

Lazy SMP retired the old YBW machinery: `SearchStatePool` and `ThreadPool` (and their
`kSearchStatePoolCapacity`/`kThreadPoolQueueCapacity` constants) no longer exist. Threads are plain `std::thread`s
spawned per search in `SearchRootNode`, each constructing its own `SearchState` on its stack.

## Transposition table

One table: 64 MB main by default (`kHashtableMegabytes`), resizable at runtime via the UCI `Hash` option
(`TranspositionTable::Resize`, which reallocates and clears the table). (Quiescence search has no table of its own.)
Each entry is exactly 128 bits: a 64-bit Zobrist `hash` and a 64-bit `move` whose spare bits encode the score, depth,
node type (CUT/ALL/PV) and age. `Transposition` exposes `score()`/`depth()`/`node_type()`/`age()` accessors that read
those packed bits.

The table is **lockless** (Hyatt's XOR trick). Each cell (`AtomicEntry`) stores two `std::atomic<uint64_t>`: `key = hash
^ data` and `data` (the packed move). A reader accepts a cell only when `key ^ data == probe hash`, so a torn pair
written by concurrent stores is detected and read as a miss. Words are accessed with `relaxed` ordering; the XOR check
supplies the cross-word consistency that relaxed ordering does not. Writers race benignly (last-writer-wins) — no
spinlocks.

`TranspositionTable::Prefetch(hash)` issues a `__builtin_prefetch` for the cell a future probe will read;
`SearchSingleMove` calls it right after `PlayMove` so the (random-access) line is resident by the time the recursive
node probes the table. Result-neutral; pure latency hiding.

Aging is O(1): the table holds a `generation_` counter that `Age()` increments before each search; an entry is stale
when its `age != generation_`, and `RecordTransposition` stamps the current generation when it writes. Replacement
policy: prefer replacing stale entries, lower-depth entries, or any entry for PV nodes.

## Evaluation

`EvaluatePosition` (declared in [evaluation.h](../src/evaluation.h), defined inline in the
[search_state.h](../src/search_state.h) hub) is **NNUE-only**: after the draw short-circuit (`kDrawScore` for
material/fifty-move/repetition draws) it returns the network's score for the (lazily-maintained) accumulator, **clamped
to ±`kMaxEvaluation` (30000)** in `Dequant` so a pathological max-material position can't overflow the int16 eval cache
or collide with the mate band (the score band is `|eval| ≤ 30000 < kWinThreshold 31000 < |mate| < kBeta 32000 < int16
max`), memoized by Zobrist hash in the net-specific eval cache, then **scaled toward draw by the fifty-move clock**
(`ScaleByRule50`: identity for `reversible_move_count_ <= 20` plies, then a linear ramp to 0 as the clock approaches
100). NNUE inputs are piece placements only, so without this a winning eval is identical at clock 0 and 99 and the
search has no gradient to prefer progress (a clock-resetting pawn move/capture) over shuffling in a won-but-unconverted
position. The scaling is applied **after** the eval cache (the cache stores the raw, clock-independent eval; the Zobrist
hash excludes the clock). SPRT-measured **Elo-neutral at 8+0.08** (−0.25 ± 3.08, 25k games) — kept as a non-regressing
correctness fix (it stops the engine drawing won endgames by the fifty-move rule; the gain is in longer TC / vs weaker
opponents, which equal-strength fast self-play can't see). It does **not** help cases with no clock-resetting move
available (e.g. KBN-vs-K, where every move raises the clock so the scaling has no gradient — that needs mating
technique/depth, a separate matter). NNUE is the engine's only evaluator — a loaded net is required to search;
`main.cpp` loads the shipped net at startup and falls back to a copy embedded in the binary **only when there is no net
file to read**; a net that is read and refused is fatal ([nnue.md](nnue.md), *Loading*). The former handcrafted
evaluation (material, piece-square tables, pawn structure, king safety, mobility, tapering) and its
`EvaluateMaterial`/`DeterminePawnStructure`/etc. functions, the PST/mask tables in `evaluation.h`, and the HCE-only
generated bitboards (`kKingAttacks2`, `kKingPawnShelter*`, the pawn-structure masks) were all removed when NNUE became
the sole evaluator. `evaluation.h` now declares only `EvaluatePosition`.

SEE (static exchange evaluation, [static_exchange_evaluation.h](../src/static_exchange_evaluation.h)) resolves a capture
sequence on a square; `EvaluateStaticExchange` returns `{score, is_checking}`. It computes **without a full
`Position::MakeMove`** — it applies just the capturing move to a lightweight `SeeBoard` (the post-move piece/color
bitboards) and derives the check flag directly via `SeeAttackersTo` (a `SeeBoard` mirror of `Position::AttacksTo`: a
move gives check iff the side that just moved now attacks the opposing king — covering direct, discovered, promotion and
en-passant-discovered checks uniformly). This is bit-identical to the kept `EvaluateStaticExchangeReference` (the old
MakeMove path), asserted by `test_see`'s cross-check over a recursive move tree, and ~+0.9% nps. It is independent of
the NNUE eval: it orders captures and promotions in `ScoreAndSortMoves` (see Move ordering in [search.md](search.md)),
prunes losing captures in quiescence search, and is exercised by `test_see`.

## Opening book

`OpeningBook` ([opening_book.h](../src/opening_book.h)) is loaded from `pawnstar.book` in the working directory at
startup (`main.cpp`); the shipped book ([pawnstar.book](../pawnstar.book)) was built by `tools/make_book.cpp` from the
[Lichess open database](https://database.lichess.org/), whose monthly exports are released under the Creative Commons
CC0 1.0 public-domain dedication - a real dedication by the rights holder, unlike the TSCP `book.txt` this replaced,
which was asserted to be public domain throughout this repository and was not (Copyright 1997 Tom Kerrigan, under an
informal non-commercial permission that GPLv3 cannot take). The book file's own `#` header records the monthly export,
every filter, the counts and the SHA-256 of exactly the bytes read; THIRD-PARTY-NOTICES.md credits Lichess, and says
plainly that CC0 obliges no such credit. As with the NNUE net, if the file can't be loaded (absent, wrong cwd) the
engine **falls back to a copy of the book embedded in the binary** (`src/embedded_book.S` `.incbin`'s the book at the
build's `EMBED_BOOK` path via `-DEMBED_BOOK_PATH` (the CMake build), ELF or COFF, so the embedded copy can't drift from
the shipped book; linked into the engine only) via `OpeningBook::InitializeFromMemory`; the book is optional, so failing
both is just a warning. (The built-in book lookup is also gated by the UCI `OwnBook` option.) The format is plain text,
one opening line per row, each move in **coordinate notation** (e.g. `e2e4 e7e5 g1f3`); `ParseLineOfPlay` replays each
line from the start position, ignoring tokens that begin with a digit (move numbers) and treating `#` as a
to-end-of-line comment. A move may also carry a trailing `?` - *questionable*: replayed so the rest of its line still
parses and the engine keeps its prepared reply, but recorded in `questionable_` rather than `book_` so `GetMove` never
selects it. **The shipped book was screened at depth 12 with a 100 cp margin** against the engine's own judgment
(`amphitheater-cli screenbook -engine cmd=<engine> -book <book> [-out <book>] [-depth 12] [-margin 100] [-marks <file>]`
in the public `amphitheater-chess` repository, which drives any engine over UCI; the retired `tools/filter_book.cpp`
linked one engine's evaluation in and so needed a copy per engine). 555 of its 8,923 (position, move) pairs were marked,
1,172 marks in the file; 84 positions whose every move was marked were given the engine's own move, unmarked, so that no
position the book reaches is left with nothing to play. Why it marks rather than deletes, why every score comes from a
`searchmoves` search and why `ucinewgame` is sent before each one are written up in `amphitheater-chess`'s
`src/match/BookScreener.h`. The book is a `std::map<zobrist_t, std::vector<Move>>` storing moves *with repeats*, so
`GetMove`'s uniform-random pick is frequency-weighted. `SearchRootNode` returns a book move immediately on a hit, before
searching; the `bookmoves` UCI command lists moves and frequencies for the current position. There is no SAN/PGN parser
— coordinate notation only.

## Generated data

[generated_data.h](../src/generated_data.h) holds the precomputed lookup tables (attack/ray bitboards, magic-bitboard
sliding-attack tables, intervening-squares masks, Zobrist hashes) as `inline const` globals. They are computed once at
program startup (dynamic initialization of the `inline const` globals) by the pure helper functions in the same header —
there is no separate generator program or build step. To keep the build helpers (which include a
`BishopAttacks`/`RookAttacks` that would otherwise collide with `attacks.h` at global scope) out of the global
namespace, they and the table definitions live in a named `gendata_detail` namespace, and the public tables are
re-exported to global scope with `using`-declarations. Edit `generated_data.h` when the table logic changes.
(Historically these were emitted as literals by a standalone `generate_constants.cpp`, since removed; later they were
`extern const` globals defined in `generated_data.cpp`, before the header-only conversion folded them inline.)
