# The sibling ports

The two bit-exact ports of this engine and what keeps the three together.

Two **bit-exact ports** of this engine exist as sibling checkouts: **Go**
([pawnstar-go](https://github.com/reckless-technology/pawnstar-go), `../pawnstar-go`) and **Rust**
([pawnstar-rs](https://github.com/reckless-technology/pawnstar-rs), `../pawnstar-rs`). All three engines
produce the identical single-threaded `bench` signature (5,617,906 nodes at depth 13 with net v20;
it was 6,601,454 with the retired v12 net at the old shape)
and identical `PAWNSTAR_BENCH_DEBUG` transcripts (per-position nodes, best moves, every DEBUGX
counter) — that transcript diff is the full cross-engine parity check, and this repo's determinism
engineering (the fixed-seed xorshift* Zobrist draw, the stable `SortMoves` insertion sort, the
integer-only eval path) exists precisely to make it possible. Each engine pins the signature as a test:
here `test_bench_golden` (`test/bench_golden_test.cpp`: every position's best move and node count and the
total), in Rust `tests/bench_golden_test.rs` (the same 16 pairs and total), in Go `engine/uci_test.go`
(`benchGoldenNodes`, the total). **Any search/eval/ordering change here breaks parity with both ports until
re-ported**: `test_bench_golden` fails first, by design. The rule (a change is owed to all three; re-bless a golden only
for a deliberate, SPRT-passed change or a new net) is in the `reckless-chess-engines` skill, "The three pawnstar ports
are bit-exact"; the Rust repo's CLAUDE.md documents the procedure. A 900-game round-robin at 10+0.1 (2026-07,
300 games/pairing, UHO openings, single-threaded) measured all three within error bars of one
another — C++ vs Rust was an exact 150–150 tie.
