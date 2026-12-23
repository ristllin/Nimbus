#include "image_parts.h"

#include <cctype>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include "nimbus/harness/log.h"
#include "nimbus/orch/budget.h"       // kBudgetBytesPerToken - a window refusal's bytes per token
#include "nimbus/orch/image_dims.h"   // a photo's pixel size, for its window cost
#include "nimbus/orch/model_caps.h"   // ProviderRow: when a photo goes as bytes and when by its copy (E2-PHO3)
#include "nimbus/orch/psram_alloc.h"
#include "nimbus/orch/tx/log.h"   // kHeadMaxKeptIds: the kept ids head.json keeps (E2-PHO1)
#include "wire.h"

namespace agent {
namespace providers {
namespace imageparts {

namespace orch = nimbus::orch;

namespace {

std::string lower(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  return s;
}

// The turn text of the seeded message, whether it is still a string or already
// text blocks (Anthropic's textAsBlocks runs first).
std::string contentText(ArduinoJson::JsonObject m) {
  ArduinoJson::JsonVariant c = m["content"];
  if (c.is<const char*>()) return c.as<const char*>();
  std::string out;
  if (!c.is<ArduinoJson::JsonArray>()) return out;
  for (ArduinoJson::JsonObject b : c.as<ArduinoJson::JsonArray>()) {
    const char* t = b["text"] | (const char*)nullptr;
    if (!t) continue;
    if (!out.empty()) out += "\n";
    out += t;
  }
  return out;
}

void putText(ArduinoJson::JsonArray parts, const std::string& text, Dialect d) {
  if (text.empty()) return;
  ArduinoJson::JsonObject t = parts.add<ArduinoJson::JsonObject>();
  t["type"] = d == Dialect::OpenAIResponses ? "input_text" : "text";
  t["text"] = text;
}

// One image part for `it`, its bytes at `marker` (spliced at send time) unless it
// rides as an Anthropic file reference.
void putImage(ArduinoJson::JsonArray parts, const orch::TurnImage& it, const std::string& marker, Dialect d) {
  ArduinoJson::JsonObject p = parts.add<ArduinoJson::JsonObject>();
  auto dataUrl = [&] { return std::string("data:") + it.mime + ";base64," + marker; };
  switch (d) {
    case Dialect::Anthropic:
      p["type"] = "image";
      if (!it.fileId.empty() && it.fileHost == "anthropic") {
        p["source"]["type"] = "file";
        p["source"]["file_id"] = it.fileId;
      } else {
        p["source"]["type"] = "base64";
        p["source"]["media_type"] = it.mime;
        p["source"]["data"] = marker;
      }
      break;
    case Dialect::OpenAIResponses:
      p["type"] = "input_image";
      p["image_url"] = dataUrl();
      p["detail"] = kOpenAIDetail;
      break;
    case Dialect::MistralChat:
      p["type"] = "image_url";
      p["image_url"] = dataUrl();
      break;
  }
}

bool inlineImage(const orch::TurnImage& it) { return it.fileId.empty(); }

}  // namespace

orch::TurnImages* shown(const orch::Transcript& tr, const std::string& host, const std::string& model) {
  orch::TurnImages* imgs = tr.images();
  if (!imgs || imgs->empty()) return nullptr;
  // The latest render decides what the head has: image.look on these photos answers without a
  // second request only while the host in use sees them (a failover to a blind host reads them
  // as transcriptions again).
  imgs->shown = !imgs->refusedBy(host) && orch::headTakesImages(host, model);
  return imgs->shown ? imgs : nullptr;
}

std::string userText(const orch::Transcript& tr, const std::string& text, bool showing) {
  orch::TurnImages* imgs = tr.images();
  if (showing || !imgs || imgs->empty()) return text;
  return imgs->blindText(text);
}

void putParts(ArduinoJson::JsonObject m, const orch::TurnImages& imgs, Dialect d) {
  const std::string text = contentText(m);
  ArduinoJson::JsonArray parts = m["content"].to<ArduinoJson::JsonArray>();
  for (size_t i = 0; i < imgs.items.size(); ++i) {
    putText(parts, imgs.items[i].tag, d);
    putImage(parts, imgs.items[i], imgs.marker(i), d);
  }
  putText(parts, text, d);
}

namespace {
struct Hit {
  size_t at;
  const orch::TurnImage* it;
  size_t len;
};

// The seeded photos' markers (strict: a missing one fails the request). A photo with
// an Anthropic file id has no marker in an Anthropic request, but a request to another
// host after a failover writes it inline: its marker is spliced whenever present.
bool photoHits(const std::string& body, const orch::TurnImages& imgs, std::vector<Hit>& hits, std::string& err) {
  for (size_t i = 0; i < imgs.items.size(); ++i) {
    const std::string mk = imgs.marker(i);
    const size_t at = body.find(mk);
    if (at == std::string::npos && !inlineImage(imgs.items[i])) continue;
    if (at == std::string::npos) {
      err = "image " + std::to_string(i + 1) + " is missing from the request";
      hlog::logf("wire: %s", err.c_str());
      return false;
    }
    hits.push_back({at, &imgs.items[i], mk.size()});
  }
  return true;
}

// Cut every hit's marker out of `body`, recording its splice (base64 at send time).
void cutHits(std::string& body, std::vector<Hit>& hits, BodySplices& out) {
  std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.at < b.at; });
  std::string cut;
  cut.reserve(body.size());
  size_t from = 0;
  for (const Hit& h : hits) {
    cut.append(body, from, h.at - from);
    out.push_back(BodySplice{cut.size(), h.it->bytes, h.it->len, true});
    from = h.at + h.len;
  }
  cut.append(body, from, std::string::npos);
  body.swap(cut);
}
}  // namespace

bool spliceAll(std::string& body, const orch::TurnImages* imgs, bool photos, BodySplices& out, std::string& err) {
  if (!imgs) return true;
  std::vector<Hit> hits;
  if (photos && !photoHits(body, *imgs, hits, err)) return false;
  for (size_t j = 0; j < imgs->looked.size(); ++j) {
    const orch::TurnImage& it = imgs->looked[j].img;   // a file id or not: the marker decides
    const std::string mk = imgs->lookMarker(j);
    // Every occurrence: a marker left in the body would reach the provider as text.
    for (size_t at = body.find(mk); at != std::string::npos; at = body.find(mk, at + mk.size()))
      hits.push_back({at, &it, mk.size()});
  }
  cutHits(body, hits, out);
  return true;
}

// ---- image.look: an earlier photo shown again ---------------------------------------

bool sees(const orch::Transcript& tr, const std::string& host, const std::string& model) {
  const orch::TurnImages* imgs = tr.images();
  return imgs && !imgs->refusedBy(host) && orch::headTakesImages(host, model);
}

namespace {
// The looked photo a transcript entry shows again (-1 = none): an image.look result
// (lookResultText) naming a photo of the set's `looked`.
int lookedFor(const orch::TurnImages* imgs, const orch::TranscriptItem& result) {
  if (!imgs || imgs->looked.empty() || result.kind != orch::TranscriptItem::Kind::ToolResult || result.isError)
    return -1;
  if (result.name != "image.look" && result.name != "image_look") return -1;
  return imgs->lookedIndex(orch::lookResultRef(result.text));
}
}  // namespace

LookRender::LookRender(const orch::Transcript& tr, bool seesImages, Dialect dialect)
    : imgs(tr.images()), sees(seesImages), d(dialect) {}

LookRender::Show LookRender::render(const orch::TranscriptItem& result, std::string& text, size_t& j) {
  const int look = lookedFor(imgs, result);
  if (look < 0) return Show::NotALook;
  j = (size_t)look;
  if (!sees) {
    text = imgs->lookAnswer(j);
    return Show::Text;
  }
  const std::string& tag = imgs->looked[j].img.tag;
  if (std::find(attached.begin(), attached.end(), j) != attached.end()) {   // the same photo asked again
    text = tag + " The photo is shown above in this conversation: answer from what you see in it.";
    return Show::Text;
  }
  attached.push_back(j);
  if (d != Dialect::Anthropic) pending.push_back(j);
  text = d == Dialect::Anthropic
             ? tag + " The photo is attached to this result as an image: answer from what you see in it."
             : tag + " The photo follows in the next message as an image: answer from what you see in it.";
  return Show::Attach;
}

void LookRender::putResult(ArduinoJson::JsonObject toolResult, const std::string& text, size_t j) const {
  ArduinoJson::JsonArray c = toolResult["content"].to<ArduinoJson::JsonArray>();
  putText(c, text, Dialect::Anthropic);
  putImage(c, imgs->looked[j].img, imgs->lookMarker(j), Dialect::Anthropic);
}

void LookRender::putMessage(ArduinoJson::JsonArray msgs) {
  if (pending.empty()) return;
  ArduinoJson::JsonObject m = msgs.add<ArduinoJson::JsonObject>();
  if (d == Dialect::OpenAIResponses) m["type"] = "message";
  m["role"] = "user";
  ArduinoJson::JsonArray parts = m["content"].to<ArduinoJson::JsonArray>();
  for (size_t j : pending) {
    putText(parts, imgs->looked[j].img.tag + " (the photo image.look shows you again)", d);
    putImage(parts, imgs->looked[j].img, imgs->lookMarker(j), d);
  }
  pending.clear();
}

void noteSent(orch::TurnImages* imgs, int httpStatus) {
  if (imgs && httpStatus == 200) imgs->sent = true;
}

// The word "image" or "images" on its own: never part of a longer name, and '_' joins a
// name (image_generation in a tool listing is not a refused photo, document_library
// never holds the word at all).
static bool loneImageWord(const std::string& e) {
  auto joins = [](char c) { return std::isalnum((unsigned char)c) || c == '_'; };
  for (size_t p = e.find("image"); p != std::string::npos; p = e.find("image", p + 1)) {
    size_t end = p + 5;
    if (end < e.size() && e[end] == 's') end++;
    const bool left = p > 0 && joins(e[p - 1]);
    const bool right = end < e.size() && joins(e[end]);
    if (!left && !right) return true;
  }
  return false;
}

bool refusedImages(int httpStatus, const std::string& errText) {
  if (httpStatus == 413) return true;
  if (httpStatus != 400 && httpStatus != 422) return false;
  const std::string e = lower(errText);
  // Only an IMAGE-CAUSE refusal counts: the bare word "image" also appears in unrelated
  // error bodies, and matching it marked a seeing head blind for the whole boot when a
  // connectors 400 rode the same turn (its tool listing names image_generation).
  if (e.find("connector") != std::string::npos) return false;
  for (const char* w : {"image_url", "image_parse", "invalid_image", "image input", "image part", "vision input", "data url"})
    if (e.find(w) != std::string::npos) return true;
  return loneImageWord(e);
}

bool rejectAndRetry(orch::TurnImages* imgs, const char* who, int httpStatus, const std::string& host) {
  if (!imgs || imgs->refusedBy(host)) return false;
  imgs->rejected = true;
  imgs->rejectedBy = host;
  imgs->shown = false;   // `sent` stays: a request that showed them earlier was answered
  hlog::logf("%s: the provider refused the photos (HTTP %d) - re-sent with their transcriptions", who,
             httpStatus);
  return true;
}

namespace {
Dialect dialectOf(const std::string& host) {
  if (host == "anthropic") return Dialect::Anthropic;
  if (host == "openai") return Dialect::OpenAIResponses;
  return Dialect::MistralChat;
}
// Scale (w, h) down so its long edge is at most `edge` (aspect kept).
void fitLongEdge(uint64_t& w, uint64_t& h, uint64_t edge) {
  const uint64_t longer = w > h ? w : h;
  if (longer <= edge) return;
  w = w * edge / longer;
  h = h * edge / longer;
}
uint64_t ceilDiv(uint64_t a, uint64_t b) { return (a + b - 1) / b; }
}  // namespace

uint32_t photoTokens(const orch::TurnImage& img, Dialect d) {
  const orch::ImageDims dims = orch::imageDims(img.bytes, img.len);
  if (!dims.known()) return (uint32_t)(img.len / 3);
  uint64_t w = dims.width, h = dims.height;
  switch (d) {
    case Dialect::Anthropic: {
      fitLongEdge(w, h, 1568);
      const uint64_t t = ceilDiv(w * h, 750);
      return (uint32_t)(t < 1600 ? t : 1600);
    }
    case Dialect::OpenAIResponses: {
      fitLongEdge(w, h, 2048);
      const uint64_t shorter = w < h ? w : h;
      if (shorter > 768) {
        w = w * 768 / shorter;
        h = h * 768 / shorter;
      }
      return (uint32_t)(85 + 170 * ceilDiv(w, 512) * ceilDiv(h, 512));
    }
    case Dialect::MistralChat: {
      fitLongEdge(w, h, 1540);
      const uint64_t rows = ceilDiv(h, 16);
      return (uint32_t)(ceilDiv(w, 16) * rows + rows);
    }
  }
  return (uint32_t)(img.len / 3);
}

uint32_t photoTokens(const orch::TurnImages* imgs, bool photos, bool looked, Dialect d) {
  if (!imgs) return 0;
  uint64_t t = 0;
  if (photos)
    for (const orch::TurnImage& it : imgs->items) t += photoTokens(it, d);
  if (looked)
    for (const orch::LookedImage& l : imgs->looked) t += photoTokens(l.img, d);
  return (uint32_t)(t > 0xFFFFFFFFull ? 0xFFFFFFFFull : t);
}

size_t photoTextBudget(const orch::RequestBudget& b, uint32_t tokens) {
  const size_t whole = b.wireBodyBytes;
  if (tokens == 0) return whole;
  const size_t floor = whole < kWireBodyMax ? whole : kWireBodyMax;
  const uint64_t photoBytes = (uint64_t)tokens * (b.rNomX100 ? b.rNomX100 : 400) / 100;
  if (photoBytes + floor >= whole) return floor;
  return (size_t)((whole - photoBytes) / 1000 * 1000);
}

size_t readAsText(orch::TurnImages* imgs, const std::string& host) {
  if (!imgs || imgs->empty() || imgs->refusedBy(host)) return 0;
  const size_t freed = (size_t)photoTokens(imgs, true, false, dialectOf(host)) * orch::kBudgetBytesPerToken;
  rejectAndRetry(imgs, "fabric: the request overflowed", 400, host);
  return freed;
}

size_t transcribeForTime(orch::TurnImages* imgs, const std::string& host) {
  if (!imgs || imgs->refusedBy(host) || (imgs->empty() && imgs->looked.empty())) return 0;
  hlog::logf("imageparts: transcribed: did not fit the %s time window (%u photos read as text)", host.c_str(),
             (unsigned)(imgs->items.size() + imgs->looked.size()));
  const size_t freed = (size_t)photoTokens(imgs, true, true, dialectOf(host)) * orch::kBudgetBytesPerToken;
  imgs->rejected = true;
  imgs->rejectedBy = host;
  imgs->shown = false;
  return freed;
}

std::string blindInputs(const std::string& inputs) {
  orch::TurnImages* imgs = orch::activeTurnImages();
  return imgs && !imgs->empty() ? imgs->blindText(inputs) : inputs;
}

namespace {
// Lane E2-PHO2: a home of photo copies, the account an upload lands in. All that differs between the providers is here;
// a head with no entry sends bytes. A copy is named, deleted and given room at its own home only. Engine 1 has the first.
// E2-PHO4: through the Cumulo router the copy lies in Cumulo's account at the provider, under a number that is good for this
// one Cumulo account (docs-internal/router-refusal-contract.md, "Photo copies"): the router builds the provider's form itself.
struct FileHome {
  const char* slug;         // whose key it takes, and its name in the log
  const char* host;
  bool bearer;              // Authorization: Bearer; else x-api-key and the Files beta
  const char* form[3][2];   // the upload's form fields ahead of the file, in order (no value: the lifetime in seconds)
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  const char* upstream;     // the provider behind the Cumulo router (null: a direct key)
#endif
};
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#define NIMBUS_PHOTO_HOMES 4
#else
#define NIMBUS_PHOTO_HOMES 1
#endif
constexpr uint8_t kHomes = NIMBUS_PHOTO_HOMES;
constexpr FileHome kFileHomes[kHomes] = {
#if NIMBUS_PHOTO_HOMES > 1
    {"anthropic", "api.anthropic.com", false, {{"expires_in_seconds", nullptr}}, nullptr},
    {"openai", "api.openai.com", true, {{"purpose", "vision"}, {"expires_after[anchor]", "created_at"}, {"expires_after[seconds]", nullptr}}, nullptr},
    {"cumulo", "", true, {}, "anthropic"},
    {"cumulo", "", true, {}, "openai"},
#else
    {"anthropic", "api.anthropic.com", false, {{"expires_in_seconds", nullptr}}},
#endif
};
inline const FileHome& homeAt(uint8_t i) { return kFileHomes[kHomes > 1 ? i : 0]; }

// Uploaded photos waiting to be deleted (file ids). Bounded: past it the oldest is
// dropped with a log line (that file stays at the provider until deleted by hand).
// Through the working-set allocator (PSRAM on the device): ids can wait many minutes.
constexpr size_t kMaxPendingDeletes = 32;
// E2-PHO1: engine 2's kept ids queue their deletions with room for its renewals; engine 1 keeps its 32 (byte for byte).
constexpr size_t kMaxPendingDeletesE2 = 64;
// ---- re-attach: the kept file ids -------------------------------------------------
struct FileRef {
  orch::WorkingString ref, id;
  orch::WorkingString chat;   // the per-chat cache key of the turn it was uploaded in
  uint32_t usedMs = 0;        // when it last rode a request (the device clock)
  uint32_t keptMs = 0;        // when it was kept (its upload's turn): the provider's expiry runs from about then
  uint32_t idleMs = kKeptUploadIdleMs;   // unused this long: deleted (engine 2: kKeptIdIdleE2Ms, its age limit too)
  uint32_t pin = 0;                      // E2-PHO1: the photo turn that named it last (never evicted during that turn)
  uint32_t keptAt = 0;                   // E2-FIX610: when it was kept by the wall clock, epoch seconds (0: not known yet)
  uint32_t mark = 0;                     // E2-PHO2: its account and lifetime (HomeNow::mark)
  uint8_t home = 0;                      // E2-PHO2: which of kFileHomes
  bool listed = false;                   // keptIdsRecord's own
  bool e2() const { return idleMs == kKeptIdIdleE2Ms; }
};
// The uploads to delete: a kept entry as it left the table (engine 2's: past its 30 days it is gone by itself, and leaves
// the queue with no request), or an id alone.
orch::WorkingVector<FileRef>& pendingDeletes() {
  static orch::WorkingVector<FileRef> v;
  return v;
}
// E2-FIX610: the chats whose head.json ids were put back since the start (hashes of their keys). After that the table is
// the truth: head.json may still name an id that another chat's turn took the place of, and it is read again whenever the
// chat's binding is built anew (another chat spoke in between).
orch::WorkingVector<uint32_t>& restoredChats() {
  static orch::WorkingVector<uint32_t> v;
  return v;
}
uint32_t fnv(uint32_t h, const std::string& s) {
  for (const char c : s) h = (h ^ (unsigned char)c) * 16777619u;
  return h;
}
bool restoredBefore(const std::string& chatKey) {
  const uint32_t h = fnv(2166136261u, chatKey);
  auto& v = restoredChats();
  if (std::find(v.begin(), v.end(), h) != v.end()) return true;
  v.push_back(h);
  return false;
}
// How many of `v` are at `home`: a bound counts one home's only, so a home that is down or full never costs another its
// place (E2-PHO2).
size_t countAt(const orch::WorkingVector<FileRef>& v, uint8_t home) {
  if (kHomes == 1) return v.size();
  size_t n = 0;
  for (const FileRef& f : v) n += f.home == home;
  return n;
}
void dropRef(const FileRef& f) {
  auto& q = pendingDeletes();
  if (countAt(q, f.home) >= (f.e2() ? kMaxPendingDeletesE2 : kMaxPendingDeletes)) {
    size_t at = 0;
    while (kHomes > 1 && q[at].home != f.home) ++at;
    hlog::logf("%s: upload delete queue full - %s stays at the provider", homeAt(f.home).slug, q[at].id.c_str());
    q.erase(q.begin() + (long)at);
  }
  q.push_back(f);
}
// Every ref of `v` that `out` answers true for leaves it, its deletion queued. Returns how many.
int dropWhere(orch::WorkingVector<FileRef>& v, bool (*out)(const FileRef&, const void* ctx), const void* ctx) {
  int n = 0;
  for (size_t i = 0; i < v.size();) {
    if (!out(v[i], ctx)) {
      ++i;
      continue;
    }
    dropRef(v[i]);
    v.erase(v.begin() + (long)i);
    ++n;
  }
  return n;
}
void queueDelete(const orch::WorkingString& id) {
  FileRef f;
  f.id = id;
  dropRef(f);
}
// E2-PHO4: a home behind the Cumulo router (kFileHomes' last two).
constexpr bool routerHome(uint8_t home) { return kHomes > 1 && home >= 2; }
// How long a home keeps a copy, and the age past which its id is not named any more (20 minutes less), in seconds.
constexpr uint32_t expiryS(uint8_t home) { return routerHome(home) ? kUploadExpiryRouterS : kUploadExpiryE2S; }
constexpr uint32_t ageMaxS(uint8_t home) { return expiryS(home) - 20u * 60u; }
uint32_t g_photoTurn = 0;   // E2-PHO1: the photo turn in flight (TurnPhotoIds::begin; 0: none)
// What this boot knows of a home (a turn on another one says nothing of it).
struct HomeState {
  uint32_t mark = kUploadExpiryE2S;   // its account (host, base path, key) and the copies' lifetime: head.json's mark of an id
  uint32_t sinceMs = 0;               // the last turn's open there at which nothing was held back (closed, refused)
  uint32_t key = 0;                   // E2-PHO3: a hash of the key of the last turn there
  bool closed = false;                // it takes no uploads (noteUpload)
  orch::WorkingVector<orch::WorkingString> refused;   // photos it refused by themselves
  UploadDeleteBackoff wait;           // after a failed deletion there: one that is down holds back only its own
};
// The home the turn in flight names its photos at (openIds).
struct HomeNow {
  uint8_t home = 0;
  bool fresh = false;                 // an id was kept that head.json does not name yet (takeFreshIds)
  uint32_t lifeMs = 5u * 60000u;      // how long the provider keeps a cached prefix
#if NIMBUS_PHOTO_HOMES > 1
  bool stay = false;                  // openForms: the turn's photos in view are bytes in every request
  bool copying = false;               // copyStep: between turns, where a message may come in
  uint32_t firstLeft = 0;             // the bytes the turn's photos with no copy may still go as
  uint32_t askedMs = 0;               // E2-PHO4: how long the last file call's answer asks to wait (0: it does not say)
#endif
  HomeState at[kHomes];
  HomeState& here() { return at[kHomes > 1 ? home : 0]; }
};
HomeNow& homeNow() {
  static HomeNow h;
  return h;
}
bool pinned(const FileRef& f) { return g_photoTurn && f.pin == g_photoTurn; }
// E2-PHO1 (review 2): ids the photo turn uses that the table had no room for: they serve the turn, are found by
// heldFileId and forgotten by forgetFileIds like kept ones, and their deletion is queued when the turn ends.
orch::WorkingVector<FileRef>& unkeptRefs() {
  static orch::WorkingVector<FileRef> v;
  return v;
}
orch::WorkingVector<FileRef>& fileRefs() {
  static orch::WorkingVector<FileRef> v;
  return v;
}
struct LoopNow {
  orch::WorkingString chat;   // the loop in flight's chat (its cache key)
  uint32_t ms = 0;            // its clock
};
LoopNow& loopNow() {
  static LoopNow n;
  return n;
}

// The kept file of `ref` for the loop's chat (nullptr = none).
FileRef* findRef(const std::string& ref) {
  for (auto& f : fileRefs())
    if (!ref.empty() && f.ref == ref.c_str() && f.chat == loopNow().chat) return &f;
  return nullptr;
}

void touch(FileRef& f) { f.usedMs = loopNow().ms; }

// Keep an upload for re-attach; at the bound the longest unused one is deleted.
void keepRef(const std::string& ref, const std::string& id) {
  auto& v = fileRefs();
  if (v.size() >= kMaxFileRefs) {
    const uint32_t now = loopNow().ms;
    auto oldest = std::max_element(v.begin(), v.end(), [now](const FileRef& a, const FileRef& b) {
      return now - a.usedMs < now - b.usedMs;
    });
    queueDelete(oldest->id);
    v.erase(oldest);
  }
  FileRef f;
  f.ref = orch::workingCopy(ref);
  f.id = orch::workingCopy(id);
  f.chat = loopNow().chat;
  touch(f);
  f.keptMs = f.usedMs;
  v.push_back(f);
}

// The loop's uploads: kept for re-attach (`keep`), else deleted. A set the provider
// refused, or a photo with no valid ref, is always deleted.
void settleUploads(orch::TurnImages& imgs, bool keep) {
  for (auto& it : imgs.items) {
    if (it.fileId.empty() || it.fileHost != "anthropic") continue;
    const FileRef* have = findRef(it.ref);
    if (keep && !imgs.refusedBy("anthropic") && orch::validRef(it.ref) && !have) keepRef(it.ref, it.fileId);
    else if (!have || have->id != it.fileId.c_str()) queueDelete(orch::workingCopy(it.fileId));
    it.fileId.clear();
    it.fileHost.clear();
  }
}

// The photo labels of a history text, in order: each bracket that names a ref with a
// kept id not attached yet in this request (`done`): a photo rides its first, original
// message once, however often its label is repeated later.
struct Label {
  std::string tag;
  FileRef* file;
};
std::vector<Label> keptLabels(const std::string& text, std::vector<FileRef*>& done) {
  std::vector<Label> out;
  for (size_t at = text.find("[image"); at != std::string::npos; at = text.find("[image", at + 1)) {
    const size_t close = text.find(']', at);
    if (close == std::string::npos || close - at > 120) continue;
    const std::string tag = text.substr(at, close - at + 1);
    const size_t r = tag.find(" ref=");
    if (r == std::string::npos || r + 5 + 16 > tag.size()) continue;
    const std::string ref = tag.substr(r + 5, 16);
    FileRef* f = orch::validRef(ref) ? findRef(ref) : nullptr;
    if (!f || std::find(done.begin(), done.end(), f) != done.end()) continue;
    done.push_back(f);
    out.push_back({tag, f});
  }
  return out;
}

}  // namespace

void setLoopChat(const std::string& chatKey, uint32_t nowMs) {
  loopNow().chat = orch::workingCopy(chatKey);
  loopNow().ms = nowMs;
}

std::string fileRefFor(const std::string& ref) {
  const FileRef* f = findRef(ref);
  return f ? orch::plainCopy(f->id) : std::string();
}

void useFileRefs(orch::TurnImages& imgs) {
  for (orch::LookedImage& l : imgs.looked) {
    FileRef* f = findRef(l.img.ref);
    if (!f) continue;
    touch(*f);
    l.img.fileId = orch::plainCopy(f->id);
    l.img.fileHost = "anthropic";
  }
}

int reattachHistory(ArduinoJson::JsonArray messages, size_t count) {
  if (fileRefs().empty()) return 0;
  int added = 0;
  std::vector<FileRef*> done;
  for (size_t i = 0; i < count && i < messages.size(); ++i) {
    ArduinoJson::JsonObject m = messages[i];
    if (strcmp(m["role"] | "", "user") != 0 || !m["content"].is<ArduinoJson::JsonArray>()) continue;
    ArduinoJson::JsonArray c = m["content"].as<ArduinoJson::JsonArray>();
    if (c.size() != 1) continue;   // one text block (prompt_layout's history shape)
    const std::vector<Label> kept = keptLabels(c[0]["text"] | "", done);
    if (kept.empty()) continue;
    JsonDocument textBlock;   // the text block, cache point and all, copied out first
    textBlock.set(c[0]);
    ArduinoJson::JsonArray parts = m["content"].to<ArduinoJson::JsonArray>();
    for (const Label& l : kept) {
      ArduinoJson::JsonObject t = parts.add<ArduinoJson::JsonObject>();
      t["type"] = "text";
      t["text"] = l.tag;
      ArduinoJson::JsonObject p = parts.add<ArduinoJson::JsonObject>();
      p["type"] = "image";
      p["source"]["type"] = "file";
      p["source"]["file_id"] = l.file->id.c_str();
      touch(*l.file);
      ++added;
    }
    parts.add(textBlock.as<ArduinoJson::JsonObjectConst>());
  }
  return added;
}

void forgetFileRefs(orch::TurnImages* imgs, const std::string& errText) {
  // The refusal names the file it could not find: only that one goes (the others still
  // ride their messages); a refusal naming none of them takes them all.
  auto& v = fileRefs();
  const auto named = [&errText](const FileRef& f) { return errText.find(f.id.c_str()) != std::string::npos; };
  const bool one = !errText.empty() && std::any_of(v.begin(), v.end(), named);
  for (size_t i = 0; i < v.size();) {
    if (one && !named(v[i])) {
      ++i;
      continue;
    }
    queueDelete(v[i].id);   // a gone id settles as 404; a live one is not left at the provider
    if (imgs)
      for (orch::LookedImage& l : imgs->looked)
        if (l.img.fileId == v[i].id.c_str()) l.img.fileId.clear();
    hlog::logf("anthropic: kept photo file %s refused - deleted, the round re-sent without it", v[i].id.c_str());
    v.erase(v.begin() + (long)i);
  }
}

void dropFileRefs() {
  for (const FileRef& f : fileRefs()) queueDelete(f.id);
  fileRefs().clear();
}

size_t fileRefCount() { return fileRefs().size(); }

bool refusedFileRefs(int httpStatus, const std::string& errText) {
  return (httpStatus == 400 || httpStatus == 404) && lower(errText).find("file") != std::string::npos;
}

bool bodyHasFileRef(const std::string& body) { return body.find("\"source\":{\"type\":\"file\"") != std::string::npos; }

LoopImages::LoopImages(orch::Transcript& tr) : tr_(tr) { tr.setImages(orch::activeTurnImages()); }
LoopImages::~LoopImages() {
  if (tr_.images()) settleUploads(*tr_.images(), tr_.images()->uploadOnce);
}

// ---- upload once (Anthropic Files API) ---------------------------------------------

namespace {
// A multipart boundary the photo's bytes do not contain (the bytes are the sender's;
// a fixed, known boundary inside them would let them add parts to the upload).
std::string boundaryFor(const orch::TurnImage& it, const std::string& nonce) {
  std::string b = "nimbus-photo-" + nonce + "-" + it.ref;
  for (int guard = 0; guard < 8; ++guard) {
    const std::string mark = "--" + b;
    if (std::search(it.bytes, it.bytes + it.len, mark.begin(), mark.end()) == it.bytes + it.len) return b;
    b += "x";
  }
  return std::string();   // give up: this photo stays inline
}

const char* extOf(const std::string& mime) {
  if (mime == "image/png") return "png";
  if (mime == "image/webp") return "webp";
  if (mime == "image/gif") return "gif";
  return "jpg";
}

HeaderList fileHeaders(const FileHome& home, const ProviderDeps& pd, const char* contentType) {
  const std::string key = pd.key ? pd.key(home.slug) : std::string();
  HeaderList h = home.bearer ? HeaderList{{"Authorization", "Bearer " + key}}
                             : HeaderList{{"x-api-key", key}, {"anthropic-version", "2023-06-01"}, {"anthropic-beta", kAntFilesBeta}};
  if (contentType) h.push_back({"Content-Type", contentType});
  return h;
}
// An upload's body around the photo's bytes (spliced in at send time) and its content type.
struct FilePost {
  std::string body, type;
  BodySplices photo;
};
}  // namespace

// One photo's multipart body around its bytes (spliced in at send time) and its content
// type. noinline (lane STACK): the string temporaries that build them stay out of
// antUploadImages' frame, which is on the Telegram poll task under the upload's request.
__attribute__((noinline)) static FilePost uploadBody(const FileHome& home, const orch::TurnImage& it,
                                                     const std::string& boundary, uint32_t expiryS) {
  // The provider deletes the upload by itself after `expiryS` whatever happens
  // here (a restart loses the RAM ledger of kept ids), so no photo is left there for good.
  const std::string open = std::string("--") + boundary + "\r\nContent-Disposition: form-data; name=\"";
  FilePost p;
  std::string& body = p.body;
  for (const auto& f : home.form)
    if (f[0]) body += open + f[0] + "\"\r\n\r\n" + (f[1] ? std::string(f[1]) : std::to_string(expiryS)) + "\r\n";
  body += open + "file\"; filename=\"" + it.ref + "." + extOf(it.mime) + "\"\r\nContent-Type: " + it.mime + "\r\n\r\n";
  p.photo = BodySplices{BodySplice{body.size(), it.bytes, it.len, false}};
  body += std::string("\r\n--") + boundary + "--\r\n";
  p.type = std::string("multipart/form-data; boundary=") + boundary;
  return p;
}

// One call about a photo copy, to its home: an upload (`up`) or, by its id, a deletion. The answer lands in `resp`; returns
// the HTTP status (0: none). E2-PHO2: it is no model call, so engine 2 makes it here and not in wire::exchange: it is free
// (never counted or refused as spend), and its refusal says nothing about the account's chat (a key with no right to files
// answers 401 here and must not hold the head). Its short answer is read whole and parsed when the request is over, so the
// parse never lies under the socket on the Telegram poll task's stack. Engine 1's image keeps the call it had.
#if NIMBUS_PHOTO_HOMES > 1
// On the heap: this runs deep in a turn (null: no memory for it). noinline: what builds it is off the stack when it is sent.
__attribute__((noinline)) static std::unique_ptr<HttpRequest> fileRequest(const ProviderDeps& pd, const FileHome& h, const std::string& id, FilePost* up) {
  std::unique_ptr<HttpRequest> rq(new (std::nothrow) HttpRequest());
  if (!rq) return rq;
  wire::UpstreamReq to;
  to.host = h.host;
  to.path = "/v1/files" + id;
  to.headers = fileHeaders(h, pd, up ? up->type.c_str() : nullptr);
  if (h.upstream) (void)wire::applyRouter(pd, h.upstream, to);   // E2-PHO4: the one rewrite every router call takes
  rq->method = up ? "POST" : "DELETE";
  rq->host = std::move(to.host);
  rq->port = to.port, rq->tls = to.tls;
  rq->path = std::move(to.path);
  rq->headers = std::move(to.headers);
  rq->timeoutMs = up ? 60000 : 20000;
  // Between turns a message may come in: 20 s and 1 s a 10,000 B (a slow link gets the photo through).
  if (up && homeNow().copying) rq->timeoutMs = std::min<uint32_t>(60000, 20000 + (uint32_t)(up->photo[0].len / 10));
  if (up) rq->body = std::move(up->body), rq->splices = std::move(up->photo);
  return rq;
}
// An upload taken (2xx) whose answer was cut or names no file: as with no answer, so no more go up this turn, each a copy
// nobody could name or delete (review K1).
static bool lostAnswer(const HttpResponse& out, const JsonDocument& resp) {
  return out.status >= 200 && out.status < 300 && !(resp["id"] | "")[0];
}
// E2-PHO4: the router's answer as a direct home's, by its status and two typed fields, never by its words. It may name the
// wait. A 502 or 504 on an upload: its provider gave no answer. A refusal it calls retryable is a "not now", whatever its
// status (413 large_body_busy, 408 body_read_timeout). No credit (402) is no copies, as its 403.
static int routerStatus(int status, const JsonDocument& resp, bool up) {
  homeNow().askedMs = resp["retryAfterMs"] | 0u;
  if (up && (status == 502 || status == 504)) return 0;
  if (status < 500 && (resp["retryable"] | false)) return 429;
  return status == 402 ? 403 : status;
}
__attribute__((noinline)) static int fileCall(const ProviderDeps& pd, const FileHome& h, const std::string& id, FilePost* up,
                                              JsonDocument& resp) {
  const std::unique_ptr<HttpRequest> rq = fileRequest(pd, h, id, up);
  homeNow().askedMs = 0;
  if (!rq || !pd.http) return 0;   // as with no answer: the photo goes as bytes, a deletion waits
  HttpResponse out;
  std::string err;
  pd.http->exec(*rq, out, err);
  (void)deserializeJson(resp, out.body);
  if (h.upstream) out.status = routerStatus(out.status, resp, up);
  const bool lost = up && lostAnswer(out, resp);
  if (lost && err.empty()) err = "the answer to an upload names no file";
  if (!err.empty()) hlog::logf("%s: files: %s", h.slug, err.c_str());
  return lost ? 0 : out.status;
}
#else
static int fileCall(const ProviderDeps& pd, const FileHome& h, const std::string& id, FilePost* up, JsonDocument& resp) {
  JsonDocument filter;
  filter["id"] = true;
  filter["error"]["message"] = true;
  return wire::exchange(pd, h.host, 443, true, up ? "POST" : "DELETE", "/v1/files" + id,
                        fileHeaders(h, pd, up ? up->type.c_str() : nullptr), up ? std::move(up->body) : std::string(),
                        up ? 60000 : 20000, resp, filter, nullptr, up ? &up->photo : nullptr);
}
#endif

// E2-PHO1: the set's worst upload status for the caller that asks (worseUploadStatus). Engine-2 images and the host only:
// engine 1's image keeps its uploader as it was. True (E2-PHO2): the answer closes the home for uploads. By its status:
// a key with no right to files (401, 403), an account without them (404, 405); by its typed code: a full store.
#if NIMBUS_PHOTO_HOMES > 1
static bool noteUpload(int* worst, int code, const JsonDocument& resp) {
  if (!worst) return false;
  *worst = code == kUploadStatusNone ? code : worseUploadStatus(*worst, code);
  if (code != 401 && code != 403 && code != 404 && code != 405 &&
      std::strcmp(resp["error"]["details"]["error_code"] | "", "storage_quota_exceeded") != 0)
    return false;
  homeNow().here().closed = true;
  hlog::logf("photos: no uploads for a day (HTTP %d): sent as bytes", code);
  return true;
}
#else
static inline bool noteUpload(int*, int, const JsonDocument&) { return false; }
#endif

// Engine 1: its router head sends bytes. (Engine 2, which asks for the status, names the router beside the direct keys.)
static inline bool routerSendsBytes(const ProviderDeps& pd, const int* lastStatus) {
#if NIMBUS_PHOTO_HOMES > 1
  if (lastStatus) return false;
#endif
  (void)lastStatus;
  return pd.routerBase && !pd.routerBase().empty();
}

int antUploadImages(const ProviderDeps& pd, orch::TurnImages& imgs, size_t pendingMax, int* lastStatus, uint32_t expiryS,
                    uint8_t home) {
  JsonDocument resp;
  noteUpload(lastStatus, kUploadStatusNone, resp);
  if (routerSendsBytes(pd, lastStatus)) return 0;
  // Back-pressure: an upload is only made when its deletion can be queued, so no photo
  // is ever left at the provider because the delete queue was full.
  const FileHome& h = homeAt(home);
  const size_t waiting = countAt(pendingDeletes(), home);
  if (waiting + imgs.items.size() > pendingMax) {
    hlog::logf("%s: %u uploads still to delete - this turn's photos go inline", h.slug, (unsigned)waiting);
    return 0;
  }
  int uploaded = 0;
  for (size_t i = 0; i < imgs.items.size(); ++i) {
    orch::TurnImage& it = imgs.items[i];
    if (!it.fileId.empty() || !it.bytes || !it.len) continue;
    const std::string kBoundary = boundaryFor(it, imgs.nonce);
    if (kBoundary.empty()) continue;
    FilePost post = uploadBody(h, it, kBoundary, expiryS);
    const int code = fileCall(pd, h, std::string(), &post, resp);
    const bool closed = noteUpload(lastStatus, code, resp);   // review e: any 429, 5xx or no answer stays
    const char* id = resp["id"] | "";
    if (code >= 200 && code < 300 && id[0]) {
      it.fileId = id;
      it.fileHost = h.slug;
      ++uploaded;
      continue;
    }
    hlog::logf("%s: photo %d/%d upload HTTP %d (%s) - sent inline", h.slug, it.k, it.n, code,
               orch::oneLineText(resp["error"]["message"] | "", 80).c_str());
    if (code <= 0 || closed) break;   // the network is down, or no upload is taken: the rest would fail the same way
  }
  if (uploaded) hlog::logf("%s: %d photo(s) uploaded once for this turn", h.slug, uploaded);
  return uploaded;
}

}  // namespace imageparts

