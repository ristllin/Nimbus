// What a start hands to a helper (plain/helper_files.h), lane E2-SUB1.
#include "nimbus/harness/plain/helper_files.h"

#include <algorithm>
#include <cstring>

#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/path_rules.h"    // storePathFor - the path rule of the file tools
#include "nimbus/orch/psram_alloc.h"   // workingAlloc - a file's bytes sit in the large memory
#include "nimbus/orch/turn_images.h"   // sniffImageMime
#include "nimbus/utf8.h"

namespace agent {
namespace plain {

namespace {

namespace tr = texts::tool_results;
using Kind = HelperFile::Kind;

constexpr size_t kHeadBytes = 512;           // enough to tell a picture, a PDF and a text apart
constexpr size_t kReadSlice = 32 * 1024;     // one hold of the card, as a photo of a turn

std::string bytesText(size_t n) { return std::to_string(n) + tr::kHelperBytes; }

const char* kindName(const HelperFile& f) {
  switch (f.kind) {
    case Kind::Text: return tr::kHelperText;
    case Kind::Image: return f.mime;
    case Kind::Pdf: return "PDF";
    default: return tr::kHelperOther;
  }
}

std::string described(const HelperFile& f) { return f.name + " (" + kindName(f) + ", " + bytesText(f.size) + ")"; }

std::shared_ptr<uint8_t> room(size_t n) {
  return std::shared_ptr<uint8_t>(static_cast<uint8_t*>(nimbus::orch::workingAlloc(n)), nimbus::orch::workingFree);
}

// The first `n` bytes of the file, slice by slice.
bool readInto(const HelperFileIo& io, const HelperFile& f, uint8_t* to, size_t n) {
  for (size_t at = 0; at < n; at += kReadSlice)
    if (!io.read(f, at, to + at, std::min(kReadSlice, n - at))) return false;
  return true;
}

// UTF-8 text: no zero byte, no sequence that is not one. `cut`: the bytes are only the file's beginning (its last
// character may be cut).
bool isText(const uint8_t* b, size_t n, bool cut) {
  if (std::memchr(b, 0, n)) return false;
  const size_t bad = nimbus::utf8InvalidAt(reinterpret_cast<const char*>(b), n);
  return bad == n || (cut && n - bad < 4);
}

// What the beginning of a file says of its kind ("Text" is only likely until the whole is read).
void sniff(HelperFile& f, const uint8_t* b, size_t n) {
  const char* mime = nimbus::orch::sniffImageMime(b, n);
  if (*mime) f.kind = Kind::Image, f.mime = mime;
  else if (n >= 5 && !std::memcmp(b, "%PDF-", 5)) f.kind = Kind::Pdf;
  else f.kind = isText(b, n, n < f.size) ? Kind::Text : Kind::Other;
}

// One file, found and read as far as its kind needs; the reason when it cannot go, "" when it can so far.
std::string lookUp(const HelperFileIo& io, const std::string& chatId, bool load, HelperFile& f) {
  const nimbus::orch::StorePath sp = nimbus::orch::storePathFor(f.name);
  HelperFile found = f;
  if (sp.ok()) found.name = sp.str();
  if (!sp.ok() || !io.find(chatId, found)) return f.name + tr::kHelperNoFile;
  f = std::move(found);
  if (!f.size) return f.name + tr::kHelperEmpty;
  uint8_t head[kHeadBytes];
  const size_t n = std::min(f.size, sizeof head);
  if (!io.read(f, 0, head, n)) return f.name + tr::kHelperUnread;
  sniff(f, head, n);
  if (f.kind != Kind::Text) return described(f) + tr::kHelperKind;
  if (f.size > kHelperTextsMax) return std::string();   // its size is the reason (textsFit), whatever its end holds
  std::shared_ptr<uint8_t> whole = room(f.size);
  if (!whole) return f.name + tr::kHelperNoMemory;
  if (!readInto(io, f, whole.get(), f.size)) return f.name + tr::kHelperUnread;
  if (!isText(whole.get(), f.size, false)) return f.kind = Kind::Other, described(f) + tr::kHelperKind;
  if (load) f.bytes = std::move(whole);
  return std::string();
}

// The texts go whole or not at all: "" when they fit next to the task, the skill and the chat. Else the one that is too
// large by itself, or all of them.
std::string textsFit(const HelperStart& s, size_t task) {
  const size_t used = task + s.skill.size() + s.chat.size();
  const size_t left = std::min(kHelperTextsMax, kHelperBriefMax > used ? kHelperBriefMax - used : size_t(0));
  size_t sum = 0;
  std::string names, large;
  for (const HelperFile& f : s.files) {
    if (f.kind != Kind::Text) continue;
    sum += f.size;
    names += (names.empty() ? "" : ", ") + described(f);
    if (f.size > left) large += (large.empty() ? "" : ", ") + described(f);
  }
  if (sum <= left) return std::string();
  return (large.empty() ? names : large) + tr::kHelperRoom + bytesText(left) + tr::kHelperTogether;
}

void also(std::string& all, const std::string& why) {
  if (!why.empty()) all += (all.empty() ? "" : "; ") + why;
}

}  // namespace

void checkStart(const HelperFileIo& io, const HelperAsk& ask, bool load, HelperStart& s) {
  s.cannot.clear();
  s.files.clear();
  if (ask.task.size() > kHelperTaskMax)
    s.cannot = tr::kHelperTask + bytesText(ask.task.size()) + tr::kHelperTaskRoom + bytesText(kHelperTaskMax);
  for (const std::string& name : ask.files) {
    HelperFile f;
    f.name = name;
    const std::string why = lookUp(io, ask.chatId, load, f);
    also(s.cannot, why);
    if (why.empty()) s.files.push_back(std::move(f));
  }
  also(s.cannot, textsFit(s, ask.task.size()));
}

std::string gotText(const HelperStart& s) {
  std::string out = tr::kHelperGotTask;
  for (const HelperFile& f : s.files) out += ", " + described(f);
  if (!s.skill.empty()) out += tr::kHelperGotSkill + s.skillId;
  if (!s.chat.empty()) out += tr::kHelperGotChat;
  return out;
}

std::string briefOf(const HelperStart& s, const std::string& task, const std::string& now) {
  std::string out = now;
  if (!s.skill.empty()) out += tr::kBriefSkill + s.skillId + tr::kBriefNameEnd + s.skill + tr::kBriefSkillEnd;
  out += task;
  if (!s.chat.empty()) out += "\n\n" + s.chat;
  return out;
}

void appendTexts(const HelperStart& s, std::string& brief) {
  for (const HelperFile& f : s.files)
    if (f.kind == Kind::Text && f.bytes)
      brief.append(tr::kBriefFile).append(f.name).append(tr::kBriefNameEnd).append(reinterpret_cast<const char*>(f.bytes.get()), f.size);
}

}  // namespace plain
}  // namespace agent
