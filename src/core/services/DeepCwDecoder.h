// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Adrian Scripcă (YO6SSW)

#pragma once

#include <array>
#include <complex>
#include <cstddef>
#include <deque>
#include <memory>
#include <string>
#include <vector>

// DeepCW: a neural (CTC) Morse decoder, used by CwSkimmer as an alternative to
// its classic envelope/Viterbi/timing chain. The model and the streaming
// algorithm are e04's (https://github.com/e04/deepcw-engine, MIT); this file is
// a C++ port of the reference decoder's posterior stitcher plus a feature
// extractor fitted to the skimmer's per-channel layout.
//
// The "narrow" model takes a 3-bin spectrogram of one carrier centred in the
// middle bin (12.5 Hz bins, 80 ms Hann window, 15 ms hop) and emits per-frame
// character log-probabilities at half that frame rate. Everything here runs on
// the skimmer's worker thread; nothing is thread-safe except Model::load.
//
// Built without ONNX Runtime (XLOG_HAVE_DEEPCW undefined) the model never
// loads, so the skimmer simply keeps using the classic decoder.
namespace deepcw {

// A loaded model: the ONNX Runtime session plus the alphabet from its metadata
// (`<model>.json` beside the .onnx). Immutable once loaded.
class Model {
 public:
  // Was ONNX Runtime available at build time?
  static bool compiledIn();

  // Load `onnxPath` and its `<onnxPath>.json` metadata. Returns null (with a
  // reason in *err) if the runtime is missing, a file is unreadable, or the
  // metadata describes features other than the ones Features produces.
  static std::shared_ptr<const Model> load(const std::string& onnxPath,
                                           std::string* err = nullptr);
  ~Model();

  // Run one window. `feats` holds `frames` normalised rows of kBins values;
  // `out` receives outFrames rows of classes() log-probabilities.
  bool run(const std::vector<float>& feats, int frames, std::vector<float>& out,
           int& outFrames) const;

  int classes() const { return classes_; }
  int blank() const { return blank_; }
  int space() const { return space_; }  // -1 if the alphabet has no space
  const std::vector<char>& chars() const { return chars_; }

 private:
  Model() = default;
  struct Impl;
  std::unique_ptr<Impl> impl_;
  std::vector<char> chars_;
  int classes_ = 0, blank_ = 0, space_ = -1;
};

// Geometry the narrow model was trained on, expressed at the model's nominal
// 3200 Hz audio rate. Model::load refuses metadata that disagrees.
constexpr int kBins = 3;             // spectrogram bins fed to the model
constexpr int kModelRate = 3200;     // nominal audio rate (Hz)
constexpr int kModelHop = 48;        // samples per feature row (15 ms)
constexpr int kOutStride = 2;        // feature rows per output frame (30 ms)

// Per-channel feature extractor. The model wants |STFT| at the carrier and
// one 12.5 Hz bin either side. Rather than shift each carrier to 800 Hz and
// resample to 3200 Hz, the same three numbers are computed from the channel's
// complex baseband: mix the carrier to DC, decimate to 200 Hz, and take a
// 16-sample Hann DFT (80 ms) at -12.5 / 0 / +12.5 Hz every 3 samples (15 ms).
// The result matches the reference features (verified numerically).
class Features {
 public:
  // The working rate must decimate to 200 Hz exactly (8000, 12000, 16000...).
  static bool rateSupported(int rate) { return rate >= 800 && rate % 200 == 0; }

  Features(int rate, double carrierHz);

  // Feed real audio at the working rate.
  void push(const float* x, std::size_t n);

  // Rows are numbered from 0 at construction; a bounded history is kept.
  long rowEnd() const { return base_ + static_cast<long>(rows_.size()); }
  long rowBase() const { return base_; }

  // Copy rows [r0, r1) into `out` (row-major), normalised the way the model
  // expects: divided by the window's noise level (its 90th-percentile
  // magnitude over the Rayleigh factor), then log1p.
  void window(long r0, long r1, std::vector<float>& out) const;

 private:
  int decim_;
  double loRe_ = 1.0, loIm_ = 0.0, rotRe_, rotIm_;
  std::vector<float> taps_;                // decimating low-pass
  std::vector<std::complex<float>> hist_;  // mixed samples, ring of taps_.size()
  std::size_t histPos_ = 0;
  int phase_ = 0;                          // input samples since the last output
  std::array<std::complex<float>, 16> bb_{};  // last 16 baseband samples (ring)
  long bbCount_ = 0;
  std::deque<std::array<float, kBins>> rows_;
  long base_ = 0;
};

// One decoded character, with whether the model was sure of it.
struct Emitted {
  char c;
  bool confident;
};

// Streaming glue, ported from the reference decoder's PosteriorStitcher. The
// model is not causal, so the stream is decoded by re-running a sliding window
// (up to 12 s) about once a second and blending the overlapping posteriors,
// weighting each window's frames by how far they sit from its edges. Text is
// committed once it is safely behind the newest window's edge (~2 s); what lies
// beyond is returned as a provisional "pending" tail that may still change.
class Stitcher {
 public:
  explicit Stitcher(const Model& m);

  // Begin decoding at `frame` instead of 0 (a stitcher created mid-stream).
  void startAt(long frame);

  // First output frame the next window should start at, given the stream's
  // length so far in model-rate samples.
  long windowStartFrame(long endSample) const;

  // Blend one window of model output (frames x classes) starting at
  // `startFrame`.
  void addWindow(long startFrame, const float* logits, int frames);

  // Collect newly committed characters (appended to `committed`, word spaces
  // included) and the current provisional tail.
  void take(std::vector<Emitted>& committed, std::string& pending);

 private:
  struct Span {
    char c;
    long start, end;
    float prob;
  };
  enum class Prev { None, Char, Space };

  void ensureRows(long endFrame);
  void dropRowsBefore(long frame);
  void readScores(long start, long end, std::vector<float>& scores) const;
  void greedy(const std::vector<float>& scores, long frames,
              std::vector<Span>& spans, std::vector<int>& argmax) const;

  std::vector<char> chars_;
  int classes_, blank_, space_;
  double fps_;
  long maxSegmentSamples_, leftContextFrames_, freezeGuardFrames_;
  long wordBoundaryFrames_;

  long rowBase_ = 0;
  std::deque<std::vector<float>> sums_;  // per-frame weighted log-prob sums
  std::deque<float> weights_;
  long coveredEnd_ = 0, frozenEnd_ = 0, committedEnd_ = 0;
  Prev prev_ = Prev::None;
  long blankFrames_ = 0;
  bool hasCommitted_ = false;  // any character committed yet (reference state)
  bool emittedAny_ = false;    // any character handed to the caller yet
};

// One channel's DeepCW state: its features, its stitcher, and the cadence.
class Lane {
 public:
  Lane(int rate, double carrierHz, int stagger);

  void push(const float* x, std::size_t n) { feats_.push(x, n); }

  // About a second of new audio since the last run?
  bool due() const;

  // Run the model over the newest window and collect what it committed.
  // Returns false if there was nothing to do or inference failed.
  bool tick(const std::shared_ptr<const Model>& model,
            std::vector<Emitted>& committed, std::string& pending);

  // Forget the decode position (not the audio), so the next tick re-reads the
  // buffered audio from scratch. Used when the operator switches decoders.
  void reset();

 private:
  Features feats_;
  std::shared_ptr<const Model> model_;  // the model stitcher_ was built for
  std::unique_ptr<Stitcher> stitcher_;
  long lastTickRow_;
  std::vector<float> in_, out_;
};

}  // namespace deepcw