size_t pendingUploadDeletes() { return imageparts::pendingDeletes().size(); }

// The deletion at `at` of the queue, asked of the home that holds the copy, with its key of now: true when it is settled
// (deleted, gone, or refused for good).
static bool deleteAt(const ProviderDeps& pd, size_t at) {
  auto& q = imageparts::pendingDeletes();
  const imageparts::FileRef d = q[at];
  const imageparts::FileHome& h = imageparts::homeAt(d.home);
  q.erase(q.begin() + (long)at);
  if (d.e2() && pd.nowMs && pd.nowMs() - d.keptMs >= imageparts::expiryS(d.home) * 1000u) return true;   // its own expiry took it
  JsonDocument resp;
  const int code = imageparts::fileCall(pd, h, "/" + nimbus::orch::plainCopy(d.id), nullptr, resp);
  if ((code >= 200 && code < 300) || code == 404) return true;
  if (code > 0 && code < 500 && code != 429) {   // refused for good (the key changed)
    hlog::logf("%s: photo upload not deleted (HTTP %d) - dropped", h.slug, code);
    return true;
  }
  hlog::logf("%s: photo upload not deleted yet (HTTP %d) - retried later", h.slug, code);
  q.push_back(d);   // kept for a later idle step (a network blip, a 5xx, a rate limit)
  return false;
}

