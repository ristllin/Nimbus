#pragma once
// Lane E2-PHO1 (v6.1.0 item H1): photos stay real images. The owner: "I want to keep photos in full not sentences,
// this impacts answer quality significantly... the sentence is a fallback only." Through the plain engine and each
// provider wire with the PRODUCT's photo caps (plain/photo_caps.h deviceViewCapacity and withPhotoBudget, which the
// device binding and ChatBinding::viewCapNow call), a person's chat as the device runs it (stable prefix, the owner's
// cache lifetime), a scripted provider, the card's copy (txb::Battery::photoStore) and, on a direct Anthropic key, the
// PRODUCT's photo-id composition (providers::TurnPhotoIds, which the device's photo hook runs) over a fake Files API.
#include <unity.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "nimbus/harness/plain/photo_caps.h"
#include "nimbus/orch/request_budget.h"   // the device link's upload and pacing model
#include "nimbus/orch/router_reasons_e2.h"   // the contract's table (RouterState)
#include "photo_tests.h"
#include "providers/image_parts.h"

namespace photo_budget_tests {

namespace tx = nimbus::orch::tx;
namespace plain = agent::plain;
namespace sp = harness_test::scripted;
namespace caps = nimbus::orch::caps;
namespace ip = agent::providers::imageparts;
namespace pv = agent::providers;
using photo_tests::has;
using photo_tests::jpeg;
using photo_tests::pixelsOf;

// The wires a photo goes out on.
// OpenAI: a direct key whose uploads are not taken (bytes); OpenAIId: lane E2-PHO2, by file id.
// CumuloAnthropic, CumuloOpenAI: lane E2-PHO4, through the router with copies kept there (RouterFake below); Routed*: as before it.
enum class Wire : uint8_t { AnthropicId, AnthropicInline, OpenAI, Mistral, RoutedAnthropic, RoutedOpenAI, RoutedMistral, Zai, OpenAIId, CumuloAnthropic, CumuloOpenAI };
inline const char* wireName(Wire w) {
  static const char* const kNames[] = {"anthropic by id", "anthropic inline", "openai", "mistral", "routed anthropic",
                                       "routed openai",   "routed mistral",   "zai",    "openai by id",
                                       "cumulo to anthropic", "cumulo to openai"};
  return kNames[(int)w];
}
inline bool rowOf(caps::Slot slot, bool routed, txb::Row& out) {
  for (const txb::Row& r : txb::tableRows())
    if (r.slot == slot && r.routed == routed) {
      out = r;
      return true;
    }
  return false;
}
inline bool cumuloWire(Wire w) { return w == Wire::CumuloAnthropic || w == Wire::CumuloOpenAI; }
inline bool idWire(Wire w) { return w == Wire::AnthropicId || w == Wire::OpenAIId || cumuloWire(w); }
inline bool inlineWire(Wire w) { return !idWire(w) && w != Wire::Zai; }
inline bool routedWire(Wire w) {
  return w == Wire::RoutedAnthropic || w == Wire::RoutedOpenAI || w == Wire::RoutedMistral || cumuloWire(w);
}
// Where a wire's copies live (image_parts.cpp kFileHomes).
inline int homeOfWire(Wire w) {
  return w == Wire::OpenAIId ? 1 : w == Wire::CumuloAnthropic ? 2 : w == Wire::CumuloOpenAI ? 3 : 0;
}

// Fills whose pixels never show up inside another's: a fill's base64 is one 4-character group repeated, so no group may
// be a rotation of another's ('g' and 'v' are: "Z2dn" sits inside "dnZ2dnZ2").
inline char fillOf(int i) {
  static std::string fills;
  if (fills.empty()) {
    std::vector<std::string> taken;
    for (int ch = 33; ch < 127 && fills.size() < 48; ++ch) {
      const std::string g = pixelsOf((char)ch).substr(0, 4);
      bool clash = false;
      for (const std::string& t : taken)
        for (int r = 0; r < 4 && !clash; ++r) clash = (t + t).substr((size_t)r, 4) == g;
      if (clash) continue;
      taken.push_back(g);
      fills += (char)ch;
    }
  }
  return fills[(size_t)i % fills.size()];
}
inline std::string hexOf(int i) {
  char b[16];
  std::snprintf(b, sizeof b, "%08x", 0xa0000000u + (unsigned)i);
  return b;
}
inline std::string refOf(int i) { return "p" + hexOf(i); }

enum class Form : uint8_t { None, Pixels, Id, Line };
inline const char* formName(Form f) {
  static const char* const kNames[] = {"none", "pixels", "id", "line"};
  return kNames[(int)f];
}
inline bool isImage(Form f) { return f == Form::Pixels || f == Form::Id; }

struct Opts {
  Wire wire = Wire::AnthropicId;
  uint16_t setting = tx::kPhotosInViewDefault;   // the owner's e2_photos_in_view
  uint16_t cacheMin = 5;                         // the owner's e2_cache_min
  bool noCard = false;                           // the card cannot give an earlier photo back
  // E2-PHO3: the two limits of the provider row in KB, for the tests whose subject is the copies themselves: 0 and 0, a
  // photo with no copy is uploaded before the request that shows it. -1: the product's own (photo_forms_tests.h).
  int stayKB = 0, firstKB = 0;
  bool copiesAfter = false;   // every turn is followed by the idle steps that make its copies
  std::string model;          // E2-FBK1: another model than the wire's own ("": its own)
};

inline caps::Slot slotOfWire(Wire w) {
  switch (w) {
    case Wire::OpenAI: case Wire::RoutedOpenAI: case Wire::OpenAIId: case Wire::CumuloOpenAI: return caps::Slot::OpenAI;
    case Wire::Mistral: case Wire::RoutedMistral: return caps::Slot::Mistral;
    case Wire::Zai: return caps::Slot::Zai;
    default: return caps::Slot::Anthropic;
  }
}

// Lane E2-PHO4: the Cumulo router as its contract describes it (tools/router_contract/router-refusal-contract-cloud.md, "Photo
// copies at Anthropic and OpenAI"): what the test sets of it. Its answers are FilesApi's (uploads, deletions) and
// routerAnswers' (requests that name a photo).
struct RouterState {
  bool old = false;          // a router of before the copies: no upload, no number
  bool off = false;          // the owner's switch: no upload, no naming; deletions go on
  std::string uploadReason;  // every upload is refused with this reason ("": it is taken)
  std::string deleteReason;  // every deletion
  std::string nameReason;    // the next requests that name a photo, nameTimes of them (-1: every one), whatever it says to uploads
  int nameTimes = 1;
  uint32_t retryAfterMs = 0; // the wait a refusal names
  std::set<std::string> revoked;   // keys that are no longer good
  int refusedUploads = 0, refusedRequests = 0, deletions = 0;
};
// A refusal as the router writes it, status and retryable from the contract's table.
inline std::string routerBody(const std::string& reason, int& status, uint32_t retryAfterMs = 0) {
  for (const nimbus::orch::RouterReasonRow& r : nimbus::orch::kRouterReasonsE2)
    if (reason == r.reason) {
      status = r.http;
      return "{\"error\":\"" + reason + "\",\"reason\":\"" + reason + "\",\"message\":\"words nobody reads\",\"charged\":false,\"retryable\":" +
             (r.retryable ? "true" : "false") + (retryAfterMs ? ",\"retryAfterMs\":" + std::to_string(retryAfterMs) : std::string()) + "}";
    }
  TEST_FAIL_MESSAGE(reason.c_str());
  return std::string();
}

// One chat on one wire, with its photos and (on a direct Anthropic or OpenAI key) its uploads: the product's uploader over a
// fake Files API at both homes (FilesApi below).
struct Chat {
  std::unique_ptr<txb::Battery> b;
  Opts o;
  int photos = 0, uploads = 0, attempts = 0;
  uint32_t uploadTimeoutMs = 0;   // the last upload's
  int failStatus = 0;    // the fake Files API answers this status (0: every upload succeeds; -1: no answer)
  std::string failBody = "{}";
  std::set<std::string> reads;         // photos read from the card (the test clears it)
  std::vector<std::string> heldRefs;   // card copies the photo-id composition holds (read, not dropped)
  int maxHeld = 0;
  std::vector<int> albumOf;    // each photo's message (album) number
  std::map<std::string, std::string> ids;   // ref -> its newest upload's id
  std::map<std::string, uint32_t> uploadedMs;   // id -> when it was uploaded (the device clock)
  struct Copy {   // E2-FIX610: one file in a provider's account (`home`: 0 Anthropic, 1 OpenAI)
    std::string ref, key;
    uint64_t born = 0;
    bool deleted = false;
    int home = 0;
  };
  // The key of a home the head is not at (E2-PHO2); 2 and 3 are one Cumulo key ("<account>-<n>").
  std::string keys[4] = {"sk-fake-battery", "sk-other-battery", "ck-one-first", "ck-one-first"};
  RouterState router;
  std::vector<sp::Step> script;   // the model's answers behind the router, one an accepted request
  std::map<std::string, Copy> account;   // every upload ever made, by its id
  std::set<std::string> deletedHere;     // photos whose file was deleted from the card (not one the card cannot read now)
  std::vector<std::string> arriving;        // this turn's photo refs
  pv::TurnPhotoIds turnIds;

