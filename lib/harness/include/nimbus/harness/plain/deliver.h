#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/harness/http.h"
#include "nimbus/harness/plain/hooks.h"
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/billing_refusal.h"   // refusalWordsFor: the one cause decision (E2-COPYA)
#include "nimbus/harness/plain/turn.h"
#include "nimbus/harness/plain/wire.h"
#include "nimbus/orch/tx/arena.h"
#include "nimbus/orch/tx/item.h"
#include "nimbus/orch/place_text.h"   // placed (E2-FIX650, 52)

namespace agent {
struct Channel;
}  // namespace agent
namespace nimbus {
namespace orch {
namespace tx {
class TxLog;
}  // namespace tx
}  // namespace orch
}  // namespace nimbus

// plain/deliver.h - the delivery seam (PRD section 1, step 6, and section 8.9): the model's
// text goes through one portable deliver function (markup sanitiser, Telegram HTML,
// splitting) used by the device and nimbusd; then the d and e items. A harness-written
// message is one of a closed list, at most one after a turn, each separate from the reply.
//
// Seam declared by lane RB-B0a; the bodies (plain_deliver.cpp) are lane RB-E3's.
namespace agent {
namespace plain {

struct ExchangeResult;   // plain/exchange.h

// StatusLine, the closed list of harness-written messages, lives in plain/turn.h (the
// beforeDeliver seam carries one too).

struct DeliverDeps {
  const Channel* channel = nullptr;
  const PlainHooks* hooks = nullptr;
  nimbus::orch::tx::TxLog* log = nullptr;
};

// What one delivery sends. Nothing is copied: the reply and the status line are the
// engine's own strings, read for the length of the call (a 60 KB reply is never held twice
// at the point memory is tightest). A retry after a refused allocation passes `fromPart`,
// the reply parts that already went out: deliverTurn skips them, so nothing is sent twice.
struct DeliverInput {
  const TurnCtx* turn = nullptr;
  const std::string* text = nullptr;   // the model's text, exactly as returned; null or empty: none
  uint16_t fromPart = 0;               // reply parts already sent (skip them)
  StatusLine status = StatusLine::None;
  const std::string* statusText = nullptr;   // the one status line, separate from the reply
  // Lane E2-FIX610: what the conversation keeps of a line that quotes the service's own words: the same line without
  // them, so it is the device's words and taints nothing. Null: it quotes none and is kept as it went.
  const std::string* statusKept = nullptr;
  bool statusOutside = false;   // it still quotes a result from outside (a receipt of one): kept fenced
  // Lane E2-LAT2: the reply alone, ahead of its check: the turn's status line, if it gets one, comes with a delivery
  // of its own. The last delivery of a turn never says so, also when it has nothing left to send.
  bool more = false;
};

// Progress, recorded the moment each send succeeds (not when the call returns): when a
// later part throws, the engine reads what already went out and never sends it again.
// `out` carries the progress of every earlier attempt of this turn's delivery: deliverTurn never
// resets it (no `out = DeliverOutcome{}`); it adds to msgIds, parts and bytes and only sets the
// flags, so a retry with fromPart keeps part 1's message id and its sent state (ruling 79).
struct DeliverOutcome {
  bool sent = false;                   // some of the reply went out
  uint16_t parts = 0;                  // reply parts that went out, in order
  bool replyDone = false;              // every part of the reply went out
  bool statusSent = false;             // the status line went out
  std::vector<int64_t> msgIds;
  uint32_t bytes = 0;                  // the delivered bytes (after markup and splitting)
};

// One delivery (lane RB-E3). The reply goes out as nimbus::orch::telegramParts(*in.text) makes
// it (lib/core/src/orch_deliver_text.cpp: the markup sanitiser, then the split): the same
// function the device's Telegram send and nimbusd call, so a host test sees the device's bytes.
// Each part is one Channel::send, in order, from part `in.fromPart` on; nothing else is added
// to or removed from the model's text. Then the status line, as its own message, only when
// `in.status` is one of kAllStatusLines (the closed list of harness-written messages) and the
// line is not blank (it is the harness's own text: not sanitised): a line under any other name is never sent (InvalidArgument, the reply
// still goes out). A line longer than one part goes out as its first part, never as two
// messages. A part the channel refuses (send returns false) ends the reply there (the parts
// after it would arrive out of order); the status line still goes; Io is returned.
// The channel receives each part already made deliverable: a binding sends it as
// nimbus::orch::telegramPart(part) (Telegram HTML, plain resend), never through telegramParts
// again. Channel gives no message ids: a binding that has them delivers through its own
// EngineDeps::deliver. deps.hooks and deps.log are not read (the engine runs the seams).
// InvalidArgument without a channel or a turn.
Status deliverTurn(const DeliverDeps& deps, const DeliverInput& in, DeliverOutcome& out);
// Spaces and line breaks alone: a text no channel shows. As a reply it is none (lane E2-EVP2).
bool blankText(const std::string& s);

// The e item of a turn (lane RB-E3): `out` (a TurnEnd item with its q, turn and time set by the
// caller) gets the facts, bounded so the line always encodes, measured at the widest q and time
// the store may give it: at most kMaxListItems events ("events:cut" names a cut) and exchanges
// (the newest kept, "exchanges:cut"); when the line would still pass kMaxLineBytes, the oldest
// request references are shed first ("dossier:shed"), then the oldest exchanges, then events.
// An e item that cannot be stored leaves the turn open, so it never fails for its size.
// InvalidArgument when `out` is not a TurnEnd item, or the turn has no number.
Status turnEndItem(const TurnCtx& turn, const nimbus::orch::tx::TurnEndFacts& facts, nimbus::orch::tx::Item& out);

// A full arena with nothing closed left to drop (ruling 60) sheds the e item's request
// references before the e item is refused: the oldest exchange's first (its three figures
// stay), and the event "dossier:shed" says so. False when `e` is not a TurnEnd item or holds
// no reference. The references are the dossier's, never the conversation's: they never cost
// a resident turn.
bool shedReference(nimbus::orch::tx::Item& e);

// ---- the dossier by reference (PRD section 7, "/api/lastturn rebuilds the exact request by
// re-rendering"; DIAGNOSIS DR-22) ------------------------------------------------------------
// The e item keeps each request as a reference, not a copy: the turn's prompt and manifest
// hashes, and per exchange (tx::ExchangeFacts) the item range it rendered, the render state
// (stub pointer, ladder, output cap, tool choice, effort) and a hash of what was sent.
// rebuildRequest renders it again through the same wire and proves it byte for byte.
//
// Owner ruling 81: the reference never describes less than the request carried. The range is
// taken from the items the engine rendered (every resident item, oldest to newest), never
// chosen; a rebuild renders exactly that range and refuses, rather than renders less, when
// the items it is given miss any of it.

// fnv1a-32 of the three system blocks and of the tools, as the engine's e item stores them.
uint32_t promptHashOf(const SystemBlocks& system);
uint32_t manifestHashOf(const std::vector<ToolSpec>& tools);
// fnv1a-32 of a request's path, body and spliced bytes in order (never a header: the key rides
// one). Never 0 (0 is "no reference").
uint32_t requestHashOf(const HttpRequest& req);

// The reference fields of `out` from the request `in` rendered and `sent` (the exchange calls
// this for each request it sends; the last one stands). requestBytes, ms and httpStatus are
// left to the caller.
void recordRequest(const RenderInput& in, const HttpRequest& sent, nimbus::orch::tx::ExchangeFacts& out);
// The e item's facts of one exchange: its last request's reference (ExchangeResult::ref) with
// the request's size, the exchange's time and the last answer's status.
nimbus::orch::tx::ExchangeFacts exchangeFacts(const ExchangeResult& ex);

struct RebuildInput {
  const nimbus::orch::tx::TurnEndFacts* end = nullptr;   // the turn's e item facts
  size_t exchange = 0;                                   // which request (0 = the first)
  const TurnCtx* turn = nullptr;            // the turn (number, model, day start) as it ran
  const HeadEndpoint* head = nullptr;       // its head; the effort comes from the reference
  const WireCodec* wire = nullptr;          // the wire it was rendered by
  const SystemBlocks* system = nullptr;     // must hash to end->promptHash
  const std::vector<ToolSpec>* tools = nullptr;   // must hash to end->manifestHash
  const nimbus::orch::tx::TxArena* items = nullptr;   // holds the range (the live arena, or one
                                                      // filled from the card); more is fine
  BulkReadFn bulk;                          // the bulk payloads, by handle
  PhotoFn photo;                            // the visible photos, by ref
  // What the request carried beside those (lane E2-P-SURF; the engine sets them, a test leaves the defaults).
  nimbus::orch::tx::BoundTools bound;
  bool longCache = false;
  const std::vector<std::string>* refusedPhotos = nullptr;
  nimbus::orch::tx::ArenaAllocFn alloc;     // the range's own block (PSRAM on the device);
  nimbus::orch::tx::ArenaFreeFn release;    // empty: malloc and free
};

// Render request `in.exchange` of a closed turn again into `out`. InvalidArgument for missing
// inputs or an exchange with no reference; NotFound when the system text or the tools no longer
// hash to the stored ones (the reference is stale), or `in.items` does not hold every item of
// the range; Torn when the render does not hash to what was sent (`out` is then not the
// request). Ok: `out` is the request as sent, byte for byte (headers rebuilt by the wire).
Status rebuildRequest(const RebuildInput& in, HttpRequest& out);

// ---- what a person reads (the owner's copy pass of 15 Dec 2026, lane E2-COPYA) ------------------------
// The person's words for the engine's status lines: what happened, the one next step, a support reference
// "(ref A03-500)" at the end of an error. They are never stored and never read by a model: the stored form (the
// chat's history row) is texts.h device_notes, kept as before the pass, with the provider's own short reason where
// the person's line had one. One definition for the engine, the binding, the head gate and their tests.
namespace person_words {
inline constexpr char kServiceOpen[] = "the AI service (";
inline constexpr char kServiceClose[] = ")";
inline constexpr char kService[] = "the AI service";
inline constexpr char kCouldntAnswer[] = "Couldn't answer: ";
inline constexpr char kNotAnswered[] = "Not answered: ";
inline constexpr char kBackupMeanwhile[] = " A backup answers for now.";
inline constexpr char kContinueRest[] = " Reply \"continue\" for the rest.";
}  // namespace person_words

// "the AI service (Anthropic)", always mid-sentence; "the AI service" for a provider the table does not name.
inline std::string servicePhraseOf(const std::string& slug) {
  namespace w = person_words;
  const char* name = slug == "anthropic" ? "Anthropic"
                     : slug == "openai"  ? "OpenAI"
                     : slug == "mistral" ? "Mistral"
                     : slug == "zai"     ? "Z.ai"
                     : slug == "cumulo"  ? "Cumulo"
                                         : nullptr;
  return name ? std::string(w::kServiceOpen) + name + w::kServiceClose : std::string(w::kService);
}

// " (ref A03-500)": the support reference that ends an error line, the HTTP status inside it when there is one.
inline std::string supportRef(const char* code, int httpStatus = 0) {
  std::string r = std::string(" (ref ") + code;
  if (httpStatus > 0) r += "-" + std::to_string(httpStatus);
  return r + ")";
}

using nimbus::orch::placed;   // a text's own words where this Nimbus runs (E2-FIX650, 52)

// One person line from its words: every '@' is `who` (the service phrase) and every '#' the models page's place
// (" on the device's web page under Assistant > Models"), then the support reference `ref` (none: nullptr). The lines
// are whole literals with placeholders rather than chains of pieces: one copy of the composing code and of the common
// words keeps the image small (lane E2-COPYA review rounds).
inline constexpr char kModelsPlace[] = " on the device's web page under Assistant > Models";
__attribute__((noinline)) inline std::string fillLine(const char* words, const std::string& who,
                                                      const char* ref = nullptr, int httpStatus = 0) {
  std::string s;
  for (const char* c = placed(words); *c; ++c) {
    if (*c == '@')
      s += who;
    else if (*c == '#')
      s += placed(kModelsPlace);
    else
      s += *c;
  }
  return ref ? s + supportRef(ref, httpStatus) : s;
}

// The one cause decision's words (nimbus::orch::refusalWordsFor): a clause that starts in lower case, then its one
// step ('@' is the service). "Out of credit" only where the account is known empty (HTTP 402, or the router's typed
// reason).
__attribute__((noinline)) inline const char* refusalClauseWords(nimbus::orch::RefusalWords w) {
  using W = nimbus::orch::RefusalWords;
  switch (w) {
    case W::Credit: return "your account at @ is out of credit. Add credit on their website.";
    case W::Limit:
      return "@ is refusing this access key, usually for the account's credit or a limit set on it. Check the account "
             "on their website.";
    case W::Model:
      return placed("@ refused the AI model picked on this device, or this account. Pick another model#. If that doesn't help, "
                    "check the account on their website.");
    case W::RouterCredit: return "your Cumulo credit has run out. Add credits on the Cumulo website.";
    case W::RouterPlan: return "your Cumulo account needs credits or a plan. Choose one on the Cumulo website.";
    case W::RouterLimit:
      return placed("this device reached the monthly limit set in your Cumulo account. Raise it on the Cumulo website.");
    case W::RouterHold: return "your Cumulo account is on hold. Contact Cumulo support through the Cumulo website.";
    case W::RouterClamp:
      return "your Cumulo credit is too low for this request. Add credits on the Cumulo website, or try a shorter "
             "message.";
    case W::KeyOrModel:
      return "@ is refusing this access key or the AI model picked for it. Check both#.";
    case W::Key: break;
  }
  return "the access key for @ stopped working. Paste a new one#.";
}
inline std::string refusalClause(const std::string& who, nimbus::orch::RefusalWords w) {
  return fillLine(refusalClauseWords(w), who);
}
// The cause decision of an exchange's refusal: a routed (Cumulo) park by the router's typed reason in the body.
inline nimbus::orch::RefusalWords refusalWordsOf(const std::string& slug, bool billing, bool modelOnly, int httpStatus,
                                                 const std::string& parkBody) {
  namespace orch = nimbus::orch;
  const orch::ParkCause cause = slug == "cumulo" ? orch::parkCauseFor(parkBody) : orch::ParkCause::Unspecified;
  return orch::refusalWordsFor(billing ? orch::ParkKind::Billing : orch::ParkKind::Auth, cause, httpStatus, modelOnly);
}
__attribute__((noinline)) inline const char* refusalRef(nimbus::orch::RefusalWords w) {
  using W = nimbus::orch::RefusalWords;
  switch (w) {
    case W::Credit:
    case W::Limit: return "A11";
    case W::Model: return "A09";
    case W::RouterCredit:
    case W::RouterPlan:
    case W::RouterLimit:
    case W::RouterHold:
    case W::RouterClamp: return "A12";
    case W::KeyOrModel:
    case W::Key: break;
  }
  return "A06";
}

// The service's own words after the plain line, where the device does not know the cause (the owner's ruling of 15
// Dec 2026 on the copy pass's second read): ` The service said: "..."`, `said` already one safe line of at most
// 160 B (refusalReason). "" when there are none.
// The words cannot close their own marking: a double quote becomes a single one, and anything shaped like this
// device's support reference ("(ref ") reads "(reference " (the third read).
// The service's own words for one line, and (optional) the fact that they were put into it: `quoted` is set by
// serviceSaid alone, where that happens (lane E2-FIX610).
struct ServiceWords {
  ServiceWords(const std::string& s, bool* q = nullptr) : said(s), quoted(q) {}   // a string converts: no fact asked
  const std::string& said;   // the caller's, for the length of the call
  bool* quoted;
};
inline std::string serviceSaid(const ServiceWords& service) {
  const std::string& said = service.said;
  if (said.empty()) return std::string();
  if (service.quoted) *service.quoted = true;
  std::string w;
  for (size_t i = 0; i < said.size(); ++i) {
    if (said[i] == '"') {
      w += '\'';
    } else if (said.compare(i, 5, "(ref ") == 0) {
      w += "(reference ";
      i += 4;
    } else {
      w += said[i];
    }
  }
  return " The service said: \"" + w + "\"";
}
// The causes the device does not know: the service's words may help (never a 402, a routed cause or a dead key).
inline bool causeUnknown(nimbus::orch::RefusalWords w) {
  using W = nimbus::orch::RefusalWords;
  return w == W::Limit || w == W::Model || w == W::KeyOrModel;
}

// One exchange's person line per error class (plain_exchange.cpp exchangeLine chooses; the words are here, as no
// plain engine file holds prose). `who` is servicePhraseOf the provider.
// After an effect of the turn landed, no failure line tells the person to resend (the third read: by the error class
// and the effects check, never by the line's text): the landed step replaces each class's own step.
inline constexpr char kLandedStep[] =
    " Some of it was done before it stopped: ask \"what changed?\" before you send it again.";
namespace person_lines {
// What happened, then its step or (`landed`) the landed step, then the reference.
__attribute__((noinline)) inline std::string stepped(const char* what, const char* step, const std::string& who,
                                                     bool landed, const char* ref, int status = 0) {
  return fillLine(what, who) + (landed ? kLandedStep : placed(step)) + supportRef(ref, status);
}
inline std::string unreachable(const std::string& who, bool landed = false) {
  return landed ? stepped("Couldn't reach @. Check the device's Wi-Fi.", "", who, true, "A01")
                : stepped("Couldn't reach @.", " Check the device's Wi-Fi, then send your message again.", who, false,
                          "A01");
}
inline std::string timedOut(const std::string& who, bool landed = false) {
  return stepped("No answer came from @ in time.", " Send your message again.", who, landed, "A02");
}
inline std::string serverError(const std::string& who, int status, bool landed = false) {
  return stepped("There's a problem at @ right now.", " Try again in a minute.", who, landed, "A03", status);
}
inline std::string busy(const std::string& who, int status, bool landed = false) {
  return stepped("Couldn't answer: @ is busy right now.", " Try again in a minute.", who, landed, "A04", status);
}
// The request was refused for its size after the device made room: the stored history or one message (the device
// does not tell which here), so the shorter message first and /clear only as the last way.
inline std::string tooLarge(bool landed = false) {
  return stepped("Couldn't answer: that was too much to send at once.",
                 " Try a shorter message or a smaller file. If it keeps happening, /clear starts a new conversation (the "
                 "assistant forgets this one).",
                 std::string(), landed, "A05");
}
// The one composition of a refusal's line: `prefix` ("" starts the clause in capitals), the clause and its step,
// `tail`, the service's own words where the cause is not known, the reference. The exchange line, the stand-in and
// the park notice share it.
__attribute__((noinline)) inline std::string clauseLine(const char* prefix, const std::string& who,
                                                        nimbus::orch::RefusalWords w, int status, const ServiceWords& said,
                                                        const char* tail) {
  std::string s = fillLine(refusalClauseWords(w), who);
  if (!*prefix && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 'a' + 'A');
  return prefix + s + tail + (causeUnknown(w) ? serviceSaid(said) : std::string()) + supportRef(refusalRef(w), status);
}
inline std::string refused(const std::string& who, nimbus::orch::RefusalWords w, int status,
                           const ServiceWords& said = std::string()) {
  return clauseLine(person_words::kCouldntAnswer, who, w, status, said, "");
}
inline std::string cut() { return "That answer was cut short. Reply \"continue\" for the rest."; }
inline std::string unreadable(bool landed = false) {
  return stepped("Something went wrong with the answer.", " Send your message again.", std::string(), landed, "A07");
}
// Lane E2-BIG1: longer than the device can take. The same message would bring the same answer: the step is a smaller one.
// Nobody can read there what a connected service did, so the line says that it may have (review B6).
inline std::string tooLong(bool landed = false) {
  return stepped("That answer was too long for the device, so none of it was kept. Anything a connected service was asked to do may "
                 "already be done.",
                 " Ask for less at once, such as one page or one section.", std::string(), landed, "A16");
}
inline std::string blocked(bool landed = false) {
  return std::string("A safety check stopped that answer.") + (landed ? kLandedStep : " Try asking another way.");
}
// The router's credit clamp after an effect landed: what happened and the step, with no "shorter message" resend.
inline std::string clampLanded(int status) {
  return std::string(placed("Couldn't answer: your Cumulo credit is too low for this request. Add credits on the Cumulo "
                            "website.")) +
         kLandedStep + supportRef("A12", status);
}
// A refusal with no known cause: the device's settings may be the cause, so the step is one that can help.
inline std::string other(const std::string& who, int status, const ServiceWords& said = std::string(),
                         bool landed = false) {
  return fillLine("Couldn't get an answer from @.", who) +
         (landed ? kLandedStep : fillLine(" Send your message again. If it keeps happening, check the AI model#.", who)) +
         serviceSaid(said) + supportRef("A08", status);
}
// A chat that is not the owner's (a member, a group): a refusal's line with no service words and no owner-only step
// (the third read; the stored form is unchanged).
inline constexpr char kMemberRefusedWords[] =
    "Couldn't answer: @ isn't accepting this device's requests right now. Please let the person who set up this device "
    "know.";
// E2-SML2: one reference for every refusal, and no HTTP status: "A11-402" named the owner's credit. The cause is in his
// log and under Health.
inline std::string memberRefused(const std::string& who) { return fillLine(kMemberRefusedWords, who, "A08"); }
inline std::string memberOther(const std::string& who, bool landed = false) {
  return stepped("Couldn't get an answer from @.", " Send your message again.", who, landed, "A08");
}
inline std::string modelGone(const std::string& who) {
  return fillLine("Couldn't answer: the AI model picked on this device is no longer offered by @. Pick another#.", who,
                  "A10");
}
// A held head's stand-in, or a fail-over for a refused key or credit: the cause, its step, that a backup answers.
inline std::string standIn(const std::string& who, nimbus::orch::RefusalWords w, int status,
                           const ServiceWords& said = std::string()) {
  return clauseLine("", who, w, status, said, person_words::kBackupMeanwhile);
}
}  // namespace person_lines

// Lane E2-FBK1: the answer is a backup's whose request held `got` of the `all` photos of the message. A member is told no
// more of the backup than in every other line.
inline std::string missedPhotosLine(size_t got, size_t all, bool member) {
  std::string s = member ? "Heads-up: this answer was written " : "Heads-up: a backup answered ";
  if (got) s += "with only " + std::to_string(got) + " of your " + std::to_string(all) + " photos.";
  else s += all == 1 ? "without seeing your photo." : "without seeing your photos.";
  return s + (member ? " Ask again later." : " Ask again when the main AI service is back.");
}

// The device's memory ended the turn; after an effect landed, the heads-up carries the step (landedNoteLine).
inline std::string noMemoryLine() {
  return placed("The device was overloaded and stopped. Send your message again. (ref M01)");
}
inline std::string noMemoryLandedLine() { return placed("The device was overloaded and stopped. (ref M01)"); }
// A part of the turn over the stored line's limit: the reply text (the rest can follow), or a step's arguments or
// thinking (the device's own limit: asking again the same way stops the same way).
inline std::string tooLongLine(bool replyText) {
  return replyText ? placed("That answer got too long for the device to keep, so it stopped partway. Reply \"continue\" for "
                            "the rest. (ref M02)")
                   : placed("That step was too big for the device to keep, so it stopped. Ask for it in smaller parts. (ref "
                            "M02)");
}
inline std::string messageTooLongLine() { return "That message is too long. Send it in parts."; }
inline std::string tooManyPartsLine() { return "Too many parts at once. Send them in smaller groups."; }
// Items storage gave up this turn: the memory card's one step (the card notices' words, lane E2-COPYC).
inline std::string storageLostLine() {
  return nimbus::orch::placed("Couldn't save your last few messages, so the assistant may forget them. If this keeps "
                              "happening, unplug the power and battery for ten seconds, then plug it back in. (ref S01)");
}
// A guard stopped the turn: "Stopped partway (this is a big job). Reply "continue" for the rest." (`why`:
// guardTripWords, the one mapping).
inline std::string limitStopLine(const char* why) {
  return std::string(texts::device_notes::kLimitStopped) + why + texts::device_notes::kLimitStoppedEnd +
         person_words::kContinueRest;
}
// The truth check's lines: a flagged reply with nothing landed, one with an effect landed, and a turn the device's
// memory stopped after an effect landed.
// Lane E2-SRCH4: the check knows only that nothing was saved this turn (it also fires on a reply that claims no save),
// so the line says that and the one step that keeps it.
inline std::string nothingSavedLine() {
  return "Heads-up: nothing was saved this turn. To keep it, ask the assistant to save it.";
}
inline std::string mayOverstateLine() {
  return "Heads-up: the reply above may say more than was done. Ask \"what changed?\" to check.";
}
inline std::string landedNoteLine() {
  return "Heads-up: some of it was done before it stopped. Ask \"what changed?\" before you send it again.";
}

// ---- progress on a long turn (owner ruling 82 item 6) ------------------------------------
// A long turn says that it is still working and on what. The progress line is its own class
// of harness-written message, apart from the closed list of kAllStatusLines: it goes out
// while the turn runs, through the binding's ProgressDeps (never Channel::send, never
// deliverTurn), is edited in place where the channel can edit, is never stored as a
// transcript item (no a or d item; the d item holds the reply's ids only), never counts as
// the answer and never counts against "at most one device-written message after a turn".
// The test_delivery_bytes exemption table names it ("progress"). It never shortens a turn's
// work or its answer: it only reports.
//
// Timings (DECISION, ruling 82): the first line after kProgressFirstMs with no visible update
// (the turn's start counts as one); then, where the channel edits, the same message is edited
// at most every kProgressEditMs when what the turn does has changed; where it cannot edit, a
// new line at most every kProgressNewLineMs and at most kProgressMaxLines a turn. At the
// turn's end an editable line gets its final form; nothing new is sent then.
// Lane E2-PAR1 (parity audit surfaces-progress-line): one line a turn, as the released engine
// sends (PRD section 9 bounds the spacing, no ruling chose three); the line names no tool (a
// person never reads a machine name); and only a turn a person started shows a line: the
// binding holds the reporter quiet on a wake-up's, reminder's or report's turn.
// The owner's copy pass (15 Dec 2026, lane E2-COPYA): the line says that the assistant is on it, never a step count or
// a tool, and from two minutes on how long so far in whole minutes: "Still working on it (3 min so far)...". A soft
// guard and the summary each say so in words; a wait on the AI service reads as the ordinary line. At the end an editable line reads "Done."
// (a reply went out) or "Stopped.".
// The words live here, not in plain/texts.h: the line is never a transcript item and no model reads it.
namespace progress_words {
inline constexpr char kWorking[] = "Still working on it";
inline constexpr char kSoFarOpen[] = " (";
inline constexpr char kSoFarClose[] = " min so far)";
inline constexpr char kMore[] = "...";
inline constexpr char kLonger[] = ". This one is taking longer than usual...";
inline constexpr char kSummary[] = "One moment, catching up on the earlier conversation first...";
inline constexpr char kDone[] = "Done.";
inline constexpr char kStopped[] = "Stopped.";   // the turn ended with no reply (a failure, a stop, a park)
}  // namespace progress_words
inline constexpr uint32_t kProgressMinutesFromMs = 120000;   // whole minutes shown from here on
inline constexpr uint32_t kProgressFirstMs = 20000;
inline constexpr uint32_t kProgressEditMs = 10000;
inline constexpr uint32_t kProgressNewLineMs = 60000;
inline constexpr uint8_t kProgressMaxLines = 1;

// What the turn is doing when a progress event fires.
enum class ProgressKind : uint8_t {
  ToolRound = 0,      // a tool ran (detail: the tool's name)
  ProviderWait = 1,   // a request to the provider is about to leave, or a retry waits (detail: "")
  SoftGuard = 2,      // a soft guard was reached while the turn still progresses (detail: its slug)
  Summary = 3,        // the turn waits for the summary of the earlier conversation (lane RB-C3)
};

struct ProgressEvent {
  ProgressKind kind = ProgressKind::ToolRound;
  uint32_t nowMs = 0;        // the platform's monotonic clock
  std::string detail;
  bool person = true;        // a turn a person started (the binding sets it): only those show typing (E2-PAR1)
};

// How a binding sends and edits a progress line. `send` gives back the message id an `edit`
// needs; an empty `edit` (or a send that gives no id) means the channel cannot edit. A send that
// returns false with the id kProgressNotSent is one the channel did not take (it never left the
// device, or Telegram answered 429): only that one gets one more try in the same turn, no sooner
// than kProgressEditMs after the first (E2-PROG1). kProgressMaxTries sends a turn in all: a send
// that does not leave can block for its connect tries, and a turn never waits on more than two.
inline constexpr int64_t kProgressNotSent = -1;
inline constexpr uint8_t kProgressMaxTries = 2;
struct ProgressDeps {
  std::function<bool(const std::string& chatId, const std::string& text, int64_t& msgId)> send;
  std::function<bool(const std::string& chatId, int64_t msgId, const std::string& text)> edit;
};

class ProgressReporter {
 public:
  explicit ProgressReporter(ProgressDeps deps) : deps_(std::move(deps)) {}
  // A new turn: nothing shown yet; `startedMs` is its start (the first visible update). A numbered open of
  // the turn already open in the same chat (unnumbered so far, or the same number) only takes the number and keeps
  // what was sent (E2-PROG1); an unnumbered open always starts a turn.
  void open(const TurnCtx& turn, uint32_t startedMs);
  // Quiet: nothing is sent or edited until it is lifted (a turn no person started). Open keeps it.
  void quiet(bool q) { quiet_ = q; }
  // One event of the open turn: sends or edits the line when due. True when something went out.
  // A send or edit that fails or throws std::bad_alloc is dropped: progress never ends a turn. A send attempt is the
  // turn's line whatever it returns (E2-PROG1): a refused or lost send is never tried again in the same turn; one
  // the channel did not take (kProgressNotSent, or a throw) gets one more try, no sooner than kProgressEditMs.
  bool tick(const ProgressEvent& e);
  // The turn ended at `nowMs`: an editable line gets its final form, "Done." when a reply went out, else "Stopped."
  // (a failure, a stop or a park says why in its own line). Nothing new is sent.
  void close(uint32_t nowMs, bool answered = true);
  uint16_t lines() const { return lines_; }   // messages sent this turn
  uint16_t edits() const { return edits_; }   // edits this turn
  bool isOpen() const { return open_; }
  uint32_t turn() const { return turn_; }
  // The owner's line for an event at `elapsedMs` into the turn (the step count stays in the reporter).
  static std::string text(const ProgressEvent& e, uint32_t elapsedMs);
  static std::string finalText(bool answered = true);

 private:
  bool due(const ProgressEvent& e) const;   // whether the event sends or edits the line now
  bool show(const std::string& line, uint32_t nowMs);
  ProgressDeps deps_;
  std::string chatId_;
  uint32_t turn_ = 0, startedMs_ = 0, lastVisibleMs_ = 0;
  int64_t msgId_ = 0;
  uint32_t triedMs_ = 0;   // the last send tried (E2-PROG1)
  uint8_t tries_ = 0;      // sends tried this turn, at most kProgressMaxTries (E2-PROG1)
  bool open_ = false, haveMsg_ = false, quiet_ = false, tried_ = false;
  uint16_t lines_ = 0, edits_ = 0, steps_ = 0;
  std::string last_;
};

// Ticks `r` from the seams the engine already calls: afterResult (a tool round; a new turn
// number opens the turn) and afterDeliver (close), both in the Observer slot. The provider wait
// and a soft guard are the engine's to tick at its round boundary (see PR_BODY). Err::Busy
// when the Observer slot of either seam is taken.
Status installProgress(PlainHooks& hooks, ProgressReporter& r, std::function<uint32_t()> nowMs);

}  // namespace plain
}  // namespace agent
