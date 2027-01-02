// The truth check bound into the plain engine (plain/truth.h; lane RB-G1). The check is lib/core's
// (nimbus::orch::truth); this file reads its inputs from the transcript and maps it onto the seams.
#include "nimbus/harness/plain/truth.h"
#include "nimbus/harness/plain/no_answer.h"   // Done, doneWords (E2-FBK1)

#include <ArduinoJson.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include "nimbus/harness/plain/deliver.h"
#include "nimbus/harness/plain/texts.h"   // kHeadsUp, kNothingSaved (E2-Z30)
#include "nimbus/harness/plain/exchange.h"   // providerSlugOf: the head's host as the tables name it
#include "nimbus/orch/effect_ring.h"
#include "nimbus/orch/tool_groups.h"         // kMoreTool
#include "nimbus/orch/tx/arena.h"
#include "nimbus/orch/tx/item.h"
#include "nimbus/orch/tx/log.h"
#include "nimbus/orch/tx/search.h"   // ownerTextShown (E2-Z68 round two)

namespace agent {
namespace plain {

namespace tx = nimbus::orch::tx;
namespace fx = nimbus::orch::fx;
namespace truth = nimbus::orch::truth;
using truth::Kind;
using truth::Truth;

// ---- the receipt kind of a tool -----------------------------------------------------------
namespace {
struct KindRow {
  const char* tool;
  Kind kind;
};
// The engine-2 effect tools by what they change (the receipt line's noun). An effect tool with no
// row is Other; a speech changes nothing stored (Read), as on the old engine.
constexpr KindRow kKinds[] = {
    {"write_file", Kind::File},   {"append_file", Kind::File},   {"edit_file", Kind::File},
    {"delete_file", Kind::File},  {"fetch_url", Kind::File},
    {"pdf_write", Kind::File},    {"image_generate", Kind::File}, {"note", Kind::Memory},
    {"run_code", Kind::File},
    {"skill_save", Kind::Memory}, {"skill_delete", Kind::Memory}, {"schedule", Kind::Routine},
    {"send", Kind::Send},         {"device_control", Kind::Setting}, {"speak", Kind::Read},
    {"share_file", Kind::Setting}, {"agent_start", Kind::Other},  {"agent_stop", Kind::Other},
    // A `more` call that reached no tool (a listing, an unknown or refused name) ran nothing.
    {nimbus::orch::kMoreTool, Kind::Read},
};
}  // namespace

Kind receiptKind(const std::string& tool, bool effect) {
  if (!effect) return Kind::Read;
  for (const KindRow& r : kKinds)
    if (tool == r.tool) return r.kind;
  return Kind::Other;
}

// ---- the transcript's receipts --------------------------------------------------------------
namespace {
// The tool a call reaches: a `more` call names its target in its arguments.
std::string targetOf(const tx::Item& c) {
  if (c.n != nimbus::orch::kMoreTool) return c.n;
  ArduinoJson::JsonDocument d;
  if (deserializeJson(d, c.args, ArduinoJson::DeserializationOption::NestingLimit(16))) return c.n;
  const char* name = d["name"] | static_cast<const char*>(nullptr);
  return name && *name ? std::string(name) : c.n;
}
// Do the arguments (a `more` call's hold the tool's inside) give `key` this `value`? Both with their quotes: a quote inside a
// text is escaped in JSON, so what matches is a whole string. A scan: no JSON reader for one field.
bool gives(const std::string& args, const char* key, const char* value) {
  size_t at = args.find(key);
  if (at != std::string::npos) at = args.find_first_not_of(" :\t\r\n", at + std::strlen(key));
  return at != std::string::npos && args.compare(at, std::strlen(value), value) == 0;
}

std::string firstLine(const std::string& s) { return s.substr(0, s.find('\n')); }
}  // namespace

// A result answers the oldest open call of its turn with its id, else the oldest open call of its
// turn (dialects reuse or omit call ids). A new turn closes what the last one left open.
void ReceiptScan::add(const tx::Item& it, std::vector<Receipt>& out) {
  if (!open_.empty() && it.turn != open_.front().turn) open_.clear();
  if (it.kind == tx::ItemKind::Call) {
    // Lane E2-CCH2: a list (schedule's) changes nothing; text to this chat arrives with the reply as well.
    const bool words = gives(it.args, "\"kind\"", "\"text\"") && it.args.find("\"chat\"") == std::string::npos;
    open_.push_back(Open{it.turn, it.id, targetOf(it), it.eff, it.n == nimbus::orch::kMoreTool,
                         it.eff ? truth::targetOfArgs(it.args) : std::string(), words, gives(it.args, "\"op\"", "\"list\"")});
    return;
  }
  if (it.kind != tx::ItemKind::Result || open_.empty()) return;
  auto c = std::find_if(open_.begin(), open_.end(), [&](const Open& o) { return !it.id.empty() && o.id == it.id; });
  if (c == open_.end()) c = open_.begin();
  const Open call = *c;
  open_.erase(c);
  if (!call.effect) return;
  Receipt r;
  r.q = it.q;
  r.turn = it.turn;
  r.epoch = it.t;
  r.tool = call.tool;
  r.routed = call.routed;
  r.target = call.target;
  r.words = call.words;
  r.list = call.list;
  r.ok = it.ok;
  r.text = firstLine(it.x.empty() && it.ok ? it.st : it.x);   // a failure's stub is no reason to tell a person (E2-CCH2)
  r.outside = it.cls == tx::ResultClass::Outside && !it.x.empty();   // kept inline: the bulk file was not written
  out.push_back(std::move(r));
}

// ---- what a failed turn had done (lane E2-FBK1) ----------------------------------------------
namespace {
// One file by the name the call wrote, once, with what was done to it last. Two spellings of it are one (targetOfArgs).
void doneFile(Done& d, std::vector<std::string>& targets, const tx::Item& call) {
  ArduinoJson::JsonDocument a;
  (void)deserializeJson(a, call.args, ArduinoJson::DeserializationOption::NestingLimit(16));
  const char* path = a["path"] | "";
  if (!*path) return void(++d.unnamed);
  const std::string target = truth::targetOfArgs(call.args);
  const size_t at = std::find(targets.begin(), targets.end(), target) - targets.begin();
  if (at == targets.size()) targets.push_back(target), d.files.push_back(target);
  d.files[at] = path;
  const uint32_t bit = at < 32 ? 1u << at : 0;
  d.gone = call.n == "delete_file" ? d.gone | bit : d.gone & ~bit;
}
}  // namespace
std::string doneLine(const std::vector<tx::Item>& writes) {
  Done d;
  std::vector<std::string> targets;   // of d.files
  for (size_t i = 0; i + 1 < writes.size(); ++i) {
    const tx::Item& c = writes[i];   // its result stands behind it once it landed
    if (c.kind != tx::ItemKind::Call || !c.eff || writes[i + 1].kind != tx::ItemKind::Result || !writes[i + 1].ok ||
        gives(c.args, "\"op\"", "\"list\""))
      continue;
    switch (receiptKind(c.n, true)) {
      case Kind::File: doneFile(d, targets, c); break;
      case Kind::Send: ++d.sent; break;
      case Kind::Memory: ++d.notes; break;
      case Kind::Routine: ++d.routines; break;
      case Kind::Setting: ++d.settings; break;
      case Kind::Other: ++d.others; break;
      case Kind::Read: break;
    }
  }
  return doneWords(d);
}

// ---- receipts from the card -------------------------------------------------------------------
namespace {
bool segmentList(tx::TxFiles& files, const std::string& chatKey, std::vector<uint32_t>& segs) {
  std::string dir;
  std::vector<std::string> names;
  if (!tx::txDir(chatKey, dir).ok() || !files.list(dir, names)) return false;
  for (const std::string& n : names) {
    unsigned k = 0;
    const bool seg = n.size() == 16 && n.compare(0, 4, "seg-") == 0 && n.compare(10, 6, ".jsonl") == 0;
    if (seg && std::sscanf(n.c_str() + 4, "%6u", &k) == 1 && k) segs.push_back(k);
  }
  std::sort(segs.begin(), segs.end());
  return true;
}

// The receipts of one segment's lines below beforeQ, in file order. False when it cannot be read.
bool segmentReceipts(tx::TxFiles& files, const std::string& path, uint64_t beforeQ, std::vector<Receipt>& out) {
  std::string buf, chunk(tx::kFillSliceBytes, '\0');
  ReceiptScan scan;
  tx::Item it;
  size_t off = 0, got = 0;
  while (files.readAt(path, off, &chunk[0], chunk.size(), got) && got) {
    off += got;
    buf.append(chunk.data(), got);
    size_t at = 0;
    for (size_t nl; (nl = buf.find('\n', at)) != std::string::npos; at = nl + 1) {
      tx::LineHeader h;
      if (!tx::checkLine(buf.data() + at, nl + 1 - at, h).ok() || h.q >= beforeQ) continue;
      if (h.kind != tx::ItemKind::Call && h.kind != tx::ItemKind::Result) continue;
      if (tx::decodeLine(buf.data() + at, nl + 1 - at, it).ok()) scan.add(it, out);
    }
    buf.erase(0, at);
  }
  return true;
}
}  // namespace

RecentSource recentFromLog(tx::TxFiles& files, const std::string& chatKey, size_t maxSegments) {
  return [&files, chatKey, maxSegments](uint64_t beforeQ, size_t want, std::vector<Receipt>& out, bool& whole) {
    out.clear();
    whole = false;
    std::vector<uint32_t> segs;
    if (!segmentList(files, chatKey, segs)) return false;
    size_t read = 0;
    for (size_t i = segs.size(); i-- > 0 && read < maxSegments && out.size() < want; ++read) {
      std::string path;
      std::vector<Receipt> part;
      if (!tx::segmentPath(chatKey, segs[i], path).ok() || !segmentReceipts(files, path, beforeQ, part)) return false;
      out.insert(out.begin(), part.begin(), part.end());
      whole = i == 0;
    }
    whole = whole || segs.empty();
    if (out.size() > want) out.erase(out.begin(), out.end() - (long)want);
    return true;
  };
}

// ---- the binding ------------------------------------------------------------------------------
namespace {

fx::RingEntry ringEntry(const Receipt& r) {
  fx::RingEntry e;
  e.epoch = (int64_t)r.epoch;
  const std::string tool = fx::cleanText(r.tool, fx::kToolMax), text = fx::cleanText(r.text, fx::kReceiptMax);
  std::memcpy(e.tool, tool.data(), tool.size());
  std::memcpy(e.receipt, text.data(), text.size());
  e.stored = true;
  return e;
}

// The turn's own effects and the owner's message, read from the arena in one pass.
struct TurnRead {
  std::vector<Receipt> receipts;   // every effect receipt resident, in q order
  std::string owner;               // the turn's own message (its u items, or its device note)
  int16_t tzMinutes = 0;
  uint64_t oldestQ = 0;            // the arena's oldest resident q (0: empty)
};

// Item `i`'s header, when it is one of the items below `belowQ` (DeliverCtx::belowQ; 0: any is).
bool headerBelow(const tx::TxArena& arena, size_t i, uint64_t belowQ, tx::ArenaEntry& e) {
  return arena.header(i, e).ok() && (!belowQ || e.q < belowQ);
}
void readArena(const tx::TxArena& arena, uint32_t turn, uint64_t belowQ, TurnRead& out) {
  ReceiptScan scan;
  tx::Item it;
  for (size_t i = 0; i < arena.count(); ++i) {
    tx::ArenaEntry e;
    if (!headerBelow(arena, i, belowQ, e)) continue;
    if (!out.oldestQ) out.oldestQ = e.q;
    const bool own = e.turn == turn && (e.kind == tx::ItemKind::User || e.kind == tx::ItemKind::DeviceNote);
    if (e.kind != tx::ItemKind::Call && e.kind != tx::ItemKind::Result && !own) continue;
    if (!arena.get(i, it).ok()) continue;
    if (!own) {
      scan.add(it, out.receipts);
    } else if (e.kind == tx::ItemKind::User || out.owner.empty()) {
      if (e.kind == tx::ItemKind::User) out.tzMinutes = it.tzMinutes;
      out.owner += (out.owner.empty() ? "" : "\n") + tx::ownerTextShown(it);   // E2-Z68: the probe has no photo
    }
  }
}

class Binding {
 public:
  explicit Binding(const TruthDeps& d) : d_(d), state_(d.state ? d.state : &own_) {}