  ~Chat() { ip::setPhotoLimitsForTest(-1, -1); }
  explicit Chat(const Opts& opts) : o(opts) {
    ip::loseKeptIdsForTest();
    ip::setPhotoLimitsForTest(o.stayKB, o.firstKB);
    txb::Row row;
    const caps::Slot slot = slotOfWire(o.wire);
    if (slot != caps::Slot::Anthropic || routedWire(o.wire)) {
      TEST_ASSERT_TRUE_MESSAGE(rowOf(slot, routedWire(o.wire), row), wireName(o.wire));
      b.reset(new txb::Battery(row));
    } else {
      b.reset(new txb::Battery());
    }
    if (!o.model.empty()) b->modelOverride = o.model;
    b->viewCap = plain::withPhotoBudget(plain::deviceViewCapacity(), o.setting);   // the product's caps
    b->stablePrefix = true;   // a person's chat, as the device runs it
    b->longCache = o.cacheMin == tx::kCacheMinLong;
    if (o.noCard) b->photoStore["pffffffff"] = jpeg('~', 16);   // the hook stays installed, as on the device
    if (homeNow()) b->headKeyText = keys[homeNow()];
    installHook();
  }
  int homeNow() const { return homeOfWire(o.wire); }
  // The device's PhotoIdsTurn: the photos of this head go by their copies.
  bool goesById() const {
    if (!idWire(o.wire)) return false;
    const char* const slot = homeNow() % 2 ? "openai" : "anthropic";
    return plain::photoHomeOfHead(slot, b->modelOverride.empty() ? "claude-sonnet-5-5" : b->modelOverride, routedWire(o.wire), b->dialect) >= 0;
  }
  std::string keyAt(int home) const {
    const bool same = home == homeNow() || (home >= 2 && homeNow() >= 2);
    return idWire(o.wire) && same ? b->headKeyText : keys[home];
  }
  void setKey(const std::string& k) { storeKey(homeNow(), b->headKeyText = k); }
  void storeKey(int home, const std::string& k) {
    keys[home] = k;
    if (home >= 2) keys[2] = keys[3] = k;
  }
  void behindRouter();   // the model's requests go through routerAnswers
  void installHook() {
    if (cumuloWire(o.wire)) behindRouter();
    b->photoHook = b->photoInline = nullptr;
    b->aroundBoot = [this](bool on) {   // the device's PhotoIdsTurn around chatFor's boot; a restart has no intake's set
      arriving.clear();
      if (on && goesById() && b->epoch) turnIds.begin(b->chatKey);   // (not before the clock is set)
      if (!on) turnIds.end();
    };
    if (!idWire(o.wire)) return;
    b->photoHook = [this](const std::string& ref, plain::PhotoBytes& px) { return hook(ref, px); };
    b->photoInline = [this](const std::string& ref, plain::PhotoBytes& px) {   // the device's photoInlineFor
      const auto it = b->photoStore.find(ref);
      if (it == b->photoStore.end()) return tx::Status::fail(tx::Err::NotFound, "rig.photoInline");
      px.fileId.clear();
      px.bytes = reinterpret_cast<const uint8_t*>(it->second.data()), px.len = it->second.size(), px.mime = "image/jpeg";
      return tx::Status::success();
    };
  }
  // E2-PHO2: the owner picks another model: the chat's binding is built anew on it; the kept ids and the queue stay.
  void switchTo(Wire w) {
    if (idWire(o.wire)) storeKey(homeNow(), b->headKeyText);
    o.wire = w;
    txb::Row row;
    TEST_ASSERT_TRUE_MESSAGE(rowOf(slotOfWire(w), routedWire(w), row), wireName(w));
    b->dialect = row.dialect;
    b->hostOverride = row.host;
    b->modelOverride = txb::turnModel(row);
    b->routed = row.routed;
    b->model.chatShape = row.slot == caps::Slot::Mistral ? sp::ChatShape::Mistral
                         : row.slot == caps::Slot::Zai   ? sp::ChatShape::Zai
                                                         : sp::ChatShape::OpenAI;
    b->headKeyText = idWire(w) ? keys[homeNow()] : std::string("sk-elsewhere");
    installHook();
    TXB_OK(b->powerCycle());
  }
  int upload(nimbus::orch::TurnImages& s, int& status);   // the product's uploader over FilesApi
  // The device's photo hook (orchestrator_plain.cpp photoFor / photoByForm) over the product's composition: an arriving
  // photo from the intake's RAM set (here photoStore); an earlier one by its held id with no card read, else its card copy
  // (photoStore: a missing entry is a card that cannot give it back).
  bool isArriving(const std::string& ref) const { return std::find(arriving.begin(), arriving.end(), ref) != arriving.end(); }
  bool unread = false;   // the last read found no copy
  pv::PhotoIo io() {
    pv::PhotoIo io;
    io.ctx = this;
    io.read = [](void* self, const std::string& ref, pv::CardCopy& copy) {   // the device keeps one copy a photo a turn (carriedPhoto)
      Chat& c = *static_cast<Chat*>(self);
      const auto it = c.b->photoStore.find(ref);
      if ((c.unread = it == c.b->photoStore.end())) return false;
      copy.bytes = reinterpret_cast<const uint8_t*>(it->second.data()), copy.len = it->second.size();
      c.reads.insert(ref);
      if (c.isArriving(ref)) return true;
      auto& held = c.heldRefs;
      if (std::find(held.begin(), held.end(), ref) == held.end()) held.push_back(ref);
      c.maxHeld = std::max(c.maxHeld, (int)held.size());
      return true;
    };
    io.gone = [](void* self, const std::string& ref) {   // E2-FIX610: the card answers and has no such file
      const Chat& c = *static_cast<Chat*>(self);
      return !c.isArriving(ref) && c.deletedHere.count(ref) > 0;
    };
    io.drop = [](void* self, const std::string& ref) {
      auto& held = static_cast<Chat*>(self)->heldRefs;
      held.erase(std::remove(held.begin(), held.end(), ref), held.end());
    };
    io.upload = [](void* self, nimbus::orch::TurnImages& one, int& status) { return static_cast<Chat*>(self)->upload(one, status); };
    return io;
  }
  tx::Status hook(const std::string& ref, plain::PhotoBytes& px) {
    const bool inlineOk = px.inlineOk;
    px = plain::PhotoBytes{};
    if (!turnIds.on()) {   // the device's photoFor with its ids off: no copy past the inline budget
      const auto it = b->photoStore.find(ref);
      if (it == b->photoStore.end() || (!inlineOk && !isArriving(ref)))
        return tx::Status::fail(inlineOk ? tx::Err::NotFound : tx::Err::Busy, "rig.carried");
      px.bytes = reinterpret_cast<const uint8_t*>(it->second.data()), px.len = it->second.size(), px.mime = "image/jpeg";
      return tx::Status::success();
    }
    unread = false;
    pv::TurnPhotoIds::Ask a;
    a.ref = ref;
    a.inlineOk = inlineOk;
    const pv::TurnPhotoIds::Form f = turnIds.form(a, io(), b->ms);
    if (f == pv::TurnPhotoIds::Form::None) return tx::Status::fail(unread ? tx::Err::NotFound : tx::Err::Busy, "rig.form");
    px.mime = "image/jpeg";
    if (f == pv::TurnPhotoIds::Form::Id) px.fileId = a.id;
    else px.bytes = a.copy.bytes, px.len = a.copy.len;
    return tx::Status::success();
  }
  // E2-PHO3: the device's step after the reply (photoCopyStep), once if a copy is due; true: one was made.
  bool copyStep() {
    if (!b->engine || !b->engine->photoCopyDue()) return false;
    const bool made = b->engine->photoCopyStep(io());
    heldRefs.clear();
    return made;
  }
  std::vector<tx::Part> album(int n, size_t size = 60000) {
    std::vector<tx::Part> parts;
    const int albumNo = albumOf.empty() ? 0 : albumOf.back() + 1;
    for (int k = 0; k < n; ++k, ++photos) {
      albumOf.push_back(albumNo);
      b->photoStore[refOf(photos)] = jpeg(fillOf(photos), size);
      parts.push_back(photo_tests::photoPart(refOf(photos), size));
    }
    return parts;
  }
  void openTurn(const std::vector<tx::Part>& parts) {
    arriving.clear();
    for (const tx::Part& p : parts) arriving.push_back(p.ref);
    if (goesById()) turnIds.begin(b->chatKey);
  }
  void closeTurn() {
    turnIds.end();
    if (o.noCard)   // the card cannot give them back: only the intake's RAM copy served this turn
      for (const std::string& r : arriving) b->photoStore.erase(r);
    heldRefs.clear();
  }
  tx::Status turnWith(const std::string& text, plain::TurnOutcome& out, std::vector<tx::Part> parts, std::vector<sp::Step> steps) {
    if (!b->engine) {   // as the device: the chat's binding boots before the turn opens
      const tx::Status booted = b->boot();
      if (!booted.ok()) return booted;
    }
    for (sp::Step& s : steps) {
      if (cumuloWire(o.wire)) script.push_back(std::move(s));   // answered by routerAnswers
      else b->model.push(std::move(s));
    }
    openTurn(parts);
    const tx::Status st = b->owner(text, out, std::move(parts));
    closeTurn();
    while (o.copiesAfter && copyStep()) {
    }
    return st;
  }
  tx::Status turn(const std::string& text, plain::TurnOutcome& out, std::vector<tx::Part> parts = {}) {
    return turnWith(text, out, std::move(parts), {sp::say("ok")});
  }
  const std::string& last() const { return b->model.requests().back().body; }
  Form formIn(const std::string& body, int i) const {
    if (has(body, pixelsOf(fillOf(i)))) return Form::Pixels;
    if (!namedId(body, i).empty()) return Form::Id;
    if (has(body, "[photo " + refOf(i))) return Form::Line;
    return Form::None;
  }
  bool image(const std::string& body, int i) const { return isImage(formIn(body, i)); }
  // The file id photo i goes by in `body` ("": none).
  static std::string namedId(const std::string& body, int i) {
    size_t at = body.find("\"file_id\":\"file_" + hexOf(i) + "_");
    if (at == std::string::npos) at = body.find("\"file_id\":\"file-" + hexOf(i) + "-");   // OpenAI's
    if (at == std::string::npos) at = body.find("\"file_id\":\"cph1_file_" + hexOf(i) + "_");   // the router's numbers
    if (at == std::string::npos) at = body.find("\"file_id\":\"cph1_file-" + hexOf(i) + "-");
    if (at == std::string::npos) return std::string();
    const size_t from = at + 11, end = body.find('"', from);
    return body.substr(from, end - from);
  }
  void restart() {
    ip::loseKeptIdsForTest();   // a power cut loses the RAM table and the queue
    TXB_OK(b->powerCycle());
  }
};

// The Files API of both homes, for the product's uploader and its delete step. Files belong to a workspace or project:
// "sk-<workspace>-<key>". It fails the test when a home is asked with another's key, shape or id.
struct FilesApi : agent::HttpTransport {
  Chat& c;
  explicit FilesApi(Chat& chat) : c(chat) {}
  static std::string workspaceOf(const std::string& key) { return key.substr(0, key.rfind('-')); }
  bool lives(const std::string& id, bool anyKey = false) const {
    const auto it = c.account.find(id);
    return it != c.account.end() && !it->second.deleted &&
           (anyKey || workspaceOf(it->second.key) == workspaceOf(c.keyAt(it->second.home))) &&
           c.b->epoch < it->second.born + (it->second.home >= 2 ? ip::kUploadExpiryRouterS : ip::kUploadExpiryE2S);
  }
  int down[4] = {0, 0, 0, 0}, askedAt[4] = {0, 0, 0, 0}, asked = 0;   // `down`: the status every deletion there gets (0: it is done)
  static std::string headerOf(const agent::HttpRequest& r, const char* name) {
    for (const auto& h : r.headers)
      if (h.first == name) return h.second;
    return std::string();
  }
  // A form field's value in a multipart body ("": no such field).
  static std::string field(const std::string& body, const char* name) {
    const std::string head = std::string("; name=\"") + name + "\"\r\n\r\n";
    const size_t at = body.find(head);
    return at == std::string::npos ? std::string() : body.substr(at + head.size(), body.find("\r\n", at + head.size()) - at - head.size());
  }
  bool exec(const agent::HttpRequest& req, agent::HttpResponse& out, std::string& err) override {
    const engine_tests::alloc_hook::Pause own;   // the account's own bookkeeping is never refused memory
    if (req.host == txb::kRouterHost) return throughRouter(req, out, err);
    const int home = req.host == "api.openai.com";
    TEST_ASSERT_EQUAL_STRING(home ? "api.openai.com" : "api.anthropic.com", req.host.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE((home ? "Bearer " + c.keyAt(1) : c.keyAt(0)).c_str(),
                                     headerOf(req, home ? "Authorization" : "x-api-key").c_str(), "a home was asked with another key");
    TEST_ASSERT_EQUAL(home, headerOf(req, "anthropic-beta").empty());
    out.body = "{}";
    if (req.method == "POST") return posted(req, home, out, err);
    TEST_ASSERT_EQUAL_STRING("DELETE", req.method.c_str());
    const std::string id = req.path.substr(std::strlen("/v1/files/"));
    const auto file = c.account.find(id);
    if (file != c.account.end()) TEST_ASSERT_EQUAL_MESSAGE(home, file->second.home, "a deletion went to another home");
    ++asked, ++askedAt[home];
    if (down[home]) return out.status = down[home], true;
    const bool mine = lives(id);
    if (mine) c.account[id].deleted = true;
    out.status = mine ? 200 : 404;
    return true;
  }
  // E2-PHO4: the router's two file calls. It fails the test when it is asked with a provider's key, a form it does not
  // need, or a number of another home.
  bool refused(const std::string& reason, agent::HttpResponse& out) {
    return out.body = routerBody(reason, out.status, c.router.retryAfterMs), true;
  }
  bool throughRouter(const agent::HttpRequest& req, agent::HttpResponse& out, std::string& err) {
    const int home = req.path.rfind("/router/openai/", 0) == 0 ? 3 : 2;
    const std::string files = std::string("/router/") + (home == 3 ? "openai" : "anthropic") + "/v1/files";
    TEST_ASSERT_EQUAL_STRING(files.c_str(), req.path.substr(0, files.size()).c_str());
    TEST_ASSERT_TRUE(req.tls && req.port == 443);
    TEST_ASSERT_TRUE_MESSAGE(headerOf(req, "x-api-key").empty(), "a provider's key went to the router");
    const std::string key = c.keyAt(home);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(("Bearer " + key).c_str(), headerOf(req, "Authorization").c_str(), "the router was asked with another key");
    if (c.router.revoked.count(key)) return refused("invalid_router_key", out);
    if (req.method == "POST") {
      TEST_ASSERT_EQUAL_STRING(files.c_str(), req.path.c_str());
      const std::string why = c.router.old ? "endpoint_not_allowed" : c.router.off ? "photo_copies_off" : c.router.uploadReason;
      if (!why.empty()) return ++c.attempts, ++c.router.refusedUploads, refused(why, out);
      return posted(req, home, out, err);
    }
    TEST_ASSERT_EQUAL_STRING("DELETE", req.method.c_str());
    const std::string id = req.path.substr(files.size() + 1);
    ++asked, ++askedAt[home], ++c.router.deletions;
    if (c.router.old) return refused("endpoint_not_allowed", out);
    if (!c.router.deleteReason.empty()) return refused(c.router.deleteReason, out);
    if (down[home]) return out.status = down[home], out.body = "{}", true;
    const auto file = c.account.find(id);
    if (file == c.account.end() || !lives(id)) return refused("image_file_unknown", out);
    TEST_ASSERT_EQUAL_MESSAGE(home, file->second.home, "a deletion went to another home");
    file->second.deleted = true;
    out.body = "{\"id\":\"" + id + "\",\"deleted\":true}";
    return out.status = 200, true;
  }
  // The number of a copy: the longest the contract allows (76), over the provider's file id, its sizes and a signature.
  static std::string numberOf(const std::string& file) {
    std::string n = "cph1_" + file + ".rs.zk.1fw0.";
    return n + std::string(76 - n.size(), 'S');
  }
  bool posted(const agent::HttpRequest& req, int home, agent::HttpResponse& out, std::string& err) {
    const std::string body = agent::materializeBody(req);
    if (home < 2) {   // (the router reads the part `file` alone and sends a form of its own)
      TEST_ASSERT_EQUAL_STRING("/v1/files", req.path.c_str());
      TEST_ASSERT_EQUAL_STRING("2592000", field(body, home ? "expires_after[seconds]" : "expires_in_seconds").c_str());
      TEST_ASSERT_EQUAL_STRING(home ? "vision" : "", field(body, "purpose").c_str());
    }
    TEST_ASSERT_TRUE(has(body, "; name=\"file\"; filename=\""));
    ++c.attempts;
    c.uploadTimeoutMs = req.timeoutMs;
    if (c.failStatus < 0) return err = "no response", false;
    if (c.failStatus) return out.status = c.failStatus, out.body = c.failBody, true;
    const size_t at = body.find("filename=\"") + 10;
    const std::string ref = body.substr(at, body.find('.', at) - at);
    std::string id = (home % 2 ? "file-" + ref + "-" : "file_" + ref + "_") + std::to_string(++c.uploads);
    if (home >= 2) id = numberOf(id);
    c.ids["p" + ref] = id;
    c.uploadedMs[id] = c.b->ms;
    c.account[id] = Chat::Copy{"p" + ref, c.keyAt(home), c.b->epoch, false, home};
    out.status = 200;
    out.body = "{\"id\":\"" + id + "\"}";
    return true;
  }
  pv::ProviderDeps deps() {
    pv::ProviderDeps pd;
    pd.http = this;
    pd.key = [this](const char* slug) { return c.keyAt(!std::strcmp(slug, "cumulo") ? 2 : !std::strcmp(slug, "openai")); };
    pd.routerBase = [] { return std::string("https://") + txb::kRouterHost; };
    pd.routerKey = [this] { return c.keyAt(2); };
    pd.nowMs = [this] { return c.b->ms; };
    return pd;
  }
  void drain() {   // the idle step, one deletion a pass
    const pv::ProviderDeps pd = deps();
    for (int i = 0; i < 160 && pv::pendingUploadDeletes(); ++i) (void)pv::deletePendingUploads(pd, 1);
    TEST_ASSERT_EQUAL(0, (int)pv::pendingUploadDeletes());
  }
  int copiesOf(const std::string& ref, int home = -1) const {
    int n = 0;
    for (const auto& a : c.account) n += a.second.ref == ref && (home < 0 || a.second.home == home) && lives(a.first);
    return n;
  }
};
// The router's answer to a request for the model (`up`: 2 to Anthropic, 3 to OpenAI): its own refusal, or the next of the
// script. A number counts only while its copy lives in this account at this provider.
inline sp::Step routerAnswers(Chat& c, const sp::Recorded& r) {
  FilesApi api(c);
  const int up = r.req.path.rfind("/router/openai/", 0) == 0 ? 3 : 2;
  int status = 0;
  const auto refuse = [&](const std::string& reason) {
    ++c.router.refusedRequests;
    const std::string body = routerBody(reason, status, c.router.retryAfterMs);
    return sp::httpError(status, body);
  };
  if (c.router.revoked.count(c.keyAt(up))) return refuse("invalid_router_key");
  int named = 0;
  const std::string mark = "\"file_id\":\"";
  for (size_t at = r.body.find(mark); at != std::string::npos; at = r.body.find(mark, at + 1)) {
    const size_t from = at + mark.size();
    const std::string id = r.body.substr(from, r.body.find('"', from) - from);
    ++named;
    if (c.router.old || id.rfind("cph1_", 0) != 0) return refuse("image_source_not_allowed");
    if (!c.router.nameReason.empty()) {
      const std::string why = c.router.nameReason;
      if (c.router.nameTimes > 0 && --c.router.nameTimes == 0) c.router.nameReason.clear();
      return refuse(why);
    }
    const auto it = c.account.find(id);
    if (c.router.off || it == c.account.end() || it->second.home != up || !api.lives(id)) return refuse("image_file_unknown");
  }
  TEST_ASSERT_TRUE_MESSAGE(named <= 20, "more photos by number than the router takes");
  if (up == 2)   // the router adds no header: the provider needs its files beta, and only with a number
    TEST_ASSERT_EQUAL_MESSAGE(named > 0, FilesApi::headerOf(r.req, "anthropic-beta") == ip::kAntFilesBeta, "the files beta header");
  TEST_ASSERT_FALSE_MESSAGE(c.script.empty(), "the script ran out");
  sp::Step s = std::move(c.script.front());
  c.script.erase(c.script.begin());
  return s;
}
inline void Chat::behindRouter() {
  b->model.respondWith([this](const sp::Recorded& r, size_t) { return routerAnswers(*this, r); });
}

inline int Chat::upload(nimbus::orch::TurnImages& s, int& status) {
  FilesApi api(*this);
  return pv::uploadTurnPhotos(api.deps(), s, &status);
}

inline void dump(const std::string& body) {
  if (const char* d = std::getenv("PHO_DUMP")) {
    FILE* f = std::fopen(d, "w");
    if (f) std::fwrite(body.data(), 1, body.size(), f), std::fclose(f);
  }
}
inline void expectForm(const Chat& c, const std::string& body, int i, Form want, const char* when) {
  if (c.formIn(body, i) != want) dump(body);
  char msg[200];
  std::snprintf(msg, sizeof msg, "%s, %s: photo %d is %s, wanted %s", wireName(c.o.wire), when, i, formName(c.formIn(body, i)),
                formName(want));
  TEST_ASSERT_TRUE_MESSAGE(c.formIn(body, i) == want, msg);
}
// Every head request since `from` names only ids that live at the home it went to, under the key in use.
inline void namesOnlyLiving(const Chat& c, const FilesApi& api, size_t from, const char* what) {
  for (size_t i = from; i < c.b->model.requests().size(); ++i)
    for (const auto& a : c.account) {
      const sp::Recorded& r = c.b->model.requests()[i];
      if (!has(r.body, "\"file_id\":\"" + a.first + "\"")) continue;
      const bool openai = r.req.host == "api.openai.com" || r.req.path.rfind("/router/openai/", 0) == 0;
      TEST_ASSERT_EQUAL_MESSAGE(a.second.home, openai + 2 * (r.req.host == txb::kRouterHost), what);
      TEST_ASSERT_TRUE_MESSAGE(api.lives(a.first), what);
    }
}
inline std::string errBody(const char* type, const char* message) {
  return std::string(R"({"type":"error","error":{"type":")") + type + R"(","message":")" + message + R"("}})";
}

// ---- the product's caps -----------------------------------------------------------------------------------------
// The tests run on plain::deviceViewCapacity and withPhotoBudget (the device's and the binding's own): their figures,
// for every setting the owner may choose.
inline void test_the_device_caps_and_every_budget_setting() {
  const plain::ViewCapacity d = plain::deviceViewCapacity();
  TEST_ASSERT_EQUAL(tx::kPhotosInViewDefault, d.earlierCount);
  TEST_ASSERT_EQUAL_UINT32(1500000u, d.earlierBytes);
  TEST_ASSERT_EQUAL(20, d.fileRefCount);
  TEST_ASSERT_EQUAL(30, d.fileRefWarmCount);
  TEST_ASSERT_EQUAL_UINT32(980000u, d.routedBytes);
  for (uint16_t n = tx::kPhotosInViewMin; n <= tx::kPhotosInViewMax; ++n) {
    const plain::ViewCapacity v = plain::withPhotoBudget(d, n);
    TEST_ASSERT_EQUAL(n, v.earlierCount);
    TEST_ASSERT_EQUAL_UINT32(n * tx::kPhotoPlaceBytes, v.earlierBytes);
  }
  TEST_ASSERT_EQUAL(0, plain::withPhotoBudget(plain::ViewCapacity{}, 3).earlierCount);   // a host without a budget
}

// ---- A and B: an album never pushes an earlier photo out in its own turn -------------------------------------------
// Three earlier photos, then an album of four: the album's request shows all seven as images (at the base four in all,
// the album's own). One turn later the budget holds: by id all seven (a warm cache keeps them all), inline the newest
// six (the oldest leaves: the intended trade on an inline head, rules.h).
inline void test_an_album_never_pushes_an_earlier_photo_out_in_its_turn() {
  for (Wire w : {Wire::AnthropicId, Wire::AnthropicInline, Wire::OpenAI, Wire::Mistral}) {
    Chat c(Opts{w});
    plain::TurnOutcome out;
    for (int t = 0; t < 3; ++t) {
      c.b->advance(60);
      TXB_OK(c.turn("photo " + std::to_string(t), out, c.album(1)));
    }
    c.b->advance(60);
    TXB_OK(c.turn("an album of four", out, c.album(4)));
    const Form want = w == Wire::AnthropicId ? Form::Id : Form::Pixels;
    for (int i = 0; i < 7; ++i) expectForm(c, c.last(), i, want, "the album's turn");
    c.b->advance(60);
    TXB_OK(c.turn("and now?", out));
    for (int i = 1; i < 7; ++i) expectForm(c, c.last(), i, want, "the turn after the album");
    expectForm(c, c.last(), 0, w == Wire::AnthropicId ? Form::Id : Form::Line, "the turn after the album, the oldest");
  }
}

// ---- item 1: the renewal cutoff is fixed for the whole turn ----------------------------------------------------
// A cold open with an id 30 s under the renewal age (95 minutes at the 5-minute lifetime), then a turn of three requests
// a minute apart: the same id on every request and no upload (at the base the age was compared with the clock of each
// request, so the second one dropped and re-uploaded the id inside the warm window).
inline void test_the_renewal_cutoff_holds_for_the_whole_turn() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(1)));
  const std::string id = c.ids[refOf(0)];
  for (int m = 4; m <= 88; m += 4) {   // warm turns every four minutes keep the id in use (never idle)
    c.b->advance(240);
    TXB_OK(c.turn("still " + std::to_string(m), out));
  }
  c.b->advance(6 * 60 + 30);   // a cold open with the id 94.5 minutes old: 30 s under the renewal age
  sp::Step one = sp::call("clock_now"), two = sp::call("clock_now");
  one.takesMs = two.takesMs = 60000;
  const size_t before = c.b->model.requests().size();
  TXB_OK(c.turnWith("still there?", out, {}, {one, two, sp::say("yes")}));
  TEST_ASSERT_EQUAL(before + 3, c.b->model.requests().size());
  for (size_t r = before; r < c.b->model.requests().size(); ++r)
    TEST_ASSERT_TRUE_MESSAGE(has(c.b->model.requests()[r].body, "\"file_id\":\"" + id + "\""), "the id changed inside the turn");
  TEST_ASSERT_EQUAL_MESSAGE(1, c.uploads, "the photo was uploaded again inside a warm turn");
}

