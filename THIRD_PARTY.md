# Third-party components

xlog2 itself is licensed under GPL-3.0-or-later (see [`LICENSE`](LICENSE)). It
uses the following third-party components:

## Bundled / vendored

| Component | Location | License | Upstream |
|-----------|----------|---------|----------|
| multimaster | `third_party/multimaster` (git submodule) | LGPL-3.0-or-later | https://github.com/benishor/multimaster |
| libopus | `android/third_party/…` (Android build only) | BSD-3-Clause | https://opus-codec.org |
| libsodium | `android/third_party/…` (Android build only) | ISC | https://libsodium.org |
| Natural Earth coastline (1:110m) | `data/coastline.txt` | Public domain | https://www.naturalearthdata.com |
| DeepCW narrow-band model | `data/deepcw/` | MIT | https://github.com/e04/deepcw-engine |

The DeepCW model (`model_narrow.onnx` + its `.json` metadata) is copied
unmodified from deepcw-engine commit `79104fbe1ea0abd09eb27c6ebf9c6bab364d0d7f`
(sha256 `fc80c4baec72d756af1dbce9b70357a731b0b1a6b8306815bcfc61b6403c46e5`); its
licence is `data/deepcw/LICENSE`. `src/core/services/DeepCwDecoder.cpp` contains
a C++ port of that repository's reference streaming decoder
(`examples/python/decode_morse.py`), under the same MIT licence. The skimmer
panel's *Update model* button (or `xlog2-cwdecode --fetch-model`) can download a
newer model from the same repository, with its `LICENSE`, into
`$XDG_DATA_HOME/xlog2/deepcw/`; that copy is not distributed by xlog2.

The `multimaster` submodule is fetched from its public repository; run
`git clone --recurse-submodules` (or `git submodule update --init --recursive`).

## Linked system libraries (provided by your distribution)

SQLite (public domain), **hamlib** (LGPL/GPL), **libcurl** (curl license),
**Opus** (BSD), **ALSA** `libasound` (LGPL), **gtkmm-4** (LGPL) and/or **Qt 6**
(LGPL), PipeWire (MIT), D-Bus (GPL/AFL), libsodium (ISC), and — optionally, for
the DeepCW decoder — **ONNX Runtime** (MIT). LoTW upload shells out
to ARRL's `tqsl` at runtime; it is not bundled.