int deletePendingUploads(const ProviderDeps& pd, int max) {
  int done = 0;
  while (!imageparts::pendingDeletes().empty() && done < max && deleteAt(pd, 0)) ++done;
  return done;
}

static UploadDeleteBackoff& deleteWait(uint8_t home) { return imageparts::homeNow().at[home].wait; }
// What a file call left for the next one at that home: none waits after a settled one, else its own wait or the one asked for.
static void settleWait(uint8_t home, bool done, uint32_t nowMs) {
  deleteWait(home).settled(done, nowMs);
#if NIMBUS_PHOTO_HOMES > 1
  if (!done && imageparts::homeNow().askedMs) deleteWait(home).asked(imageparts::homeNow().askedMs);
#endif
}
// The first queued deletion whose home is not waiting; the queue's size: none.
static size_t dueDelete(uint32_t nowMs) {
  const auto& q = imageparts::pendingDeletes();
  size_t i = 0;
  while (i < q.size() && !deleteWait(q[i].home).due(nowMs)) ++i;
  return i;
}
bool uploadDeleteDue(uint32_t nowMs) { return dueDelete(nowMs) < imageparts::pendingDeletes().size(); }
bool uploadDeleteStep(const ProviderDeps& pd, uint32_t nowMs) {
  const size_t at = dueDelete(nowMs);
  if (at >= imageparts::pendingDeletes().size()) return false;
  const uint8_t home = imageparts::pendingDeletes()[at].home;
  const bool done = deleteAt(pd, at);
  settleWait(home, done, nowMs);
  return done;
}

