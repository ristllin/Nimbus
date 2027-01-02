// plain_plan.cpp - the shared planner of engine 2's wires (plain_plan.h). Moved out of
// plain_wire_anthropic.cpp by lane E2-R2b; the rules are the ones that file's header names
// (messages after thru, pairing, send order, the stub rule, photos, the ladder, the cache marks).
// Lane E2-P-CONN2 adds providerTools at the end: the provider-side connectors and sandbox.
#include "plain_plan.h"

#include <ArduinoJson.h>

#include "nimbus/orch/tx/photo_text.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "nimbus/harness/log.h"
#include "nimbus/harness/plain/connector_watch.h"   // the connectors left out for now (lane E2-CON1)
#include "nimbus/harness/plain/connectors.h"   // safeName
#include "nimbus/harness/plain/exchange.h"   // providerSlugOf (lane E2-P-CONN2)
#include "nimbus/harness/plain/history.h"   // viewedPhoto (lane E2-SRCH)
#include "nimbus/harness/plain/photo_sight.h"   // takesFormat (E2-FBK1)
#include "nimbus/harness/plain/route.h"     // the request's row (lane E2-R4b)
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/connector_grant.h"    // whose connectors ride (CUM-828, lane E2-P-CONN2)
#include "nimbus/orch/connectors_wire.h"    // engine 1's attach builders (lane E2-P-CONN2)
#include "nimbus/orch/psram_alloc.h"   // workingAlloc: the plan state off the stack
#include "nimbus/orch/tx/arena.h"
#include "nimbus/orch/tx/item.h"
#include "nimbus/orch/tx/rules.h"
#include "nimbus/orch/tx/search.h"   // ownerTextShown (E2-Z68 round two)
#include "nimbus/orch/media_label.h"   // the tags' reader (E2-P2)

namespace agent {
namespace plain {
namespace plan {

namespace {

namespace tx = nimbus::orch::tx;
namespace caps = nimbus::orch::caps;

// ---- small rules ---------------------------------------------------------------------

// The bytes of a blank character at s[i] (ASCII and Unicode white space), 0 when not blank.
size_t blankAt(const std::string& s, size_t i) {
  const unsigned char c = (unsigned char)s[i];
  if (c == ' ' || (c >= '\t' && c <= '\r')) return 1;
  static const char* const kBlanks[] = {
      "\xC2\x85",     "\xC2\xA0",     "\xE1\x9A\x80", "\xE2\x80\x80", "\xE2\x80\x81", "\xE2\x80\x82",
      "\xE2\x80\x83", "\xE2\x80\x84", "\xE2\x80\x85", "\xE2\x80\x86", "\xE2\x80\x87", "\xE2\x80\x88",
      "\xE2\x80\x89", "\xE2\x80\x8A", "\xE2\x80\xA8", "\xE2\x80\xA9", "\xE2\x80\xAF", "\xE2\x81\x9F",
      "\xE3\x80\x80"};
  for (const char* b : kBlanks) {
    const size_t n = std::strlen(b);
    if (s.compare(i, n, b) == 0) return n;
  }
  return 0;
}
// A provider refuses a text block that is empty or white space only.
bool visible(const std::string& s) {
  for (size_t i = 0; i < s.size();) {
    const size_t b = blankAt(s, i);
    if (!b) return true;
    i += b;
  }
  return false;
}

// The id pattern a wire takes, ^[a-zA-Z0-9_-]+$.
bool idChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}
// A stored call id a wire cannot take (another dialect's id, an empty one) is sent as
// 'h' and its bytes in hex: one to one, so two ids never collide, and the result's
// call id is mapped the same way.
std::string wireId(const std::string& id) {
  bool ok = !id.empty();
  for (char c : id) ok = ok && idChar(c);
  if (ok) return id;
  static const char kHex[] = "0123456789abcdef";
  std::string out = "h";
  for (unsigned char c : id) {
    out += kHex[c >> 4];
    out += kHex[c & 15];
  }
  return out;
}

// Mistral's rule: exactly 9 alphanumerics; another id is a deterministic 9-character digest
// (engine 1's mistralCallId, the same digest).
std::string nineId(const std::string& id) {
  bool ok = id.size() == 9;
  for (char c : id) ok = ok && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'));
  if (ok) return id;
  static const char kAl[] = "abcdefghijklmnopqrstuvwxyz0123456789";
  uint32_t h = 2166136261u;   // FNV-1a
  for (char c : id) {
    h ^= (uint8_t)c;
    h *= 16777619u;
  }
  std::string out(9, 'a');
  for (int i = 0; i < 9; i++) {
    out[i] = kAl[h % 36];
    h /= 36;
    h = h * 31 + 7;
  }
  return out;
}

// A stored call id as the request's row takes it (lane E2-R4b, router design section 5 item 5): mapped at
// render time, identically for the call and its result; storage keeps the provider's own id.
std::string mappedId(caps::IdRule rule, const std::string& id) {
  switch (rule) {
    case caps::IdRule::Passthrough: return id.empty() ? wireId(id) : id;
    case caps::IdRule::Mistral9: return nineId(id);
    case caps::IdRule::AnthropicPattern: break;
  }
  return wireId(id);
}

// What the request's row says about the planner's choices (lane E2-R4b). No route, or a host no table
// slot names: the Anthropic Messages facts every request had before the router.
struct RowRules {
  caps::IdRule idRule = caps::IdRule::AnthropicPattern;
  caps::ReplayScope replayScope = caps::ReplayScope::OpenTurn;
  bool dropUnderRung = true;
  bool thinkingBound = false;   // models.toml thinking_bound (lane E2-MDL1)
  bool tools = true;
  uint8_t order = caps::order::kEndsOnUser | caps::order::kResultsFirstInUser | caps::order::kNoEmptyText |
                  caps::order::kMergeUsers | caps::order::kNotOnlySystem;
  uint32_t realBytesMax = 0;   // the route's real-byte limit (0 = none)
  // Lane E2-REP4: the row's image limits (0 = none): photos a request carries as pixels, the largest
  // one in bytes, the formats it takes (caps::imgfmt).
  uint16_t imagesMax = 0;
  uint32_t imageMaxBytes = 0;
  uint8_t imageFormats = 0;
};

RowRules rowRules(const RenderInput& in) {
  RowRules r;
  if (!in.route) return r;
  r.realBytesMax = in.route->realBytesMax;
  if (!in.route->caps.provider) return r;
  const caps::ModelRow& row = in.route->caps.row;
  r.idRule = row.idRule;
  r.replayScope = row.replayScope;
  r.dropUnderRung = row.flags & caps::flag::kDropUnderRung;
  r.thinkingBound = row.flags & caps::flag::kThinkingBound;
  r.imagesMax = row.imagesMax;
  r.imageMaxBytes = (uint32_t)row.imageMaxKiB * 1024u;
  r.imageFormats = row.imageFormats;
  // Text-mode history only for a request that offers no tools: a row without tools whose codec or pre-flight
  // sends none (a custom Messages head keeps its tools array until the verify step, lane R8).
  r.tools = (row.flags & caps::flag::kTools) || (in.tools && !in.tools->empty());
  r.order = row.orderRules;
  return r;
}

size_t base64Of(size_t n);

bool imageMime(const std::string& m) {
  return m == "image/jpeg" || m == "image/png" || m == "image/gif" || m == "image/webp";
}

// ---- pass 1: the facts of the transcript ---------------------------------------------

struct Row {
  uint64_t q = 0;
  uint64_t t = 0;
  uint32_t turn = 0;
  tx::ItemKind kind = tx::ItemKind::User;
  bool begins = false;     // the first item of a turn as it stands (tx::TurnWalk)
  bool omitted = false;    // the omission line stands for it
  bool keep = false;       // rendered
  bool emits = true;       // writes a block (a blank text or a broken meta item does not)
  std::string id;          // c and r: the stored call id
  std::string wid;         // c: the id as sent
  std::string tag;         // k: its replay tag ("" = stored before the tag)
  size_t est = 0;          // the body bytes it may take
};

struct Facts {
  std::vector<Row> rows;
  uint64_t thru = 0;                  // the newest s item's thru
  uint64_t pointer = 0;               // max(input pointer, newest x item's)
  std::vector<uint64_t> superseded;   // the stub lists (tx::stubList x items' sup), sorted, unique
  std::vector<std::string> photos;    // the open turn's visible photo refs (its t item)
  size_t estimate = 0;                // body bytes the rows after thru not left out may take
  FragmentOk sendable = nullptr;      // the codec's test of a stored fragment
  RowRules rules;                     // the request's row
  std::string tag;                    // the request's replay tag
  std::string reaches;                // the provider it reaches (reachedProvider; lane E2-MCT1)
  std::vector<std::pair<uint32_t, std::string>> turnModel;   // each resident t item's model
};

// The provider whose models read the request: "" over the router, or not known.
std::string reachedProvider(const RenderInput& in) {
  if (!in.head || (in.route ? in.route->routed : in.head->routed)) return std::string();
  return in.route ? std::string(in.route->provider) : providerSlugOf(*in.turn, *in.head);
}

// Whether a stored item writes a block at all (a blank text or a broken meta item does not).
bool emitsBlock(const tx::Item& it, uint16_t dayStartMin, FragmentOk sendable, bool blankOut) {
  switch (it.kind) {
    case tx::ItemKind::User: {
      char stamp[tx::kStampMaxBytes];
      for (const tx::Part& p : it.parts)
        if (p.kind == tx::PartKind::Image) return true;
      return visible(it.x) || tx::messageStamp(it.t, it.tzMinutes, dayStartMin, stamp, sizeof stamp).ok();
    }
    case tx::ItemKind::Assistant:
    case tx::ItemKind::DeviceNote:
      return !blankOut || visible(it.x);
    case tx::ItemKind::RoundMeta:
      return sendable(it.x);
    default:
      return true;
  }
}

// What one item tells the request beyond its own blocks.
// Returns the body bytes it may take.
size_t noteFacts(const RenderInput& in, const tx::Item& it, Facts& f) {
  switch (it.kind) {
    case tx::ItemKind::PointerMove:
      f.pointer = std::max(f.pointer, it.stub);
      if (tx::stubList(it)) f.superseded.insert(f.superseded.end(), it.sup.begin(), it.sup.end());
      break;
    case tx::ItemKind::Digest:
      f.thru = std::max(f.thru, it.thru);
      break;
    case tx::ItemKind::TurnOpen: {
      if (it.turn == in.turn->turn) f.photos = in.openPhotos ? *in.openPhotos : it.photos;
      const size_t slash = it.head.find('/');   // "host/model"
      if (slash != std::string::npos) f.turnModel.push_back({it.turn, it.head.substr(slash + 1)});
      break;
    }
    default:
      break;
  }
  // Lane E2-RPT2: a helper's report that shows as its first line counts as that line.
  size_t text = it.kind == tx::ItemKind::DeviceNote ? noteShown(it, in.ladder ? in.ladder->closedThrough : 0) : it.x.size();
  // The bulk file's bytes only where this request may show them: not behind a head of the text, and not an outside result of a
  // closed turn (its stub, and none of its head: lane E2-SML5). Every such result counted whole for as long as it was in RAM: the
  // wires reserve the body by this sum.
  if (it.kind == tx::ItemKind::Result) {
    if (it.cls == tx::ResultClass::Outside && it.turn != in.turn->turn) text = 0;
    else if (!it.handle.empty() && it.x.empty()) text = it.bytes;
  }
  return text + it.args.size() + it.st.size() + 96;
}

Status readFacts(const RenderInput& in, const tx::TxArena& arena, Facts& f) {
  const size_t n = arena.count();
  f.rows.reserve(n);
  f.pointer = std::max(in.stubPointer, in.ladder ? in.ladder->closedThrough : 0);
  tx::Item it;
  for (size_t i = 0; i < n; ++i) {
    Row row;
    if (!arena.get(i, it).ok()) {   // a line kept by the restart fill that cannot be read
      row.kind = tx::ItemKind::Delivery;
      f.rows.push_back(row);
      continue;
    }
    tx::ArenaEntry e;
    row.begins = arena.header(i, e).ok() && e.begins;
    row.q = it.q;
    row.t = it.t;
    row.turn = it.turn;
    row.kind = it.kind;
    if (it.kind == tx::ItemKind::Call || it.kind == tx::ItemKind::Result) row.id = it.id;
    if (it.kind == tx::ItemKind::RoundMeta) row.tag = it.wr;
    row.emits = emitsBlock(it, in.turn->dayStartMin, f.sendable, f.rules.order & caps::order::kNoEmptyText);
    row.est = noteFacts(in, it, f);
    f.rows.push_back(std::move(row));
  }
  std::sort(f.superseded.begin(), f.superseded.end());
  f.superseded.erase(std::unique(f.superseded.begin(), f.superseded.end()), f.superseded.end());
  return Status::success();
}

// One turn as it stands, rows [from, to): left out when its items after thru are all at or below omitThrough, never the open
// turn.
void omitTurn(const RenderInput& in, Facts& f, size_t from, size_t to) {
  uint64_t last = 0;
  for (size_t i = from; i < to; ++i) {
    const Row& r = f.rows[i];
    if (r.q <= f.thru || tx::ofNoTurn(r.kind, r.turn)) continue;
    if (r.turn == in.turn->turn) return;
    last = std::max(last, r.q);
  }
  if (last > in.ladder->omitThrough) return;
  for (size_t i = from; last && i < to; ++i) f.rows[i].omitted = !tx::ofNoTurn(f.rows[i].kind, f.rows[i].turn);
}

// Rung 3: the whole turns the omission line stands for, told by position as the engine tells them (tx::TurnWalk); only when
// the engine wrote the line that stands in their place.
void chooseOmitted(const RenderInput& in, Facts& f) {
  if (!in.ladder || !in.ladder->omitThrough || in.ladder->omissionLine.empty()) return;
  size_t from = 0;
  for (size_t i = 1; i <= f.rows.size(); ++i) {
    if (i < f.rows.size() && !f.rows[i].begins) continue;
    omitTurn(in, f, from, i);
    from = i;
  }
}

// The engine's omission line stands at the head of the request whenever its ladder names one,
// even when no resident turn is left out by it (turns a full arena already dropped from RAM).
bool omissionNamed(const RenderInput& in) {
  return in.ladder && in.ladder->omitThrough && !in.ladder->omissionLine.empty();
}

// The calls of the transcript, in q order: which row, answered yet.
struct Pairs {
  struct Open {
    std::string id;
    uint32_t turn;
    size_t row;
    bool answered;
  };
  std::vector<Open> calls;
  std::vector<std::string> sent;   // wire ids already used
  caps::IdRule rule = caps::IdRule::AnthropicPattern;