// ---- A: every earlier photo by its id, up to twenty at a cold open ---------------------------------------------
inline void test_every_earlier_photo_goes_by_id_up_to_twenty_at_a_cold_open() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  for (int t = 0; t < 5; ++t) {
    c.b->advance(60);
    TXB_OK(c.turn("five more", out, c.album(5)));
  }
  c.b->advance(600);   // cold: the set is trimmed to the budget here, never while warm
  TXB_OK(c.turn("which one showed the red car?", out));
  for (int i = 0; i < 25; ++i) expectForm(c, c.last(), i, i >= 5 ? Form::Id : Form::Line, "25 photos, 20 by id");
  TEST_ASSERT_EQUAL_MESSAGE(25, c.uploads, "a photo was uploaded twice or not at all");
}

// ---- A: an id the provider no longer holds is uploaded again from the card, never sent inline -------------
inline void test_an_expired_id_is_uploaded_again_from_the_card() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(2)));
  const std::string first = c.ids[refOf(0)];
  c.b->advance(ip::kUploadExpiryE2S);
  TXB_OK(c.turn("and the first one again?", out));
  expectForm(c, c.last(), 0, Form::Id, "thirty days later");
  TEST_ASSERT_TRUE_MESSAGE(c.ids[refOf(0)] != first && has(c.last(), c.ids[refOf(0)]), "the expired id was named again");
  TEST_ASSERT_EQUAL(4, c.uploads);
}