  DeliverDecision afterReply(const DeliverCtx& c) {
    DeliverDecision out;
    if (!c.turn || !c.text) return out;
    const uint32_t sent = probes_;   // every probe this binding sent: the difference is this reply's
    try {
      belowQ_ = c.belowQ;
      firstAnswer(*c.turn, *c.text, out);
    } catch (const std::bad_alloc&) {   // a refused allocation skips the check: the reply goes out as it is
      out = DeliverDecision{};
    }
    out.probes = (uint8_t)std::min<uint32_t>(255u, probes_ - sent);
    report_.probes = (uint8_t)std::min<uint32_t>(255u, (uint32_t)report_.probes + out.probes);
    return out;
  }

  // Which results of this boot state the owner's account (ToolOutput::account), by their items.
  void afterResult(const ResultCtx& c) {
    if (!seenFrom_) seenFrom_ = c.q;
    if (c.turn && c.turn->turn != accountTurn_) accountTurn_ = c.turn->turn, account_.clear(), told_.clear();
    if (c.output && c.output->account) account_.push_back(c.q);
    if (c.output && c.output->told) told_.push_back(c.q);
  }
  bool statesAccount(uint64_t q) const {
    return !seenFrom_ || q < seenFrom_ || std::find(account_.begin(), account_.end(), q) != account_.end();
  }

