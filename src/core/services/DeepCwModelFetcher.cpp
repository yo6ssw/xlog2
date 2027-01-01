// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2027 Adrian Scripcă (YO6SSW)

#include "DeepCwModelFetcher.h"

#include <curl/curl.h>

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <system_error>

#include "DeepCwDecoder.h"
#include "Geo.h"

namespace deepcw {
namespace {

// Upstream's default branch is resolved to a commit first, so the three files
// are guaranteed to come from the same revision.
constexpr const char* kCommitUrl =
    "https://api.github.com/repos/e04/deepcw-engine/commits/HEAD";
constexpr const char* kRawUrl =
    "https://raw.githubusercontent.com/e04/deepcw-engine/";

constexpr const char* kLicence = "LICENSE";
constexpr const char* kMeta = "model_narrow.onnx.json";
constexpr const char* kOnnx = "model_narrow.onnx";
// Installed in this order: the .onnx last, so the model only becomes loadable
// once its metadata is already beside it.
constexpr const char* kFiles[] = {kLicence, kMeta, kOnnx};

// Far above the real sizes (the model is 1.2 MB); stops a runaway response.
constexpr std::size_t kMaxBytes = 16u * 1024 * 1024;

std::once_flag g_curlInit;

struct Sink {
  std::string body;
  bool tooBig = false;
};

size_t writeCb(char* ptr, size_t size, size_t nmemb, void* userdata) {
  auto* s = static_cast<Sink*>(userdata);
  const size_t n = size * nmemb;
  if (s->body.size() + n > kMaxBytes) {
    s->tooBig = true;
    return 0;  // aborts the transfer
  }
  s->body.append(ptr, n);
  return n;
}

int progressCb(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  const auto* abort = static_cast<const std::atomic<bool>*>(userdata);
  return abort && abort->load() ? 1 : 0;
}

bool download(const std::string& url, const std::atomic<bool>* abort,
              std::string& body, std::string& err,
              const char* header = nullptr) {
  CURL* curl = curl_easy_init();
  if (!curl) {
    err = "failed to initialise libcurl";
    return false;
  }
  Sink sink;
  curl_slist* headers = header ? curl_slist_append(nullptr, header) : nullptr;
  if (headers) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &writeCb);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "xlog2/" XLOG_VERSION);
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
  curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 180L);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &progressCb);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, abort);
  const CURLcode rc = curl_easy_perform(curl);
  long status = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
  curl_easy_cleanup(curl);
  curl_slist_free_all(headers);

  if (rc == CURLE_OK) {
    body = std::move(sink.body);
    return true;
  }
  if (abort && abort->load())
    err = "cancelled";
  else if (sink.tooBig)
    err = "response is larger than expected";
  else if (rc == CURLE_HTTP_RETURNED_ERROR)
    err = "HTTP " + std::to_string(status);
  else
    err = curl_easy_strerror(rc);
  return false;
}

}  // namespace

std::string userModelDir() {
  std::string base;
  if (const char* v = std::getenv("XDG_DATA_HOME"); v && *v) {
    base = v;
  } else {
    const char* home = std::getenv("HOME");
    base = std::string(home ? home : "") + "/.local/share";
  }
  return base + "/xlog2/deepcw";
}

namespace {

bool readFile(const std::string& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  out.assign(std::istreambuf_iterator<char>(in), {});
  return true;
}

bool writeFile(const std::filesystem::path& path, const std::string& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  out.close();
  return static_cast<bool>(out);
}

bool isCommitId(const std::string& s) {
  return s.size() == 40 &&
         s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

}  // namespace

FetchResult fetchLatestModel(const std::string& dir,
                             const std::atomic<bool>* abort) {
  FetchResult res;
  auto fail = [&res](const std::string& why) {
    res.error = why;
    return res;
  };
  std::call_once(g_curlInit, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });

  // Pin the branch tip to a commit. If the API can't be reached (it is
  // rate-limited) fall back to the moving ref; the test load below still
  // catches a model/metadata pair that doesn't fit together.
  std::string ref = "HEAD";
  {
    std::string body, why;
    if (download(kCommitUrl, abort, body, why,
                 "Accept: application/vnd.github.sha")) {
      while (!body.empty() && std::isspace(static_cast<unsigned char>(body.back())))
        body.pop_back();
      if (isCommitId(body)) ref = res.commit = body;
    } else if (abort && abort->load()) {
      return fail(why);
    }
  }

  std::string bodies[std::size(kFiles)];
  for (std::size_t i = 0; i < std::size(kFiles); ++i) {
    std::string why;
    if (!download(std::string(kRawUrl) + ref + "/" + kFiles[i], abort,
                  bodies[i], why))
      return fail(std::string("downloading ") + kFiles[i] + ": " + why);
  }

  // Same as the model already in use (shipped or fetched earlier)? Then there
  // is nothing to install.
  if (const std::string cur = geo::dataFilePath(std::string("deepcw/") + kOnnx);
      !cur.empty()) {
    std::string curOnnx, curMeta;
    if (readFile(cur, curOnnx) && readFile(cur + ".json", curMeta) &&
        curOnnx == bodies[2] && curMeta == bodies[1]) {
      res.ok = true;
      return res;
    }
  }

  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path stage = fs::path(dir) / ".staging";
  fs::remove_all(stage, ec);
  fs::create_directories(stage, ec);
  if (ec) return fail("cannot create " + stage.string() + ": " + ec.message());
  struct Cleanup {
    fs::path p;
    ~Cleanup() {
      std::error_code e;
      fs::remove_all(p, e);
    }
  } cleanup{stage};

  for (std::size_t i = 0; i < std::size(kFiles); ++i)
    if (!writeFile(stage / kFiles[i], bodies[i]))
      return fail("cannot write " + (stage / kFiles[i]).string());

  // Only install a model this build can really run.
  {
    std::string why;
    if (!Model::load((stage / kOnnx).string(), &why))
      return fail("the latest upstream model" +
                  (res.commit.empty() ? std::string()
                                      : " (" + res.commit.substr(0, 7) + ")") +
                  " cannot be used by this build: " + why);
  }

  for (const char* name : kFiles) {
    fs::rename(stage / name, fs::path(dir) / name, ec);  // atomic replace
    if (ec)
      return fail("cannot install " + (fs::path(dir) / name).string() + ": " +
                  ec.message());
  }
  // Provenance, for the curious; nothing reads it back.
  writeFile(fs::path(dir) / "VERSION",
            (res.commit.empty() ? std::string("unknown") : res.commit) + "\n");
  res.ok = res.updated = true;
  return res;
}

ModelFetcher::ModelFetcher(IUiDispatcher& ui) : ui_(ui) {}

ModelFetcher::~ModelFetcher() {
  abort_.store(true);
  if (thread_.joinable()) thread_.join();
}

bool ModelFetcher::start() {
  if (busy_.exchange(true)) return false;
  if (thread_.joinable()) thread_.join();
  thread_ = std::thread([this] {
    const FetchResult res = fetchLatestModel(userModelDir(), &abort_);
    std::weak_ptr<bool> alive = alive_;
    ui_.post([this, alive, res] {
      if (alive.expired()) return;
      busy_.store(false);
      if (onDone) onDone(res);
    });
  });
  return true;
}

}  // namespace deepcw
