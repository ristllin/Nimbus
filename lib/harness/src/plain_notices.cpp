// plain_notices.cpp - the device's own messages to a person, in that person's conversation (lane E2-NTC1).
#include "nimbus/harness/plain/notices.h"

#include <cstdio>
#include <cstdlib>

#include "nimbus/harness/jobs.h"           // fenceOutsideContent: the one fence (RB-Q2a)
#include "nimbus/harness/plain/asks.h"     // askKindRow
#include "nimbus/harness/plain/rails.h"    // dispatchShowsOutside
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/file_aids.h"        // join, Num
#include "nimbus/orch/tx/item.h"
#include "nimbus/orch/tx/old_engine.h"     // rowIdNumber, hasTag

namespace agent {
namespace plain {

namespace tx = nimbus::orch::tx;
using nimbus::orch::aids::detail::join;
using nimbus::orch::aids::detail::Num;

std::string noticeRowTags(const std::string& own, uint64_t at, bool outside) {
  char a[24] = "";
  if (at) std::snprintf(a, sizeof a, ",%s%llu", kNoticeAtTag, (unsigned long long)at);
  char t[64];
  std::snprintf(t, sizeof t, "%s%s%s%s,e2", own.empty() ? "" : ",", kNoticeTag, a, outside ? ",ev:out" : "");
  return own + t;
}

std::string askRowTag(uint32_t n, unsigned kind) { return join({kAskRowTag, Num(n), ".", Num(kind)}); }

std::string noticeWords(const std::string& tags, const std::string& words) {
  if (tags.rfind(kAskRowTag, 0) != 0) return words;
  char* end = nullptr;
  const unsigned long n = std::strtoul(tags.c_str() + sizeof kAskRowTag - 1, &end, 10);
  const unsigned long kind = *end == '.' ? std::strtoul(end + 1, nullptr, 10) : kAskKinds;
  const bool known = kind < kAskKinds;
  return join({texts::device_notes::kAskWaits, Num(n), known ? " (" : "", known ? askKindRow(AskKind(kind)).noun : "", known ? ")" : ""});
}

const char* sentRowTags(bool samePerson) {   // tx::kHeldTag, tx::kOutsideTag
  return !samePerson && dispatchShowsOutside() ? "via:telegram,e2h,ev:out" : "via:telegram,e2h";
}

std::string noticeNoteText(const std::string& words, uint64_t at, int16_t tzMinutes, uint16_t dayStartMin, bool outside) {
  char stamp[tx::kStampMaxBytes];
  std::string out = texts::device_notes::kSentNote;
  if (tx::messageStamp(at, tzMinutes, dayStartMin, stamp, sizeof stamp).ok())
    out += stamp + 1;   // the stamp without its '[' ("2026-11-17 Tue 13:02]")
  else
    out += ']';         // no clock: the note still says the device sent it
  out += ' ';
  out += outside ? fenceOutsideContent(words) : words;
  return out;
}

namespace {

// The exact time a row carries in its "at:<epoch>" tag (0: none). noticeRowTags writes it after the notice tag, so it
// always follows a comma.
uint64_t rowAt(const std::string& tags) {
  static_assert(sizeof(kNoticeAtTag) == 4, "the literal below is \",\" + kNoticeAtTag");
  const size_t p = tags.find(",at:");
  return p == std::string::npos ? 0 : std::strtoull(tags.c_str() + p + 4, nullptr, 10);
}

}  // namespace

std::vector<NoticeRow> noticesToReplay(const std::vector<nimbus::orch::EpisodicMessage>& newestFirst) {
  std::vector<NoticeRow> out;
  for (auto m = newestFirst.rbegin(); m != newestFirst.rend(); ++m) {   // oldest first
    if (tx::hasTag(m->tags, kNoticeClearTag)) {   // a conversation ended: what came before is not this one's
      out.clear();
      continue;
    }
    if (!tx::hasTag(m->tags, kNoticeTag) || m->text.empty()) continue;
    NoticeRow r;
    r.id = tx::rowIdNumber(m->id);
    r.at = rowAt(m->tags);
    if (!r.at) r.at = (uint64_t)m->tsHours * 3600u;
    r.text = noticeWords(m->tags, m->text);
    r.outside = tx::hasTag(m->tags, tx::kOutsideTag);
    out.push_back(std::move(r));
  }
  return out;
}

bool fireRowThere(const std::vector<nimbus::orch::EpisodicMessage>& rows, const std::string& id) {
  const std::string tag = kFireRowTag + id;
  for (const nimbus::orch::EpisodicMessage& m : rows)
    if (tx::hasTag(m.tags, tag.c_str())) return true;
  return false;
}

bool noticeSentWithin(const std::vector<nimbus::orch::EpisodicMessage>& rows, const char* tag, uint64_t now, uint32_t withinS) {
  for (const nimbus::orch::EpisodicMessage& m : rows) {
    const uint64_t at = tx::hasTag(m.tags, tag) ? rowAt(m.tags) : 0;
    if (at && at <= now && now - at < withinS) return true;
  }
  return false;
}

std::string stagedText(const char* text, size_t cap) {
  size_t n = 0;
  while (n < cap && text[n]) ++n;
  if (n + 1 < cap) return std::string(text, n);
  // The slot may have cut the last character: it goes whole or not at all.
  size_t i = n;
  while (i > 0 && (static_cast<unsigned char>(text[i - 1]) & 0xC0) == 0x80) --i;
  if (i == 0) return std::string();
  const unsigned char lead = static_cast<unsigned char>(text[i - 1]);
  const size_t need = lead < 0x80 ? 1 : lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
  return std::string(text, n - (i - 1) < need ? i - 1 : n);
}

}  // namespace plain
}  // namespace agent