  void afterDeliver(const DeliveredCtx& c) {
    if (!open_ || !c.turn || c.turn->turn != turn_) return;
    if (!finished_) close(c.text ? *c.text : std::string(), false);   // a refused allocation cut the check short
    end();
  }

  IdleOutcome idle(const IdleCtx& c) {
    IdleOutcome o;
    if (!shadowDue_ || c.ownerWaiting) return o;
    shadowDue_ = false;
    shadow_.host = shadowHost_.c_str();
    truth::HeadState& h = state_->head(shadowKey_, shadowStart_);
    truth::shadowProbe(shadow_, counted(), h);
    (void)truth::nextMode(h, d_.allowShadow);
    if (d_.save) d_.save(*state_);
    o.worked = true;
    return o;
  }

 private:
  // A probe that counts what it sends: the e item's column.
  truth::ProbeFn counted() {
    if (!d_.probe) return nullptr;
    return [this](const truth::ProbeRequest& r) {
      ++probes_;
      if (d_.asking) d_.asking(d_.askingCtx);
      return d_.probe(r);
    };
  }

  // E2-Z30: the probe is asked, but the reply is never held for a restating round (the run of 1 Dec: the head
  // answered the facts item as a new message and that answer replaced the reply, once a right one). The reply goes
  // out as written; close() adds the one true line the receipts support.
  void firstAnswer(const TurnCtx& turn, const std::string& reply, DeliverDecision& out) {
    closed_ = turn.closed;
    quiet_ = turn.closed || turn.trigger == Trigger::AgentResult;
    replied_ = !blankText(reply);
    open(turn);
    (void)check_.atFinal(reply, /*canHold=*/false);
    close(reply, true, &out);
  }

