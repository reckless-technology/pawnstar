# Third-party notices

Pawnstar is distributed under the GNU General Public License, version 3 only (see [LICENSE](LICENSE)); it is not
licensed under any later version. Two things in it carry a third party's notice, both notices follow, and a third
thing is credited although nothing requires it.

- **The shipped network.** `nnue/pawnstar-v20.bin` was trained entirely on a database published under the
  Open Database License, which obliges a notice naming the source wherever a work trained on it is
  distributed. That is the first section below, and it applies to every copy of Pawnstar — source tree or
  release binary.
- **Two files of trainer source.** `tools/bullet/pawnstar.rs` and `tools/bullet/pawnstar_eval.rs` are adapted
  from MIT-licensed code, whose copyright and permission notice must accompany them. That is the second
  section.
- **The shipped opening book.** `pawnstar.book` was built from the Lichess open database, which is released
  under a CC0 public-domain dedication. **CC0 waives the attribution requirement**, so the third section is
  not a notice Pawnstar owes; it is there because saying where the data came from is the right thing to do.

## Leela Chess Zero self-play training data

**The shipped network `nnue/pawnstar-v20.bin` was trained entirely on the Leela Chess Zero self-play training
data**, and so is every network Pawnstar ships from release 2.0.0 onward. That data is published as a database
under the Open Database License, so this notice accompanies the network wherever it goes.

- **Source:** Leela Chess Zero self-play training data, <https://storage.lczero.org/files/training_data/>
- **Database license:** Open Database License 1.0 (`ODbL-1.0`),
  <http://opendatacommons.org/licenses/odbl/1.0/>
- **Contents license:** Database Contents License 1.0 (`DbCL-1.0`),
  <http://opendatacommons.org/licenses/dbcl/1.0/>
- **The runs the v20 training pool was built from:** `test91`, 62.83% of its 6,143,698,748 positions, and
  `test60`, the other 37.17%. Both were extracted with `tools/lc0_extract`, which records the license, the
  source URL and the run in a provenance sidecar beside every training shard it writes.

The attribution, in the form `tools/lc0_extract` writes into each of those sidecars, one line per run:

