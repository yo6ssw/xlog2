// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2027 Adrian Scripcă (YO6SSW)

#include "WorkedBefore.h"

#include <algorithm>
#include <cctype>
#include <cstddef>

#include "Bands.h"

namespace {

std::string upperTrim(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s)
    if (!std::isspace(c)) out.push_back(static_cast<char>(std::toupper(c)));
  return out;
}

// Position of `band` in the band drop-down, unknown bands last.
std::size_t bandRank(const std::string& band) {
  const auto& names = bands::names();
  return static_cast<std::size_t>(
      std::find(names.begin(), names.end(), band) - names.begin());
}

struct Slot {
  std::string band, mode;  // mode upper-cased
  int count = 0;
};

}  // namespace

std::string WorkedBefore::plain() const {
  std::string s;
  for (const auto& p : parts) s += p.text;
  return s;
}

namespace workedbefore {

std::string baseCall(const std::string& call) {
  const std::string c = upperTrim(call);
  std::string best;
  std::size_t start = 0;
  while (start <= c.size()) {
    std::size_t end = c.find('/', start);
    if (end == std::string::npos) end = c.size();
    if (end - start > best.size()) best = c.substr(start, end - start);
    start = end + 1;
  }
  return best;
}

WorkedBefore compute(const std::vector<Qso>& log, const std::string& call,
                     const std::string& band, const std::string& mode,
                     long excludeId) {
  WorkedBefore wb;
  const std::string typed = upperTrim(call);
  const std::string base = baseCall(typed);
  if (base.size() < 3) return wb;
  const std::string curMode = upperTrim(mode);

  std::vector<Slot> slots;
  std::vector<std::string> variants;  // other forms of the call, as logged
  std::string first, last;
  bool confirmed = false;
  std::vector<const Qso*> matches;

  for (const Qso& e : log) {  // oldest first
    if (e.id == excludeId || e.call.size() < base.size()) continue;
    const std::string logged = upperTrim(e.call);
    if (logged != base && baseCall(logged) != base) continue;

    ++wb.count;
    matches.push_back(&e);
    if (first.empty()) first = e.date;
    last = e.date;
    if (!e.name.empty()) wb.name = e.name;  // the most recent one wins
    if (!e.qth.empty()) wb.qth = e.qth;
    if (e.lotw_rcvd == "Y") confirmed = true;
    if (logged != typed &&
        std::find(variants.begin(), variants.end(), logged) == variants.end())
      variants.push_back(logged);

    const std::string m = upperTrim(e.mode);
    auto it = std::find_if(slots.begin(), slots.end(), [&](const Slot& s) {
      return s.band == e.band && s.mode == m;
    });
    if (it == slots.end()) it = slots.insert(slots.end(), Slot{e.band, m, 0});
    ++it->count;
  }
  if (wb.count == 0) return wb;
  wb.base = base;
  const std::string& name = wb.name;

  // Compact lines for the newest few contacts.
  for (auto it = matches.rbegin();
       it != matches.rend() &&
       wb.recent.size() < static_cast<std::size_t>(WorkedBefore::kRecent);
       ++it) {
    const Qso& e = **it;
    std::string line;
    auto field = [&line](const std::string& s) {
      if (s.empty()) return;
      if (!line.empty()) line += "  ·  ";
      line += s;
    };
    field(e.date + (e.time_on.empty() ? "" : " " + e.time_on));
    field(e.band + (e.band.empty() || e.mode.empty() ? "" : " ") + e.mode);
    if (!e.rst_sent.empty() || !e.rst_rcvd.empty())
      field((e.rst_sent.empty() ? "–" : e.rst_sent) + "/" +
            (e.rst_rcvd.empty() ? "–" : e.rst_rcvd));
    field(e.name + (e.name.empty() || e.qth.empty() ? "" : ", ") + e.qth);
    field(e.comment);
    const std::string logged = upperTrim(e.call);
    if (logged != typed) field("as " + logged);
    wb.recent.push_back(line);
  }

  std::stable_sort(slots.begin(), slots.end(), [](const Slot& a, const Slot& b) {
    const std::size_t ra = bandRank(a.band), rb = bandRank(b.band);
    return ra != rb ? ra < rb : a.mode < b.mode;
  });

  using Kind = WorkedBefore::Kind;
  auto add = [&wb](const std::string& text, Kind kind = Kind::Plain) {
    wb.parts.push_back({text, kind});
  };
  const char* const sep = "  ·  ";

  add("Worked " + std::to_string(wb.count) + "×");
  if (!last.empty()) add(sep + std::string("last ") + last);
  if (wb.count > 1 && !first.empty() && first != last)
    add(sep + std::string("first ") + first);
  if (!name.empty()) add(sep + name);

  add(sep);
  bool haveCurrent = false;
  for (std::size_t i = 0; i < slots.size(); ++i) {
    const Slot& s = slots[i];
    const bool cur = !band.empty() && s.band == band && s.mode == curMode;
    haveCurrent = haveCurrent || cur;
    std::string text = s.band;
    if (!s.mode.empty()) text += (text.empty() ? "" : " ") + s.mode;
    if (text.empty()) text = "?";
    if (s.count > 1) text += " ×" + std::to_string(s.count);
    if (i) add("   ");
    add(text, cur ? Kind::CurrentSlot : Kind::Slot);
  }
  if (!haveCurrent && !band.empty() && !curMode.empty())
    add(sep), add("new on " + band + " " + curMode, Kind::NewSlot);

  if (confirmed) add(sep), add("LoTW ✓", Kind::Confirmed);

  if (!variants.empty()) {
    std::string v;
    const std::size_t shown = std::min<std::size_t>(variants.size(), 3);
    // Newest variants are the interesting ones.
    for (std::size_t i = 0; i < shown; ++i)
      v += (i ? ", " : "") + variants[variants.size() - 1 - i];
    if (variants.size() > shown) v += ", …";
    add(sep + std::string("also as ") + v);
  }
  return wb;
}

}  // namespace workedbefore