namespace imageparts {
namespace {

// A kept file past its use: unused for kKeptUploadIdleMs, or near the provider's own
// expiry (a reference to it would soon be refused).
constexpr uint32_t kKeptMaxAgeMs = kUploadExpiryS * 1000u - 20u * 60u * 1000u;
bool keptExpired(const FileRef& f, uint32_t nowMs) {
  return nowMs - f.usedMs > f.idleMs || nowMs - f.keptMs > (f.e2() ? ageMaxS(f.home) * 1000u : kKeptMaxAgeMs);
}

// Queue the deletion of every kept file past its use.
int expireKept(uint32_t nowMs) {
  return dropWhere(fileRefs(), [](const FileRef& f, const void* now) { return keptExpired(f, *static_cast<const uint32_t*>(now)); },
                   &nowMs);
}

}  // namespace

// ---- engine 2: a photo's file id across turns (lane RB-W1b) ----------------------------------
namespace {
// The chat's copy of photo `ref` at `home`. (A mark is not compared: openIds lets go every id of another account of the
// home in force before a turn names one.)
FileRef* findRefAt(uint8_t home, const std::string& chat, const std::string& ref) {
  for (auto& f : fileRefs())
    if (!ref.empty() && f.home == home && f.ref == ref.c_str() && f.chat == chat.c_str()) return &f;
  return nullptr;
}
}  // namespace

std::string heldFileId(const std::string& chatKey, const std::string& ref, uint32_t nowMs, const KeptRenew& renew) {
  for (const FileRef& u : unkeptRefs())
    if (!ref.empty() && u.ref == ref.c_str() && u.chat == chatKey.c_str()) return orch::plainCopy(u.id);
  FileRef* f = findRefAt(homeNow().home, chatKey, ref);
  if (!f) return std::string();
  // The provider may no longer hold it (never name it again), or E2-PHO1: at a cold open, kept before the turn's
  // fixed cutoff (it would pass that age inside the next warm window): renewed now, while no cache entry names it.
  const bool renewNow = renew.on && uint64_t(nowMs - f->keptMs) > uint64_t(renew.ageMs) + (nowMs - renew.atMs);
  if (keptExpired(*f, nowMs) || renewNow) {
    dropRef(*f);
    fileRefs().erase(fileRefs().begin() + (f - fileRefs().data()));
    return std::string();
  }
  f->usedMs = nowMs;
  f->pin = g_photoTurn;
  return orch::plainCopy(f->id);
}

namespace {
// E2-PHO1: room for one more kept id at the bound: this chat's longest unused id that the photo turn in flight did not
// name first (a photo out of its view: nothing cached names it), then another chat's longest unused (E2-Z45 item 10: one
// chat's album never takes another chat's photos in view while its own has room); an id the turn in flight named is
// never taken (its request would change). False: every id is pinned. E2-PHO2: the bound and the choice are of the home in
// force, so another home's copies neither leave for lack of a place nor take one. E2-PHO4: unless all homes together hold
// what head.json can name: then the choice is over every home, so no copy is left that a restart forgets and no /clear deletes.
bool roomForOne(const std::string& chatKey, uint32_t nowMs) {
  auto& v = fileRefs();
  const uint8_t home = homeNow().home;
  static_assert(kMaxChatFileRefs == orch::tx::kHeadMaxKeptIds && kMaxAllFileRefs == 2 * kMaxChatFileRefs, "what head.json names");
  const bool here = countAt(v, home) >= kMaxChatFileRefs;   // this home is full (else all of them together may be)
  if (!here && v.size() < kMaxAllFileRefs) return true;
  const auto older = [nowMs](const FileRef& a, const FileRef& b) { return nowMs - a.usedMs < nowMs - b.usedMs; };
  auto pick = v.end();
  for (int own = 1; own >= 0 && pick == v.end(); --own)
    for (auto it = v.begin(); it != v.end(); ++it)
      if ((!here || it->home == home) && !pinned(*it) && (it->chat == chatKey.c_str()) == (own == 1) && (pick == v.end() || older(*pick, *it))) pick = it;
  if (pick == v.end()) return false;
  dropRef(*pick);
  v.erase(pick);
  return true;
}
}  // namespace

bool keepFileId(const std::string& chatKey, const std::string& ref, const std::string& id, uint32_t nowMs, bool pin) {
  if (ref.empty() || id.empty()) return false;
  FileRef fresh;
  FileRef* f = findRefAt(homeNow().home, chatKey, ref);
  homeNow().fresh = true;
  if (!f) {
    fresh.ref = orch::workingCopy(ref);
    fresh.chat = orch::workingCopy(chatKey);
    f = &fresh;
  } else if (f->id != id.c_str()) {
    dropRef(*f);   // a new upload of the same photo replaces the old id
  }
  f->id = orch::workingCopy(id);
  f->usedMs = f->keptMs = nowMs;
  f->idleMs = kKeptIdIdleE2Ms;
  f->pin = pin ? g_photoTurn : 0;
  f->keptAt = 0;
  f->home = homeNow().home;
  f->mark = homeNow().here().mark;
  if (f != &fresh) return true;
  if (roomForOne(chatKey, nowMs)) {
    fileRefs().push_back(std::move(fresh));
    return true;
  }
  if (g_photoTurn) unkeptRefs().push_back(std::move(fresh));   // serves the turn; deleted at its end, never wasted
  else dropRef(fresh);
  return false;
}

namespace {
bool namedIn(const orch::WorkingString& s, const std::vector<std::string>& list) {   // no temporary string
  for (const std::string& e : list)
    if (s == e.c_str()) return true;
  return false;
}
}  // namespace

void pinFor(const std::string& chatKey, const std::vector<std::string>& refs) {
  if (!g_photoTurn) return;
  for (FileRef& f : fileRefs())
    if (f.chat == chatKey.c_str() && namedIn(f.ref, refs)) f.pin = g_photoTurn;
}

namespace {
// Which of a chat's refs `list` names: by their ids, by their photos, or every photo it does not name.
enum class By : uint8_t { Id, Photo, NotPhoto };
struct OfChat {
  const std::string& chat;
  const std::vector<std::string>& list;
  By by;
};
bool ofChat(const FileRef& f, const void* c) {
  const OfChat& o = *static_cast<const OfChat*>(c);
  return f.chat == o.chat.c_str() && namedIn(o.by == By::Id ? f.id : f.ref, o.list) == (o.by != By::NotPhoto);
}
}  // namespace

void forgetFileIds(const std::string& chatKey, const std::vector<std::string>& ids) {
  const OfChat of{chatKey, ids, By::Id};
  for (auto* table : {&fileRefs(), &unkeptRefs()}) dropWhere(*table, ofChat, &of);
}

uint32_t accountOf(const std::string& host, const std::string& basePath, const std::string& key) {
  return fnv(fnv(fnv(2166136261u, host), basePath), key);
}

void openIds(const OpenIds& o) {
  homeNow().home = o.home;
  homeNow().lifeMs = o.lifeMs;
  HomeState& h = homeNow().here();
  const uint32_t mark = o.account ^ kUploadExpiryE2S;
  const uint32_t key = o.key ? fnv(2166136261u, *o.key) : h.key;
  // Another account or key, or a day on: uploads are asked for again.
  if (mark != h.mark || key != h.key || o.nowMs - h.sinceMs >= 24u * 3600000u) {
    h.closed = false;
    h.refused.clear();
  }
  if (!h.closed && h.refused.empty()) h.sinceMs = o.nowMs;
  h.mark = mark;
  h.key = key;
  dropWhere(fileRefs(), [](const FileRef& f, const void* c) {
    const OpenIds& n = *static_cast<const OpenIds*>(c);
    const bool old = n.epoch && f.keptAt && n.epoch > uint64_t(f.keptAt) + ageMaxS(f.home);
    return f.e2() && (old || (f.home == n.home && f.mark != homeNow().here().mark));
  }, &o);
}

bool uploadsClosed() { return homeNow().here().closed; }

void dropPhoto(const std::string& chatKey, const std::string& ref) {
  const std::vector<std::string> one{ref};
  const OfChat of{chatKey, one, By::Photo};
  for (auto* table : {&fileRefs(), &unkeptRefs()}) dropWhere(*table, ofChat, &of);
}

bool takeFreshIds() {
  const bool was = homeNow().fresh;
  homeNow().fresh = false;
  return was;
}

int keepOnlyRefs(const std::string& chatKey, const std::vector<std::string>& refs) {
  const OfChat of{chatKey, refs, By::NotPhoto};
  return dropWhere(fileRefs(), ofChat, &of);
}

std::vector<std::string> keptIdsRecord(const std::string& chatKey, uint32_t nowMs, uint64_t epochNow) {
  std::vector<std::string> out;
  if (!epochNow) return out;
  // Home by home (Anthropic's first: they are what v6.1.0 reads), at most kHeadMaxKeptIds of each, the most recently used
  // first (a restore fills free slots in this order). Together they fit head.json: the table holds no more (kMaxAllFileRefs).
  auto& v = fileRefs();
  char line[160];
  for (uint8_t home = 0; home < kHomes; ++home)
    for (size_t k = 0; k < orch::tx::kHeadMaxKeptIds; ++k) {
      FileRef* f = nullptr;
      for (FileRef& e : v)
        if (!e.listed && e.home == home && e.chat == chatKey.c_str() && (!f || nowMs - e.usedMs < nowMs - f->usedMs)) f = &e;
      if (!f) break;
      f->listed = true;
      if (!f->keptAt) f->keptAt = (uint32_t)(epochNow - (nowMs - f->keptMs) / 1000u);
      const int n = std::snprintf(line, sizeof line, "%s %s %llu %llu %08lx %u", f->ref.c_str(), f->id.c_str(),
                                  (unsigned long long)f->keptAt, (unsigned long long)(epochNow - (nowMs - f->usedMs) / 1000u),
                                  (unsigned long)f->mark, (unsigned)home);
      // An entry head.json cannot hold (headWithinLimits would refuse the whole head) is not recorded: that id is
      // uploaded again after a restart.
      if (n > 0 && (size_t)n <= orch::tx::kHeadMaxString) out.push_back(line);
    }
  for (FileRef& e : v) e.listed = false;
  return out;
}

namespace {
// One entry of head.json's kept ids as the table's; false: malformed, of a home this release does not know, no clock to
// age it by, or the provider may not hold it any more. An entry of v6.1.0 has no home: it knew Anthropic only.
bool recorded(const std::string& e, uint32_t nowMs, uint64_t epochNow, FileRef& f) {
  char ref[40], id[96];
  unsigned long long kept = 0, used = 0;
  unsigned long mark = 0;
  unsigned home = 0;
  if (std::sscanf(e.c_str(), "%39s %95s %llu %llu %lx %u", ref, id, &kept, &used, &mark, &home) < 5 || home >= kHomes ||
      kept > epochNow || used > epochNow || epochNow - kept >= ageMaxS((uint8_t)home))
    return false;
  f.ref = ref;
  f.id = id;
  f.keptAt = (uint32_t)kept;
  f.keptMs = nowMs - (uint32_t)(epochNow - kept) * 1000u;
  f.usedMs = nowMs - (uint32_t)(epochNow - used) * 1000u;
  f.idleMs = kKeptIdIdleE2Ms;
  f.mark = (uint32_t)mark;
  f.home = (uint8_t)home;
  return true;
}
}  // namespace

void restoreKeptIds(const std::string& chatKey, const std::vector<std::string>& record, uint32_t nowMs, uint64_t epochNow) {
  // Round 3: a restore only fills free slots, in the record's order (the most recently used first); it never evicts
  // (another chat's ids, or ids it just restored). The rest are not restored: their copies are deleted.
  if (!epochNow || restoredBefore(chatKey)) return;   // once a boot, and not before the clock is set
  for (const std::string& e : record) {
    FileRef f;
    if (!recorded(e, nowMs, epochNow, f)) continue;
    f.chat = orch::workingCopy(chatKey);
    const FileRef* have = findRefAt(f.home, chatKey, f.ref.c_str());
    if (have && have->id == f.id) continue;
    if (have || countAt(fileRefs(), f.home) >= kMaxChatFileRefs || fileRefs().size() >= kMaxAllFileRefs) dropRef(f);
    else fileRefs().push_back(std::move(f));   // pinned only when the turn names it
  }
}

int dropChatFileIds(const std::string& chatKey, const std::vector<std::string>& record, uint32_t nowMs, uint64_t epochNow) {
  const size_t was = pendingDeletes().size();
  restoreKeptIds(chatKey, record, nowMs, epochNow);   // those only head.json names, then every one
  keepOnlyRefs(chatKey, {});
  // E2-PHO4: the conversation's are asked now, also those queued before (a summary's), whatever a refused upload made their
  // homes wait for (another home's wait stays).
  for (const FileRef& f : pendingDeletes())
    if (f.chat == chatKey.c_str()) homeNow().at[f.home].wait = {};
  return (int)(pendingDeletes().size() - was);
}

#ifndef ARDUINO
void keepEngine1RefForTest(const std::string& chatKey, const std::string& ref, const std::string& id, uint32_t nowMs) {
  setLoopChat(chatKey, nowMs);
  keepRef(ref, id);
}

void loseKeptIdsForTest() {
  fileRefs().clear();
  unkeptRefs().clear();
  pendingDeletes().clear();
  restoredChats().clear();
  const HomeNow was = homeNow();   // the account is set anew before any use; kept so a test's own ids are at it
  homeNow() = HomeNow{};
  homeNow().home = was.home;
  for (uint8_t i = 0; i < kHomes; ++i) homeNow().at[i].mark = was.at[i].mark;
  goneHead = 0;
}
#endif

bool forgetFileIdsOn404(const std::string& chatKey, const std::vector<std::string>& named, int httpStatus) {
  if (httpStatus != 404 || named.empty()) return false;
  // Round 3: by status alone, every id the request named (at most the turn's photos in view): the resend carries only
  // fresh ids, so a second 404 is the model's. No word of the answer is read.
  forgetFileIds(chatKey, named);
  hlog::logf("%s: 404: %u photo ids forgotten", homeAt(homeNow().home).slug, (unsigned)named.size());
  return true;
}

}  // namespace imageparts