// ---- A and I: a restart names the same ids ---------------------------------------------------------------------
inline void test_a_restart_names_the_same_ids() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(3)));
  c.b->advance(60);
  TXB_OK(c.turn("next", out));
  const std::string before = c.last();
  c.b->advance(60);
  c.restart();
  TXB_OK(c.turn("after the restart", out));
  TEST_ASSERT_EQUAL_MESSAGE(3, c.uploads, "a restart uploaded the photos again");
  for (int i = 0; i < 3; ++i) TEST_ASSERT_TRUE(has(c.last(), "\"file_id\":\"" + c.ids[refOf(i)] + "\""));
  const std::string ahead = photo_tests::aheadOfClosed(before);
  TEST_ASSERT_TRUE_MESSAGE(photo_tests::stripCacheMarks(photo_tests::fromSystem(c.last())).compare(0, ahead.size(), ahead) == 0,
                           "a restart inside the warm window rewrote the bytes ahead of the closed turns");
}

// ---- item 15: with the clock unset the stored ids are kept for later --------------------------------------------
inline void test_a_restart_before_the_clock_keeps_the_stored_ids() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(2)));
  const std::string first = c.ids[refOf(0)];
  c.b->advance(60);
  c.restart();
  const uint64_t epoch = c.b->epoch;
  c.b->epoch = 0;   // before SNTP: no restore, and the close never writes an empty list over the stored one
  TXB_OK(c.turn("no clock yet", out));
  c.b->epoch = epoch + 120;
  c.restart();
  c.b->advance(60);
  const int before = c.uploads;
  TXB_OK(c.turn("the clock is back", out));
  for (int i = 0; i < 2; ++i) expectForm(c, c.last(), i, Form::Id, "after the clock came back");
  TEST_ASSERT_EQUAL_MESSAGE(before, c.uploads, "the stored ids were lost: the photos were uploaded again");
  TEST_ASSERT_TRUE_MESSAGE(has(c.last(), "\"file_id\":\"" + first + "\""), "the id head.json kept is not the one named");
}