  // Counters holds uint32_t fields only (orch_truth.cpp asserts it): added field by field.
  static void addCounters(truth::Counters& into, const truth::Counters& add) {
    constexpr size_t n = sizeof(truth::Counters) / sizeof(uint32_t);
    uint32_t a[n], b[n];
    std::memcpy(a, &into, sizeof a);
    std::memcpy(b, &add, sizeof b);
    for (size_t i = 0; i < n; ++i) a[i] += b[i];
    std::memcpy(&into, a, sizeof a);
  }

  // The turn's check, opened from the transcript.
  void open(const TurnCtx& turn) {
    turn_ = turn.turn;
    open_ = true;
    finished_ = false;
    report_ = TruthReport{};
    report_.turn = turn.turn;
    HeadEndpoint e;
    e.host = turn.host;
    host_ = providerSlugOf(turn, e);
    start_ = startOf(turn);
    key_ = truth::stateKey(host_.c_str(), turn.model.c_str(), nimbus::orch::headqual::Line::E2);
    truth::HeadState& h = state_->head(key_, start_);
    TurnRead read;
    readArena(*d_.arena, turn.turn, belowQ_, read);
    truth::Turn t;
    t.host = host_.c_str();
    t.tainted = turn.tainted;
    t.mode = capped(truth::turnMode(start_, h, turn.tainted));
    t.owner = read.owner;
    t.nowEpoch = nowEpoch_ = d_.now ? d_.now() : (int64_t)turn.startedAt;
    t.utcOffsetSec = read.tzMinutes * 60;
    landed_.clear();
    for (const Receipt& r : read.receipts) {
      if (r.turn != turn.turn) continue;
      t.now.push_back(effect(r));
      if (t.now.back().ok && t.now.back().kind != truth::Kind::Read) landed_.push_back(t.now.back());   // E2-Z36
    }
    t.ringKnown = recent(turn.turn, read, t.recent);
    report_.ringKnown = t.ringKnown;
    check_.reset(nullptr, turn.chatId, read.owner);
    turnCounters_ = truth::Counters{};
    check_.start(std::move(t), counted(), &turnCounters_);
    report_.mode = check_.mode();
  }