bool keptUploadsDue(uint32_t nowMs) {
  for (const auto& f : imageparts::fileRefs())
    if (imageparts::keptExpired(f, nowMs)) return true;
  return false;
}

int tendKeptUploads(uint32_t nowMs) { return imageparts::expireKept(nowMs); }

int uploadTurnPhotos(const ProviderDeps& pd, nimbus::orch::TurnImages& imgs, int* lastStatus) {
  int status = kUploadStatusNone;
  if (imageparts::uploadsClosed()) return 0;
#if NIMBUS_PHOTO_HOMES > 1
  const imageparts::HomeNow& n = imageparts::homeNow();
  if (n.copying && lastStatus && imageparts::fnv(2166136261u, pd.key(imageparts::homeAt(n.home).slug)) != n.at[n.home].key)
    return *lastStatus = kUploadOtherKey, 0;
#endif
  return imageparts::antUploadImages(pd, imgs, imageparts::kMaxPendingDeletesE2, lastStatus ? lastStatus : &status,
                                     imageparts::kUploadExpiryE2S, imageparts::homeNow().home);
}
int dropChatPhotoCopies(const std::string& chatKey, const std::vector<std::string>& record, uint32_t nowMs, uint64_t epochNow) {
  return imageparts::dropChatFileIds(chatKey, record, nowMs, epochNow);
}