// ---- item 3: the kept-id table never drops an id the turn in flight names ---------------------------------------
inline void test_the_table_never_evicts_an_id_the_turn_names() {
  ip::loseKeptIdsForTest();
  const size_t bound = ip::kMaxChatFileRefs;
  for (size_t i = 0; i < bound - 4; ++i) ip::keepFileId("chatB", "pb" + std::to_string(1000 + i), "file_b" + std::to_string(i), 1000);
  ip::setPhotoTurn(true);   // chat A's turn: it names its ids
  for (int i = 0; i < 8; ++i) TEST_ASSERT_TRUE(ip::keepFileId("chatA", "pa" + std::to_string(1000 + i), "file_a" + std::to_string(i), 2000));
  for (int i = 0; i < 8; ++i)
    TEST_ASSERT_EQUAL_STRING_MESSAGE(("file_a" + std::to_string(i)).c_str(), ip::heldFileId("chatA", "pa" + std::to_string(1000 + i), 3000).c_str(),
                                     "an id the turn named was evicted");
  ip::setPhotoTurn(false);
  // A table holding only ids the turn in flight names keeps none more and evicts none.
  ip::loseKeptIdsForTest();
  ip::setPhotoTurn(true);
  for (size_t i = 0; i < bound; ++i) TEST_ASSERT_TRUE(ip::keepFileId("chatA", "pa" + std::to_string(2000 + i), "file_x" + std::to_string(i), 4000));
  TEST_ASSERT_FALSE(ip::keepFileId("chatA", "pa9999", "file_new", 4001));
  TEST_ASSERT_EQUAL((int)bound, (int)ip::fileRefCount());
  TEST_ASSERT_EQUAL_STRING("file_x0", ip::heldFileId("chatA", "pa2000", 4002).c_str());
  // Round 2 item 2: the id the table had no room for serves the turn, and its deletion is queued when the turn ends.
  TEST_ASSERT_EQUAL_STRING_MESSAGE("file_new", ip::heldFileId("chatA", "pa9999", 4003).c_str(), "an upload with no room was wasted");
  const size_t pending = pv::pendingUploadDeletes();
  ip::setPhotoTurn(false);
  TEST_ASSERT_EQUAL_MESSAGE(pending + 1, pv::pendingUploadDeletes(), "an unkept id was never queued for deletion");
  ip::loseKeptIdsForTest();
}

