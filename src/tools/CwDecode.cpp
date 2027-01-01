// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Adrian Scripcă (YO6SSW)

// xlog2-cwdecode — run a WAV file through the CW skimmer and print what it
// copied. A headless, repeatable harness for the decoder: the same CwSkimmer
// the GUI uses, fed from a file instead of the rig-audio stream, as fast as it
// will go. Use it to compare the two decoders on the same recording, or to
// check that a change to the skimmer did not alter its output.
//
//   xlog2-cwdecode [--decoder classic|deepcw] [--model model_narrow.onnx]
//                  [--scp master.scp] [--gate dB] [--min-snr dB] file.wav
//   xlog2-cwdecode --fetch-model
//
// --fetch-model fetches the latest upstream DeepCW model into
// $XDG_DATA_HOME/xlog2/deepcw, where this tool and the GUIs prefer it to the
// shipped one — the same thing the skimmer panel's "Update model" button does.
//
// The WAV must be 16-bit PCM (mono or stereo) at a rate the skimmer accepts
// (8000 Hz, or a multiple of 12000 Hz), e.g.
//   ffmpeg -i in.wav -ac 1 -ar 8000 -sample_fmt s16 out.wav

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "CwSkimmer.h"
#include "DeepCwModelFetcher.h"
#include "IUiDispatcher.h"