> Position data from the Leela Chess Zero self-play training data
> (https://storage.lczero.org/files/training_data/), run test91, used under the Open Database License 1.0
> (http://opendatacommons.org/licenses/odbl/1.0/).
>
> Position data from the Leela Chess Zero self-play training data
> (https://storage.lczero.org/files/training_data/), run test60, used under the Open Database License 1.0
> (http://opendatacommons.org/licenses/odbl/1.0/).

**What this notice means, and what it does not.** A trained network is a *Produced Work* under ODbL §1.0. The
obligation that attaches to distributing a Produced Work is **this notice** — naming the source database and its
license — and that is the whole of it.

- **ODbL does not require the network itself to be licensed under ODbL.** `nnue/pawnstar-v20.bin` is not a
  database and is not offered under ODbL; it is a Produced Work derived from an ODbL database, and the license
  places no licensing condition on a Produced Work. ODbL's share-alike applies to the database, not to what is
  learned from it.
- **Nor does the network become GPL merely because this project's GPLv3 code and tooling trained it.** The GPL
  covers Pawnstar's program and its source; the network file is data shipped alongside it, and neither license
  makes the other reach it.
- **No part of the database is redistributed here.** The archives are downloaded from the address above;
  `tools/lc0_extract` reads them as a stream and writes training shards, and neither the archives nor the
  shards are in this repository or in any release.

The license text below is the `LICENSE` member that every training-data tar carries, quoted unaltered (it is
also quoted in `tools/lc0_extract.h`, where the reasoning above is recorded in full):

```text
This collection of training data for Leela Chess Zero is made available under the Open Database
License: http://opendatacommons.org/licenses/odbl/1.0/. Any rights in individual contents of the
database are licensed under the Database Contents License:
http://opendatacommons.org/licenses/dbcl/1.0/
```

## bullet

Source: <https://github.com/jw1912/bullet>, the commit pinned as `BULLET_COMMIT` in `tools/setup_bullet.sh`
(`da426a49b2a4b79a55a87031cd51c89bdf1ff030`). The text below is that commit's `LICENSE`, unaltered.

Adapted here:

- `tools/bullet/pawnstar.rs`, the NNUE trainer, is adapted from bullet's `examples/simple.rs`. The imports, the
  `QA`, `QB` and `SCALE` constants, the `SavedFormat` list, the loss function, the two-layer SCReLU network
  definition and the layout of the training schedule, settings and data loader follow that example. What is
  Pawnstar's own: the network shape (hidden width, mirrored king buckets, material output heads), the
  transposed output layer and its 32-bit bias, and the environment-variable configuration.
- `tools/bullet/pawnstar_eval.rs`, the reference evaluator, follows the same example's SCReLU inference, the
  field layout of its `Network` struct and its dequantisation order, and takes the per-piece feature index and
  the king-bucket offset and the mirror flip from bullet's `Chess768` and `ChessBucketsMirrored` input types
  (`crates/bullet_lib/src/game/inputs/chess768.rs` and `chess_buckets.rs`). The net loader, the FEN driver and
  the rest are Pawnstar's own.

bullet itself is not part of this repository: `tools/setup_bullet.sh` fetches it, and installs these two files
into it as examples.

```text
MIT License

Copyright (c) 2023 Jamie Whiting

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Lichess open database (the opening book)

**The shipped opening book `pawnstar.book` was built from the Lichess open database** — specifically the
monthly export of standard rated games named in the book file's own header, which also records the filters
used, the counts and the SHA-256 of exactly the bytes read. `tools/make_book.cpp` built it, and
`nnue/openings.epd` (the match opening set, built by `tools/make_openings.sh`) is derived from the same book.

**84 of its 3,328 lines end in a move this engine chose, not one the database played.** The book was screened
against the engine's own judgment at depth 12 with a 100 cp margin, by `amphitheater-cli screenbook` in the
public `amphitheater-chess` repository: a move scoring more than the margin below its position's best carries a
trailing `?`, which the loader replays but never selects, and where that left a position with nothing it could
play, the engine's own choice was added there. The book's own header says so of them and gathers them in a
marked section at its end. **The CC0
statement below is about the database's lines.** Those 84 are this project's own work and carry no condition
either, so nothing downstream changes - but a reader checking the book's provenance against this file should
not have to discover the distinction from the file it describes.

- **Source:** Lichess open database, standard rated games, <https://database.lichess.org/>
- **Dedication:** Creative Commons CC0 1.0 Universal (`CC0-1.0`),
  <https://creativecommons.org/publicdomain/zero/1.0/>

**This section is a courtesy, not an obligation, and it should not be read as one.** CC0 is a dedication of
the work to the public domain so far as the law allows, and it explicitly waives attribution: whoever uses
the data owes Lichess nothing, this project included. Saying where a book's lines came from is simply how a
provenance claim is made checkable, and Lichess made the database freely available, so the credit is given
because it is right. Nobody downstream of Pawnstar inherits a condition from this section — there is none to
inherit, and the book carries no third party's restriction.

That matters here for a reason worth recording. **The book this replaced did not have a license anybody could
point to.** It was derived from TSCP's `book.txt` and was described throughout this repository as public
domain; TSCP is Copyright 1997 Tom Kerrigan, and the only permission ever located for it was an informal 2002
email allowing use "as long as you're not making any money off of it" — a non-commercial permission, which is
incompatible with the GPLv3 this engine is distributed under, and not a public-domain dedication at all. The
material was removed rather than re-worded, because no wording could have made the claim true. CC0 was chosen
for the replacement precisely because it is a dedication the rights holder actually made, so "this book
carries no restriction" is now a statement that can be checked rather than believed.
