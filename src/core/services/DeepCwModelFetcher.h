// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2027 Adrian Scripcă (YO6SSW)

#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "IUiDispatcher.h"

// Fetches the latest DeepCW model from upstream. xlog2 ships a known-good copy
// of the model (data/deepcw, installed by xlog2-data); this lets the operator
// pick up a newer one e04 has published
// (https://github.com/e04/deepcw-engine, MIT) without waiting for an xlog2
// release, from the skimmer panel's "Update model" button. It is installed in
// the per-user data directory — the first place geo::dataFilePaths() looks, so
// it takes precedence over the shipped copy.
//
// "Latest" means the tip of upstream's default branch, so there is no checksum
// to pin. Instead a downloaded model is only installed once it has actually
// loaded: Model::load checks its metadata against the feature extractor and
// builds the ONNX Runtime session. A model this build can't use is discarded
// and whatever was in use before stays in use.
namespace deepcw {

// Where a fetched model is installed: $XDG_DATA_HOME/xlog2/deepcw (or
// ~/.local/share/xlog2/deepcw).
std::string userModelDir();

struct FetchResult {
  bool ok = false;       // false: see `error`; nothing was changed
  bool updated = false;  // a new model was installed (false: already current)
  std::string commit;    // upstream commit the files came from ("" if unknown)
  std::string error;
};

// Blocking: fetch the model, its metadata and its licence from upstream's
// default branch. If they are the same as the model already in use nothing is
// written; otherwise they are staged, test-loaded, and only then moved into
// `dir` (created if needed; the .onnx last, so a partial install is never
// loadable). Setting *abort cancels a transfer in progress. Needs a build with
// ONNX Runtime (the test load fails without it).
FetchResult fetchLatestModel(const std::string& dir,
                             const std::atomic<bool>* abort = nullptr);

// fetchLatestModel on a worker thread, with the result delivered to the UI
// thread (same shape as LotwClient).
class ModelFetcher {
 public:
  std::function<void(const FetchResult&)> onDone;  // UI thread

  explicit ModelFetcher(IUiDispatcher& ui);
  ~ModelFetcher();  // cancels a download in progress
  ModelFetcher(const ModelFetcher&) = delete;
  ModelFetcher& operator=(const ModelFetcher&) = delete;

  bool isBusy() const { return busy_.load(); }

  // Start a fetch into userModelDir(). Returns false if one is running.
  bool start();

 private:
  IUiDispatcher& ui_;
  std::thread thread_;
  std::atomic<bool> busy_{false};
  std::atomic<bool> abort_{false};
  // Liveness token for the posted result (see RigController).
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace deepcw
