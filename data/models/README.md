# Bundled Auto-detect models

These are the audio classifiers behind Auto-detect, the content-aware
choice of EQ preset (see
[docs/content-detect-plan.md](../../docs/content-detect-plan.md)). The
daemon loads them through ONNX Runtime 1.17 or newer. ONNX Runtime comes
from your distribution, and the packages depend on it. Without it,
Auto-detect shows as unavailable and everything else works as before.

## The three models

Auto-detect's card in the GUI has a **Model** choice. A bigger model tells
genres apart a little better, but costs more CPU and memory per run.

| Model | File | Size | Test set (of 97) | CPU per run* | Memory added | Shipped |
|---|---|---|---|---|---|---|
| Fast (default) | `audio_classifier.onnx` | 24 MB | 71 | 14 ms | 49 MB | main package |
| Balanced | `audio_classifier_balanced.onnx` | 76 MB | 72-76 | 26 ms | 121 MB | main package |
| Accurate | `audio_classifier_accurate.onnx` | 278 MB | 77-78 | 70 ms | 339 MB | separate package |

\* One core of an i9-14900K. Expect about 2-3 times that on an average
PC. The test set and its scores are described in phase 7 of the plan;
ranges are with and without the CPU limit slowing the runs down.

- **The CPU limit decides how often a model runs.** Detection may use 1%
  of one core by default, so a model taking 26 ms runs every 2.6 s
  rather than every 2 s.
- **A model too slow for the limit gives way to a smaller one.** That
  happens when even one run every 15 s would break the limit, which is
  where Accurate ends up on most CPUs without a GPU. The GUI then says
  which model is running instead. Changing the device or the CPU limit,
  or picking the model again, retries it.
- **A model that isn't installed** gives way to the next smaller one.
- **Accurate is meant for a GPU** ("Run detection on: GPU", with an
  ONNX Runtime built for it, such as Arch's `onnxruntime-cuda`).

## Getting the Accurate model

It is too big for the repository and the main package, so it is a
release asset (`models-1`) of this repository:

- **Arch:** the `ramkolfx-model-accurate` package
  ([packaging/arch-model-accurate](../../packaging/arch-model-accurate/PKGBUILD)).
- **A source build:** `tools/model/fetch_accurate_model.sh` downloads it
  into this directory and checks its SHA-256. The daemon then finds it in
  the build tree, and `cmake --install` installs it.
- **By hand:** put the file in `/usr/share/ramkolfx/models` (or the
  directory `RAMKOLFX_MODEL_DIR` names).

## Source and license

- **Models:** EfficientAT `mn10_as` (Fast), `mn20_as` (Balanced) and
  `mn40_as` (Accurate), MobileNetV3s trained on AudioSet (mAP 0.471,
  0.478 and 0.484; 527 labels), by Florian Schmid et al.:
  <https://github.com/fschmid56/EfficientAT>.
- **Weights:** `mn10_as_mAP_471.pt`, `mn20_as_mAP_478.pt` and
  `mn40_as_mAP_484.pt` from that repository's v0.0.1 release.
- **License:** MIT; full text in [LICENSE-EfficientAT](LICENSE-EfficientAT).
  The MIT license is compatible with both of RamkolFX's licenses.
- **Paper:** F. Schmid, K. Koutini, G. Widmer, "Efficient Large-Scale
  Audio Tagging via Transformer-to-CNN Knowledge Distillation", ICASSP 2023.

## What was exported

[tools/model/export_efficientat.py](../../tools/model/export_efficientat.py)
builds each file from those weights; it says how to run it. Fast:
`--seconds 5.0`; Balanced: `--width 2.0 --seconds 5.0`; Accurate:
`--width 4.0 --seconds 5.0`, each with the matching `--weights` and
`--name`. The result follows the contract in
`daemon/src/detect/onnx_classifier.hpp`:

- **Format:** fp32 ONNX, opset 17.
- **Input:** `waveform` `[1, 160000]`: 5 s of 32 kHz mono audio.
- **Output:** `scores` `[1, 527]`: AudioSet probabilities.
- **In-graph preprocessing:** EfficientAT's mel front end, as plain ops.
  The 5 s window gives 500 mel frames. The models were trained on 10 s
  clips and saturate below ~400 frames, so a shorter window would be
  tiled to 500. For Fast, a real 5 s window costs ~14 ms against a tiled
  3 s one's ~11 ms, and scores better on the test set (71 of 97 clips
  against 69); for Accurate, 78 against 77 at the same cost.
- **Metadata:** `ramkolfx.sample_rate`, `ramkolfx.labels`,
  `ramkolfx.input_samples` and `ramkolfx.output`, plus the source.

SHA-256 of the files as shipped:

- `audio_classifier.onnx`:
  `fe3c9318600dbc2ea6feecf5d81a2225a4b170fd628727454a3a0b1cbb0143a3`
- `audio_classifier_balanced.onnx`:
  `05443fcbd0f523750fb20f4e1df7bd5ec0a87b4dfdd7d7ca5c50fd5b942b4d73`
- `audio_classifier_accurate.onnx`:
  `37445bf97d03811521fd5e8976f120c485b665782f9cc6a138ec4c17f0dfb6f6`

The exporter reproduces these bit for bit (checked with torch 2.15).

## Known limits

The models recognize speech, music and film sound well, but their genre
scores on real music are small (mostly 0.02-0.1, even with long windows):
AudioSet's genre labels are sparse. Auto-detect still picks the
best-scoring genre for music, but genre choices are a weak guess. Pop,
Blues and R&B are the hardest to tell apart, with every model; a bigger
model narrows the gap a little but does not close it. A dedicated
music-tagging model is planned.