// ---- item 8: one failed upload a photo a turn, none after a 429 --------------------------------------------------
// Twenty earlier photos whose ids are gone, the Files API answering 429, a turn of three requests: one attempt in all
// (at the base: one for each photo on every render).
inline void test_a_rate_limited_files_api_is_asked_once_a_turn() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  for (int t = 0; t < 2; ++t) {
    c.b->advance(60);
    TXB_OK(c.turn("ten", out, c.album(10)));
  }
  ip::loseKeptIdsForTest();   // every id gone (the provider's expiry)
  c.failStatus = 429;
  const int before = c.attempts;
  c.b->advance(60);
  TXB_OK(c.turnWith("what now?", out, {}, {sp::call("clock_now"), sp::call("clock_now"), sp::say("ok")}));
  TEST_ASSERT_TRUE(out.delivered);
  TEST_ASSERT_EQUAL_MESSAGE(1, c.attempts - before, "the Files API was asked again after a 429 in the same turn");
}

// ---- item 9: a failed upload holds no card copy past the inline budget ------------------------------------------
inline void test_a_failed_upload_holds_no_copy_past_the_inline_budget() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("twelve", out, c.album(12)));
  ip::loseKeptIdsForTest();
  c.failStatus = 400;   // refused for good: one attempt each, the copy inline within the budget, else its line
  c.b->advance(60);
  TXB_OK(c.turn("and now?", out));
  char msg[96];
  std::snprintf(msg, sizeof msg, "%d card copies held, the inline budget is %d", c.maxHeld, (int)tx::kPhotosInViewDefault);
  // The budget's copies and the one being uploaded (read to send it, dropped when its upload failed and it is past
  // the budget): never more.
  TEST_ASSERT_TRUE_MESSAGE(c.maxHeld <= (int)tx::kPhotosInViewDefault + 1, msg);
  int inlineImages = 0;
  for (int i = 0; i < 12; ++i) inlineImages += c.formIn(c.last(), i) == Form::Pixels;
  TEST_ASSERT_EQUAL(tx::kPhotosInViewDefault, inlineImages);
}

// ---- the PSRAM seam: one photo the device has no memory for is its line for that request only ---------------
inline void test_a_photo_with_no_memory_is_its_line_for_one_request_only() {
  Chat c(Opts{Wire::AnthropicInline});
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(3)));
  c.b->advance(60);
  c.b->photoBusy[refOf(1)] = 1000;
  TXB_OK(c.turn("next", out));
  c.b->photoBusy.clear();
  expectForm(c, c.last(), 0, Form::Pixels, "beside a photo with no memory");
  expectForm(c, c.last(), 2, Form::Pixels, "beside a photo with no memory");
  TEST_ASSERT_FALSE_MESSAGE(c.image(c.last(), 1), "a photo the device had no memory for went out");
  TEST_ASSERT_TRUE(out.delivered);
  c.b->advance(60);
  TXB_OK(c.turn("and now", out));
  for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Pixels, "the request after");
}

}  // namespace photo_budget_tests

#include "photo_budget_tests_2.h"
