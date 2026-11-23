// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Adrian Scripcă (YO6SSW)
//
// The Stitcher (and the feature normalisation) are a C++ port of the reference
// decoder in e04's deepcw-engine (examples/python/decode_morse.py):
//   Copyright (c) 2026 e04 — MIT License, see THIRD_PARTY.md.

#include "DeepCwDecoder.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>

#ifdef XLOG_HAVE_DEEPCW
#include <fcntl.h>
#include <unistd.h>

#include <onnxruntime_cxx_api.h>
#endif

namespace deepcw {

namespace {

// --- reference decoder constants (decode_morse.py) -------------------------
constexpr double kNoiseQuantile = 0.9;
constexpr float kNoiseMinRelToPeak = 1e-3f;
constexpr float kNoiseMin = 1e-5f;
constexpr double kMaxSegmentSeconds = 12.0;
constexpr double kMinPendingSeconds = 2.0;
constexpr double kLeftContextSeconds = 4.0;
constexpr double kFreezeGuardSeconds = 2.0;
constexpr double kLeftRampSeconds = 2.0;
constexpr double kRightRampSeconds = 1.0;
constexpr int kWordBoundaryBlankHops = 134;
constexpr float kMinViewWeight = 1e-3f;
constexpr float kUncoveredLogProb = -30.0f;

// --- ours -------------------------------------------------------------------
constexpr int kTickRows = 67;        // ~1 s of feature rows between model runs
constexpr long kHistoryRows = 900;   // feature rows kept (12 s window + slack)
constexpr long kStaleRows = 400;     // a gap this long restarts the stitcher
constexpr float kConfidentProb = 0.9f;

double smoothstep(double v) {
  const double t = std::clamp(v, 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

void logSoftmax(float* row, int n) {
  float peak = row[0];
  for (int i = 1; i < n; ++i) peak = std::max(peak, row[i]);
  double sum = 0.0;
  for (int i = 0; i < n; ++i) sum += std::exp(static_cast<double>(row[i] - peak));
  const float lse = peak + static_cast<float>(std::log(sum));
  for (int i = 0; i < n; ++i) row[i] -= lse;
}

long ceilDiv(long a, long b) {  // b > 0
  return a >= 0 ? (a + b - 1) / b : -((-a) / b);
}

#ifdef XLOG_HAVE_DEEPCW
// --- a just-enough reader for the flat metadata JSON ------------------------
std::size_t valuePos(const std::string& j, const std::string& key) {
  const std::size_t k = j.find("\"" + key + "\"");
  if (k == std::string::npos) return k;
  const std::size_t c = j.find(':', k + key.size() + 2);
  return c == std::string::npos ? c : j.find_first_not_of(" \t\r\n", c + 1);
}

bool jsonNumber(const std::string& j, const std::string& key, double& out) {
  const std::size_t p = valuePos(j, key);
  if (p == std::string::npos) return false;
  char* end = nullptr;
  out = std::strtod(j.c_str() + p, &end);
  return end != j.c_str() + p;
}

// Parse a JSON string starting at the opening quote; returns the index after
// the closing quote (npos on error).
std::size_t jsonStringAt(const std::string& j, std::size_t p, std::string& out) {
  out.clear();
  if (p >= j.size() || j[p] != '"') return std::string::npos;
  for (++p; p < j.size(); ++p) {
    if (j[p] == '"') return p + 1;
    if (j[p] == '\\' && p + 1 < j.size()) ++p;
    out.push_back(j[p]);
  }
  return std::string::npos;
}

bool jsonString(const std::string& j, const std::string& key, std::string& out) {
  const std::size_t p = valuePos(j, key);
  return p != std::string::npos && jsonStringAt(j, p, out) != std::string::npos;
}

bool jsonChars(const std::string& j, std::vector<char>& out) {
  std::size_t p = valuePos(j, "chars");
  if (p == std::string::npos || j[p] != '[') return false;
  for (++p; p < j.size();) {
    p = j.find_first_not_of(" \t\r\n,", p);
    if (p == std::string::npos) return false;
    if (j[p] == ']') return !out.empty();
    std::string s;
    p = jsonStringAt(j, p, s);
    if (p == std::string::npos || s.size() != 1) return false;
    out.push_back(s[0]);
  }
  return false;
}
#endif

#ifdef XLOG_HAVE_DEEPCW
// Silences stderr for its lifetime. Debian/Ubuntu's ONNX Runtime (built against
// the system libonnx) registers every ONNX operator schema a second time when
// the first session is created and libonnx reports each one on stderr —
// ~600 harmless "Schema error: ... already registered" lines. Real failures
// still reach us as exceptions, so nothing of value is lost.
class QuietStderr {
 public:
  QuietStderr() {
    std::fflush(stderr);
    saved_ = ::dup(STDERR_FILENO);
    const int null = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (saved_ >= 0 && null >= 0) ::dup2(null, STDERR_FILENO);
    if (null >= 0) ::close(null);
  }
  ~QuietStderr() {
    if (saved_ < 0) return;
    std::fflush(stderr);
    ::dup2(saved_, STDERR_FILENO);
    ::close(saved_);
  }

 private:
  int saved_ = -1;
};
#endif

void fail(std::string* err, const std::string& why) {
  if (err) *err = why;
}

}  // namespace

// ---------------------------------------------------------------------------
// Model
// ---------------------------------------------------------------------------

#ifdef XLOG_HAVE_DEEPCW

struct Model::Impl {
  std::unique_ptr<Ort::Session> session;
  std::string inName, outName;
};

bool Model::compiledIn() { return true; }

std::shared_ptr<const Model> Model::load(const std::string& onnxPath,
                                         std::string* err) {
  if (onnxPath.empty()) {
    fail(err, "model file not found");
    return nullptr;
  }
  std::ifstream mf(onnxPath + ".json");
  if (!mf) {
    fail(err, "cannot read " + onnxPath + ".json");
    return nullptr;
  }
  std::stringstream ss;
  ss << mf.rdbuf();
  const std::string j = ss.str();

  std::shared_ptr<Model> m(new Model());
  m->impl_ = std::make_unique<Impl>();
  double rate = 0, fft = 0, win = 0, hop = 0, stride = 0, bins = 0, lo = 0,
         hi = 0, blank = 0, classes = 0, q = 0;
  std::string norm;
  const bool parsed =
      jsonChars(j, m->chars_) && jsonNumber(j, "sample_rate", rate) &&
      jsonNumber(j, "fft_length", fft) && jsonNumber(j, "win_length", win) &&
      jsonNumber(j, "hop_length", hop) &&
      jsonNumber(j, "output_time_stride", stride) &&
      jsonNumber(j, "spectrogram_frequency_bins", bins) &&
      jsonNumber(j, "spectrogram_min_freq_hz", lo) &&
      jsonNumber(j, "spectrogram_max_freq_hz", hi) &&
      jsonNumber(j, "blank_index", blank) &&
      jsonNumber(j, "num_classes", classes) &&
      jsonNumber(j, "noise_level_quantile", q) &&
      jsonString(j, "normalization", norm) &&
      jsonString(j, "onnx_input_name", m->impl_->inName) &&
      jsonString(j, "onnx_output_name", m->impl_->outName);
  if (!parsed) {
    fail(err, "unreadable model metadata");
    return nullptr;
  }
  // Features hard-codes this geometry (80 ms Hann, 15 ms hop, three 12.5 Hz
  // bins around the carrier); a model trained on anything else would be fed
  // the wrong thing, so refuse it rather than decode garbage.
  const double binHz = rate / fft;
  const bool fits =
      rate == kModelRate && fft == 256 && win == 256 && hop == kModelHop &&
      stride == kOutStride && bins == kBins && binHz == 12.5 &&
      std::abs((lo + hi) / 2.0 - 800.0) < 1e-6 && hi - lo == 2 * binHz &&
      q == kNoiseQuantile && norm == "noise_q90_log1p" &&
      classes == static_cast<double>(m->chars_.size()) + 1 && blank >= 0 &&
      blank < classes;
  if (!fits) {
    fail(err, "model is not the DeepCW narrow-band model this build supports");
    return nullptr;
  }
  m->classes_ = static_cast<int>(classes);
  m->blank_ = static_cast<int>(blank);
  for (std::size_t i = 0; i < m->chars_.size(); ++i)
    if (m->chars_[i] == ' ') m->space_ = static_cast<int>(i);

  try {
    static Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "xlog2-deepcw");
    Ort::SessionOptions so;
    // One thread: the model is tiny (a few ms per window) and the skimmer
    // worker calls it inline; a thread pool would only add wake-up latency.
    so.SetIntraOpNumThreads(1);
    so.SetInterOpNumThreads(1);
    so.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    QuietStderr quiet;
    m->impl_->session =
        std::make_unique<Ort::Session>(env, onnxPath.c_str(), so);
  } catch (const std::exception& e) {
    fail(err, std::string("cannot load model: ") + e.what());
    return nullptr;
  }
  return m;
}

bool Model::run(const std::vector<float>& feats, int frames,
                std::vector<float>& out, int& outFrames) const {
  outFrames = 0;
  if (frames <= 0 || feats.size() < static_cast<std::size_t>(frames) * kBins)
    return false;
  try {
    const Ort::MemoryInfo mem =
        Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const std::array<std::int64_t, 4> shape{1, 1, frames, kBins};
    Ort::Value in = Ort::Value::CreateTensor<float>(
        mem, const_cast<float*>(feats.data()),
        static_cast<std::size_t>(frames) * kBins, shape.data(), shape.size());
    const char* inNames[] = {impl_->inName.c_str()};
    const char* outNames[] = {impl_->outName.c_str()};
    auto res = impl_->session->Run(Ort::RunOptions{nullptr}, inNames, &in, 1,
                                   outNames, 1);
    const auto dims = res[0].GetTensorTypeAndShapeInfo().GetShape();
    if (dims.size() != 3 || dims[0] != 1 || dims[2] != classes_) return false;
    outFrames = static_cast<int>(dims[1]);
    const float* p = res[0].GetTensorData<float>();
    out.assign(p, p + static_cast<std::size_t>(outFrames) * classes_);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

#else  // built without ONNX Runtime: the model never loads

struct Model::Impl {};
bool Model::compiledIn() { return false; }
std::shared_ptr<const Model> Model::load(const std::string&, std::string* err) {
  fail(err, "this build has no ONNX Runtime support");
  return nullptr;
}
bool Model::run(const std::vector<float>&, int, std::vector<float>&,
                int& outFrames) const {
  outFrames = 0;
  return false;
}

#endif

Model::~Model() = default;

// ---------------------------------------------------------------------------
// Features
// ---------------------------------------------------------------------------

Features::Features(int rate, double carrierHz) : decim_(rate / 200) {
  const double omega = -2.0 * M_PI * carrierHz / rate;
  rotRe_ = std::cos(omega);
  rotIm_ = std::sin(omega);
  // Decimating low-pass (Hann-windowed sinc): flat to ~40 Hz, which covers the
  // three bins and the window's main lobe, and down by 160 Hz — the first
  // frequency that would fold back onto 40 Hz at the 200 Hz output rate.
  const int n = static_cast<int>(3.3 * rate / 120.0) | 1;
  const double fc = 100.0 / rate;
  const double mid = (n - 1) / 2.0;
  taps_.resize(n);
  double sum = 0.0;
  for (int i = 0; i < n; ++i) {
    const double t = i - mid;
    const double sinc =
        t == 0.0 ? 2.0 * fc : std::sin(2.0 * M_PI * fc * t) / (M_PI * t);
    const double w = 0.5 - 0.5 * std::cos(2.0 * M_PI * i / (n - 1));
    taps_[i] = static_cast<float>(sinc * w);
    sum += taps_[i];
  }
  for (float& v : taps_) v /= static_cast<float>(sum);
  hist_.assign(n, {0.0f, 0.0f});
}

void Features::push(const float* x, std::size_t count) {
  // Hann window and the -1/0/+1 bin phasors of the 16-point DFT.
  static const struct Basis {
    std::array<std::array<std::complex<float>, 16>, kBins> b;
    Basis() {
      for (int k = 0; k < kBins; ++k)
        for (int m = 0; m < 16; ++m) {
          const double w = 0.5 - 0.5 * std::cos(2.0 * M_PI * m / 16.0);
          const double ph = -2.0 * M_PI * (k - 1) * m / 16.0;
          // x16 puts the magnitudes on the reference path's absolute scale
          // (it only matters for the normalisation's tiny absolute floor).
          b[k][m] = {static_cast<float>(16.0 * w * std::cos(ph)),
                     static_cast<float>(16.0 * w * std::sin(ph))};
        }
    }
  } basis;

  const std::size_t n = taps_.size();
  for (std::size_t s = 0; s < count; ++s) {
    hist_[histPos_] = {static_cast<float>(x[s] * loRe_),
                       static_cast<float>(x[s] * loIm_)};
    histPos_ = histPos_ + 1 == n ? 0 : histPos_ + 1;
    const double nlo = loRe_ * rotRe_ - loIm_ * rotIm_;
    loIm_ = loRe_ * rotIm_ + loIm_ * rotRe_;
    loRe_ = nlo;
    if (++phase_ < decim_) continue;
    phase_ = 0;
    const double lm = std::sqrt(loRe_ * loRe_ + loIm_ * loIm_);
    loRe_ /= lm;  // keep the phasor unit-length
    loIm_ /= lm;

    // One 200 Hz baseband sample: the FIR over the last n mixed samples
    // (oldest at histPos_).
    std::complex<float> acc{0.0f, 0.0f};
    std::size_t t = 0;
    for (std::size_t i = histPos_; i < n; ++i) acc += taps_[t++] * hist_[i];
    for (std::size_t i = 0; i < histPos_; ++i) acc += taps_[t++] * hist_[i];
    bb_[bbCount_ % 16] = acc;
    ++bbCount_;

    // Row i is centred on baseband sample 3i: it spans [3i-8, 3i+8), so it is
    // complete once sample 3i+7 is in (samples before the start are zero).
    if (bbCount_ < 8 || (bbCount_ - 8) % 3 != 0) continue;
    std::array<float, kBins> row{};
    for (int k = 0; k < kBins; ++k) {
      std::complex<float> v{0.0f, 0.0f};
      for (int m = 0; m < 16; ++m) {
        const long idx = bbCount_ - 16 + m;
        if (idx >= 0) v += bb_[idx % 16] * basis.b[k][m];
      }
      row[k] = std::abs(v);
    }
    rows_.push_back(row);
    if (static_cast<long>(rows_.size()) > kHistoryRows) {
      rows_.pop_front();
      ++base_;
    }
  }
}

void Features::window(long r0, long r1, std::vector<float>& out) const {
  r0 = std::max(r0, base_);
  r1 = std::min(r1, rowEnd());
  out.clear();
  if (r1 <= r0) return;
  out.reserve(static_cast<std::size_t>(r1 - r0) * kBins);
  for (long r = r0; r < r1; ++r)
    for (float v : rows_[static_cast<std::size_t>(r - base_)]) out.push_back(v);

  // noise_q90_log1p: scale by the window's noise level — its 90th-percentile
  // magnitude, converted to the Rayleigh sigma — then compress.
  std::vector<float> sorted(out);
  const std::size_t qi = static_cast<std::size_t>(
      std::floor(kNoiseQuantile * static_cast<double>(sorted.size() - 1)));
  std::nth_element(sorted.begin(), sorted.begin() + qi, sorted.end());
  const float qv = sorted[qi];
  const float peak = *std::max_element(sorted.begin(), sorted.end());
  const float rayleigh =
      static_cast<float>(std::sqrt(-2.0 * std::log(1.0 - kNoiseQuantile)));
  const float noise =
      std::max({qv / rayleigh, peak * kNoiseMinRelToPeak, kNoiseMin});
  for (float& v : out) v = std::log1p(v / noise);
}

// ---------------------------------------------------------------------------
// Stitcher
// ---------------------------------------------------------------------------

Stitcher::Stitcher(const Model& m)
    : chars_(m.chars()),
      classes_(m.classes()),
      blank_(m.blank()),
      space_(m.space()) {
  const long hop = kModelHop * kOutStride;  // model-rate samples per out frame
  fps_ = static_cast<double>(kModelRate) / hop;
  maxSegmentSamples_ = static_cast<long>(kMaxSegmentSeconds * kModelRate);
  leftContextFrames_ = std::lround(kLeftContextSeconds * kModelRate / hop);
  freezeGuardFrames_ = std::lround(kFreezeGuardSeconds * kModelRate / hop);
  wordBoundaryFrames_ = ceilDiv(kWordBoundaryBlankHops, kOutStride);
}

void Stitcher::startAt(long frame) {
  rowBase_ = coveredEnd_ = frozenEnd_ = committedEnd_ = std::max(0L, frame);
  sums_.clear();
  weights_.clear();
}

long Stitcher::windowStartFrame(long endSample) const {
  const long hop = kModelHop * kOutStride;
  const long context = std::max(0L, frozenEnd_ - leftContextFrames_);
  return std::max(context, ceilDiv(endSample - maxSegmentSamples_, hop));
}

void Stitcher::ensureRows(long endFrame) {
  long missing = endFrame - rowBase_ - static_cast<long>(weights_.size());
  for (; missing > 0; --missing) {
    sums_.emplace_back(classes_, 0.0f);
    weights_.push_back(0.0f);
  }
}

void Stitcher::dropRowsBefore(long frame) {
  long drop = std::min(frame - rowBase_, static_cast<long>(weights_.size()));
  for (; drop > 0; --drop) {
    sums_.pop_front();
    weights_.pop_front();
    ++rowBase_;
  }
}

void Stitcher::addWindow(long startFrame, const float* logits, int frames) {
  if (frames <= 0) return;
  const long endFrame = startFrame + frames;
  ensureRows(endFrame);

  // Log-probabilities, with each character class dilated by one frame either
  // side (max over neighbours) so the same character landing a frame apart in
  // two overlapping windows still reinforces itself. Blank is left alone.
  std::vector<float> lp(logits, logits + static_cast<std::size_t>(frames) * classes_);
  for (int f = 0; f < frames; ++f) logSoftmax(&lp[static_cast<std::size_t>(f) * classes_], classes_);
  std::vector<float> dil(lp.size());
  for (int f = 0; f < frames; ++f) {
    float* d = &dil[static_cast<std::size_t>(f) * classes_];
    for (int c = 0; c < classes_; ++c) {
      float v = lp[static_cast<std::size_t>(f) * classes_ + c];
      if (c != blank_) {
        if (f > 0) v = std::max(v, lp[static_cast<std::size_t>(f - 1) * classes_ + c]);
        if (f + 1 < frames) v = std::max(v, lp[static_cast<std::size_t>(f + 1) * classes_ + c]);
      }
      d[c] = v;
    }
    logSoftmax(d, classes_);
  }

  // Blend into the running sums. Frames near a window edge saw less context,
  // so they count for less; frames already frozen are left as they are.
  for (long f = std::max(0L, frozenEnd_ - startFrame); f < frames; ++f) {
    const long row = startFrame + f - rowBase_;
    if (row < 0) continue;
    const double left = startFrame == 0 ? 1.0 : smoothstep(f / fps_ / kLeftRampSeconds);
    const double right = smoothstep((frames - 1 - f) / fps_ / kRightRampSeconds);
    const float w = std::max(kMinViewWeight, static_cast<float>(left * right));
    std::vector<float>& sum = sums_[static_cast<std::size_t>(row)];
    const float* d = &dil[static_cast<std::size_t>(f) * classes_];
    for (int c = 0; c < classes_; ++c) sum[c] += w * d[c];
    weights_[static_cast<std::size_t>(row)] += w;
  }
  coveredEnd_ = std::max(coveredEnd_, endFrame);
  frozenEnd_ = std::max(frozenEnd_, endFrame - freezeGuardFrames_);
}

void Stitcher::readScores(long start, long end, std::vector<float>& scores) const {
  const long frames = end - start;
  scores.assign(static_cast<std::size_t>(frames) * classes_, kUncoveredLogProb);
  for (long f = 0; f < frames; ++f) {
    float* s = &scores[static_cast<std::size_t>(f) * classes_];
    s[blank_] = 0.0f;
    const long row = start + f - rowBase_;
    if (row < 0 || row >= static_cast<long>(weights_.size())) continue;
    const float w = weights_[static_cast<std::size_t>(row)];
    if (w <= 0.0f) continue;
    const std::vector<float>& sum = sums_[static_cast<std::size_t>(row)];
    for (int c = 0; c < classes_; ++c) s[c] = sum[c] / w;
  }
}

// Greedy CTC over blended scores: best class per frame, a long enough blank
// run between two characters promoted to a word space, repeats collapsed.
void Stitcher::greedy(const std::vector<float>& scores, long frames,
                      std::vector<Span>& spans, std::vector<int>& argmax) const {
  argmax.resize(static_cast<std::size_t>(frames));
  for (long f = 0; f < frames; ++f) {
    const float* s = &scores[static_cast<std::size_t>(f) * classes_];
    argmax[f] = static_cast<int>(std::max_element(s, s + classes_) - s);
  }
  std::vector<int> idx(argmax);

  if (space_ >= 0) {
    int previous = prev_ == Prev::Char ? -2 : prev_ == Prev::Space ? space_ : -1;
    for (long f = 0; f < frames;) {
      if (idx[f] != blank_) {
        previous = idx[f++];
        continue;
      }
      const long runStart = f;
      while (f < frames && idx[f] == blank_) ++f;
      const int following = f < frames ? idx[f] : -1;
      const long runLength = f - runStart + (runStart == 0 ? blankFrames_ : 0);
      if (runLength >= wordBoundaryFrames_ && previous != -1 &&
          previous != space_ && following >= 0 && following != space_)
        std::fill(idx.begin() + runStart, idx.begin() + f, space_);
    }
  }

  spans.clear();
  int previousIndex = -1;
  bool active = false;
  for (long f = 0; f < frames; ++f) {
    const int i = idx[f];
    if (i == blank_) {
      previousIndex = -1;
      active = false;
      continue;
    }
    const float p = std::exp(scores[static_cast<std::size_t>(f) * classes_ + i]);
    if (i == previousIndex) {
      if (active) {
        spans.back().end = f;
        spans.back().prob = std::max(spans.back().prob, p);
      }
      continue;
    }
    previousIndex = i;
    if (i >= static_cast<int>(chars_.size())) {
      active = false;
      continue;
    }
    spans.push_back({chars_[i], f, f, p});
    active = true;
  }
}

void Stitcher::take(std::vector<Emitted>& committed, std::string& pending) {
  pending.clear();
  const long start = committedEnd_;
  const long frames = coveredEnd_ - start;
  if (frames <= 0) return;

  std::vector<float> scores;
  std::vector<Span> spans;
  std::vector<int> argmax;
  readScores(start, coveredEnd_, scores);
  greedy(scores, frames, spans, argmax);
  for (Span& s : spans) {
    s.start += start;
    s.end += start;
  }

  // Emit spans [from, to) as text: spaces collapse, a leading one only becomes
  // real if something was already emitted on this lane.
  auto emit = [&](std::size_t from, std::size_t to, bool leadingSpace,
                  std::vector<Emitted>* chars, std::string* text) {
    bool any = false, pendingSpace = false;
    for (std::size_t i = from; i < to; ++i) {
      const Span& s = spans[i];
      if (s.c == ' ') {
        if (any) pendingSpace = true;
        else leadingSpace = true;
        continue;
      }
      if ((!any && leadingSpace && emittedAny_) || pendingSpace) {
        if (chars) chars->push_back({' ', true});
        if (text) text->push_back(' ');
        pendingSpace = false;
      }
      any = true;
      if (chars) chars->push_back({s.c, s.prob >= kConfidentProb});
      if (text) text->push_back(s.c);
    }
    return any;
  };

  // Commit every character that ends safely before the frozen frontier.
  const bool startsWord = !hasCommitted_ || prev_ == Prev::Space;
  std::size_t count = 0;
  for (std::size_t i = 0; i < spans.size(); ++i) {
    if (spans[i].end + 1 >= frozenEnd_) break;
    if (spans[i].c != ' ') count = i + 1;
  }
  if (count > 0) {
    if (emit(0, count, startsWord, &committed, nullptr)) emittedAny_ = true;
    hasCommitted_ = true;
    committedEnd_ = spans[count - 1].end + 1;
    prev_ = Prev::Char;
    blankFrames_ = 0;
  }

  // Release the silence up to the next (uncommitted) character too, carrying
  // "was there a space / how long has it been blank" across the boundary.
  long nextStart = std::numeric_limits<long>::max();
  for (std::size_t i = count; i < spans.size(); ++i)
    if (spans[i].c != ' ') {
      nextStart = spans[i].start;
      break;
    }
  const long releaseEnd = std::min(frozenEnd_, nextStart) - 1;
  Prev prev = prev_;
  long blankFrames = blankFrames_;
  for (long f = committedEnd_; f < releaseEnd; ++f) {
    if (argmax[static_cast<std::size_t>(f - start)] == space_) {
      prev = Prev::Space;
      blankFrames = 0;
    } else {
      ++blankFrames;
    }
  }
  if (releaseEnd > committedEnd_) {
    prev_ = prev;
    blankFrames_ = blankFrames;
    committedEnd_ = releaseEnd;
  }
  dropRowsBefore(committedEnd_);

  std::size_t from = count;
  while (from < spans.size() && spans[from].end < committedEnd_) ++from;
  emit(from, spans.size(), !hasCommitted_ || prev_ == Prev::Space, nullptr,
       &pending);
}

// ---------------------------------------------------------------------------
// Lane
// ---------------------------------------------------------------------------

Lane::Lane(int rate, double carrierHz, int stagger)
    : feats_(rate, carrierHz), lastTickRow_(-(std::abs(stagger) % kTickRows)) {}

bool Lane::due() const { return feats_.rowEnd() - lastTickRow_ >= kTickRows; }

void Lane::reset() { stitcher_.reset(); }

bool Lane::tick(const std::shared_ptr<const Model>& model,
                std::vector<Emitted>& committed, std::string& pending) {
  if (!model) return false;
  const long rows = feats_.rowEnd();
  // A different model, or a long pause (the channel was gated off): the old
  // decode position is meaningless, so start over from the buffered audio.
  bool fresh = !stitcher_ || model != model_ || rows - lastTickRow_ > kStaleRows;
  lastTickRow_ = rows;
  const long endSample = (rows - 1) * kModelHop;
  if (endSample < static_cast<long>(kMinPendingSeconds * kModelRate))
    return false;
  if (fresh) {
    model_ = model;
    stitcher_ = std::make_unique<Stitcher>(*model);
    const long hop = kModelHop * kOutStride;
    stitcher_->startAt(ceilDiv(
        endSample - static_cast<long>(kMaxSegmentSeconds * kModelRate), hop));
  }
  // Output frame f covers feature rows 2f, 2f+1; never reach behind the
  // feature history.
  long startFrame = stitcher_->windowStartFrame(endSample);
  startFrame = std::max(startFrame, ceilDiv(feats_.rowBase(), kOutStride));
  const long r0 = startFrame * kOutStride;
  if (rows - r0 < 2) return false;
  feats_.window(r0, rows, in_);
  int outFrames = 0;
  if (!model->run(in_, static_cast<int>(rows - r0), out_, outFrames))
    return false;
  stitcher_->addWindow(startFrame, out_.data(), outFrames);
  stitcher_->take(committed, pending);
  return true;
}

}  // namespace deepcw
