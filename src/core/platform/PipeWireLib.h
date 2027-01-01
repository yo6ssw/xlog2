// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025 Adrian Scripcă (YO6SSW)

#pragma once

// Runtime-loaded PipeWire client library.
//
// xlog2 does not link libpipewire: it dlopen()s the host's
// libpipewire-0.3.so.0 the first time audio is needed. Audio (rig-audio
// playback and the paddle sidetone) is optional, so a machine without PipeWire
// must still start the logger — and the AppImage can't bundle libpipewire
// (it's on the AppImage excludelist because the client library loads the
// host's own PipeWire modules, so a bundled copy would mismatch the host
// daemon). The headers are still used at build time for the types, macros
// and the header-only SPA pod builders.

#include <pipewire/pipewire.h>

#include <string>

namespace pwlib {

struct Api {
  decltype(&::pw_init) init;
  decltype(&::pw_thread_loop_new) thread_loop_new;
  decltype(&::pw_thread_loop_destroy) thread_loop_destroy;
  decltype(&::pw_thread_loop_start) thread_loop_start;
  decltype(&::pw_thread_loop_stop) thread_loop_stop;
  decltype(&::pw_thread_loop_get_loop) thread_loop_get_loop;
  decltype(&::pw_properties_new) properties_new;
  decltype(&::pw_properties_set) properties_set;
  decltype(&::pw_stream_new_simple) stream_new_simple;
  decltype(&::pw_stream_connect) stream_connect;
  decltype(&::pw_stream_destroy) stream_destroy;
  decltype(&::pw_stream_dequeue_buffer) stream_dequeue_buffer;
  decltype(&::pw_stream_queue_buffer) stream_queue_buffer;
};

// Loads the library and resolves every symbol once (thread-safe), then calls
// pw_init(). Returns nullptr when PipeWire isn't available, with the reason in
// `err` (if given). The result is cached: later calls are cheap.
const Api* load(std::string* err = nullptr);

}  // namespace pwlib