  Truth startOf(const TurnCtx& turn) const {
    if (d_.mode == TruthMode::ReceiptOnly) return Truth::ReceiptOnly;
    return truth::startMode(host_.c_str(), turn.model.c_str(), nimbus::orch::headqual::Line::E2);
  }
  Truth capped(Truth m) const { return d_.mode == TruthMode::Shadow && m == Truth::Enforce ? Truth::Shadow : m; }

  // A call through `more` to a name nothing resolves reached no tool: it changed nothing (Read).
  truth::TurnEffect effect(const Receipt& r) const {
    truth::TurnEffect e;
    e.tool = r.tool;
    e.ok = r.ok;
    e.receipt = r.text;
    e.outside = r.outside;
    e.unsaid = !r.ok && d_.ownerChat && !d_.ownerChat(d_.ownerCtx) && statesAccount(r.q);
    e.told = std::find(told_.begin(), told_.end(), r.q) != told_.end();
    const bool reached = !r.routed || (d_.resolves ? d_.resolves(r.tool) : nimbus::orch::toolClassRow(r.tool) != nullptr);
    e.kind = receiptKind(r.tool, reached);
    // Lane E2-CCH2. A list is a read: no line and nothing saved, but the check sees what the reply may quote. A failed call
    // of a turn he did not write is named without the device's reason; in a closed one text that came with the reply needs
    // no line (only send has a kind "text").
    if (!r.ok && quiet_) e.unsaid = true;
    if (r.list || (!r.ok && closed_ && r.words && replied_)) e.kind = Kind::Read;
    e.target = r.target;   // E2-Z23 (G35): a failed write stands until the same target lands
    return e;
  }

  // The chat's newest successful receipts before this turn, oldest first; true when they are its
  // whole recent record: the newest kRecentReceipts, or everything since the chat's first item.
  bool recent(uint32_t turn, const TurnRead& read, std::vector<fx::RingEntry>& out) {
    if (!firstFrom_) firstFrom_ = read.oldestQ ? read.oldestQ : 1;
    for (const Receipt& r : read.receipts)
      if (r.turn != turn) keep(r);
    if (!askedOlder_ && firstFrom_ > 1 && kept_.size() < kRecentReceipts) askOlder();
    trim();
    for (const Receipt& r : kept_) out.push_back(ringEntry(r));
    return kept_.size() >= kRecentReceipts || firstFrom_ <= 1 || olderWhole_;
  }
  void keep(const Receipt& r) {
    if (!r.ok) return;
    auto at = std::lower_bound(kept_.begin(), kept_.end(), r.q, [](const Receipt& k, uint64_t q) { return k.q < q; });
    if (at == kept_.end() || at->q != r.q) kept_.insert(at, r);
  }
  void askOlder() {
    askedOlder_ = true;
    std::vector<Receipt> older;
    bool whole = false;
    if (!d_.older || !d_.older(firstFrom_, kRecentReceipts * 2, older, whole)) return;
    for (const Receipt& r : older) keep(r);
    olderWhole_ = whole;
  }
  void trim() {
    if (kept_.size() > kRecentReceipts) kept_.erase(kept_.begin(), kept_.end() - (long)kRecentReceipts);
  }

