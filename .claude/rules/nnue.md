---
paths:
  - "src/nnue.h"
  - "src/crc64.h"
  - "src/eval_cache.h"
  - "src/embedded_net.S"
  - "src/main.cpp"
  - "nnue/**"
  - "tools/bullet/**"
  - "tools/stamp_net.cpp"
  - "tools/print_net_header.cpp"
  - "tools/net_header_report.h"
  - "tools/new-shape-signature.sh"
  - "tools/train_pipeline.sh"
  - "tools/verify_net.sh"
  - "tools/setup_bullet.sh"
  - "tools/gen_data.cpp"
  - "tools/lc0_extract.*"
  - "test/nnue*"
  - "test/net_header_test.cpp"
  - "test/nnue_reference.txt"
---

# Rules for editing the net, its container and its training

The description is in [docs/nnue.md](../../docs/nnue.md) and the experiment state in
[docs/nnue-playbook.md](../../docs/nnue-playbook.md). The format, the shape and the gates shared with the other
engines are the `reckless-nnue` skill (`~/.claude/skills/reckless-nnue/SKILL.md`); load it before touching any of this.

- **A change to the `RNNUE1` container, the shape or the king-bucket map is owed to `pawnstar-rs`, `pawnstar-go` and
  `trebuchet`.** Do not flip the `PAWNSTAR_NNUE_KING_MIRRORING` or `PAWNSTAR_NNUE_OUTPUT_BUCKETS` defaults for one
  engine. A shape change moves the bench signature.
- **A refused net is fatal and never falls back** (`~/.claude/skills/reckless-nnue/SKILL.md`, "A refusal must be
  loud and must not fall back"): the embedded copy is only for a net file that is not there, and a refused `setoption
  EvalFile`
  leaves the net that was playing in place. `test/uci_test.sh` gates all three paths.
- **The king-bucket map is written once for both sides**: `kKingBucketMapHalf` in `src/nnue.h` and `KING_BUCKETS_HALF`
  in `tools/bullet/pawnstar.rs`, which `test_primitives` compares. Compare `nnue::Perspective` whole, never a bucket
  index alone: on the mirrored map a king stepping d1 to e1 keeps its bucket while every feature row moves.
- **`tools/new-shape-signature.sh` is byte-identical in four repositories** (also `pawnstar-rs`, `pawnstar-go` and
  `nnue-training`, there as `pipeline/new-shape-signature.sh`): change all four or none.
- **Read a net with `build/print_net_header`, never `od`**, and never hand-edit a net file. `pawnstar_eval` takes the
  raw (unstamped) net; the engine accepts only a stamped one, so `tools/verify_net.sh` stamps a scratch copy.
- **Shipping a new net**: stamp it, regenerate `test/nnue_reference.txt` from the raw net, regenerate the
  Bratko-Kopec accepted moves (24 of 24 at depths 8 to 11), re-bless `test_bench_golden`, update the net's two CRCs in
  `test/net_header_test.cpp`, point `EMBED_NET` and `main.cpp` at it, retire the old net, **rebuild** (the net is
  `.incbin`'d at `EMBED_NET`), and update the docs; the checklist is `nnue/README.md` section 7. Keep the `license`
  command, `THIRD-PARTY-NOTICES.md` and the README's notices in step when a net ships from a new data source, and keep
  `kLicenseNotice` line for line with `pawnstar-rs`'s `LICENSE_NOTICE` ([docs/releases.md](../../docs/releases.md)).
- **A trainer edit takes effect only after it is copied into the bullet checkout and rebuilt**
  (`tools/setup_bullet.sh`, then `cargo build`): the repository's `tools/bullet/pawnstar.rs` is a copy source, not
  what runs. Confirm the example binary is newer than the source.
- **Sanity-check a new architecture before trusting it**: evals must track material (up a queen is about +1200), since
  a `test_nnue` cross-check passes with a mis-read head when both sides misread alike. Spot-check a quantization-aware
  retrain at the first superbatch (`PAWNSTAR_SAVE_RATE=1`) before sinking GPU time.
- **Do not bypass the trainer's learning-rate schedule refusal**: a schedule whose last drop cannot apply truncated
  every net trained before 2026-10-29. `tools/train_pipeline.sh` gates a data pool on `tools/check_duplicates.sh`
  (0.80).
- **Do not reintroduce rejected NNUE experiments** without a new idea (SPRT-measured,
  [docs/nnue-playbook.md](../../docs/nnue-playbook.md)): int8 feature weights, a hidden layer in the head, 8 output
  buckets at scale, hand-written inline asm kernels, a 1536-wide net.
- **The `Game`, and so the network, is heap-allocated** (`std::make_unique<Game>()`): the 12.6 MB feature weights
  overflow the default stack. They stay an inline member of it, because a separate page-aligned allocation aliases the
  cache sets and costs about 10% nps.