  bool used(const std::string& wid) const { return std::find(sent.begin(), sent.end(), wid) != sent.end(); }
  // Every call gets a wire id of its own: a stored id used again (a dialect that numbers its
  // calls per answer, an empty id) is told apart by the call's q.
  void call(Row& r, size_t row) {
    r.wid = mappedId(rule, r.id);
    for (std::string again = r.id; used(r.wid);) {   // Mistral's 9 characters: a digest of the id and its q
      again += "-" + std::to_string(r.q);
      r.wid = rule == caps::IdRule::Mistral9 ? nineId(again) : r.wid + "-" + std::to_string(r.q);
    }
    sent.push_back(r.wid);
    calls.push_back(Open{r.id, r.turn, row, false});
  }
  // A result answers the earliest unanswered call of its id in its own turn (two calls of one
  // round sharing an id get their results in order); any other is left out (an orphan, a
  // second result).
  void result(Row& r, std::vector<Row>& rows) {
    for (size_t i = 0; i < calls.size(); ++i) {
      Open& c = calls[i];
      if (c.answered || c.id != r.id || c.turn != r.turn) continue;
      c.answered = true;
      r.keep = true;
      r.wid = rows[c.row].wid;
      return;
    }
  }
};

bool userKind(tx::ItemKind k) { return k == tx::ItemKind::User || k == tx::ItemKind::DeviceNote; }
bool assistantKind(tx::ItemKind k) {
  return k == tx::ItemKind::Assistant || k == tx::ItemKind::RoundMeta || k == tx::ItemKind::Call;
}

// Whether the open turn's signed thinking is sent: not once a ladder rung is applied. Settled live
// by RB-W1b (evidence/LIVE-CONFORMANCE.md, claude-haiku-5-5, 19 Nov 2026): a signature binds the
// block to every byte before it, a rung changes bytes before it (rungs 1 and 2 stub earlier
// results, rung 3 replaces earlier turns), and where the API enforces that check (accounts made on
// or after 31 Aug 2026, or a request that sets prefix_mismatch_behavior) the request is a 400
// ("bound to a different conversation"); the same request with the open turn's thinking left out
// is accepted, enforced or not, with no block reported dropped. The engine's ladder only climbs
// inside a turn, so from the first rung on every request of the turn goes without it (leaving out
// all of them keeps nothing that a later rung could invalidate).
bool sendOpenTurnThinking(const RenderInput& in) {
  const LadderState* l = in.ladder;
  return !l || (!l->closedThrough && !l->stubThrough && !omissionNamed(in));
}

// The tag a k item was written under: its own, else (stored before the tag) Anthropic, direct, its
// turn's model; a turn whose t item is not resident reads as the request's model.
std::string storedTag(const Facts& f, const Row& r, const std::string& requestModel) {
  if (!r.tag.empty()) return r.tag;
  std::string model = requestModel;
  for (const auto& tm : f.turnModel)
    if (tm.first == r.turn) model = tm.second;
  return replayTag(Dialect::AnthropicMessages, false, model);
}

// Lane E2-R4b (router design section 5 item 4): a stored k item goes back only to the request whose tag
// equals the one it was written under, in the turns the row's replay scope covers, and under a ladder rung
// only on a row that keeps it there. Anything else is left out at render time; storage is never rewritten.
bool replays(const RenderInput& in, const Facts& f, const Row& r) {
  if (f.rules.replayScope == caps::ReplayScope::OpenTurn && r.turn != in.turn->turn) return false;
  if (f.rules.dropUnderRung && !sendOpenTurnThinking(in)) return false;
  if (f.rules.thinkingBound && in.turnPhotos && in.turnPhotos->thinkingOff) return false;
  return storedTag(f, r, in.turn->model) == f.tag;
}

// What is rendered, and the pairing: a call with its one result. Assistant items before the
// first user item after thru (a turn cut by compaction) are not sent: the request opens with
// the user's turn.
void chooseRows(const RenderInput& in, Facts& f) {
  Pairs pairs;
  pairs.rule = f.rules.idRule;
  bool userSeen = omissionNamed(in);   // the omission line opens the request
  for (size_t i = 0; i < f.rows.size(); ++i) {
    Row& r = f.rows[i];
    if (r.q == 0 || r.q <= f.thru || r.omitted) continue;
    f.estimate += r.est;
    if (!r.emits) continue;
    if (assistantKind(r.kind) && !userSeen) continue;
    if (userKind(r.kind)) r.keep = userSeen = true;
    else if (r.kind == tx::ItemKind::Assistant) r.keep = true;
    else if (r.kind == tx::ItemKind::RoundMeta) r.keep = replays(in, f, r);
    else if (r.kind == tx::ItemKind::Call) pairs.call(r, i);
    else if (r.kind == tx::ItemKind::Result) pairs.result(r, f.rows);
  }
  for (const Pairs::Open& c : pairs.calls) f.rows[c.row].keep = c.answered;
}

bool waitingFor(const std::vector<std::string>& waiting, const std::string& id) {
  return std::find(waiting.begin(), waiting.end(), id) != waiting.end();
}

// While calls wait: the round's next assistant item stored before its results (until the
// first result is sent), else the first waiting result.
size_t nextWhileWaiting(const Facts& f, const std::vector<size_t>& queue, const std::vector<bool>& done, size_t first,
                        const std::vector<std::string>& waiting, bool answering) {
  size_t join = queue.size();
  for (size_t k = first; k < queue.size(); ++k) {
    if (done[k]) continue;
    const Row& r = f.rows[queue[k]];
    if (r.kind == tx::ItemKind::Result && waitingFor(waiting, r.id)) return join < k ? join : k;
    if (r.kind == tx::ItemKind::Result) answering = true;   // a later round's result: the round is over
    else if (!answering && join == queue.size() && assistantKind(r.kind)) join = k;
  }
  return first;   // unreachable: every kept call has its result later
}

// Signed thinking goes back exactly where it was stored (before the text, between calls, after
// the last call: wire.h MetaPart), in q order; only a run of one turn's assistant items made of
// thinking alone (its round's calls all left out) is not sent.
void dropThinkingAlone(const Facts& f, std::vector<size_t>& order) {
  std::vector<size_t> out;
  out.reserve(order.size());
  for (size_t i = 0; i < order.size();) {
    const Row& r = f.rows[order[i]];
    size_t j = i;
    while (j < order.size() && assistantKind(f.rows[order[j]].kind) && f.rows[order[j]].turn == r.turn) ++j;
    if (j == i) {
      out.push_back(order[i++]);
      continue;
    }
    bool said = false;
    for (size_t k = i; k < j; ++k) said = said || f.rows[order[k]].kind != tx::ItemKind::RoundMeta;
    if (said) out.insert(out.end(), order.begin() + (long)i, order.begin() + (long)j);
    i = j;
  }
  order.swap(out);
}

// The send order: q order, except while a round's calls wait for their results. Until the
// first of those results is sent, the round's further assistant items (more calls, text,
// meta) stored before it join the round; then only the waiting results are sent. Anything
// else stored between a call and its result (a device note, a late owner message) waits.
std::vector<size_t> sendOrder(const Facts& f) {
  std::vector<size_t> queue;
  for (size_t i = 0; i < f.rows.size(); ++i)
    if (f.rows[i].keep) queue.push_back(i);
  std::vector<size_t> order;
  order.reserve(queue.size());
  std::vector<bool> done(queue.size(), false);
  std::vector<std::string> waiting;   // stored ids of calls sent, results not yet
  bool answering = false;             // a result of the waiting round was sent
  size_t first = 0;
  while (order.size() < queue.size()) {
    while (first < queue.size() && done[first]) ++first;
    size_t pick = first;
    if (!waiting.empty()) pick = nextWhileWaiting(f, queue, done, first, waiting, answering);
    const Row& r = f.rows[queue[pick]];
    if (r.kind == tx::ItemKind::Call) waiting.push_back(r.id);
    if (r.kind == tx::ItemKind::Result) {
      auto w = std::find(waiting.begin(), waiting.end(), r.id);
      if (w != waiting.end()) waiting.erase(w);
      answering = !waiting.empty();
    }
    done[pick] = true;
    order.push_back(queue[pick]);
  }
  dropThinkingAlone(f, order);
  // The request ends with the user's turn (a provider takes no assistant prefill): assistant
  // text or meta left last by a round whose calls were all left out is not sent.
  if (f.rules.order & caps::order::kEndsOnUser)
    while (!order.empty() && assistantKind(f.rows[order.back()].kind)) order.pop_back();
  return order;
}

// ---- pass 2: the pieces -------------------------------------------------------------------

struct Builder {
  const RenderInput& in;
  const Facts& f;
  Plan& out;
  // Photos attached to this request so far and their stored bytes (E2-FIX4's caps also bound the
  // photos a view result brings back, lane E2-SRCH).
  size_t photosAttached = 0;
  size_t photoBytesAttached = 0;
  size_t viewsAttached = 0;        // photos the open turn's view results carry (lane E2-BFIX2)
  size_t viewBytesAttached = 0;    // their stored bytes (a photo by file id counts 0)
  // E2-Z33: the open turn's view results that carry their photo: the newest asked-for photos, each once (its
  // newest view), within the caps; (ref, item) pairs, newest first (pickViews).
  std::vector<std::pair<std::string, uint32_t>> viewPick{};
  std::vector<uint32_t> inFront{};   // E2-P1: the pieces that will say which of a message's photos ride (photosInFront)
  std::vector<std::pair<std::string, tx::PhotoAbsent>> viewNever{};   // E2-Z35: views no place could take (state d)
  // E2-Z35: a state-d view's reason: u unreadable, r the row's limits, l larger than a place, n no place.
  std::vector<std::pair<std::string, char>> viewWhy{};
  std::string gaveUp{};   // E2-FIX650 (111): the photo of an earlier message whose place a view has in this request ("": none)
  // E2-Z35 (ruling 138 item 1): the facts a photo's line reads: its place in its message ("k of n"), the photos each
  // turn showed at its open (TurnOpen::photos: an arrival photo the turn sent), and the views each closed turn
  // sent (its e item's "sent:p<ref>" events: every photo an answered request of the turn carried).
  // E2-P2 (ruling 197 item 1): k and n are the ones the photo's own tag in its message's text gives (the tags number
  // every item, a photo, a file or one the device could not keep); a message with no tags counts its image parts; a
  // message with tags where one of its photos has none counts its parts too and says nothing of what is in front
  // (`quiet`). `all`: every one of the n items is an image part (the only state "you saw all n" may be said in).
  struct PhotoFact {
    std::string ref, mime;
    uint16_t k = 0, n = 0;   // its place in its message
    uint32_t bytes = 0;      // stored size (0: unknown)
    uint32_t turn = 0;       // its message's turn
    uint32_t msg = 0;        // E2-P1: its message's item index
    uint16_t part = 0;       // E2-P2: its place among its message's image parts (0-based)
    bool quiet = false, all = true;
  };
  std::vector<PhotoFact> facts{};
  std::vector<std::string> viewUnread{};   // picked views whose copy could not be read (their line says so)
  bool turnPlacementsUsed = false;       // E2-Z68: this request's picks use the turn's last placements
  std::vector<std::string> viewNoMemory{};   // E2-Z45 item 9: picked views the host had no memory for in this request
  // E2-Z47 claim 16: the "attached above" lines of in-view photos (ref, its head, its line), and the refs fitRealBytes
  // shed after them: those lines are rewritten once the shedding is done.
  std::vector<std::pair<std::string, std::pair<std::string, uint32_t>>> aboveLines{};
  std::vector<std::string> shed{};
  std::vector<std::pair<uint32_t, std::string>> openSeen{}, placedViews{};
  const PhotoFact* fact(const std::string& ref) const {
    for (const PhotoFact& f : facts)
      if (f.ref == ref) return &f;
    return nullptr;
  }
  // E2-P2 (ruling 197 item 2): a photo at its message is found by its message and its own part, never by ref alone.
  const PhotoFact* factAt(uint32_t msg, uint16_t part) const {
    for (const PhotoFact& f : facts)
      if (f.msg == msg && f.part == part) return &f;
    return nullptr;
  }
  // The fact a viewed ref reads: its one message's; when it sits in several, the first while every one of them gives
  // it the same place and count (the same photo sent alone twice keeps "1 of 1", ruling 199 item 3), else nullptr.
  const PhotoFact* viewFact(const std::string& ref) const {
    const PhotoFact* one = nullptr;
    for (const PhotoFact& f : facts)
      if (f.ref == ref) {
        if (one && one->msg != f.msg && (one->k != f.k || one->n != f.n || one->quiet != f.quiet)) return nullptr;
        one = one ? one : &f;
      }
    return one;
  }
  // Whether `ref` sits in more than one message (a view of it gets no tail: no one message can be named).
  bool shared(const std::string& ref) const {
    const PhotoFact* one = nullptr;
    for (const PhotoFact& f : facts)
      if (f.ref == ref) {
        if (one && one->msg != f.msg) return true;
        one = &f;
      }
    return false;
  }
  std::vector<int> photoFactOf{};   // E2-P2: per out.photos entry, its fact's index (-1: none or ambiguous)
  // E2-P2 (ruling 199 item 2): a quiet message's photos carry no "k of n" either (nothing is said for it).
  std::string kOfN(const PhotoFact* f) const {
    return f && !f->quiet ? std::to_string(f->k) + texts::tool_results::kOf + std::to_string(f->n) : std::string();
  }
  std::string kOfN(const std::string& ref) const { return kOfN(fact(ref)); }
  // Turns whose e item says what its open's photos did ("sent", or "sent-open" from the boot: E2-Z45 item 6); of
  // them, those whose "sent:" events are the whole truth for its views too ("sent" alone).
  std::vector<uint32_t> sentKnown{}, sentWhole{};
  // A turn closed before E2-Z35 has no "sent" record: its open's photos are taken as sent (they were in view).
  bool seenAtOpen(uint32_t turn, const std::string& ref) const {
    if (std::find(sentKnown.begin(), sentKnown.end(), turn) != sentKnown.end()) return false;
    return std::find(openSeen.begin(), openSeen.end(), std::make_pair(turn, ref)) != openSeen.end();
  }
  bool viewPlacedIn(uint32_t turn, const std::string& ref) const {
    return std::find(placedViews.begin(), placedViews.end(), std::make_pair(turn, ref)) != placedViews.end();
  }
  // E2-Z45 item 7: a photo an answered request of ANY closed turn carried.
  bool sentEver(const std::string& ref) const {
    return std::any_of(placedViews.begin(), placedViews.end(), [&ref](const auto& v) { return v.second == ref; });
  }
  // E2-P1 (ruling 195): every photo of message `msg` went out in an answered request of a turn whose record is
  // whole (one turn or several; no single request is claimed).
  bool sawAll(uint32_t msg) const {
    for (const PhotoFact& f : facts)
      if (f.msg == msg && (!f.all || !*seenBy(f.ref))) return false;   // E2-P2: an item never an image part: no
    return true;
  }
  // E2-Z68 closing round (claim 8): sent by an answered request of a turn whose record is whole ("sent"), so the
  // head itself saw it: its seen words say "by you"; an inferred record keeps "seen in its turn".
  const char* seenBy(const std::string& ref) const {
    const bool whole = std::any_of(placedViews.begin(), placedViews.end(), [&](const auto& v) {
      return v.second == ref && std::find(sentWhole.begin(), sentWhole.end(), v.first) != sentWhole.end();
    });
    return whole ? texts::tool_results::kSeenByYou : "";
  }
  std::vector<std::string> refs{};   // the ref of each photo attached, one to one with out.photos