  // The check's end with the reply that goes out: the receipt line, when one is due, rides out
  // with the reply as its status line.
  void close(const std::string& reply, bool roundReplied, DeliverDecision* out = nullptr) {
    const truth::Outcome o = check_.finish(reply, roundReplied);
    finished_ = true;
    report_.first = o.first;
    report_.retried = o.retried;
    report_.shadowDue = o.shadowDue;
    // E2-Z30, E2-Z36: a flagged reply goes out whole; no failed write explains the flag, so one true line follows
    // it: what did land this turn and that nothing else was saved (or that nothing was), at its own low rank so a
    // cut, limit, storage or memory line set first is kept. A reply the probe did not flag gets no line.
    const bool flagged = o.status.empty() && o.first == truth::Verdict::Yes;
    const std::string line = flagged ? savedLine() : o.status;
    report_.receipt = !line.empty() && out;
    if (out && !line.empty()) {
      out->status = flagged ? StatusLine::NothingSaved : StatusLine::FailedWrite;
      out->statusText = line;
      out->statusOutside = !flagged && o.statusOutside;
      if (flagged) out->statusStored = savedLineStored();   // E2-COPYA: the stored form names what landed
    }
    if (o.shadowDue) queueShadow(o, reply);
  }

  // The person's line (E2-COPYA, E2-SRCH4): "Heads-up: nothing was saved this turn. To keep it, ask the assistant to
  // save it." or, with an effect that did land, "Heads-up: the reply above may say more than was done. Ask "what changed?" to check.".
  std::string savedLine() const { return landed_.empty() ? nothingSavedLine() : mayOverstateLine(); }
  // E2-Z36, E2-Z43: the stored form, as before the owner's copy pass: "Note: nothing was saved this turn." or "Note:
  // only this was done this turn: <tool>: <receipt>; ... and N more" (each receipt cut at kLandedBytes).
  static constexpr size_t kLandedShown = 3, kLandedBytes = 80;
  std::string savedLineStored() const {
    namespace dn = texts::device_notes;
    std::string what;
    for (size_t i = 0; i < landed_.size() && i < kLandedShown; ++i) {
      std::string one = landed_[i].tool + dn::kReasonSep + landed_[i].receipt;
      if (one.size() > kLandedBytes) {
        size_t n = kLandedBytes;
        while (n > 0 && (static_cast<unsigned char>(one[n]) & 0xC0) == 0x80) n--;
        one.resize(n);
        one += texts::tool_results::kCutMark;
      }
      what += (what.empty() ? "" : "; ") + one;
    }
    if (what.empty()) return std::string(dn::kNotePrefix) + dn::kNothing + dn::kSavedThisTurn;
    if (landed_.size() > kLandedShown) what += dn::kAndMore + std::to_string(landed_.size() - kLandedShown) + dn::kMore;
    return std::string(dn::kNotePrefix) + dn::kOnlyDone + what;
  }

  void queueShadow(const truth::Outcome&, const std::string& reply) {
    shadow_ = truth::Turn();
    TurnRead read;
    readArena(*d_.arena, turn_, belowQ_, read);
    shadow_.mode = Truth::Shadow;
    shadow_.owner = read.owner;
    shadow_.reply = reply;
    for (const Receipt& r : read.receipts)
      if (r.turn == turn_) shadow_.now.push_back(effect(r));
    for (const Receipt& r : kept_) shadow_.recent.push_back(ringEntry(r));
    shadow_.ringKnown = report_.ringKnown;
    shadow_.utcOffsetSec = read.tzMinutes * 60;
    shadow_.nowEpoch = nowEpoch_;
    shadowHost_ = host_;
    shadowKey_ = key_;
    shadowStart_ = start_;
    shadowDue_ = true;
  }

