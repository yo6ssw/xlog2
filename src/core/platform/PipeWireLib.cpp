// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025 Adrian Scripcă (YO6SSW)

#include "PipeWireLib.h"

#include <dlfcn.h>

#include <mutex>

namespace pwlib {
namespace {

Api gApi{};
const Api* gLoaded = nullptr;
std::string gError;

template <typename Fn>
bool resolve(void* handle, const char* name, Fn& out) {
  out = reinterpret_cast<Fn>(dlsym(handle, name));
  if (out == nullptr) {
    gError = std::string("PipeWire library lacks ") + name;
    return false;
  }
  return true;
}

void loadOnce() {
  void* h = dlopen("libpipewire-0.3.so.0", RTLD_NOW | RTLD_LOCAL);
  if (h == nullptr) {
    const char* e = dlerror();
    gError = std::string("PipeWire not available (") +
             (e ? e : "libpipewire-0.3.so.0 not found") + ")";
    return;
  }
  Api a{};
  const bool ok = resolve(h, "pw_init", a.init) &&
                  resolve(h, "pw_thread_loop_new", a.thread_loop_new) &&
                  resolve(h, "pw_thread_loop_destroy", a.thread_loop_destroy) &&
                  resolve(h, "pw_thread_loop_start", a.thread_loop_start) &&
                  resolve(h, "pw_thread_loop_stop", a.thread_loop_stop) &&
                  resolve(h, "pw_thread_loop_get_loop",
                          a.thread_loop_get_loop) &&
                  resolve(h, "pw_properties_new", a.properties_new) &&
                  resolve(h, "pw_properties_set", a.properties_set) &&
                  resolve(h, "pw_stream_new_simple", a.stream_new_simple) &&
                  resolve(h, "pw_stream_connect", a.stream_connect) &&
                  resolve(h, "pw_stream_destroy", a.stream_destroy) &&
                  resolve(h, "pw_stream_dequeue_buffer",
                          a.stream_dequeue_buffer) &&
                  resolve(h, "pw_stream_queue_buffer", a.stream_queue_buffer);
  if (!ok) {
    dlclose(h);
    return;
  }
  // The handle is deliberately never closed: PipeWire keeps threads and
  // module state alive for the life of the process.
  a.init(nullptr, nullptr);
  gApi = a;
  gLoaded = &gApi;
}

}  // namespace

const Api* load(std::string* err) {
  static std::once_flag once;
  std::call_once(once, loadOnce);
  if (gLoaded == nullptr && err != nullptr) *err = gError;
  return gLoaded;
}

}  // namespace pwlib