namespace {

// No UI thread: run each posted closure inline on the skimmer's worker. The
// callbacks below only touch state guarded by a mutex.
class InlineDispatcher : public IUiDispatcher {
 public:
  void post(std::function<void()> fn) override { fn(); }
};

struct Wav {
  int sampleRate = 0;
  int channels = 0;
  std::vector<std::int16_t> samples;  // interleaved
};

std::uint32_t le32(const unsigned char* p) {
  return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
std::uint16_t le16(const unsigned char* p) {
  return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

bool readWav(const std::string& path, Wav& out, std::string& err) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    err = "cannot open file";
    return false;
  }
  std::vector<unsigned char> d((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
  if (d.size() < 12 || std::memcmp(d.data(), "RIFF", 4) != 0 ||
      std::memcmp(d.data() + 8, "WAVE", 4) != 0) {
    err = "not a RIFF/WAVE file";
    return false;
  }
  int format = 0, bits = 0;
  for (std::size_t p = 12; p + 8 <= d.size();) {
    const std::uint32_t len = le32(&d[p + 4]);
    const std::size_t body = p + 8;
    const std::size_t avail = std::min<std::size_t>(len, d.size() - body);
    if (std::memcmp(&d[p], "fmt ", 4) == 0 && avail >= 16) {
      format = le16(&d[body]);
      out.channels = le16(&d[body + 2]);
      out.sampleRate = static_cast<int>(le32(&d[body + 4]));
      bits = le16(&d[body + 14]);
    } else if (std::memcmp(&d[p], "data", 4) == 0) {
      if (format != 1 || bits != 16 || out.channels < 1) {
        err = "only 16-bit PCM WAV is supported";
        return false;
      }
      out.samples.resize(avail / 2);
      std::memcpy(out.samples.data(), &d[body], out.samples.size() * 2);
      return true;
    }
    p = body + len + (len & 1);
  }
  err = "no data chunk";
  return false;
}

struct Row {
  double hz = 0;
  int wpm = 0;
  std::string text, call;
  bool removed = false;
};

int usage() {
  std::cerr << "usage: xlog2-cwdecode [--decoder classic|deepcw] "
               "[--model FILE.onnx] [--scp FILE] [--gate dB] [--min-snr dB] "
               "file.wav\n"
               "       xlog2-cwdecode --fetch-model\n";
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  std::string wavPath, scp, model, decoder = "classic";
  float gate = 0, minSnr = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    if (a == "--decoder" || a == "--model" || a == "--scp" || a == "--gate" ||
        a == "--min-snr") {
      const char* v = next();
      if (!v) return usage();
      if (a == "--decoder") decoder = v;
      else if (a == "--model") model = v;
      else if (a == "--scp") scp = v;
      else if (a == "--gate") gate = static_cast<float>(std::atof(v));
      else minSnr = static_cast<float>(std::atof(v));
    } else if (a == "--fetch-model") {
      const std::string dir = deepcw::userModelDir();
      const deepcw::FetchResult r = deepcw::fetchLatestModel(dir);
      if (!r.ok) {
        std::cerr << "xlog2-cwdecode: " << r.error << "\n";
        return 1;
      }
      const std::string at =
          r.commit.empty() ? "" : " (upstream " + r.commit.substr(0, 7) + ")";
      if (r.updated)
        std::cout << "DeepCW model updated" << at << ", installed in " << dir
                  << "\n";
      else
        std::cout << "DeepCW model is already the latest" << at << "\n";
      return 0;
    } else if (!a.empty() && a[0] == '-') {
      return usage();
    } else {
      wavPath = a;
    }
  }
  if (wavPath.empty() || (decoder != "classic" && decoder != "deepcw"))
    return usage();

  Wav wav;
  std::string err;
  if (!readWav(wavPath, wav, err)) {
    std::cerr << "xlog2-cwdecode: " << wavPath << ": " << err << "\n";
    return 1;
  }

  InlineDispatcher disp;
  CwSkimmer skimmer(disp);
  std::mutex mu;
  std::map<int, Row> rows;      // live channels by id
  std::vector<Row> closed;      // channels the skimmer dropped
  skimmer.onChannel = [&](int id, double hz, int wpm, const std::string& text,
                          const std::string& call) {
    std::lock_guard<std::mutex> lk(mu);
    Row& r = rows[id];
    r.hz = hz;
    r.wpm = wpm;
    r.text = text;
    r.call = call;
  };
  skimmer.onChannelRemoved = [&](int id) {
    std::lock_guard<std::mutex> lk(mu);
    if (auto it = rows.find(id); it != rows.end()) {
      closed.push_back(it->second);
      rows.erase(it);
    }
  };

  if (!scp.empty() && skimmer.loadCallsignDb(scp) == 0)
    std::cerr << "xlog2-cwdecode: no callsigns loaded from " << scp << "\n";
  skimmer.setGate(gate);
  skimmer.setMinSnr(minSnr);
  if (decoder == "deepcw") {
    std::string why;
    if (!(model.empty() ? skimmer.loadDefaultDeepCwModel(&why)
                        : skimmer.loadDeepCwModel(model, &why))) {
      std::cerr << "xlog2-cwdecode: DeepCW unavailable: " << why << "\n";
      return 1;
    }
    skimmer.setDecoder(SkimmerDecoder::DeepCw);
  }

  SkimmerConfig cfg;
  cfg.sampleRate = wav.sampleRate;
  cfg.channels = wav.channels;
  skimmer.start(cfg);

  // Feed in 20 ms blocks (the stream's datagram size), letting the worker
  // catch up every half second so nothing is dropped from its bounded queue.
  // A few seconds of trailing silence flush the last characters.
  const int block = wav.sampleRate / 50;
  const std::size_t frames = wav.samples.size() / wav.channels;
  int sinceDrain = 0;
  for (std::size_t f = 0; f < frames; f += block) {
    const int n = static_cast<int>(std::min<std::size_t>(block, frames - f));
    skimmer.pushPcm(&wav.samples[f * wav.channels], n, wav.channels,
                    wav.sampleRate);
    if (++sinceDrain >= 25) {
      skimmer.drain();
      sinceDrain = 0;
    }
  }
  const std::vector<std::int16_t> silence(
      static_cast<std::size_t>(block) * wav.channels, 0);
  for (int i = 0; i < 50 * 5; ++i) {
    skimmer.pushPcm(silence.data(), block, wav.channels, wav.sampleRate);
    if (i % 25 == 24) skimmer.drain();
  }
  skimmer.drain();
  skimmer.stop();

  std::vector<Row> all = closed;
  for (auto& [id, r] : rows) all.push_back(r);
  std::sort(all.begin(), all.end(),
            [](const Row& a, const Row& b) { return a.hz < b.hz; });
  for (const Row& r : all)
    std::printf("%7.1f Hz  %2d wpm  %-10s  %s\n", r.hz, r.wpm,
                r.call.empty() ? "-" : r.call.c_str(), r.text.c_str());
  if (all.empty()) std::printf("(nothing decoded)\n");
  return 0;
}