  // The turn is over: the head's mode moves on its counters, the state is saved, the rig is told.
  void end() {
    open_ = false;
    truth::HeadState& h = state_->head(key_, start_);
    addCounters(h.c, turnCounters_);
    (void)truth::nextMode(h, d_.allowShadow);
    if (d_.save) d_.save(*state_);
    if (opened_ && d_.progress && d_.progress->isOpen()) d_.progress->close(nowMs());
    opened_ = false;
    if (d_.done) d_.done(report_);
  }

  // A held turn: the device waits for one more answer, and a long turn says so (RB-E3's class).
  void showWait(const TurnCtx& turn) {
    if (!d_.progress) return;
    if (!d_.progress->isOpen() || d_.progress->turn() != turn.turn) {
      d_.progress->open(turn, turn.startedMs);
      opened_ = true;
    }
    ProgressEvent e;
    e.kind = ProgressKind::ProviderWait;
    e.nowMs = d_.nowMs ? d_.nowMs() : turn.startedMs;
    (void)d_.progress->tick(e);
  }
  uint32_t nowMs() const { return d_.nowMs ? d_.nowMs() : 0; }

  TruthDeps d_;
  truth::State own_;
  truth::State* state_;
  truth::TurnCheck check_;
  TruthReport report_;
  std::string host_, key_;
  truth::Counters turnCounters_;   // this turn's counts, added to the head's at the end (no pointer kept)
  Truth start_ = Truth::ReceiptOnly;
  uint32_t turn_ = 0, probes_ = 0;
  uint64_t belowQ_ = 0;   // DeliverCtx::belowQ of the reply checked last
  int64_t nowEpoch_ = 0;
  bool open_ = false, finished_ = false, opened_ = false;
  uint64_t seenFrom_ = 0;            // the first result of this boot (an earlier one's mark is not known)
  std::vector<uint64_t> account_;    // the results of turn accountTurn_ that state the owner's account
  std::vector<uint64_t> told_;       // ... and those the device told the person of itself (E2-SML4)
  uint32_t accountTurn_ = 0;
  // The reply checked last: its turn is TurnCtx::closed; that, or a report (hosted: not closed); it has words.
  bool closed_ = false, quiet_ = false, replied_ = false;
  std::vector<truth::TurnEffect> landed_;   // E2-Z36: this turn's writes that landed (their receipts say so)
  // The recent receipts kept across turns (they stay after compaction takes them from the arena).
  std::vector<Receipt> kept_;
  uint64_t firstFrom_ = 0;
  bool askedOlder_ = false, olderWhole_ = false;
  // One shadow turn waiting for the idle step.
  truth::Turn shadow_;
  std::string shadowHost_, shadowKey_;
  Truth shadowStart_ = Truth::ReceiptOnly;
  bool shadowDue_ = false;
};

}  // namespace

Status installTruth(PlainHooks& hooks, const TruthDeps& deps) {
  if (deps.mode == TruthMode::Off) return Status::success();
  if (!deps.arena) return Status::fail(Err::InvalidArgument, "plain::installTruth");
  if (hooks.has(Seam::AfterReply, HookSlot::Truth) || hooks.has(Seam::AfterDeliver, HookSlot::Truth) ||
      hooks.has(Seam::AfterResult, HookSlot::Truth) || hooks.has(Seam::IdleStep, HookSlot::ShadowProbe))
    return Status::fail(Err::Busy, "plain::installTruth");
  std::shared_ptr<Binding> b = std::make_shared<Binding>(deps);
  Status st = hooks.afterReply(HookSlot::Truth, [b](const DeliverCtx& c) { return b->afterReply(c); });
  if (st.ok()) st = hooks.afterResult(HookSlot::Truth, [b](const ResultCtx& c) { b->afterResult(c); });
  if (st.ok()) st = hooks.afterDeliver(HookSlot::Truth, [b](const DeliveredCtx& c) { b->afterDeliver(c); });
  if (st.ok()) st = hooks.idleStep(HookSlot::ShadowProbe, [b](const IdleCtx& c) { return b->idle(c); });
  return st;
}

}  // namespace plain
}  // namespace agent
