// The delivery seam (plain/deliver.h), lane RB-E3: one delivery through the device's deliver
// function, the closed list of harness-written lines, the e item, and the dossier by reference.
#include "nimbus/harness/plain/deliver.h"

#include <algorithm>
#include <cctype>
#include <new>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include "nimbus/harness/channel.h"
#include "nimbus/harness/log.h"   // hlog: a progress line's time and steps (E2-COPYA)
#include "nimbus/harness/plain/exchange.h"
#include "nimbus/harness/plain/route.h"
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/deliver_text.h"

namespace agent {
namespace plain {

std::string recordedStatus(const DeliverInput& in, const std::string& sent) {
  if (!in.statusText || !in.statusKept || *in.statusKept == *in.statusText) return sent;
  const std::string &line = *in.statusText, &kept = *in.statusKept;
  return kept.substr(0, kept.size() - std::min(in.noteKept, kept.size())) +
         line.substr(line.size() - std::min(in.noteSent, line.size()));
}

namespace tx = nimbus::orch::tx;

namespace {

constexpr uint32_t kFnvBasis = 2166136261u;
constexpr size_t kCauseMax = 64;   // the e item's cause is a slug

uint32_t fnv1a(uint32_t h, const void* data, size_t n) {
  const unsigned char* p = static_cast<const unsigned char*>(data);
  for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
  return h;
}
uint32_t fnv1a(uint32_t h, const std::string& s) { return fnv1a(h, s.data(), s.size()); }
uint32_t fnv1aU64(uint32_t h, uint64_t v) {
  unsigned char b[8];
  for (int i = 0; i < 8; ++i) b[i] = static_cast<unsigned char>(v >> (8 * i));
  return fnv1a(h, b, sizeof b);
}

bool listed(StatusLine s) {
  for (StatusLine l : kAllStatusLines)
    if (l == s) return true;
  return false;
}

// A text the device's deliver function sends as itself, one part: nothing for the sanitiser
// (cleanReplyMarkup returns a text with no '<' unchanged) and within one part. telegramParts
// gives exactly [text] for it (or nothing when it is blank), so it goes out with no copy
// (ruling 59 item 1: a refused allocation must not cost the reply in hand).
bool onePart(const std::string& text) {
  return text.size() <= nimbus::orch::kTelegramPartBytes && text.find('<') == std::string::npos;
}
bool blank(const std::string& s) { return s.find_first_not_of(" \t\r\n") == std::string::npos; }

// Part `i` of the reply, unless an earlier attempt sent it (`fromPart`). Progress is recorded
// the moment it went out; a refused part ends the reply (a later one would arrive out of order).
Status sendPart(const DeliverDeps& deps, const std::string& chat, const std::string& part, size_t i, uint16_t fromPart,
                DeliverOutcome& out) {
  if (i < fromPart) return Status::success();
  // notice-route: the model reply: stored by the turn
  if (!deps.channel->send(chat, part)) return Status::fail(Err::Io, "plain::deliverTurn.part");
  out.sent = true;
  out.parts = static_cast<uint16_t>(std::max<size_t>(out.parts, i + 1));
  out.bytes += static_cast<uint32_t>(part.size());
  return Status::success();
}

// ---- the e item's bound ----------------------------------------------------------------
// Counts the bytes of an encoded line without keeping them (no allocation).
class CountingSink : public tx::LineSink {
 public:
  void put(const char*, size_t) override {}
};

// Measured with the widest q and time the store may give it (put() sets both after this).
bool fits(tx::Item& e) {
  const uint64_t q = e.q, t = e.t;
  e.q = e.t = UINT64_MAX;
  CountingSink sink;
  size_t bytes = 0;
  const tx::Status st = tx::encodeLineTo(e, sink, bytes);
  e.q = q;
  e.t = t;
  return st.ok() && bytes <= tx::kMaxLineBytes;
}

bool marker(const std::string& ev) { return ev == "events:cut" || ev == "exchanges:cut" || ev == "dossier:shed"; }

// The events the e item keeps: the first `keep` of `all`, within the list cap with room for the
// markers that say what was cut.
void setEvents(const std::vector<std::string>& all, size_t keep, bool exchangesCut, bool shed, std::vector<std::string>& out) {
  const size_t want = std::min(keep, all.size());
  const size_t others = (exchangesCut ? 1 : 0) + (shed ? 1 : 0);
  const bool eventsCut = want < all.size() || want + others > tx::kMaxListItems;
  const size_t n = std::min(want, tx::kMaxListItems - others - (eventsCut ? 1 : 0));
  out.assign(all.begin(), all.begin() + static_cast<long>(n));
  if (eventsCut) out.emplace_back("events:cut");
  if (exchangesCut) out.emplace_back("exchanges:cut");
  if (shed) out.emplace_back("dossier:shed");
}

// An omission line kept once moves on to the next exchange that read it from this one.
void handOnOmission(std::vector<tx::ExchangeFacts>& xs, size_t i) {
  if (i + 1 < xs.size() && xs[i + 1].omitThrough && xs[i + 1].omission.empty()) xs[i + 1].omission.swap(xs[i].omission);
}

bool shedOneReference(std::vector<tx::ExchangeFacts>& xs) {
  for (size_t i = 0; i < xs.size(); ++i)
    if (xs[i].bodyHash) {
      handOnOmission(xs, i);
      const tx::ExchangeFacts kept{xs[i].requestBytes, xs[i].ms, xs[i].httpStatus};
      xs[i] = kept;
      return true;
    }
  return false;
}

// The oldest exchange leaves (once every reference is shed). False when none is left.
bool dropOldestExchange(std::vector<tx::ExchangeFacts>& xs) {
  if (xs.empty()) return false;
  xs.erase(xs.begin());   // holds no reference by now
  return true;
}

}  // namespace

// ---- delivery --------------------------------------------------------------------------------
namespace {

// The reply, as far as an earlier attempt did not send it.
Status sendReply(const DeliverDeps& deps, const std::string& chat, const DeliverInput& in, DeliverOutcome& out) {
  Status st = Status::success();
  if (onePart(*in.text)) {   // the reply as it is: nothing allocated on the way out
    if (!blank(*in.text)) st = sendPart(deps, chat, *in.text, 0, in.fromPart, out);
  } else {   // the device's own function: the sanitiser, then the split and the part bound
    const std::vector<std::string> parts = nimbus::orch::telegramParts(*in.text);
    for (size_t i = 0; st.ok() && i < parts.size(); ++i) st = sendPart(deps, chat, parts[i], i, in.fromPart, out);
  }
  if (st.ok()) out.replyDone = true;
  return st;
}

// The one status line, as its own message (a line over one part: its first part).
Status sendStatus(const DeliverDeps& deps, const std::string& chat, const std::string& line, DeliverOutcome& out) {
  // notice-route: device line: recorded by ChatBinding::deliverRecorded (a turn, a resume) or the owner sink's append
  const bool sent = deps.channel->send(
      chat, line.size() <= nimbus::orch::kTelegramPartBytes ? line : nimbus::orch::splitDeliverable(line).front());
  if (!sent) return Status::fail(Err::Io, "plain::deliverTurn.status");
  out.statusSent = true;
  return Status::success();
}

}  // namespace

Status deliverTurn(const DeliverDeps& deps, const DeliverInput& in, DeliverOutcome& out) {
  if (!deps.channel || !deps.channel->send || !in.turn) return Status::fail(Err::InvalidArgument, "plain::deliverTurn");
  const std::string& chat = in.turn->chatId;
  Status st = Status::success();
  if (in.text && !out.replyDone) st = sendReply(deps, chat, in, out);
  if (!in.statusText || blank(*in.statusText) || out.statusSent) return st;   // no empty message
  if (!listed(in.status)) return Status::fail(Err::InvalidArgument, "plain::deliverTurn.unlisted");
  const Status line = sendStatus(deps, chat, *in.statusText, out);
  return st.ok() ? line : st;
}

// ---- the e item --------------------------------------------------------------------------------
Status turnEndItem(const TurnCtx& turn, const tx::TurnEndFacts& facts, tx::Item& out) {
  if (out.kind != tx::ItemKind::TurnEnd || !turn.turn) return Status::fail(Err::InvalidArgument, "plain::turnEndItem");
  if (!out.turn) out.turn = turn.turn;
  tx::TurnEndFacts& e = out.end;
  e = facts;
  if (e.cause.size() > kCauseMax) e.cause.resize(kCauseMax);
  std::vector<std::string> events;
  events.swap(e.events);
  bool exchangesCut = false, shed = false;
  if (e.exchanges.size() > tx::kMaxListItems) {   // the newest are kept
    e.exchanges.erase(e.exchanges.begin(), e.exchanges.end() - static_cast<long>(tx::kMaxListItems));
    exchangesCut = true;
  }
  // An omission line the exchange before carried already is kept once: an empty line under a
  // set omitThrough reads as the one before it (rebuildRequest).
  for (size_t i = e.exchanges.size(); i-- > 1;)
    if (e.exchanges[i].omitThrough && e.exchanges[i].omission == e.exchanges[i - 1].omission) e.exchanges[i].omission.clear();
  const bool hadShed = std::find(events.begin(), events.end(), "dossier:shed") != events.end();
  size_t keep = events.size();
  setEvents(events, keep, exchangesCut, false, e.events);
  while (!fits(out)) {
    if (shedOneReference(e.exchanges)) {
      shed = true;
    } else if (dropOldestExchange(e.exchanges)) {
      exchangesCut = true;
    } else if (keep) {
      keep /= 2;
    } else if (!e.cause.empty()) {
      e.cause.clear();   // nothing else is left that could be long
    } else {
      return Status::fail(Err::InvalidArgument, "plain::turnEndItem.encode");   // nothing left to shed
    }
    setEvents(events, keep, exchangesCut, shed && !hadShed, e.events);
  }
  return Status::success();
}

bool shedReference(tx::Item& e) {
  if (e.kind != tx::ItemKind::TurnEnd || !shedOneReference(e.end.exchanges)) return false;
  std::vector<std::string>& ev = e.end.events;
  if (std::find(ev.begin(), ev.end(), "dossier:shed") == ev.end()) {
    if (ev.size() >= tx::kMaxListItems) {   // room from the newest plain event, never from a marker
      auto last = std::find_if(ev.rbegin(), ev.rend(), [](const std::string& x) { return !marker(x); });
      if (last == ev.rend()) return true;
      ev.erase(std::next(last).base());
      if (std::find(ev.begin(), ev.end(), "events:cut") == ev.end()) {
        ev.emplace_back("events:cut");
        return true;   // the cut marker took the room; the shed itself is named by the missing hash
      }
    }
    ev.emplace_back("dossier:shed");
  }
  return true;
}

// ---- the dossier by reference ------------------------------------------------------------------
uint32_t promptHashOf(const SystemBlocks& system) {
  return fnv1a(fnv1a(fnv1a(kFnvBasis, system.core), system.notes), system.digests);
}

uint32_t manifestHashOf(const std::vector<ToolSpec>& tools) {
  uint32_t h = kFnvBasis;
  for (const ToolSpec& s : tools) h = fnv1a(fnv1a(fnv1a(h, s.name), s.description), s.schemaJson);
  return h;
}

uint32_t requestHashOf(const HttpRequest& req) {
  uint32_t h = fnv1a(kFnvBasis, req.path);
  h = fnv1aU64(h, req.body.size());
  h = fnv1a(h, req.body);
  for (const BodySplice& s : req.splices) {
    h = fnv1aU64(fnv1aU64(fnv1aU64(h, s.at), s.len), s.base64 ? 1 : 0);
    if (s.bytes) h = fnv1a(h, s.bytes, s.len);
  }
  return h ? h : 1;   // 0 means "no reference"
}

void recordRequest(const RenderInput& in, const HttpRequest& sent, tx::ExchangeFacts& out) {
  out.fromQ = out.thruQ = 0;
  out.items = 0;
  tx::ArenaEntry first, last;
  if (in.items && in.items->count() && in.items->header(0, first).ok() &&
      in.items->header(in.items->count() - 1, last).ok()) {
    out.fromQ = first.q;   // every item the engine held: the request rendered them all
    out.thruQ = last.q;
    out.items = static_cast<uint32_t>(in.items->count());
  }
  out.stub = in.stubPointer;
  const LadderState none;
  const LadderState& l = in.ladder ? *in.ladder : none;
  out.closedThrough = l.closedThrough;
  out.stubThrough = l.stubThrough;
  out.omitThrough = l.omitThrough;
  out.omission = l.omissionLine;
  out.maxTokens = in.maxTokens;
  out.toolChoiceNone = in.toolChoiceNone;
  out.effort = in.head ? in.head->effort : std::string();
  out.bodyHash = requestHashOf(sent);
}

tx::ExchangeFacts exchangeFacts(const ExchangeResult& ex) {
  tx::ExchangeFacts f = ex.ref;
  f.requestBytes = ex.requestBytes;
  f.ms = ex.ms;
  f.httpStatus = static_cast<uint16_t>(ex.httpStatus);
  return f;
}

namespace {

bool rebuildInputs(const RebuildInput& in) {
  return in.end && in.turn && in.head && in.wire && in.system && in.tools && in.items &&
         in.exchange < in.end->exchanges.size() && in.end->exchanges[in.exchange].bodyHash;
}

bool inRange(const tx::ArenaEntry& h, const tx::ExchangeFacts& ref) { return h.q >= ref.fromQ && h.q <= ref.thruQ; }

// How many items of `items` fall in the range, and the block bytes they need.
size_t countRange(const tx::TxArena& items, const tx::ExchangeFacts& ref, size_t& bytes) {
  size_t n = 0;
  bytes = tx::kArenaMinBytes;
  tx::ArenaEntry h;
  for (size_t i = 0; i < items.count(); ++i)
    if (items.header(i, h).ok() && inRange(h, ref)) {
      bytes += tx::recordBytes(h.lineBytes);
      ++n;
    }
  return n;
}

// The range, line for line as stored, into a block of its own: exactly the items the request
// rendered, never fewer (owner ruling 81). NotFound when `items` misses any of it.
Status copyRange(const RebuildInput& in, const tx::ExchangeFacts& ref, tx::TxArena& range) {
  size_t bytes = 0;
  const size_t n = countRange(*in.items, ref, bytes);
  if (n != ref.items) return Status::fail(Err::NotFound, "plain::rebuildRequest.items");
  tx::ArenaEntry h;
  Status st = in.alloc ? range.init(bytes, in.alloc, in.release)
                       : range.init(bytes, [](size_t k) { return std::malloc(k); }, [](void* p) { std::free(p); });
  for (size_t i = 0; st.ok() && i < in.items->count(); ++i) {
    const char* line = nullptr;
    size_t len = 0;
    if (!(st = in.items->header(i, h)).ok() || !inRange(h, ref)) continue;
    if ((st = in.items->line(i, line, len)).ok()) st = range.appendLine(line, len);
  }
  if (!st.ok() || !n) return st;
  tx::ArenaEntry first, last;
  if (!range.header(0, first).ok() || !range.header(n - 1, last).ok() || first.q != ref.fromQ || last.q != ref.thruQ)
    return Status::fail(Err::NotFound, "plain::rebuildRequest.range");
  return Status::success();
}

// The ladder as the request had it; an omission line kept once is read from the exchange before.
LadderState ladderOf(const tx::TurnEndFacts& end, size_t exchange) {
  const tx::ExchangeFacts& ref = end.exchanges[exchange];
  LadderState ladder;
  ladder.closedThrough = ref.closedThrough;
  ladder.stubThrough = ref.stubThrough;
  ladder.omitThrough = ref.omitThrough;
  ladder.omissionLine = ref.omission;
  for (size_t i = exchange; ladder.omitThrough && ladder.omissionLine.empty() && i-- > 0;)
    ladder.omissionLine = end.exchanges[i].omission;
  return ladder;
}

}  // namespace

Status rebuildRequest(const RebuildInput& in, HttpRequest& out) {
  if (!rebuildInputs(in)) return Status::fail(Err::InvalidArgument, "plain::rebuildRequest");
  const tx::ExchangeFacts& ref = in.end->exchanges[in.exchange];
  if (promptHashOf(*in.system) != in.end->promptHash) return Status::fail(Err::NotFound, "plain::rebuildRequest.prompt");
  if (manifestHashOf(*in.tools) != in.end->manifestHash) return Status::fail(Err::NotFound, "plain::rebuildRequest.manifest");
  tx::TxArena range;
  Status st = copyRange(in, ref, range);
  if (!st.ok()) return st;
  TurnCtx turn = *in.turn;
  turn.roundNo = static_cast<uint16_t>(in.exchange);
  HeadEndpoint head = *in.head;
  head.effort = ref.effort;
  const LadderState ladder = ladderOf(*in.end, in.exchange);
  RenderInput r;
  r.turn = &turn;
  r.head = &head;
  r.system = in.system;
  r.tools = in.tools;
  r.items = &range;
  r.stubPointer = ref.stub;
  r.toolChoiceNone = ref.toolChoiceNone;
  r.maxTokens = ref.maxTokens;
  r.bulk = in.bulk;
  r.photo = in.photo;
  r.bound = in.bound;
  r.longCache = in.longCache;
  r.refusedPhotos = in.refusedPhotos;
  r.ladder = &ladder;
  // The head's route, as the exchange gave it to the wire (lane E2-BFIX5): the wire reads the row from it
  // (the guard round's thinking field, E2-REP7; a routed head's path and bare model). The pre-flight is not
  // run again: the cap and the effort it chose are the reference's.
  Route route;
  if (resolveRoute(head, turn, route).ok()) r.route = &route;
  out = HttpRequest{};
  if (!(st = in.wire->render(r, out)).ok()) return st;
  if (requestHashOf(out) != ref.bodyHash) return Status::fail(Err::Torn, "plain::rebuildRequest.hash");
  return Status::success();
}

// ---- progress on a long turn -------------------------------------------------------------------
std::string ProgressReporter::text(const ProgressEvent& e, uint32_t elapsedMs) {
  namespace w = progress_words;
  switch (e.kind) {
    // The engine reports a wait before every request and no event tells a slow wait apart, so a wait reads as the
    // ordinary line (review C2; the slow words left with no producer, second read C6).
    case ProgressKind::ProviderWait: break;
    case ProgressKind::SoftGuard: return std::string(w::kWorking) + w::kLonger;
    case ProgressKind::Summary: return w::kSummary;
    case ProgressKind::ToolRound: break;
  }
  // A tool round and a wait are said in plain words, never by a tool's name or a step count (lanes E2-PAR1, E2-COPYA).
  std::string line = w::kWorking;
  if (elapsedMs >= kProgressMinutesFromMs) line += w::kSoFarOpen + std::to_string(elapsedMs / 60000) + w::kSoFarClose;
  return line + w::kMore;
}

std::string ProgressReporter::finalText(bool answered) { return answered ? progress_words::kDone : progress_words::kStopped; }

void ProgressReporter::open(const TurnCtx& turn, uint32_t startedMs) {
  // Lane E2-PROG1: the binding opens the turn before the engine numbers it (turn 0), and the afterResult seam then
  // opens it with the engine's number. A numbered open of the same chat's turn (still unnumbered, or the same
  // number) keeps what was sent (the line, its message id, its start): one line a person's turn, never one per open.
  // An unnumbered open always starts a turn.
  if (open_ && chatId_ == turn.chatId && turn.turn != 0 && (turn_ == 0 || turn_ == turn.turn)) {
    turn_ = turn.turn;
    return;
  }
  chatId_ = turn.chatId;
  turn_ = turn.turn;
  startedMs_ = lastVisibleMs_ = startedMs;
  msgId_ = 0;
  haveMsg_ = false;
  lines_ = edits_ = steps_ = 0;
  tried_ = false;
  tries_ = 0;
  last_.clear();
  open_ = true;
}

bool ProgressReporter::tick(const ProgressEvent& e) {
  if (!open_ || quiet_ || !deps_.send) return false;
  if (e.kind == ProgressKind::ToolRound) ++steps_;
  if (!due(e)) return false;
  try {
    return show(text(e, e.nowMs - startedMs_), e.nowMs);
  } catch (const std::bad_alloc&) {
    return false;
  }
}

bool ProgressReporter::due(const ProgressEvent& e) const {
  const uint32_t since = e.nowMs - lastVisibleMs_;
  // A soft guard a progressing turn passed is always shown where the line edits in place (ruling
  // 84 items 2 and 3; lane RB-X3); otherwise it keeps the first-line threshold and the 60 s rule.
  // A wait for the summary is shown at once too (ruling 98 item 1: the turn says it waits for it).
  const bool soft = e.kind == ProgressKind::SoftGuard || e.kind == ProgressKind::Summary;
  // A send the channel did not take gets one more try, no sooner than kProgressEditMs (E2-PROG1).
  if (!lines_)
    return tries_ < kProgressMaxTries && (e.kind == ProgressKind::Summary || since >= kProgressFirstMs) &&
           (!tried_ || e.nowMs - triedMs_ >= kProgressEditMs);
  if (haveMsg_) return soft || since >= kProgressEditMs;
  return lines_ < kProgressMaxLines && since >= kProgressNewLineMs;
}

bool ProgressReporter::show(const std::string& line, uint32_t nowMs) {
  if (line == last_) return false;
  if (haveMsg_) {
    if (!deps_.edit(chatId_, msgId_, line)) return false;
    ++edits_;
  } else {
    // Lane E2-PROG1: a send that left the device is the turn's line whatever it returns. A refused send is not
    // tried again at the next event (four rows on the bench), and one whose answer was lost may already be in the
    // chat. Only a send the channel did not take (kProgressNotSent, or one that threw) leaves the line for one more
    // try. The copy is made first: a refused allocation uses up nothing.
    std::string kept(line);
    ++tries_;
    tried_ = true;
    triedMs_ = nowMs;
    int64_t id = 0;
    bool ok = false;
    try {
      ok = deps_.send(chatId_, line, id);
    } catch (const std::bad_alloc&) {
      id = kProgressNotSent;
    }
    if (!ok && id == kProgressNotSent) return false;
    ++lines_;
    lastVisibleMs_ = nowMs;
    last_.swap(kept);
    if (!ok) return false;
    msgId_ = id;
    haveMsg_ = id != 0 && static_cast<bool>(deps_.edit);
    return true;
  }
  lastVisibleMs_ = nowMs;
  last_ = line;
  return true;
}

void ProgressReporter::close(uint32_t nowMs, bool answered) {
  if (!open_) return;
  open_ = false;
  if (!haveMsg_ || quiet_) return;
  try {
    if (deps_.edit(chatId_, msgId_, finalText(answered))) ++edits_;
    hlog::logf("progress: turn %u closed after %u s, %u steps", (unsigned)turn_, (unsigned)((nowMs - startedMs_) / 1000),
               (unsigned)steps_);
  } catch (const std::bad_alloc&) {
  }
}

Status installProgress(PlainHooks& hooks, ProgressReporter& r, std::function<uint32_t()> nowMs) {
  if (!nowMs) return Status::fail(Err::InvalidArgument, "plain::installProgress");
  Status st = hooks.afterResult(HookSlot::Observer, [&r, nowMs](const ResultCtx& c) {
    if (!c.turn) return;
    if (!r.isOpen() || r.turn() != c.turn->turn) r.open(*c.turn, c.turn->startedMs);
    ProgressEvent e;
    e.kind = ProgressKind::ToolRound;
    e.nowMs = nowMs();
    if (c.call) e.detail = c.call->name;
    (void)r.tick(e);
  });
  if (!st.ok()) return st;
  return hooks.afterDeliver(HookSlot::Observer,
                            [&r, nowMs](const DeliveredCtx& c) { r.close(nowMs(), c.sent && c.text && !c.text->empty()); });
}

}  // namespace plain
}  // namespace agent