  Piece& add(PieceKind kind, uint32_t item, uint32_t turn) {
    Piece p;
    p.kind = kind;
    p.item = item;
    p.turn = turn;
    out.pieces.push_back(p);
    return out.pieces.back();
  }
  uint32_t line(std::string s) {
    out.lines.push_back(std::move(s));
    return (uint32_t)(out.lines.size() - 1);
  }
  // Lane E2-ALB1: the line "[photo <ref> <k> of <n>]" of a picture's label, without what is empty or not known; kNoLabel
  // when neither is.
  __attribute__((noinline)) uint32_t pictureLabel(const std::string& ref, const PhotoFact* f) {
    std::string s = tx::kPhotoLabel + ref;
    const std::string place = kOfN(f);
    if (ref.empty() && place.empty()) return kNoLabel;
    if (!ref.empty() && !place.empty()) s += ' ';
    s += place;
    s += ']';
    return line(std::move(s));
  }
  uint32_t id(const std::string& wid) {
    out.ids.push_back(wid);
    return (uint32_t)(out.ids.size() - 1);
  }
  uint16_t photo(const PhotoBytes& px, const std::string& ref, const PhotoFact* of = nullptr) {
    ++photosAttached;
    refs.push_back(ref);
    photoFactOf.push_back(of ? (int)(of - facts.data()) : -1);   // E2-P2
    Photo ph;
    if (px.fileId.empty()) {
      photoBytesAttached += px.len;
      ph.bytes = px.bytes;
      ph.len = px.len;
    }
    ph.text = line(px.fileId.empty() ? px.mime : px.fileId);
    out.photos.push_back(ph);
    return (uint16_t)(out.photos.size() - 1);
  }
};

// A user text line of the planner's own (a photo's line, the omission line).
void linePiece(Builder& b, uint32_t item, uint32_t turn, bool opens, std::string text) {
  const uint32_t at = b.line(std::move(text));
  Piece& p = b.add(PieceKind::Line, item, turn);
  p.src = Src::Line;
  p.line = at;
  if (opens) p.flags |= kOpens;
}

// Lane E2-P-PHOTO: why this request may not carry `ref` as pixels at all (a head without image
// input, a photo the provider refused in this chat); false when it may.
bool photoAbsent(const RenderInput& in, const std::string& ref, tx::PhotoAbsent& why) {
  const std::vector<std::string>* refused = in.refusedPhotos;
  if (refused && std::find(refused->begin(), refused->end(), ref) != refused->end()) {
    why = tx::PhotoAbsent::Refused;
    return true;
  }
  const std::vector<std::string>* over = in.overLimitPhotos;   // E2-PHO1: the photo rung's
  if (over && std::find(over->begin(), over->end(), ref) != over->end()) {
    why = tx::PhotoAbsent::OverLimit;
    return true;
  }
  why = tx::PhotoAbsent::Blind;
  return in.turn && in.turn->photosBlind;
}

// The line of an owner message's photo sent without its pixels. Its note kept (RB-H81), else its stored
// caption (lane E2-R4b, design section 7). E2-FIX5: names view only when the turn's registry binds it.
// E2-Z35 (ruling 138 item 1): every photo line names the photo's place in its message ("k of n"); a photo its turn
// sent (shown at the turn's open) reads as SEEN in every later request, with the way back when view is bound.
// E2-Z64: whether a seen photo's line may name the way back (defined after the places it reads).
bool viewCanPlace(const Builder& b, const std::string& ref);

// E2-P2: the image-part ordinal of part `p` of `u` (0-based).
uint16_t partOrdinal(const tx::Item& u, const tx::Part& p) {
  uint16_t j = 0;
  for (const tx::Part& q : u.parts) {
    if (&q == &p) break;
    j += q.kind == tx::PartKind::Image;
  }
  return j;
}
const std::string& noteOf(const tx::Part& p) { return p.note.empty() ? p.cap : p.note; }
// Lane E2-SAY1: a reading is whole in its photo's own turn; a later line has its start, and says that view gives the rest.
bool viewHasRest(const Builder& b, const tx::Item& u, const tx::Part& p, std::string& stub) {
  if (u.turn != b.in.turn->turn && noteOf(p).size() > tx::kPhotoNoteMax && b.in.bound.view)
    stub.insert(stub.size() - 1, tx::kPhotoViewOpen + p.ref.substr(1) + tx::kPhotoViewClose);
  return true;
}
// `absent`: why the photo is not in this request (nullptr: it could be; its seen or stub line).
bool photoLine(const Builder& b, const tx::Item& u, uint32_t msg, const tx::Part& p, const tx::PhotoAbsent* absent,
               std::string& stub) {
  std::string when;
  if (!tx::photoWhen(u.t, u.tzMinutes, when).ok()) when.clear();
  const std::string kofn = b.kOfN(b.factAt(msg, partOrdinal(u, p)));   // E2-P2: its own message and part
  const std::string placed = kofn.empty() ? when : when.empty() ? kofn : kofn + " " + when;
  const std::string& note = noteOf(p);
  if (!absent && u.turn != b.in.turn->turn && (b.seenAtOpen(u.turn, p.ref) || b.sentEver(p.ref))) {
    stub = "[photo " + p.ref + (placed.empty() ? "" : " " + placed) + ": " + (note.empty() ? "" : tx::photoNoteShown(note, false) + "; ") +
           texts::tool_results::kSeenInTurn + b.seenBy(p.ref) + texts::tool_results::kNotAttachedNow;
    if (viewCanPlace(b, p.ref))   // the same rule as a closed view result (E2-Z64 round two)
      stub += std::string(tx::kPhotoViewOpen) + p.ref.substr(1) + tx::kPhotoViewClose;
    stub += "]";
    return true;
  }
  if (!absent) return tx::photoStub(p.ref.substr(1), placed, note, stub, b.in.bound.view).ok();
  return tx::photoAbsentLine(p.ref.substr(1), placed, note, *absent, stub, u.turn == b.in.turn->turn).ok() &&
         viewHasRest(b, u, p, stub);
}

// Lane E2-REP4: does the row take this photo as pixels: within its count (`rank` among the request's
// visible photos, which list the open turn's own first, then the earlier ones newest first, so the
// oldest go past it first), one of its formats, and within its size for inline bytes?
bool rowTakes(const RowRules& r, size_t rank, const PhotoBytes& px) {
  if (r.imagesMax && rank >= r.imagesMax) return false;
  if (!takesFormat(r.imageFormats, px.mime)) return false;
  return !(px.fileId.empty() && r.imageMaxBytes && px.len > r.imageMaxBytes);
}

// How many of the photos in view the row's count lets ride: the first ones.
size_t photosRowTakes(const Builder& b) {
  const size_t n = b.f.photos.size();
  return b.f.rules.imagesMax ? std::min<size_t>(b.f.rules.imagesMax, n) : n;
}

// A photo of an owner message: pixels when the open turn shows it (by file id, else inline bytes
// spliced at send time), else its stub line. False when nothing is sent (a part whose ref is not a
// photo ref has nothing to name).
constexpr size_t kFloorEarlierInView = 4;   // a floor head keeps four earlier photos in view and four views

// E2-PHO1: on a request where no photo goes by file id, the earlier photos in view past the host's inline budget
// (newest first, as the open chose them) are not read and render as their line: a set chosen for file ids never
// reaches the device's memory or the wire whole.
bool overInlineBudget(const Builder& b, const std::string& ref, bool inlineNow = false) {
  const ViewCapacity& v = b.in.viewCap;
  if (!v.earlierCount || !(b.in.inlineOnly || inlineNow)) return false;
  const uint32_t maxBytes = b.in.head && b.in.head->routed && v.routedBytes ? std::min(v.earlierBytes, v.routedBytes) : v.earlierBytes;
  size_t count = 0, bytes = 0;
  for (const std::string& r : b.f.photos) {
    const Builder::PhotoFact* f = b.fact(r);
    if (f && f->turn == b.in.turn->turn) continue;   // the arrival turn's own: never held to it
    ++count;
    bytes += f ? f->bytes : 0;
    if (r == ref) return count > v.earlierCount || bytes > maxBytes;
  }
  return false;
}

// Lane E2-CURE: a floor head by its body cap (a custom endpoint, a tiny window) or by its class (a routed head).
bool onFloor(const Builder& b) {
  return b.in.bodyCap && (b.in.floorHead || b.in.bodyCap <= nimbus::orch::tx::kFloorHeadBodyCap);
}

// E2-Z45 item 8: the photos in view were chosen at the turn's open against the opening head; on a floor head in
// force (85,000 B, after a fall-over too) the earlier turns' photos past the newest four are not carried (a view can
// place them).
bool floorDrops(const Builder& b, const std::string& ref) {
  if (b.in.photosOff || ref == b.gaveUp || overInlineBudget(b, ref)) return true;
  if (!onFloor(b)) return false;
  size_t earlier = 0, ownCount = 0;
  for (const std::string& r : b.f.photos) {
    const Builder::PhotoFact* f = b.fact(r);
    ownCount += f && f->turn == b.in.turn->turn;
  }
  // E2-PHO1: with an earlier budget, the album and the earlier photos together stay within tx::kFloorPhotosMax.
  const size_t share = nimbus::orch::tx::kFloorPhotosMax > ownCount ? nimbus::orch::tx::kFloorPhotosMax - ownCount : 0;
  const size_t earlierMax = b.in.viewCap.earlierCount ? std::min(kFloorEarlierInView, share) : kFloorEarlierInView;
  for (const std::string& r : b.f.photos) {
    const Builder::PhotoFact* f = b.fact(r);
    const bool own = f && f->turn == b.in.turn->turn;
    if (r == ref) return !own && earlier >= earlierMax;
    earlier += !own;
  }
  return false;
}

bool carriedInView(const Builder& b, std::vector<std::string>::const_iterator pos, const std::string& ref) {
  return pos != b.f.photos.end() && !floorDrops(b, ref);
}

// A photo in view read for its piece; a failed read is kept by its reason (E2-Z47 claims 17, 19, 21, 24: memory is not
// a bad copy): Err::Busy reads the memory line in a view of it, any other failure "stored copy unreadable".
bool readInView(Builder& b, const std::string& ref, PhotoBytes& px) {
  if (!b.in.photo) return false;
  px.inlineOk = !overInlineBudget(b, ref, true);   // E2-PHO1: the host holds no copy past the inline budget
  const Status st = b.in.photo(ref, px);
  if (!st.ok()) (st.err == Err::Busy ? b.viewNoMemory : b.viewUnread).push_back(ref);
  return st.ok();
}

bool photoLinePiece(Builder& b, const tx::Item& u, uint32_t idx, const tx::Part& p, bool opens, const tx::PhotoAbsent* why) {
  if (p.ref.size() < 2 || p.ref[0] != 'p') return false;
  std::string stub;
  if (!photoLine(b, u, idx, p, why, stub)) return false;
  linePiece(b, idx, u.turn, opens, std::move(stub));
  return true;
}

// E2-PHO1: an earlier photo the head would take by id came back as bytes the host has no room of its own for (its upload
// failed): the inline budget holds it.
bool cameBackInline(const Builder& b, const tx::Item& u, const std::string& ref, const PhotoBytes& px) {
  return px.fileId.empty() && !px.inlineOk && !b.in.inlineOnly && u.turn != b.in.turn->turn && overInlineBudget(b, ref, true);
}

// Past the row's count only, and of an earlier message: a view may show the photo, and its line says so (E2-FIX650, 111).
bool viewMayShow(const Builder& b, const tx::Item& u, const PhotoBytes& px) {
  return u.turn != b.in.turn->turn && rowTakes(b.f.rules, 0, px);
}

bool photoPiece(Builder& b, const tx::Item& u, uint32_t idx, const tx::Part& p, bool opens) {
  tx::PhotoAbsent why = tx::PhotoAbsent::Blind;
  bool absent = photoAbsent(b.in, p.ref, why);
  const auto pos = std::find(b.f.photos.begin(), b.f.photos.end(), p.ref);
  const bool shown = !absent && carriedInView(b, pos, p.ref);
  PhotoBytes px;
  const bool got = shown && readInView(b, p.ref, px);
  if (got && cameBackInline(b, u, p.ref, px)) return photoLinePiece(b, u, idx, p, opens, nullptr);
  if (got && !rowTakes(b.f.rules, (size_t)(pos - b.f.photos.begin()), px)) {
    absent = !viewMayShow(b, u, px);
    why = tx::PhotoAbsent::OverLimit;
  } else if (got && (!px.fileId.empty() || (px.bytes && px.len && imageMime(px.mime)))) {
    const uint16_t at = b.photo(px, p.ref, b.factAt(idx, partOrdinal(u, p)));   // E2-P2: this message's own part
    Piece& pc = b.add(PieceKind::Photo, idx, u.turn);
    pc.photo = at;
    if (opens) pc.flags |= kOpens;
    return true;
  }
  return photoLinePiece(b, u, idx, p, opens, absent ? &why : nullptr);
}

// E2-Z35 (ruling 138 item 1): a migrated engine-1 row's media labels name image.look; in engine 2 they name view
// with the label's ref ("; view id=p<ref> shows it"), or lose the pointer when view is not bound ("(kept)").
// False when the text names no image.look (the message is sent as stored).
// The words it searches are engine 1's (orch_media_label.cpp); the pointer is tx::kPhotoViewOpen's ("view id=p").
constexpr char kEngine1Look[] = "image.look";
constexpr char kEngine1Tag[] = "[image ";
constexpr char kEngine1Ref[] = "ref=";
constexpr char kEngine1Kept[] = "(kept;";
constexpr char kEngine1Seen[] = "(seen";

// E2-Z45 item 11: the ref of engine 1's label whose "image.look" is at `at`, "" when it is not one: the group opens
// right after its "[image <k>/<n> ref=<16 hex>] " tag, starts "(kept;" or "(seen", and closes after the look.
// E2-Z47 claims 20 and 23: the tag's 16 hex digits at h end it ("]"), or a late photo's ", sent <time>" follows
// them; either way the tag's first "]" is the one right before the group at `open`.
bool tagEndsAt(const std::string& x, size_t h, size_t open) {
  const bool sent = h + 22 < open && x.compare(h + 16, 2, ", ") == 0 && x.compare(h + 18, 4, "sent") == 0 && x[h + 22] == ' ';
  return h + 16 <= open - 2 && (h + 16 == open - 2 || sent) && x.find(']', h) == open - 2;
}

std::string engine1LabelRef(const std::string& x, size_t at, size_t& open, size_t& close) {
  open = x.rfind('(', at);
  close = x.find(')', at);
  if (open == std::string::npos || open < 2 || close == std::string::npos || x[open - 1] != ' ' || x[open - 2] != ']')
    return std::string();
  if (x.compare(open, sizeof(kEngine1Kept) - 1, kEngine1Kept) != 0 && x.compare(open, sizeof(kEngine1Seen) - 1, kEngine1Seen) != 0)
    return std::string();
  if (x.find(')', open) < at) return std::string();
  const size_t tag = x.rfind(kEngine1Tag, open);
  const size_t r = tag == std::string::npos ? tag : x.find(kEngine1Ref, tag);
  if (r == std::string::npos || r > open) return std::string();
  const size_t h = r + sizeof(kEngine1Ref) - 1;
  if (!tagEndsAt(x, h, open)) return std::string();
  for (size_t i = h; i < h + 16; ++i)
    if (!std::isxdigit((unsigned char)x[i])) return std::string();
  return x.substr(h, 16);
}

bool engine1Labels(const std::string& x, bool viewBound, std::string& out) {
  const size_t lookLen = sizeof(kEngine1Look) - 1;
  out.clear();
  size_t from = 0;
  bool changed = false;
  for (size_t at = x.find(kEngine1Look); at != std::string::npos; at = x.find(kEngine1Look, at + lookLen)) {
    size_t open = 0, close = 0;
    const std::string ref = engine1LabelRef(x, at, open, close);
    if (ref.empty() || at < from) continue;   // not engine 1's label: the owner's own words, as stored
    changed = true;
    if (viewBound) {
      out.append(x, from, at - from);
      out += (tx::kPhotoViewOpen + 2) + ref;   // "view id=p" without its "; "
      from = at + lookLen;
      continue;
    }
    const size_t semi = x.rfind("; ", at);   // no pointer: "(kept; image.look shows it)" becomes "(kept)"
    out.append(x, from, semi - from);
    from = close;
  }
  if (!changed) return false;
  out.append(x, from, std::string::npos);
  return true;
}

// E2-P1 (ruling 189 item 2): which of a message's photos ride in this request, said once every piece is placed and
// the route's real bytes have shed what they shed (fitRealBytes). After the photos a message carries: "[photos of this
// message attached here: 1, 2, 3, 4 of 10]", and "; you saw all 10 in requests you answered" when not all are here
// and each went out in an answered request of a closed turn whose record is whole (ruling 195: no single request is
// claimed); the line goes when none rides. On the open turn's last view result of a message's photos, after its own
// words: "; photos of its message in this request: 1, 2, 3, 4 at the message, 5, 6, 7, 8, 9, 10 by view; 10 of 10".
// The line at the message is fixed for the turn (what is in view is decided at its open), so the cached start does
// not move when a view attaches a photo. The tail sits on the newest such view: with a second view round in one turn
// it moves, and that round's moving cache prefix misses once (ruling 195 item 3, accepted).
const Builder::PhotoFact* pieceFact(const Builder& b, const Piece& p) {
  if (!(p.kind == PieceKind::Photo || (p.flags & kViewed))) return nullptr;
  const int fi = b.photoFactOf[p.photo];   // E2-P2: the message and part it was attached for
  return fi < 0 ? nullptr : &b.facts[(size_t)fi];
}
// Message `msg`'s photos by place: 'a' rides at the message, 'v' by a view, ' ' not in this request.
// E2-P2 (ruling 199 item 4): a view of a shared photo (no one message) is in the request at the place its ref holds
// in message `msg` too.
void markSharedView(const Builder& b, uint32_t msg, const std::string& ref, std::string& mark) {
  for (const Builder::PhotoFact& g : b.facts)
    if (g.msg == msg && g.ref == ref && g.k && g.k <= mark.size() && mark[g.k - 1] == ' ') mark[g.k - 1] = 'v';
}
std::string placesOf(const Builder& b, uint32_t msg) {
  std::string mark;
  for (const Builder::PhotoFact& f : b.facts)
    if (f.msg == msg && mark.empty()) mark.assign(f.n, ' ');
  for (const Piece& p : b.out.pieces) {
    const Builder::PhotoFact* f = pieceFact(b, p);
    if (f && f->msg == msg && f->k && f->k <= mark.size()) mark[f->k - 1] = p.kind == PieceKind::Photo ? 'a' : 'v';
    if (!f && (p.flags & kViewed)) markSharedView(b, msg, b.refs[p.photo], mark);
  }
  return mark;
}
void addNum(std::string& s, size_t n) { s += std::to_string(n); }
void addPlaces(std::string& s, const std::string& mark, char c) {
  const size_t from = s.size();
  for (size_t k = 0; k < mark.size(); ++k)
    if (mark[k] == c) {
      if (s.size() > from) s += ", ";
      addNum(s, k + 1);
    }
}
void photosInFront(Builder& b) {
  namespace R = texts::tool_results;
  for (size_t i = b.inFront.size(); i-- > 0;) {   // the lines at the messages, last first (a line may go)
    const uint32_t at = b.inFront[i], msg = b.out.pieces[at].item;
    const std::string mark = placesOf(b, msg);
    const size_t here = (size_t)std::count(mark.begin(), mark.end(), 'a');
    if (!here) {
      b.out.pieces.erase(b.out.pieces.begin() + at);
      continue;
    }
    std::string line = R::kMsgPhotosHere;
    addPlaces(line, mark, 'a');
    line += R::kOf;
    addNum(line, mark.size());
    if (here < mark.size() && b.sawAll(msg)) {
      line += R::kMsgPhotosSawAll;
      addNum(line, mark.size());
      line += R::kMsgPhotosTogether;
    }
    b.out.lines[b.out.pieces[at].line] = line + "]";
  }
  tx::Item it;
  std::vector<uint32_t> told;   // the messages whose last view already says it
  for (size_t i = b.out.pieces.size(); i-- > 0;) {   // the views, last first
    Piece& p = b.out.pieces[i];
    const Builder::PhotoFact* f = p.kind == PieceKind::Result ? pieceFact(b, p) : nullptr;
    if (!f || f->n < 2 || f->quiet || p.src != Src::X || std::count(told.begin(), told.end(), f->msg) ||
        !b.in.items->get(p.item, it).ok())
      continue;
    told.push_back(f->msg);
    const std::string mark = placesOf(b, f->msg);
    std::string line = it.x + R::kMsgPhotosInRequest;
    if (mark.find('a') != std::string::npos) {
      addPlaces(line, mark, 'a');
      line += R::kMsgPhotosAtMessage;
      line += ", ";
    }
    addPlaces(line, mark, 'v');
    line += R::kMsgPhotosByView;
    line += "; ";
    addNum(line, mark.size() - (size_t)std::count(mark.begin(), mark.end(), ' '));
    line += R::kOf;
    addNum(line, mark.size());
    p.src = Src::Line;
    p.line = b.line(std::move(line));
  }
}

// Lane E2-ALB1: "[photo <k> of <n>]" directly before each photo a message carries, as bytes or by file id (a photo sent
// as its line names its place in that line). It runs once every piece is placed and shed, so no label stands without
// its picture. A photo whose place is not known (a message whose tags are not trusted) gets none, as its line says none.
void labelPhotos(Builder& b) {
  if (b.out.photos.empty()) return;
  std::vector<Piece> pieces;
  for (Piece& p : b.out.pieces) {
    const uint32_t line = p.kind == PieceKind::Photo ? b.pictureLabel(std::string(), pieceFact(b, p)) : kNoLabel;
    if (line != kNoLabel) {
      Piece label;   // PieceKind::Line
      label.item = p.item;
      label.turn = p.turn;
      label.src = Src::Line;
      label.line = line;
      label.flags = p.flags & kOpens;   // a message with no text opens with its first label
      p.flags &= (uint8_t)~kOpens;
      pieces.push_back(label);
    }
    pieces.push_back(p);
  }
  b.out.pieces.swap(pieces);
}

// The message's photos, then (E2-P1) the place of its "attached here" line when one rides: E2-P2 (ruling 197 item 3)
// only for a message of more than one item whose tags can be trusted.
void photoPieces(Builder& b, const tx::Item& u, uint32_t idx, bool first) {
  bool here = false;
  for (const tx::Part& p : u.parts)
    if (p.kind == tx::PartKind::Image && photoPiece(b, u, idx, p, first)) {
      first = false;
      here = here || b.out.pieces.back().kind == PieceKind::Photo;
    }
  const Builder::PhotoFact* f = b.factAt(idx, 0);
  if (!here || !f || f->n < 2 || f->quiet) return;
  linePiece(b, idx, u.turn, false, std::string());
  b.inFront.push_back((uint32_t)b.out.pieces.size() - 1);
}

// An owner message opens a user message of its own: the stamped text, then its photos.
void ownerPieces(Builder& b, const tx::Item& u, uint32_t idx) {
  char stamp[tx::kStampMaxBytes];
  const bool stamped = tx::messageStamp(u.t, u.tzMinutes, b.in.turn->dayStartMin, stamp, sizeof stamp).ok();
  bool first = true;
  // E2-Z68 round two: without the receive path's stale "(attached: ...)" (tx::ownerTextShown), in every request alike.
  const std::string shown = tx::ownerTextShown(u);
  std::string relabeled;
  const bool engine1 = engine1Labels(shown, b.in.bound.view, relabeled);   // E2-Z35: a migrated row
  if (!engine1 && shown.size() != u.x.size()) relabeled = shown;
  if (engine1 || shown.size() != u.x.size()) {   // its text as a line
    linePiece(b, idx, u.turn, true, stamped ? std::string(stamp) + " " + relabeled : relabeled);
    first = false;
  } else if (stamped || visible(u.x)) {
    const uint32_t at = stamped ? b.line(stamp) : 0;
    Piece& p = b.add(PieceKind::OwnerText, idx, u.turn);
    p.flags = kOpens | (stamped ? kStamp : 0);
    p.line = at;
    first = false;
  }
  photoPieces(b, u, idx, first);
}

// A bulk file that could not be read, in the device log once per turn (the request is rendered
// again each round and on each ladder rung).
void logUnread(const RenderInput& in, const tx::Item& it) {
  static std::string s_logged;
  const std::string key = in.turn->chatKey + "#" + std::to_string(in.turn->turn);
  if (key == s_logged) return;
  s_logged = key;
  hlog::logf("wire(%s): the bulk result %s could not be read; its place says so", in.turn->chatKey.c_str(),
             it.handle.c_str());
}

// The whole text of a result: inline (its x), or its bulk payload (into `own`). A bulk file that is
// missing or short is never sent as less without a word (finding P11): the marker stands in its
// place, then the stub. Both on one item (lane E2-MCT1): the text is the head of a long one, which names view.
Src wholeText(const RenderInput& in, const tx::Item& it, std::string& own) {
  if (it.handle.empty() || !it.x.empty()) return Src::X;
  if (!in.bulk) return Src::St;   // a render with no bulk reader (stubs by design)
  if (in.bulk(it.handle, own).ok()) return Src::Line;
  logUnread(in, it);
  own = texts::stubs::kResultUnread;
  if (!it.st.empty()) own += "\n" + it.st;
  return Src::Line;
}

// The stub rule's facts for this request: the pointer (with ladder rung 1), the stub lists, rung 2.
tx::ShowFacts showFacts(const RenderInput& in, const Facts& f) {
  tx::ShowFacts sf;
  sf.pointer = f.pointer;
  sf.openTurn = in.turn->turn;
  sf.superseded = &f.superseded;
  sf.ladderStubThrough = in.ladder ? in.ladder->stubThrough : 0;
  sf.stubConnectors = in.ladder ? &in.ladder->stubConnectors : nullptr;   // lane E2-C2 round 3
  sf.reaches = &f.reaches;   // lane E2-MCT1
  return sf;
}

// Lane E2-SRCH: a view result that names a photo of this conversation, while its turn is open,
// carries the photo's pixels after its line (by file id, else inline bytes), as an owner message's
// photo does. E2-Z35 (rulings 137 and 138): the places are the host's view caps (RenderInput::viewCap) within what
// the provider row lets the WHOLE request carry; a photo the request carries as its message's photo takes no view
// place; the views no earlier answered request of this turn placed go first, then the newest; each photo once (at
// its newest view); after the turn's first refused view the places freeze. pickViews decides before the pieces.
bool attachViewed(Builder& b, const std::string& ref, uint32_t idx, Piece& p) {
  if (std::find(b.viewPick.begin(), b.viewPick.end(), std::make_pair(ref, idx)) == b.viewPick.end()) return false;
  PhotoBytes px;
  const Status st = b.in.photo ? b.in.photo(ref, px) : Status::fail(Err::NotFound, "plan.photo");
  if (!st.ok()) {   // picked by its stored size, then not read: its line says why (E2-Z45 item 9: memory or the copy)
    (st.err == Err::Busy ? b.viewNoMemory : b.viewUnread).push_back(ref);
    return false;
  }
  ++b.viewsAttached;
  b.viewBytesAttached += px.fileId.empty() ? px.len : 0;
  p.photo = b.photo(px, ref, b.shared(ref) ? nullptr : b.viewFact(ref));   // E2-P2: none for a shared ref
  b.out.photos[p.photo].label = b.pictureLabel(ref, b.viewFact(ref));   // E2-ALB1
  p.flags |= kViewed;
  return true;
}

// E2-P2: each photo fact from `from` on takes its place from its own tag in `text` (the nth copy of a ref takes the
// nth tag of that ref); `most` is the largest count the tags give (1 for a tag without k/n). False: a photo has no tag.
bool tagFacts(Builder& b, const std::string& text, size_t from, int& most) {
  for (size_t j = from; j < b.facts.size(); ++j) {
    Builder::PhotoFact& f = b.facts[j];
    size_t nth = 0;
    for (size_t e = from; e < j; ++e) nth += b.facts[e].ref == f.ref;
    int k = 0, n = 0;
    if (f.ref.size() != 17 || !nimbus::orch::mediaTagFor(text, f.ref.substr(1), nth, k, n)) return false;
    f.k = (uint16_t)(n ? k : 1);
    most = std::max(most, n ? n : 1);
  }
  return true;
}

// E2-P2 (ruling 197 item 1): a message's photo facts, numbered as its own tags number its items (see PhotoFact).
void messageFacts(Builder& b, const tx::Item& it, uint32_t i) {
  const size_t from = b.facts.size();
  uint16_t total = 0;
  for (const tx::Part& p : it.parts)
    if (p.kind == tx::PartKind::Image) {
      b.facts.push_back(Builder::PhotoFact{p.ref, p.mime, (uint16_t)(total + 1), 0, p.bytes, it.turn, i, total});
      ++total;
    }
  const bool cut = nimbus::orch::tx::longTextCut(it.x);   // ruling 199 item 2: tags past the intake's cut are gone
  const int order = total ? nimbus::orch::mediaTagOrder(it.x) : 0;
  const bool tagged = total && (cut || order);
  int most = 0;
  const bool trusted = tagged && !cut && order > 0 && tagFacts(b, it.x, from, most) &&
                       !(most < 2 && total > 1);
  const uint16_t n = trusted ? (uint16_t)most : total;
  for (size_t j = from; j < b.facts.size(); ++j) {
    Builder::PhotoFact& f = b.facts[j];
    if (!trusted) f.k = (uint16_t)(f.part + 1);   // the parts' own numbering, as before this round
    f.n = n;
    f.quiet = tagged && !trusted;
    f.all = n == total;
  }
}

// The facts photo lines read (see Builder): one pass over the transcript.
void photoFacts(Builder& b, tx::Item& it) {
  const size_t n = b.in.items->count();
  for (size_t i = 0; i < n; ++i) {
    if (!b.in.items->get(i, it).ok()) continue;
    if (it.kind == tx::ItemKind::User) {
      messageFacts(b, it, (uint32_t)i);
    } else if (it.kind == tx::ItemKind::TurnOpen) {
      for (const std::string& r : it.photos) b.openSeen.emplace_back(it.turn, r);
    } else if (it.kind == tx::ItemKind::TurnEnd) {
      for (const std::string& e : it.end.events) {
        if (e.rfind("sent:", 0) == 0) b.placedViews.emplace_back(it.turn, e.substr(5));
        if (e == "sent" || e == "sent-open") b.sentKnown.push_back(it.turn);
        if (e == "sent") b.sentWhole.push_back(it.turn);
      }
    }
  }
}

// E2-Z35 (ruling 138 item 2): the photo places this request leaves the views, every limit in one place, in the
// priority order (the arrival turn's photos, then the in-view photos of earlier turns, then the views):
// - the host's count (RenderInput::viewCap);
// - the provider row's imagesMax, less what the photos in view already take (f.photos);
// - the body cap: each photo splice counts tx::kPhotoCapBytes against it, so the photos in view and the views
//   never push the request over it (no compaction, no ladder rung for a photo); a floor head (85,000 B) keeps
//   four views as before.
// The bytes (the host's view bytes, the route's real bytes) are pickViews' (they need each photo's size).
// E2-Z45 item 8: the body's fixed part, the system blocks and the tool definitions, which the rows' estimate leaves
// out (a tool as its name, description and schema, with its JSON frame).
size_t fixedBytes(const Builder& b) {
  const SystemBlocks& sys = *b.in.system;
  size_t n = sys.core.size() + sys.notes.size() + sys.digests.size();
  if (b.in.tools)
    for (const ToolSpec& t : *b.in.tools) n += t.name.size() + t.description.size() + t.schemaJson.size() + 64;
  return n;
}

// The text a route's real-byte limit sets aside before its photos: the body cap. On a floor head the floor's, so the photos
// beside an ordinary chat through the router are the ones they were; a request whose own text is more (a long document) sets
// that aside, with a quarter for what JSON escapes add (lane E2-CURE).
size_t textAside(const Builder& b, size_t estimate) {
  const SystemBlocks& sys = *b.in.system;
  if (!b.in.bodyCap) return estimate + sys.core.size() + sys.notes.size() + sys.digests.size();
  const size_t text = estimate + fixedBytes(b), floor = nimbus::orch::tx::kFloorHeadBodyCap;
  return onFloor(b) ? std::min<size_t>(b.in.bodyCap, text > floor ? text + text / 4 : floor) : b.in.bodyCap;
}

// E2-Z68 (ruling 147 item 2): a direct head that is not a floor head takes views up to the arrival turn's own limits
// less what is in view, and never fewer than the host's count and bytes (round two, claim 9: ten arrival photos in
// view left no view place); a routed or floor head keeps the host's count and bytes (four and four on the device).
bool wideViews(const Builder& b) {
  return b.in.viewCap.arrivalBytes && b.in.bodyCap > nimbus::orch::tx::kFloorHeadBodyCap && !(b.in.head && b.in.head->routed) &&
         !b.f.rules.realBytesMax;
}
// The photos and stored bytes in view this request carries (a floor head's earlier ones past four are not).
void inViewCarried(const Builder& b, size_t& count, size_t& bytes) {
  count = bytes = 0;
  for (const std::string& r : b.f.photos) {
    if (floorDrops(b, r)) continue;
    ++count;
    const Builder::PhotoFact* f = b.fact(r);
    bytes += f ? f->bytes : 0;
  }
}
size_t viewCountCap(const Builder& b) {
  if (!wideViews(b)) return b.in.viewCap.count;
  size_t count = 0, bytes = 0;
  inViewCarried(b, count, bytes);
  return std::max<size_t>(b.in.viewCap.count, b.in.viewCap.arrivalCount > count ? b.in.viewCap.arrivalCount - count : 0);
}
size_t viewBytesCap(const Builder& b) {
  if (!wideViews(b)) return b.in.viewCap.bytes;
  size_t count = 0, bytes = 0;
  inViewCarried(b, count, bytes);
  const size_t room = b.in.viewCap.arrivalBytes > bytes ? b.in.viewCap.arrivalBytes - bytes : 0;
  return std::max<size_t>(b.in.viewCap.bytes, b.in.viewCap.viewsBytesMax ? std::min<size_t>(room, b.in.viewCap.viewsBytesMax) : room);
}

size_t viewPlaces(const Builder& b) {
  size_t places = viewCountCap(b);
  const size_t cap = b.f.rules.imagesMax;
  // The photos in view this request carries: not those past the row's count, nor a floor head's earlier ones past four.
  size_t inView = 0;
  for (size_t i = 0; i < b.f.photos.size() && (!cap || i < cap); ++i) inView += !floorDrops(b, b.f.photos[i]);
  if (cap) places = std::min(places, cap - inView);
  if (b.in.bodyCap) {
    if (onFloor(b)) places = std::min<size_t>(places, kFloorEarlierInView);
    const size_t used = b.f.estimate + fixedBytes(b) + inView * nimbus::orch::tx::kPhotoCapBytes;
    const size_t room = b.in.bodyCap > used ? (b.in.bodyCap - used) / nimbus::orch::tx::kPhotoCapBytes : 0;
    places = std::min(places, room);
  }
  return places;
}

// The route's real bytes (base64 included) the views may use: its limit less the text (the body cap, else the
// estimate) and the photos in view, which are never shed to keep a view. SIZE_MAX: no real-byte limit.
size_t viewRealBytes(const Builder& b) {
  const uint32_t limit = b.f.rules.realBytesMax;
  if (!limit) return SIZE_MAX;
  size_t used = textAside(b, b.f.estimate);
  for (const std::string& ref : b.f.photos) {
    const Builder::PhotoFact* f = b.fact(ref);
    used += f ? base64Of(f->bytes) : 0;
  }
  return limit > used ? limit - used : 0;
}

// E2-Z64 round three (closing check claim 1): the size and readability a seen line's way back reads, once a turn per
// photo (TurnPhotos::sizes): the host's size hook (a stat on the device's card, no read of the photo), else the stored
// size; a photo with neither is taken as placeable (no read to learn it: the view itself answers truly).
Status lineSize(const Builder& b, const std::string& ref, PhotoBytes& px) {
  const TurnPhotos* tp = b.in.turnPhotos;
  if (tp)
    for (const TurnPhotos::SizeSeen& s : tp->sizes)
      if (s.ref == ref) {
        px.len = s.len;
        px.mime = s.mime;
        return Status{s.err, nullptr};
      }
  const Builder::PhotoFact* f = b.fact(ref);
  Status st = Status::success();
  if (b.in.photoSize) st = b.in.photoSize(ref, px.len, px.mime);
  else if (f && f->bytes) px.len = f->bytes, px.mime = f->mime;
  else px.mime = "image/jpeg";   // unknown: placeable
  if (tp && st.err != Err::Busy) tp->sizes.push_back(TurnPhotos::SizeSeen{ref, st.err, px.len, px.mime});
  return st;
}

// E2-Z64 round two and three: a seen photo's line names the way back only where a view can place the photo now:
// view bound; the open turn's places not frozen nor the photo's or the turn's placements used up; and on this route a
// view place exists and the photo can take one (readable, a format and size the row takes, inside the view bytes and
// the real-byte room), the checks a view itself makes (viewPlaces, viewNoPlace).
// E2-PHO1: where the host keeps the in-view set append-only (ViewCapacity::earlierCount), the way back reads only facts
// that hold for the whole conversation on this route (view bound, the photo readable, a format and size the row and the
// host's view bytes take, inside the route's real bytes beside the body cap), so a line already sent never changes
// bytes inside the provider's cache; a view that finds no place now says so itself.
bool viewCanPlaceStable(const Builder& b, const std::string& ref) {
  PhotoBytes px;
  const Status st = lineSize(b, ref, px);
  if (!st.ok()) return st.err == Err::Busy;
  const uint32_t real = b.f.rules.realBytesMax;
  // A floor head's own figure here, never the text of this request: the line must not change inside the cache (E2-CURE).
  const uint32_t text = onFloor(b) ? std::min(b.in.bodyCap, nimbus::orch::tx::kFloorHeadBodyCap) : b.in.bodyCap;
  return rowTakes(b.f.rules, 0, px) && px.len <= b.in.viewCap.bytes && (!real || base64Of(px.len) + text <= real);
}

bool viewCanPlace(const Builder& b, const std::string& ref) {
  if (b.in.viewCap.earlierCount) return b.in.bound.view && viewCanPlaceStable(b, ref);
  const TurnPhotos* tp = b.in.turnPhotos;
  if (!b.in.bound.view ||
      (tp && (tp->frozen || tp->placementsOf(ref) >= kPlacementsPerPhoto || tp->total >= kPlacementsPerTurn)))
    return false;
  // E2-Z68 round two (claims 2, 10): this request's picks use the turn's last placements: a later view gains no place,
  // except of a photo these views carry (viewing it again keeps its place).
  if (b.turnPlacementsUsed &&
      std::none_of(b.viewPick.begin(), b.viewPick.end(), [&ref](const auto& v) { return v.first == ref; }))
    return false;
  if (!viewPlaces(b)) return false;
  PhotoBytes px;
  const Status st = lineSize(b, ref, px);
  if (!st.ok()) return st.err == Err::Busy;
  const size_t realRoom = viewRealBytes(b);
  return rowTakes(b.f.rules, 0, px) && px.len <= viewBytesCap(b) &&
         (realRoom == SIZE_MAX || base64Of(px.len) <= realRoom);
}

bool everPlaced(const Builder& b, const std::string& ref) {
  const TurnPhotos* tp = b.in.turnPhotos;
  return tp && std::find(tp->everPlaced.begin(), tp->everPlaced.end(), ref) != tp->everPlaced.end();
}

// Before the pieces: the open turn's views that carry their photo. A view no place could take on this route (the
// hook cannot give it, the row does not take it, larger than the view bytes by itself, no view place at all) is
// state d; one the request carries as its message's photo takes no place (state c).
struct ViewCand {
  std::string ref;
  uint32_t idx;
  size_t bytes;
  bool placedBefore;
};

// A viewed photo's size and type: the stored ones decide, before any read (only a photo that takes a place is read,
// attachViewed); its stored bytes count, a file id or not (the host holds them while it is carried). False: unreadable.
Status viewedSizeOf(const Builder& b, const std::string& ref, PhotoBytes& px) {
  const Builder::PhotoFact* f = b.fact(ref);
  if (f && f->bytes && !f->mime.empty()) {
    px.len = f->bytes;
    px.mime = f->mime;
    return Status::success();
  }
  // E2-Z45 item 9: the size from the host without reading the photo (a migrated photo has no stored size).
  if (b.in.photoSize && b.in.photoSize(ref, px.len, px.mime).ok()) return Status::success();
  return b.in.photo ? b.in.photo(ref, px) : Status::fail(Err::NotFound, "plan.viewedSize");
}
bool viewedSize(const Builder& b, const std::string& ref, PhotoBytes& px) { return viewedSizeOf(b, ref, px).ok(); }

// State d's reason for a view no place on this route can take (0: a place could): u unreadable, r the row's limits,
// l larger than a place, n no place at all. (viewCandidate's own: o, no photo rides in the rest of this turn.)
char viewNoPlace(const Builder& b, const std::string& ref, size_t places, size_t realRoom, size_t& n) {
  PhotoBytes px;
  const Status st = viewedSizeOf(b, ref, px);
  if (!st.ok()) return st.err == Err::Busy ? 'm' : 'u';
  n = px.len;
  if (!(px.fileId.empty() ? px.len && imageMime(px.mime) : true) || !rowTakes(b.f.rules, 0, px)) return 'r';
  if (n > viewBytesCap(b) || (realRoom != SIZE_MAX && base64Of(n) > realRoom)) return 'l';
  return places ? 0 : 'n';
}

// E2-PHO2: a photo in view that its own message cannot carry in this request: past the inline budget, its head has no copy
// to name (its upload was refused, or none is taken now), and the host's own bound for bytes has no room (E2-PHO3). Asked of
// the host as its message will ask. A view of it takes a place, as of a photo out of view.
bool leftAtItsMessage(const Builder& b, const std::string& ref) {
  if (!b.in.photo || !overInlineBudget(b, ref, true)) return false;
  PhotoBytes px;
  px.inlineOk = false;
  return !b.in.photo(ref, px).ok() || (px.fileId.empty() && !px.inlineOk);
}

// The photo a view's result shows, "" for none. Its text stands in the bulk file where it is long, or outside content (the
// reading of a forwarded photo); lane E2-SAY1. No other result is read for this.
std::string photoOfView(const Builder& b, const tx::Item& it) {
  std::string own;
  const bool filed = it.n == "view" && wholeText(b.in, it, own) == Src::Line;
  return viewedPhoto(it.n, filed ? own : it.x);
}

// One open-turn view result as a candidate (newest first, each photo once), or its state d, or nothing (in view: c).
void viewCandidate(Builder& b, const tx::Item& it, uint32_t idx, size_t places, size_t realRoom, std::vector<ViewCand>& cands) {
  const std::string ref = photoOfView(b, it);
  if (ref.empty() || std::any_of(cands.begin(), cands.end(), [&](const ViewCand& c) { return c.ref == ref; }) ||
      std::any_of(b.viewNever.begin(), b.viewNever.end(), [&](const auto& v) { return v.first == ref; }))
    return;
  tx::PhotoAbsent why = tx::PhotoAbsent::Blind;
  const bool absent = photoAbsent(b.in, ref, why);
  if (absent || b.in.photosOff) {   // photosOff: this head refused others in this turn, so none rides now (E2-FIX650, 107)
    if (!absent) b.viewWhy.emplace_back(ref, 'o');
    b.viewNever.emplace_back(ref, absent ? why : tx::PhotoAbsent::OverLimit);
    return;
  }
  // In view (E2-Z45 item 1): state c only where the row attaches it at its rank; refused by the row, state d with its true
  // reason (a photo whose read fails is placed by its message's piece: viewStateLine). Past the row's count its message has
  // its line, so a view of it asks for a place as one of a photo out of view does (E2-FIX650, 111).
  const size_t rank = (size_t)(std::find(b.f.photos.begin(), b.f.photos.end(), ref) - b.f.photos.begin());
  if (rank < photosRowTakes(b) && !floorDrops(b, ref) && !leftAtItsMessage(b, ref)) {
    PhotoBytes px;
    if (!viewedSize(b, ref, px) || rowTakes(b.f.rules, rank, px)) return;
    b.viewWhy.emplace_back(ref, 'r');
    b.viewNever.emplace_back(ref, tx::PhotoAbsent::OverLimit);
    return;
  }
  size_t n = 0;
  if (const char d = viewNoPlace(b, ref, places, realRoom, n)) {
    b.viewWhy.emplace_back(ref, d);
    b.viewNever.emplace_back(ref, tx::PhotoAbsent::OverLimit);
    return;
  }
  cands.push_back(ViewCand{ref, idx, n, everPlaced(b, ref)});
}

// The places in order: the views not placed in this turn first, then the others; newest first within each.
void placeViews(Builder& b, const std::vector<ViewCand>& cands, size_t places, size_t realRoom) {
  size_t bytes = 0, real = 0, gained = 0;
  const size_t bytesCap = viewBytesCap(b);
  const TurnPhotos* tp = b.in.turnPhotos;
  for (int pass = 0; pass < 2; ++pass) {
    for (const ViewCand& c : cands) {
      const bool fits = c.placedBefore == (pass == 1) && b.viewPick.size() < places && bytes + c.bytes <= bytesCap &&
                        (realRoom == SIZE_MAX || real + base64Of(c.bytes) <= realRoom);
      if (!fits) continue;
      // E2-Z68: one request may place many views, so the turn's placements are bounded here too: a view that would
      // gain a place (it held none in the last answered request) needs one left of the photo's 2 and the turn's 20.
      const bool gains = tp && std::find(tp->placedLast.begin(), tp->placedLast.end(), c.ref) == tp->placedLast.end();
      if (gains && (tp->placementsOf(c.ref) >= kPlacementsPerPhoto || tp->total + gained >= kPlacementsPerTurn)) continue;
      gained += gains;
      b.turnPlacementsUsed = tp && tp->total + gained >= kPlacementsPerTurn;
      bytes += c.bytes;
      real += base64Of(c.bytes);
      b.viewPick.emplace_back(c.ref, c.idx);
    }
  }
}

// The open turn's views that could carry their photo, newest first; the others' reasons in viewWhy and viewNever.
std::vector<ViewCand> viewCandidates(Builder& b, const std::vector<size_t>& order, tx::Item& it, size_t places, size_t realRoom) {
  std::vector<ViewCand> cands;
  b.viewWhy.clear(), b.viewNever.clear();
  for (auto at = order.rbegin(); at != order.rend(); ++at)
    if (b.in.items->get(*at, it).ok() && it.kind == tx::ItemKind::Result && it.ok && it.turn == b.in.turn->turn)
      viewCandidate(b, it, (uint32_t)*at, places, realRoom, cands);
  return cands;
}

// Lane E2-FIX650, item 111: a view this route could show but for the model's count of photos: the oldest earlier message's
// last photo in view gives its place up and goes as its line, never one of the turn's own. False: none has a place to give, or
// another limit leaves the view none either.
bool placeGivenUp(Builder& b) {
  if (std::none_of(b.viewWhy.begin(), b.viewWhy.end(), [](const auto& w) { return w.second == 'n'; })) return false;
  for (size_t i = b.f.rules.imagesMax ? photosRowTakes(b) : 0; i-- > 0 && b.gaveUp.empty();) {
    const std::string& ref = b.f.photos[i];   // sent before too: in any message of the open turn it is the turn's own
    const bool own = std::any_of(b.facts.begin(), b.facts.end(),
                                 [&](const Builder::PhotoFact& f) { return f.ref == ref && f.turn == b.in.turn->turn; });
    if (!own && !floorDrops(b, ref)) b.gaveUp = ref;
  }
  if (!viewPlaces(b)) b.gaveUp.clear();
  return !b.gaveUp.empty();
}

// Before the pieces: the open turn's views that carry their photo, not placed in this turn first, then newest, within
// the places, the host's view bytes and the route's real bytes; once the turn froze, only last request's places.
void pickViews(Builder& b, const std::vector<size_t>& order, tx::Item& it) {
  size_t places = viewPlaces(b);
  const size_t realRoom = viewRealBytes(b);
  std::vector<ViewCand> cands = viewCandidates(b, order, it, places, realRoom);
  if (!places && placeGivenUp(b)) cands = viewCandidates(b, order, it, places = viewPlaces(b), realRoom);
  const TurnPhotos* tp = b.in.turnPhotos;
  if (tp && tp->frozen) {   // E2-Z45 item 3: the places that froze, through the head in force's limits
    std::vector<ViewCand> kept;
    for (const ViewCand& c : cands)
      if (std::find(tp->placedLast.begin(), tp->placedLast.end(), c.ref) != tp->placedLast.end()) kept.push_back(c);
    cands.swap(kept);
  }
  placeViews(b, cands, places, realRoom);
  if (b.viewPick.empty()) b.gaveUp.clear();   // no view may take it now (the turn's placements are used up): the photo stays
}

// The photos the views hold in this request, each with its place in its message.
std::string heldList(const Builder& b) {
  std::string out;
  for (const auto& v : b.viewPick) {
    const std::string kofn = b.kOfN(b.viewFact(v.first));   // E2-P2: a ref in two messages has no one place
    out += (out.empty() ? "" : ", ") + v.first + (kofn.empty() ? "" : " (" + kofn + ")");
  }
  return out;
}

// State d's line: its true reason ("" with `never` set: the caller writes the absent line).
std::string viewNoPlaceLine(const Builder& b, const std::string& ref, const std::string& head, tx::PhotoAbsent absent,
                            tx::PhotoAbsent& never) {
  namespace R = texts::tool_results;
  if (absent != tx::PhotoAbsent::OverLimit) return never = absent, std::string();   // blind, refused
  char why = 'r';
  for (const auto& w : b.viewWhy)
    if (w.first == ref) why = w.second;
  if (why == 'u') return head + R::kViewPhotoUnread;
  if (why == 'm') return head + R::kViewNoMemory;
  if (why == 'r') return never = tx::PhotoAbsent::OverLimit, std::string();   // "over the model limit"
  if (why == 'l') return head + R::kViewTooLarge;
  if (why != 'o' && b.f.rules.imagesMax && b.f.photos.size() >= b.f.rules.imagesMax)   // the photos in view fill the row
    return head + R::kViewNoRoom + std::to_string(b.f.rules.imagesMax) + R::kViewNoRoomEnd;
  return head + R::kViewNoPlace;   // the body has no room for one more photo, or none rides now
}

// Review K4 (E2-PHO2): a photo its own message cannot carry, at a result that holds no place: what the message's piece met
// (no memory, no copy, no pixels) says nothing of this view.
bool leftOutHere(const Builder& b, const std::string& ref, uint32_t idx) {
  return std::find(b.viewPick.begin(), b.viewPick.end(), std::make_pair(ref, idx)) == b.viewPick.end() && leftAtItsMessage(b, ref);
}
// d: the host had no memory for it in this request (tried again next request), or its stored copy is unreadable (null: neither).
const char* readTrouble(const Builder& b, const std::string& ref) {
  namespace R = texts::tool_results;
  if (std::find(b.viewNoMemory.begin(), b.viewNoMemory.end(), ref) != b.viewNoMemory.end()) return R::kViewNoMemory;
  return std::find(b.viewUnread.begin(), b.viewUnread.end(), ref) != b.viewUnread.end() ? R::kViewPhotoUnread : nullptr;
}

// The photo rides at its message: in view and below the row's count. Past it a view waits for a place, or gave way (a, b).
bool ridesAtItsMessage(const Builder& b, const std::string& ref) {
  const auto pos = std::find(b.f.photos.begin(), b.f.photos.end(), ref);
  return (size_t)(pos - b.f.photos.begin()) < photosRowTakes(b) && carriedInView(b, pos, ref);
}

// E2-Z35 (PC-0523): the line of an open-turn view whose photo this request does not carry, in exactly one of four
// states, decided for this request. "" for state d with an absent reason (the caller writes the absent line).
std::string viewStateLine(const Builder& b, const std::string& ref, uint32_t idx, tx::PhotoAbsent& never) {
  namespace R = texts::tool_results;
  const std::string kofn = b.kOfN(b.viewFact(ref));   // E2-P2: a ref in two messages has no one place
  const std::string head = std::string(R::kViewPhoto) + ref + (kofn.empty() ? "" : " " + kofn);
  for (const auto& v : b.viewNever)
    if (v.first == ref) return viewNoPlaceLine(b, ref, head, v.second, never);
  const bool left = leftOutHere(b, ref, idx);
  const char* const met = left ? nullptr : readTrouble(b, ref);
  if (met) return head + met;
  const bool elsewhere = std::any_of(b.viewPick.begin(), b.viewPick.end(),
                                     [&](const auto& v) { return v.first == ref && v.second != idx; });
  if (elsewhere) return head + R::kViewAbove;   // c: at a newer view
  if (!left && ridesAtItsMessage(b, ref))   // c: attached?
    return head + (std::find(b.refs.begin(), b.refs.end(), ref) != b.refs.end() ? R::kViewAbove : R::kViewPhotoUnread);
  if (everPlaced(b, ref)) return head + R::kViewEarlierStep;   // b
  if ((b.in.turnPhotos && b.in.turnPhotos->frozen) || b.turnPlacementsUsed)   // E2-Z68: no later view either
    return head + R::kViewTurnFull;   // d: the turn's views are used up
  return head + R::kViewNotAttached + std::to_string(b.viewPick.size()) + R::kViewHolds + heldList(b) + R::kViewReplace;   // a
}

// Otherwise its content is a line, so it never says "shown" when nothing is attached: in the open turn the four
// states above; in a closed turn "seen in its turn" when a view of that turn placed it, else that it was not.
// True when a line replaces the content; false when the result is not a viewed photo or keeps its text.
// A closed turn's view result. E2-Z45 items 6 and 7: seen when any closed turn sent it; "not attached in its turn"
// only where the turn's record is whole (a turn the boot closed, or one from before E2-Z35, says nothing of its views:
// seen, as then). E2-Z64: it names the way back (the head read "not attached" there as a failed tool).
std::string closedViewLine(const Builder& b, uint32_t turn, const std::string& ref, const std::string& kofn,
                           const std::string& when) {
  // E2-Z64 round two: a photo absent from this request (the provider refused it, the head cannot see photos) reads
  // its absent line with its reason, as its message line and an open-turn view of it do.
  tx::PhotoAbsent why = tx::PhotoAbsent::Blind;
  std::string line;
  if (photoAbsent(b.in, ref, why) && tx::photoAbsentLine(ref.substr(1), kofn, std::string(), why, line).ok()) return line;
  const std::string head = std::string(texts::tool_results::kViewPhoto) + ref + (kofn.empty() ? "" : " " + kofn);
  const bool never = !b.sentEver(ref) && std::find(b.sentWhole.begin(), b.sentWhole.end(), turn) != b.sentWhole.end();
  if (never) return head + texts::tool_results::kViewNeverSent;   // as before E2-Z64: no "again" for a photo never sent
  line = head + (when.empty() ? "" : " " + when) + ": " + texts::tool_results::kSeenInTurn + b.seenBy(ref);
  // E2-Z64 round three (closing check claim 3): the photo in this request: at its message, which comes before this
  // line ("; attached above in this request"), or at an open-turn view's place, which comes after it.
  if (std::find(b.f.photos.begin(), b.f.photos.end(), ref) != b.f.photos.end() && !floorDrops(b, ref) &&
      std::find(b.refs.begin(), b.refs.end(), ref) != b.refs.end())
    return line + "; " + (texts::tool_results::kViewAbove + 2);
  if (std::any_of(b.viewPick.begin(), b.viewPick.end(), [&ref](const auto& v) { return v.first == ref; }))
    return line + texts::tool_results::kViewAttachedHere;
  return line + (viewCanPlace(b, ref) ? std::string(tx::kPhotoViewOpen) + ref.substr(1) + tx::kPhotoViewClose
                                      : std::string(texts::tool_results::kNotAttachedNow));
}

// E2-Z64 round three: what a closed "attached above" line becomes if real bytes shed the photo after it was written
// (seen, not attached now); "" for any other closed line.
std::string closedAboveShed(const std::string& line) {
  const std::string above = std::string("; ") + (texts::tool_results::kViewAbove + 2);
  if (line.size() <= above.size() || line.compare(line.size() - above.size(), above.size(), above) != 0) return std::string();
  return line.substr(0, line.size() - above.size()) + texts::tool_results::kNotAttachedNow;
}

// E2-Z47 claim 16: the head of an "attached above" line ("" for any other line), kept to rewrite it if the photo
// is shed for real bytes after the line was written.
std::string aboveHead(const std::string& line) {
  const size_t n = sizeof(texts::tool_results::kViewAbove) - 1;
  if (line.size() <= n || line.compare(line.size() - n, n, texts::tool_results::kViewAbove) != 0) return std::string();
  return line.substr(0, line.size() - n);
}

bool viewedPhotoContent(Builder& b, const tx::Item& it, uint32_t idx, const std::string& text, Piece& p) {
  const std::string ref = it.ok ? viewedPhoto(it.n, text) : std::string();
  if (ref.empty()) return false;
  const bool open = it.turn == b.in.turn->turn;
  if (open && attachViewed(b, ref, idx, p)) return false;
  // "photo p<ref> <when>: shown here": the line with the same time, the photo not attached. Lane E2-SAY1: a reading too
  // long for its row stands on a line of its own after the time; a head that sees no photo gets it whole.
  const size_t from = std::min(text.size(), sizeof(texts::tool_results::kViewPhoto) - 1 + ref.size() + 1);
  const size_t to = text.size() - (sizeof(texts::tool_results::kViewPhotoShown) - 1);
  std::string when = from < to ? text.substr(from, to - from) : std::string(), note;
  const size_t reading = when.find('\n');
  if (reading != std::string::npos) note = when.substr(reading + 1), when.resize(reading);
  const std::string kofn = b.kOfN(b.viewFact(ref));   // E2-P2: a ref in two messages has no one place
  std::string line;
  tx::PhotoAbsent why = tx::PhotoAbsent::Blind;
  if (open) {
    line = viewStateLine(b, ref, idx, why);
    if (line.empty() && !tx::photoAbsentLine(ref.substr(1), kofn, note, why, line, true).ok()) return false;
  } else {
    line = closedViewLine(b, it.turn, ref, kofn, when);
  }
  const std::string head = open ? aboveHead(line) : std::string();
  const std::string shedLine = head.empty() ? (open ? std::string() : closedAboveShed(line)) : head + texts::tool_results::kViewNoPlace;
  p.src = Src::Line;
  p.line = b.line(std::move(line));
  if (!shedLine.empty()) b.aboveLines.push_back({ref, {shedLine, p.line}});   // E2-Z47 claim 16: the line if shed
  return true;
}

// The answer a result came in, with the call the provider ran just before it; 0: a tool of the device's gave it.
uint16_t ranIn(const Builder& b, uint32_t wid) {
  if (b.out.pieces.empty()) return 0;
  const Piece& call = b.out.pieces.back();
  return (call.flags & kRan) && call.id == wid ? call.answer : 0;
}

// A result: whole or its stored stub (tx::showResult decides; the stub text is the one computed at
// capture, never rewritten here); not ok is an error only with content (an empty one is refused).
void resultPiece(Builder& b, const tx::Item& it, uint32_t idx, const Row& row) {
  tx::ShowAs as = tx::ShowAs::Stub;
  if (!tx::showResult(it, showFacts(b.in, b.f), as).ok()) as = tx::ShowAs::Stub;
  std::string own;
  Src src = Src::None;
  if (as == tx::ShowAs::Whole) src = wholeText(b.in, it, own);
  else if (!it.st.empty()) src = Src::St;
  else if (it.cls != tx::ResultClass::Outside) src = wholeText(b.in, it, own);   // no stub stored: never outside content
  const std::string& text = src == Src::X ? it.x : src == Src::St ? it.st : own;
  if (!b.f.rules.tools) {   // a row without tools: the call and its result as one line in their place
    linePiece(b, idx, it.turn, true, texts::stubs::kEarlierRan + it.n + texts::device_notes::kReasonSep + text);
    return;
  }
  const uint32_t wid = b.id(row.wid);
  Piece p;
  p.kind = PieceKind::Result;
  p.item = idx;
  p.turn = it.turn;
  p.id = wid;
  p.answer = ranIn(b, wid);
  if (!text.empty()) {
    p.src = src;
    if (!it.ok) p.flags |= kError;
    if (viewedPhotoContent(b, it, idx, text, p)) p.flags |= kReshaped;
    else if (src == Src::Line) p.line = b.line(std::move(own));
    if (src == Src::St) p.flags |= kReshaped;
  }
  b.out.pieces.push_back(p);
}

// A call: its arguments whole until the overflow path (E2-VERB); arguments that are not one JSON
// object (a cut or broken call, a long-argument stub) are sent as an empty object.
void callPiece(Builder& b, const tx::Item& it, uint32_t idx, const Row& row) {
  const std::string& args = tx::shownArgs(it, showFacts(b.in, b.f));
  const uint32_t wid = b.id(row.wid);
  Piece& p = b.add(PieceKind::Call, idx, it.turn);
  p.id = wid;
  p.answer = (uint16_t)(it.rd + 1);
  if (tx::ranThere(it.cp)) p.flags |= kRan;
  if (b.f.sendable(args)) p.src = &args == &it.st ? Src::St : Src::Args;
  if (p.src == Src::St) p.flags |= kReshaped;
}

void notePiece(Builder& b, const tx::Item& it, uint32_t idx) {
  const size_t shown = noteShown(it, b.in.ladder ? b.in.ladder->closedThrough : 0);
  Piece& p = b.add(PieceKind::DeviceNote, idx, it.turn);
  p.src = Src::X;
  if (shown == it.x.size()) return;
  p.src = Src::Line;
  p.line = b.line(it.x.substr(0, shown));
}

void itemPieces(Builder& b, const tx::Item& it, uint32_t idx, const Row& row) {
  switch (it.kind) {
    case tx::ItemKind::User:
      ownerPieces(b, it, idx);
      return;
    case tx::ItemKind::Assistant: {   // blank text is not kept (emitsBlock)
      Piece& p = b.add(PieceKind::AssistantText, idx, it.turn);
      p.src = Src::X;
      p.answer = (uint16_t)(it.rd + 1);
      return;
    }
    case tx::ItemKind::DeviceNote:
      notePiece(b, it, idx);
      return;
    case tx::ItemKind::RoundMeta:   // the open turn's signed thinking, as stored; never a mark
      if (b.f.sendable(it.x)) b.add(PieceKind::Meta, idx, it.turn).src = Src::X;
      return;
    case tx::ItemKind::Call:   // a row without tools: its result's line says it (resultPiece)
      if (b.f.rules.tools) callPiece(b, it, idx, row);
      return;
    case tx::ItemKind::Result:
      resultPiece(b, it, idx, row);
      return;
    default:
      return;
  }
}

size_t base64Of(size_t n) { return (n + 2) / 3 * 4; }

// E2-P2: the part of `u` an attached photo was attached for (its own part: the same photo twice, its copy).
std::vector<tx::Part>::const_iterator shedPart(const Builder& b, const tx::Item& u, uint16_t photo) {
  const std::string& ref = b.refs[photo];
  const int fi = b.photoFactOf[photo];
  const uint16_t want = fi >= 0 ? b.facts[(size_t)fi].part : 0;
  uint16_t ord = 0;
  for (auto x = u.parts.begin(); x != u.parts.end(); ++x) {
    if (x->kind != tx::PartKind::Image) continue;
    if (x->ref == ref && (fi < 0 || ord == want)) return x;
    ++ord;
  }
  return u.parts.end();
}

// Lane E2-R4b (router design section 7): a route's real-byte limit (the router's 4,194,304 B, base64
// included), kept apart from the body cap, which counts a photo as kPhotoCapBytes and climbs the ladder.
// The text of the body is at most its body cap; while text and photos pass the limit, an owner message's
// photo is sent as its line instead of its pixels, oldest first, never one of the open turn (the photo
// that just arrived). The bytes stay stored, and the ladder never climbs for this.
void fitRealBytes(Builder& b) {
  const uint32_t limit = b.f.rules.realBytesMax;
  if (!limit) return;
  const size_t text = textAside(b, b.out.estimate);
  size_t photos = 0;
  for (const Piece& p : b.out.pieces)
    if (p.kind == PieceKind::Photo || (p.flags & kViewed)) photos += base64Of(b.out.photos[p.photo].len);
  tx::Item u;
  for (Piece& p : b.out.pieces) {
    if (text + photos <= limit) return;
    if (p.kind != PieceKind::Photo || p.turn == b.in.turn->turn || !b.in.items->get(p.item, u).ok()) continue;
    const auto part = shedPart(b, u, p.photo);
    std::string stub;
    if (part == u.parts.end() || !photoLine(b, u, p.item, *part, nullptr, stub)) continue;
    photos -= base64Of(b.out.photos[p.photo].len);
    b.shed.push_back(b.refs[p.photo]);   // E2-Z47 claim 16
    p.kind = PieceKind::Line;
    p.src = Src::Line;
    p.line = b.line(std::move(stub));
    p.flags &= kOpens;
    if (b.in.lateDropped) *b.in.lateDropped |= dropped::kPhotos;   // the e item's record (E2-REP5)
  }
}

// The system blocks sent (a blank one is not) and their two marks: the end of the notes block (the
// core when there are no notes) and the end of the digests block.
void systemPlan(const SystemBlocks& s, SystemPlan& sp) {
  sp.shown[0] = visible(s.core);
  sp.shown[1] = visible(s.notes);
  sp.shown[2] = visible(s.digests);
  sp.stableAfter = sp.shown[1] ? 1 : sp.shown[0] ? 0 : -1;
  sp.digestsMark = sp.shown[2];
}

// ---- lane E2-FIX650, item 97: where the stable mark finds the conversation ----
// Claude's store keeps an entry only where a request had a mark, and a read from a mark goes back over a limited number of
// blocks: about 20 by the documentation (platform.claude.com, "Prompt caching", read 27 Dec 2026). Measured the same day on
// claude-haiku-5-5: an entry 21 blocks behind the mark was found, one 22 blocks behind it was not. By the documentation calls
// directly after each other count as one, results too.
constexpr size_t kLookback = 21;
bool onePosition(const Piece& a, const Piece& b) {
  return a.kind == b.kind && (a.kind == PieceKind::Call || a.kind == PieceKind::Result);
}
// The closed turn whose answers end at `end`, as [first, end]: notes of the device's behind them may be a turn of their own.
size_t answeredFrom(const std::vector<Piece>& ps, size_t end) {
  size_t i = end;
  while (i && !ps[i].answer) --i;
  const uint32_t turn = ps[i].turn;
  while (i && ps[i - 1].turn == turn) --i;
  return i;
}
// The newest block a request of that turn ended on that this request holds with the same bytes ahead of it: each request of a
// turn ended where an answer begins, and what the turn sent in another form (its thinking, a result that is its stub now)
// changes every byte after it. SIZE_MAX: none.
size_t lastSameEnd(const Builder& b, size_t first, size_t end) {
  const std::vector<Piece>& ps = b.out.pieces;
  size_t best = SIZE_MAX, row = ps[first].item;
  for (size_t i = first + 1; i <= end; ++i) {
    if (ps[i].answer && ps[i].answer != ps[i - 1].answer) best = i - 1;
    bool other = ps[i].flags & kReshaped;
    for (; row < ps[i].item; ++row) other = other || (b.f.rows[row].kind == tx::ItemKind::RoundMeta && !b.f.rows[row].keep);
    if (other) break;
  }
  return best;
}
// Where a stable mark finds the conversation: on the previous turn's last block, `end`, as ever, unless its search would not reach
// that entry: then on the entry itself: after ten or more connector calls in one answer (each call and each result is a position),
// and after eleven or more tool rounds behind something the turn sent in another form. Those rounds are stored anew in any case.
size_t storedEnd(const Builder& b, size_t end) {
  const std::vector<Piece>& ps = b.out.pieces;
  const size_t at = lastSameEnd(b, answeredFrom(ps, end), end);
  if (at == SIZE_MAX) return end;
  size_t behind = 0;
  for (size_t i = end; i > at; --i) behind += !onePosition(ps[i - 1], ps[i]);
  return behind > kLookback ? at : end;
}

// The two message marks: the last block of the previous turn (when it is not the last block) and the moving last block.
// Reasoning is never a mark. Where the first would not find the conversation (storedEnd), a third one does; the first stays, so
// that what comes after it finds this request's own entry for the owner's lifetime. Four marks are the most a request may have:
// that request gives up the digests' one, whose bytes stand inside both.
void messageMarks(Builder& b, uint32_t openTurn) {
  Plan& out = b.out;
  size_t last = out.pieces.size();
  for (size_t i = out.pieces.size(); i-- > 0;)
    if (out.pieces[i].kind != PieceKind::Meta) {
      last = i;
      break;
    }
  if (last == out.pieces.size()) return;
  out.anyBlock = true;
  for (size_t i = last + 1; i-- > 0;) {
    const Piece& p = out.pieces[i];
    if (p.kind == PieceKind::Meta || p.turn >= openTurn) continue;
    const Dialect wire = b.in.route ? b.in.route->dialect : b.in.turn->dialect;
    if (i == last) break;
    out.pieces[i].flags |= kMarkStable;
    const size_t at = wire == Dialect::AnthropicMessages ? storedEnd(b, i) : i;
    if (at != i) out.pieces[at].flags |= kMarkStable, out.system.digestsMark = false;
    break;
  }
  out.pieces[last].flags |= kMarkMoving;
}

}  // namespace

namespace {
// The plan's working state (the facts and one stored item) lives in the working set (PSRAM on the
// device), not on the stack: a request is planned at the bottom of the Telegram task's deepest
// chain (lane E2-STACK2). Freed on every way out.
struct PlanState {
  Facts f;
  tx::Item it;
};
struct OwnedPlanState {
  PlanState* p;
  ~OwnedPlanState() {
    if (!p) return;
    p->~PlanState();
    nimbus::orch::workingFree(p);
  }
};
}  // namespace

namespace {
// E2-Z35: what this render attaches (the engine commits it once the request is answered).
void planPhotosOf(const Builder& b, PlanPhotos& pp) {
  pp = PlanPhotos{};
  for (const Piece& p : b.out.pieces) {
    if (p.kind != PieceKind::Photo && !(p.flags & kViewed)) continue;
    pp.attached.push_back(b.refs[p.photo]);
    if (p.flags & kViewed) pp.viewPlaced.push_back(b.refs[p.photo]);
    const Photo& ph = b.out.photos[p.photo];
    if (!ph.bytes) pp.fileIds.push_back(b.out.lines[ph.text]);   // E2-PHO1: named by its provider file id
    else pp.sentBytes += (uint32_t)ph.len;
  }
  pp.viewPlaces = (uint16_t)viewPlaces(b);
  for (const auto& v : b.viewNever) pp.never.push_back(v.first);
  // E2-Z45 item 1: a photo in view that this request does not carry (its read failed, or the real bytes shed it) is
  // no place a view can give: a view of it is no progress. Past the row's count a view of it may (E2-FIX650, 111).
  for (size_t i = 0; i < photosRowTakes(b); ++i) {
    const std::string& ref = b.f.photos[i];
    if (!floorDrops(b, ref) && std::find(pp.attached.begin(), pp.attached.end(), ref) == pp.attached.end())
      pp.never.push_back(ref);
  }
}

// Lane E2-MDL1: signed thinking is bound to everything before it (models.toml thinking_bound; the coordinator's ruling
// of 22 Dec 2026): a photo of the conversation that changed its form since the last answered request (its line for its
// pixels, a file id for its bytes, another id for the same photo, a view's photo that gave its place up) makes the
// request a 400 while thinking after it is sent. So what each block holds is hashed in send order, the thinking left
// out, and the blocks the last answered request sent are compared with what it sent. A turn resumed after a restart has
// no such request (nothing stores what it sent): with a photo in the conversation, which may go in another form now, the
// cut turn's thinking stays out; with none it is sent.
uint32_t mixed(uint32_t h, const void* p, size_t n) {   // fnv1a
  for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 16777619u;
  return h;
}
uint32_t mixed(uint32_t h, const std::string& s) { return mixed(h, s.data(), s.size() + 1); }   // with its end
uint32_t formOf(const Plan& out, const Piece& p, uint32_t h) {
  const uint32_t what[] = {p.item, p.turn, (uint32_t)p.kind, (uint32_t)p.src, (uint32_t)(p.flags & (kStamp | kError | kViewed))};
  h = mixed(h, what, sizeof what);
  if (p.src == Src::Line || (p.flags & kStamp)) h = mixed(h, out.lines[p.line]);
  if (p.kind != PieceKind::Photo && !(p.flags & kViewed)) return h;
  const Photo& ph = out.photos[p.photo];
  const uint32_t len = (uint32_t)(ph.bytes ? ph.len : 0);   // 0: by file id, which `text` is
  return mixed(mixed(h, &len, sizeof len), out.lines[ph.text]);
}
void boundForms(const Builder& b, Plan& out) {
  PlanPhotos& pp = *b.in.planPhotos;
  const TurnPhotos* was = b.in.turnPhotos;
  const SystemBlocks& sys = *b.in.system;
  uint32_t h = mixed(mixed(mixed(2166136261u, sys.core), sys.notes), sys.digests);
  bool same = false;
  for (const Piece& p : out.pieces) {
    if (p.kind == PieceKind::Meta) {
      pp.thinking = b.f.rules.thinkingBound;
      continue;
    }
    h = formOf(out, p, h);
    if (was && ++pp.formCount == was->formCount) same = h == was->formHash;
  }
  pp.formHash = h;
  if (was && !was->formCount) same = b.facts.empty() && pp.attached.empty();   // resumed: no photo, nothing to change
  if (!pp.thinking || !was || same) return;
  pp.thinking = false;
  pp.formsChanged = true;
  out.pieces.erase(std::remove_if(out.pieces.begin(), out.pieces.end(), [](const Piece& p) { return p.kind == PieceKind::Meta; }),
                   out.pieces.end());
}
}  // namespace

Status plan(const RenderInput& in, FragmentOk sendable, Plan& out) {
  out = Plan{};
  if (!in.turn || !in.system || !in.items || !sendable) return Status::fail(Err::InvalidArgument, "plain::plan");
  void* mem = nimbus::orch::workingAlloc(sizeof(PlanState));
  if (!mem) return Status::fail(Err::TooLarge, "plain::plan.noMemory");
  const OwnedPlanState owned{new (mem) PlanState()};
  Facts& f = owned.p->f;
  f.sendable = sendable;
  f.rules = rowRules(in);
  f.tag = replayTag(in.turn->dialect, in.head && in.head->routed, in.turn->model);
  f.reaches = reachedProvider(in);
  Status st = readFacts(in, *in.items, f);
  if (!st.ok()) return st;
  chooseOmitted(in, f);
  chooseRows(in, f);
  const std::vector<size_t> order = sendOrder(f);
  out.estimate = f.estimate;
  systemPlan(*in.system, out.system);
  out.pieces.reserve(order.size() + 1);
  Builder b{in, f, out};
  if (omissionNamed(in)) linePiece(b, 0, 0, true, in.ladder->omissionLine);   // it opens the request
  tx::Item& it = owned.p->it;
  photoFacts(b, it);         // E2-Z35: k of n, what each turn showed and placed
  pickViews(b, order, it);   // E2-Z35: the views' places
  for (size_t idx : order)
    if (in.items->get(idx, it).ok()) itemPieces(b, it, (uint32_t)idx, f.rows[idx]);
  fitRealBytes(b);
  photosInFront(b);   // E2-P1: after the shedding, so the lines name what rides
  labelPhotos(b);     // E2-ALB1: after every step that places, sheds or removes a piece
  for (const auto& a : b.aboveLines)   // E2-Z47 claim 16: a photo shed for real bytes is not attached above
    if (std::find(b.shed.begin(), b.shed.end(), a.first) != b.shed.end())
      out.lines[a.second.second] = a.second.first;   // the line it becomes (viewedPhotoContent)
  if (in.planPhotos) {
    planPhotosOf(b, *in.planPhotos);
    boundForms(b, out);
  }
  messageMarks(b, in.turn->turn);
  return Status::success();
}

// ---- provider-side connectors and the sandbox (lane E2-P-CONN2) -----------------------------------

namespace {

namespace orch = nimbus::orch;

// One JSON object onto the list.
void joinOne(JsonVariantConst v, std::vector<std::string>& out) {
  out.emplace_back();
  serializeJson(v, out.back());
}

// The grant of the turn's person, never looser than the calling task's (a scope a routine set). A turn
// with no person is no owner's: built-ins only.
orch::ConnectorGrant turnGrant(const TurnCtx& turn) {
  const orch::ConnectorGrant own = turn.who ? orch::connectorGrantFor(*turn.who) : orch::ConnectorGrant::BuiltinsOnly;
  return std::max(own, orch::currentConnectorGrant());
}

void anthropicTools(const std::vector<orch::ConnectorInfo>& cs, const orch::BearerFn& bearer, ProviderTools& out) {
  JsonDocument d;
  orch::attachAnthropicWire(d, cs, bearer);
  JsonDocument t;
  for (JsonObject s : d["mcp_servers"].as<JsonArray>()) {
    t.clear();
    orch::anthropicToolset(s, t.to<JsonObject>(), /*helper=*/false);
    joinOne(s, out.servers);
    joinOne(t.as<JsonVariantConst>(), out.tools);
  }
}

void openaiTools(const std::vector<orch::ConnectorInfo>& cs, const orch::BearerFn& bearer, ProviderTools& out) {
  JsonDocument d;
  orch::attachOpenAIWire(d, cs, bearer);
  for (JsonVariantConst t : d["tools"].as<JsonArrayConst>()) joinOne(t, out.tools);
}

// The head the request reaches, when it is one whose own connectors engine 1 attached: "anthropic" on
// the Messages wire, "openai" on Responses; "" for every other head (Mistral, Z.ai, a custom endpoint).
std::string attachingHead(const RenderInput& in) {
  const Dialect d = in.route ? in.route->dialect : in.turn->dialect;
  const std::string provider = reachedProvider(in);   // never routed: providerTools
  if (d == Dialect::AnthropicMessages && provider == "anthropic") return provider;
  return d == Dialect::OpenAIResponses && provider == "openai" ? provider : std::string();
}

}  // namespace

const std::string& describe(const RenderInput& in, const ToolSpec& t, const ProviderTools& pt) {
  return pt.last.empty() || &t != &in.tools->back() ? t.description : pt.last;
}

// Lane E2-CON1: of the owner's connectors, those left out for now are switched off in `cs`; in his own chats the last tool's
// description says which and why (another person's chat reads nothing of his servers). It stands ahead of all the provider keeps,
// so every turn of his chat says it, a report too, which carries none of them (`rides` false): the watch learns nothing from that.
static void leaveOut(const RenderInput& in, const std::string& head, const orch::BearerFn& bearer, bool rides,
                     std::vector<orch::ConnectorInfo>& cs, ProviderTools& out) {
  std::string* const said = in.head->ownersChat ? &out.last : nullptr;
  if (said) *said = in.tools->back().description;
  const bool first = rides && in.turnPhotos->connectors == TurnPhotos::Connectors::First;
  const bool carries = connectorWatch.look(cs, bearer, head.c_str(), first, in.turn->startedMs, said);
  in.planPhotos->connectors = rides && carries;
  if (!said) return;
  const char* before = texts::tool_descriptions::kConnUnread;   // lane E2-ASK2: a tool server whose list the device could not read yet
  for (const orch::ConnectorInfo& c : cs) {
    if (c.tools != orch::ConnectorInfo::Tools::NotHeld || !orch::forwardsToProviderHead(c, head.c_str())) continue;
    const std::string name = safeName(c.name);
    *said += before;
    *said += name.empty() ? texts::tool_descriptions::kConnNoName : name.c_str();
    before = ", ";
  }
}

void providerTools(const RenderInput& in, ProviderTools& out) {
  out = ProviderTools{};
  if (!in.turn || !in.head || !in.head->connectors || !in.tools || in.tools->empty()) return;
  if (in.route ? in.route->routed : in.head->routed) return;   // engine 1's router route: no connector, no sandbox
  const std::string head = attachingHead(in);
  if (head.empty()) return;
  const orch::ConnectorGrant granted = turnGrant(*in.turn);
  const orch::ConnectorGrantScope grant(granted);
  std::vector<orch::ConnectorInfo> cs = in.head->connectors();
  const orch::BearerFn bearer = in.head->bearer ? orch::BearerFn(in.head->bearer) : orch::BearerFn();
  const bool rides = granted == orch::ConnectorGrant::Owner;
  if ((rides || in.head->ownersChat) && in.planPhotos && in.turnPhotos) leaveOut(in, head, bearer, rides, cs, out);
  if (head == "anthropic") anthropicTools(cs, bearer, out);
  else openaiTools(cs, bearer, out);
}

}  // namespace plan

std::string oldRowText(const std::string& text) {
  std::string out;
  return plan::engine1Labels(text, true, out) ? out : text;
}
}  // namespace plain
}  // namespace agent