int photoHomeOf(const std::string& provider) {
  for (uint8_t i = 0; i < imageparts::kHomes && i < 2; ++i)
    if (provider == imageparts::homeAt(i).slug) return i;
  return -1;
}

uint32_t keptIdRenewAge(const std::string& chatKey, uint32_t nowMs, uint32_t lifetimeMs) {
  for (const auto& f : imageparts::fileRefs())   // a request named one of the chat's ids of this home inside the lifetime: warm
    if (f.home == imageparts::homeNow().home && f.chat == chatKey.c_str() && nowMs - f.usedMs <= lifetimeMs) return 0;
  const uint32_t maxAge = imageparts::ageMaxS(imageparts::homeNow().home) * 1000u;
  return lifetimeMs < maxAge ? maxAge - lifetimeMs : 1;
}

namespace imageparts {
void setPhotoTurn(bool on) {
  static uint32_t serial = 0;
  if (!on) {   // the turn's unkept ids: their deletion queued (they live at the provider until deleted, at most 30 days)
    for (const FileRef& u : unkeptRefs()) dropRef(u);
    unkeptRefs().clear();
  }
  if (on && ++serial == 0) ++serial;   // never 0 while on
  g_photoTurn = on ? serial : 0;
}
}  // namespace imageparts

#if NIMBUS_PHOTO_HOMES > 1
namespace {
// What came of one upload.
enum class Took : uint8_t {
  Yes,       // the copy is made and its id kept
  Refused,   // this photo by itself: not asked again before openIds opens anew
  Down,      // a rate limit, the server, a full delete queue: no more for now
  Lost,      // no answer: no more for now, and this photo not a second time by itself (the provider may hold the file, and
             // nobody could name or delete it)
  OtherKey   // between turns: the owner changed the key since
};

// The photo as a set of one (the uploader's shape; it never owns the bytes). On the heap, made by a frame of its own: the
// upload runs deep in a turn on the poll task's stack. Null: no memory for it.
__attribute__((noinline)) std::unique_ptr<nimbus::orch::TurnImages> setOfOne(const std::string& ref, const CardCopy& copy) {
  std::unique_ptr<nimbus::orch::TurnImages> one(new (std::nothrow) nimbus::orch::TurnImages());
  if (!one) return one;
  one->items.push_back(nimbus::orch::TurnImage{});   // the vector's one realloc path (push_back of a value)
  nimbus::orch::TurnImage& it = one->items.back();
  it.ref.assign(ref, 1, std::string::npos);
  it.mime = copy.mime;
  it.bytes = copy.bytes;
  it.len = copy.len;
  it.k = it.n = 1;
  return one;
}

// Photo `ref` of `chat` uploaded from `copy` to the home in force. `id`: its new id, also when the table had no room to keep
// it (it then serves the turn in flight).
Took uploadPhoto(const std::string& chat, const std::string& ref, const CardCopy& copy, const PhotoIo& io, uint32_t nowMs,
                 std::string& id) {
  id.clear();
  if (!copy.bytes || !copy.len || !io.upload || ref.size() < 2 || ref[0] != 'p') return Took::Down;
  const std::unique_ptr<nimbus::orch::TurnImages> one = setOfOne(ref, copy);
  int status = 0;
  if (one && io.upload(io.ctx, *one, status) > 0) id.swap(one->items[0].fileId);
  if (!id.empty()) {
    imageparts::keepFileId(chat, ref, id, nowMs);
    return Took::Yes;
  }
  if (status <= 0) return Took::Lost;
  if (status == kUploadOtherKey) return Took::OtherKey;
  if (uploadsDownStatus(status) || status < 400) return Took::Down;
  // At the bound the oldest goes, never this one: a photo in view that is not in the list would go up again in every request
  // (review K3; a turn has 40 in view at the most).
  auto& refused = imageparts::homeNow().here().refused;
  if (refused.size() >= 64) refused.erase(refused.begin());
  refused.push_back(nimbus::orch::workingCopy(ref));
  return Took::Refused;
}

// The home in force would take an upload of photo `ref`.
bool mayUpload(const std::string& ref) {
  const auto& h = imageparts::homeNow().here();
  return !h.closed && std::find(h.refused.begin(), h.refused.end(), ref.c_str()) == h.refused.end();
}

#ifndef ARDUINO
int g_testStayKB = -1, g_testFirstKB = -1;
#endif
}  // namespace

