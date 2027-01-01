// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2027 Adrian Scripcă (YO6SSW)

#pragma once

#include <string>
#include <vector>

#include "Qso.h"

// "Worked before": what the log already holds for the station in the entry
// form's call field, summarised for a one-glance strip under the form —
//
//   Worked 7× · last 2026-11-03 · first 2019-04-12 · Hans · 20m CW ×3  40m CW
//   15m SSB · LoTW ✓
//
// The summary is built here, toolkit-free, as a run of styled parts; a view
// only maps each part's kind to a colour and concatenates them.
struct WorkedBefore {
  enum class Kind {
    Plain,        // ordinary text, separators included
    Slot,         // a band/mode the station was worked on
    CurrentSlot,  // ... and it is the form's current band/mode (already have)
    NewSlot,      // "new on 20m CW": worked, but not on the current band/mode
    Confirmed,    // LoTW-confirmed marker
  };
  struct Part {
    std::string text;
    Kind kind = Kind::Plain;
  };

  int count = 0;            // previous QSOs with this station (0 = none)
  std::vector<Part> parts;  // empty when there is nothing to show

  // The most recent contacts, newest first (at most kRecent), one compact
  // line each: "2026-11-03 12:00 · 15m SSB · 59/57 · Hans, Wien · comment".
  static constexpr int kRecent = 3;
  std::vector<std::string> recent;

  // What the station was last logged with, offered to the operator as
  // greyed suggestions in the empty Name / QTH fields (Tab accepts).
  std::string name, qth;

  std::string base;  // the base call the QSOs were matched on

  std::string plain() const;  // the parts concatenated, unstyled
};

namespace workedbefore {

// The station behind a portable/prefixed call: "DL1ABC/P", "OE/DL1ABC" and
// "DL1ABC/QRP" all give "DL1ABC" (the longest '/'-separated part, upper-cased).
std::string baseCall(const std::string& call);

// Summarise the QSOs in `log` (oldest first, as LogBook::qsos()) made with the
// station `call`, matched by base call so portable variants count. `band` and
// `mode` are the form's current ones, used to mark the matching slot or flag a
// new one; `excludeId` is the row being edited (0 = none). Nothing is reported
// until the base call has at least three characters.
WorkedBefore compute(const std::vector<Qso>& log, const std::string& call,
                     const std::string& band, const std::string& mode,
                     long excludeId = 0);

}  // namespace workedbefore
