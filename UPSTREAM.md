# Fork provenance

- Upstream: https://git.suckless.org/st/ (`master` at import time).
- Commit: [`fdaadd5b1e1bc900769b3c38031c0a658e5cd4da`](https://git.suckless.org/st/commit/fdaadd5b1e1bc900769b3c38031c0a658e5cd4da.html), tree `1d94c46a563ff76b7941c9d9a3858b7b034ccef8`.
- At import, all 15 files and their modes, including `LICENSE`, were verified against the Git tree. There is no nested `.git`. This file is a local provenance record, not part of the upstream tree. The upstream version string, `0.9.3`, does not replace the commit ID; jt has its own release version.
- `make` at the repository root builds `./jt`. Before the layout cleanup the executable was `2/jt` (earlier `2/st`), while root-level `./st` belonged to siduck. The historical control build had SHA-256 `f8bc38fcf5c2b05fd56b46e1b1178273f4078087cc9d2ad2d981aaa07f334417`, with a local copy at ignored path `bench/build/st-upstream-fdaadd5`. The binary hash depends on the build environment.
- Baseline on `n3`: `bench/results/upstream-fdaadd5-n3-all-glamor.jsonl` and `bench/results/upstream-fdaadd5-n3-all-xvfb.jsonl`, 19 scenarios repeated twice on each server, with the source commit verified. Files named `st-n3-all-*` measure siduck, not this base. These measurements and the working notes under `notes/` are local, untracked artifacts, not part of the release tarball or a fresh Git checkout.