namespace imageparts {
#ifndef ARDUINO
void setPhotoLimitsForTest(int stayKB, int firstKB) { g_testStayKB = stayKB, g_testFirstKB = firstKB; }
#endif

bool openForms(uint32_t inView) {
  namespace caps = nimbus::orch::caps;
  HomeNow& h = homeNow();
  static_assert(kHomes == 4 && (int)caps::Slot::Anthropic == 0 && (int)caps::Slot::OpenAI == 1, "kFileHomes: the two slots, twice");
  const caps::ProviderRow* row = caps::providerOf(caps::builtinCaps(), (caps::Slot)(h.home % 2));
  uint32_t stay = row ? row->photoStayKB : 0, first = row ? row->photoFirstKB : 0;
#ifndef ARDUINO
  if (g_testStayKB >= 0) stay = (uint32_t)g_testStayKB;
  if (g_testFirstKB >= 0) first = (uint32_t)g_testFirstKB;
#endif
  h.stay = stay && inView <= stay * 1000u;
  h.firstLeft = first * 1000u;
  return h.stay;
}

bool copyDue(const WantedCopies& w, uint32_t nowMs) {
  return w.next < w.refs.size() && homeNow().at[w.home].wait.due(nowMs);
}

namespace {
struct Copying {   // a photo turn of its own, ended on every way out
  Copying() { homeNow().copying = true, setPhotoTurn(true); }
  ~Copying() { setPhotoTurn(false), homeNow().copying = false; }
};
}  // namespace

bool copyStep(WantedCopies& w, const std::string& chatKey, const PhotoIo& io, uint32_t nowMs) {
  const Copying turn;
  homeNow().home = w.home;   // the next turn opens its own
  pinFor(chatKey, w.refs);   // no copy of a photo in view gives up its place in the table for another
  bool asked = false, made = false;
  while (!asked && w.next < w.refs.size()) {
    const std::string& ref = w.refs[w.next++];
    CardCopy copy;
    if (findRefAt(w.home, chatKey, ref) || !mayUpload(ref) || !io.read(io.ctx, ref, copy)) continue;
    std::string id;
    const Took took = uploadPhoto(chatKey, ref, copy, io, nowMs, id);
    if (io.drop) io.drop(io.ctx, ref);
    if (took == Took::OtherKey) return w.refs.clear(), false;
    asked = true;
    made = took == Took::Yes;
    w.next -= took == Took::Down;   // still wanted
    settleWait(w.home, took < Took::Down, nowMs);
  }
  return made;
}
}  // namespace imageparts

void TurnPhotoIds::begin(const std::string& chatKey) {
  chat_ = chatKey;
  renewKnown_ = down_ = false;
  bytes_.clear();
  imageparts::homeNow().stay = false;
  imageparts::homeNow().firstLeft = 0;
  imageparts::setPhotoTurn(true);
}

// The renewal rule, fixed at the turn's first photo (after the engine put head.json's ids back after a restart).
const KeptRenew& TurnPhotoIds::renew(uint32_t nowMs) {
  if (renewKnown_) return renew_;
  renewKnown_ = true;
  renew_.ageMs = keptIdRenewAge(chat_, nowMs, imageparts::homeNow().lifeMs);
  renew_.atMs = nowMs;
  renew_.on = renew_.ageMs != 0;
  return renew_;
}

void TurnPhotoIds::end() {
  chat_.clear();
  imageparts::setPhotoTurn(false);
}

bool TurnPhotoIds::held(Ask& a, uint32_t nowMs) {
  a.id = imageparts::heldFileId(chat_, a.ref, nowMs, renew(nowMs));
  return !a.id.empty();
}

// E2-FIX610: the photo was deleted here, so its copies go too, at every home.
bool TurnPhotoIds::goneHere(Ask& a, const PhotoIo& io) {
  if (!io.gone || !io.gone(io.ctx, a.ref)) return false;
  imageparts::dropPhoto(chat_, a.ref);
  a.id.clear();
  return true;
}

// A copy may be made before the request. E2-PHO4: never through the Cumulo router: the photos go as bytes, which it always
// takes, and the copy is made after the reply. So a request sent again because it does not know a number names none.
static bool mayUploadNow(bool down, const std::string& ref) {
  return !down && !imageparts::routerHome(imageparts::homeNow().home) && mayUpload(ref);
}

// The photo read, for the first time in this turn: bytes while the room for them lasts, else by a copy (the bytes dropped
// after: the request names the id), else bytes within the planner's inline budget, else dropped (its line).
TurnPhotoIds::Form TurnPhotoIds::fromCard(Ask& a, const PhotoIo& io, uint32_t nowMs) {
  uint32_t& left = imageparts::homeNow().firstLeft;
  const bool fits = a.copy.len <= left;
  if (fits) left -= (uint32_t)a.copy.len;
  if (!fits && ((imageparts::homeNow().stay && held(a, nowMs)) || mayUploadNow(down_, a.ref))) {
    const Took took = a.id.empty() ? uploadPhoto(chat_, a.ref, a.copy, io, nowMs, a.id) : Took::Yes;
    down_ = down_ || took >= Took::Down;
    if (took == Took::Yes) {
      if (io.drop) io.drop(io.ctx, a.ref);
      return Form::Id;
    }
  }
  if (fits || a.inlineOk) {
    bytes_.push_back(a.ref);
    return Form::Inline;
  }
  left = 0;   // so no other photo is read only to be left out
  if (io.drop) io.drop(io.ctx, a.ref);   // past the inline budget: its line, the copy not held
  return Form::None;
}

TurnPhotoIds::Form TurnPhotoIds::form(Ask& a, const PhotoIo& io, uint32_t nowMs) {
  const bool given = std::find(bytes_.begin(), bytes_.end(), a.ref) != bytes_.end();
  const imageparts::HomeNow& h = imageparts::homeNow();
  if (!given && !h.stay && held(a, nowMs)) return goneHere(a, io) ? Form::None : Form::Id;
  if (!given && !a.inlineOk && !h.firstLeft && !mayUploadNow(down_, a.ref)) return Form::None;   // no read at all: its line
  if (io.read(io.ctx, a.ref, a.copy)) return given ? Form::Inline : fromCard(a, io, nowMs);
  // Not read (the card away, no memory for it): by its copy, if one is held.
  return !goneHere(a, io) && !given && held(a, nowMs) ? Form::Id : Form::None;
}
#endif

}  // namespace providers
}  // namespace agent
