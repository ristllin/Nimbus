// The plain engine (plain/engine.h): the simplest agent loop with durability around it.
// Lane RB-E1a; RB-E1b is the second and last holder (guards scaled to the head,
// suppression, deferred effects).
#include "nimbus/harness/plain/engine.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>

#include "nimbus/harness/channel.h"
#include "nimbus/harness/jobs.h"   // fenceOutsideContent (lane E2-MCT1)
#include "nimbus/harness/log.h"
#include "nimbus/harness/plain/compact.h"   // recheckAsk: the account check (E2-PARK1)
#include "nimbus/harness/plain/connector_watch.h"   // the connectors left out for now (lane E2-CON1)
#include "nimbus/harness/plain/exchange.h"
#include "nimbus/harness/plain/photo_caps.h"   // photoHomeOfHead (E2-PHO4)
#include "nimbus/harness/plain/route.h"     // dropped::: the cache-relevant parts of a request (E2-DRM1)
#include "nimbus/harness/plain/prefix.h"   // the frozen system part (lane E2-CACHE)
#include "nimbus/harness/plain/rails.h"   // the item taint rule (RB-RL)
#include "nimbus/harness/plain/texts.h"
#include "nimbus/harness/plain/truth.h"   // doneLine (E2-FBK1)
#include "nimbus/harness/platform.h"
#include "nimbus/net/tg_settle.h"     // withoutCrossedNote: the turn-open recall looks for what was sent
#include "nimbus/orch/mcp_client.h"   // serverOf (E2-REP2)
#include "nimbus/harness/plain/head_gate.h"   // limitTurnLine (E2-CFIX3)
#include "nimbus/orch/provider_park.h"   // parkKeyFingerprint: a fallback head's refusal (E2-REP1)
#include "nimbus/orch/path_rules.h"   // storePathFor: an own path as the store lists it (E2-FIX8)
#include "nimbus/orch/psram_alloc.h"   // WorkingVector: the argument walks keep their list off the stack
#include "nimbus/orch/tool_groups.h"
#include "nimbus/orch/tool_registry.h"
#include "nimbus/orch/tx/arena.h"
#include "nimbus/orch/tx/budget.h"
#include "nimbus/orch/tx/log.h"
#include "nimbus/orch/tx/rules.h"
#include "nimbus/orch/tx/search.h"   // the turn-open recall (E2-Z6 G09)
#include "nimbus/orch/lexical.h"     // lexParse: the recall's counted words (engine 1's earlierQuery's)
#include "nimbus/orch/model_catalog.h"   // isoDate: a recalled line's day
#include "providers/image_parts.h"

namespace agent {
namespace plain {

namespace tx = nimbus::orch::tx;
namespace orch = nimbus::orch;

// The chat between turns: what the log and the arena do not say by themselves.
struct PlainEngine::ChatState {
  tx::HeadState head;
  std::vector<tx::DigestEntry> live;   // the digests in force (loaded at boot)
  tx::RecentFilesBlock recent;
  uint64_t nextQ = 1;                  // the next item's q (also given to items not stored)
  uint64_t lastClosedQ = 0;            // the last item of the last closed turn (its e item)
  uint64_t lastRunQ = 0;               // the same for the turns with an answered request: what came after it none carried yet
  // Overflow ladder rung 1's line, kept from turn to turn (lane E2-FIX9): the closed bulk at or below it renders as
  // stubs until a compaction stores (or a restart), so the turns after it share one cached prefix; it moves only
  // when a request is over its cap again, and then down to kLadderLowPercent of the cap.
  uint64_t ladderLine = 0;
  uint32_t lastTurn = 0;
  std::unique_ptr<LastTurn> last;      // the last closed turn, for the turn inspector (lane E2-P-SURF)
  bool booted = false;
  bool afterRestart = true;            // the first turn after boot opens cold
  LastRequest lastRequest[2];             // E2-UNA1: what the conversation's last request was billed for: at its own head, and at
                                          // one a round moved to (a backup's answer says nothing of the own head's cache)
  bool idsRestored = false;               // E2-PHO1: head.json's kept photo ids are back in the table (once a boot)
  uint64_t copiesThru = UINT64_MAX;       // E2-FIX610: HeadState::thru when the photos it took lost their copies (endLeftCopies)
  providers::imageparts::WantedCopies want;   // E2-PHO3: the last turn's photos whose copies are made after its reply
  // E2-PHO1: after a size refusal the photos caused (the resend with them shed was answered with the history untouched),
  // the earlier photos' stored bytes on that head ("host/model"), until a restart or a larger photo request is answered.
  std::string sizeBoundHead;
  uint32_t sizeBoundBytes = 0;
  bool storageEpisode = false;         // storage refused an item and has stored none since
  bool noteDue = false;                // a stored gap note is still owed for the last episode
  bool noteShown = false;              // the model has seen the note in this episode (RAM at least)
  uint32_t lostAtEpisode = 0;          // TxLog::lostCount() when the episode began (lane E2-BFIX1)
  uint64_t droppedThru = 0;            // the newest q given up from RAM (the restart fill, a full arena)
  // A full arena (ruling 60): the oldest closed turns left RAM (storage keeps them). The
  // omission line names them until a digest covers them.
  uint32_t droppedTurns = 0;
  uint64_t droppedFirstAt = 0, droppedLastAt = 0;   // the first item of the first and last dropped turn
  // The memory line, built at boot: on a refused allocation it goes out with no allocation. The person's words
  // (memoryLine; memoryLandedLine after an effect landed, with no "send again") and the stored form (memoryStored,
  // texts.h kNoMemory, as before the owner's copy pass).
  std::string memoryLine, memoryLandedLine, memoryStored;
  // The stored conversation could not be loaded (lane E2-STORE, finding S5): open() answered Io
  // on a device with a card fitted. The chat runs from RAM, the log stays closed, and reopen()
  // stores the RAM items after the stored conversation once the card answers. mergedThru is
  // the newest RAM q already appended; qShift and turnShift move RAM numbers past the stored
  // ones (set at the first append, kept across retries so a partial merge resumes in order).
  bool unloaded = false;
  // The frozen system part (lane E2-CACHE, EngineDeps::stablePrefix): what the requests send and what
  // was last seen of its parts; its record beside the transcript. prefixStore: Untried (not read yet),
  // Known (read, or listed as absent: it may be written), Unread (the card did not answer: never
  // written over, read again at the next turn open). prefixDirty: RAM is ahead of the record.
  FrozenPrefix prefix;
  enum class PrefixStore : uint8_t { Untried = 0, Known = 1, Unread = 2 } prefixStore = PrefixStore::Untried;
  bool prefixDirty = false;
  bool shiftSet = false;
  uint64_t mergedThru = 0;
  uint64_t qShift = 0;
  uint32_t turnShift = 0;
};

namespace {

uint32_t fnv1a(uint32_t h, const std::string& s) {
  for (unsigned char ch : s) h = (h ^ ch) * 16777619u;
  return h;
}

// A photo part as a candidate, `since` person turns after it arrived (each ref once).
void photoCandidate(tx::PhotoFacts& f, const tx::Part& p, uint32_t since) {
  if (p.kind != tx::PartKind::Image || std::find(f.candidates.begin(), f.candidates.end(), p.ref) != f.candidates.end())
    return;
  f.candidates.push_back(p.ref);
  f.ownerTurnsSince.push_back(since);
  f.bytes.push_back(p.bytes);
}

// The photos of the person messages the conversation still shows (resident, after the newest summary `thru`), newest
// message first, as candidates; those of turn `own` are its arrival's. False: an item could not be read now (an allocation
// refused), so the older ones were not seen.
bool shownPhotos(const tx::TxArena& arena, uint64_t thru, uint32_t own, tx::PhotoFacts& f) {
  tx::Item it;
  for (size_t i = arena.count(); i-- > 0;) {
    tx::ArenaEntry e;
    if (!arena.header(i, e).ok()) continue;
    const bool digest = e.kind == tx::ItemKind::Digest;
    if (!digest && e.kind != tx::ItemKind::User) continue;
    if (!digest && e.q <= thru) break;   // a digest covers it and everything before it
    if (!arena.get(i, it).ok()) return false;
    if (digest) thru = std::max(thru, it.thru);
    else
      for (const tx::Part& p : it.parts) photoCandidate(f, p, e.turn == own ? 0 : 1);
  }
  return true;
}

// E2-P-PHOTO: a photo a provider refused takes no place in view.
void dropRefused(tx::PhotoFacts& f, const std::vector<std::string>& no) {
  for (size_t i = f.candidates.size(); i-- > 0;)
    if (std::find(no.begin(), no.end(), f.candidates[i]) != no.end()) {
      f.candidates.erase(f.candidates.begin() + (long)i);
      f.ownerTurnsSince.erase(f.ownerTurnsSince.begin() + (long)i);
      f.bytes.erase(f.bytes.begin() + (long)i);
    }
}

// E2-PHO3: no copy is wanted any more, until the next turn notes its photos.
__attribute__((noinline)) void dropWanted(PlainEngine::ChatState& c) {
  c.want.refs.clear();
  c.want.next = 0;
}

// Lane E2-FIX610 (the owner's rule): a photo's copy at the provider lives until the photo leaves the conversation. Once a
// summary is stored (HeadState::thru moved, never before), the copies of the photos it took are deleted; what stays is
// every photo a later request may still show as an image, read from the items as photosAtOpen reads them (a photo past the
// window of 20 or 30 stays too: it comes back when a newer one is refused, or when a view asks for it). On any head, and
// of every home: the ids are in the table whatever model answers now. After a restart the first turn looks once more, so a
// summary whose deletions a restart lost is made good. Nothing is decided while stored messages are not resident, or one
// cannot be read: asked again later.
void endLeftCopies(const EngineDeps& d, PlainEngine::ChatState& c) {
  if (c.unloaded || c.copiesThru == c.head.thru || c.droppedThru > c.head.thru) return;
  try {
    tx::PhotoFacts f;
    if (!shownPhotos(*d.arena, c.head.thru, 0, f)) return;
    dropRefused(f, c.head.refusedPhotos);
    const int n = providers::imageparts::keepOnlyRefs(d.chatKey, f.candidates);
    std::vector<std::string>& want = c.want.refs;
    for (size_t i = want.size(); i-- > 0;)
      if (std::find(f.candidates.begin(), f.candidates.end(), want[i]) == f.candidates.end()) want.erase(want.begin() + (long)i);
    c.want.next = 0;   // those looked at are passed over again
    c.copiesThru = c.head.thru;
    if (n) agent::hlog::logf("plain(%s): %d photo copies left the conversation: deleted at the provider", d.chatKey.c_str(), n);
  } catch (const std::bad_alloc&) {   // asked again at the next step
  }
}

// head.json names the chat's copies as the table has them now.
void recordCopies(const EngineDeps& d, PlainEngine::ChatState& c) {
  const uint64_t epoch = d.platform->nowEpoch ? d.platform->nowEpoch() : 0;
  if (c.idsRestored && epoch) c.head.keptIds = providers::imageparts::keptIdsRecord(d.chatKey, d.platform->nowMs(), epoch);
  if (d.log->isOpen()) (void)d.log->writeHead(c.head);   // a cache: Io loses nothing
}

// The model the provider named last (E2-P-SURF); an answer that names none keeps the one before.
void keepServed(std::string& kept, const std::string& named) {
  if (!named.empty()) kept = named;
}

// One turn's state. It lives on the heap so runTurn's frame stays small.
struct Turn {
  TurnCtx ctx;
  std::string outsideBy;               // what TurnCtx::outsideBy points to
  TurnSetup setup;
  SystemBlocks system;
  std::vector<ToolSpec> tools;
  const WireCodec* wire = nullptr;
  uint32_t bodyCap = 0;                // the head's body cap (budget()); 0 only before it runs
  bool floorHead = false;              // a floor head by its class, whatever its body cap (lane E2-CURE: a routed head)
  nimbus::orch::Principal reader;      // the caller as this turn's tools see it: with the head's page size (dispatchOne)
  LostTokens lost;                     // TurnOutcome::lost
  uint32_t messageCap = tx::kInlineMessageCap;   // text kept inline (tx::HeadBudget::messageCap)
  uint32_t bulkWholeCap = tx::kBulkWholeMax;     // tier 2 whole in its own turn (tx::HeadBudget::bulkWholeCap)
  GuardLimits limits;
  GuardProgress progress;              // progressing or a loop (ruling 84 item 2; lane RB-X3)
  LadderState ladder;
  uint64_t untold = 0;                 // TurnInput::untold (E2-RPT2, review W7): this note and what is behind it stay in the request
  RenderInput render;
  // E2-Z35 (ruling 138 item 3): the turn's view placements, and what the last render attached (committed when
  // its request is answered). They live with the turn: a new turn, a retried attempt and a report turn start at 0.
  TurnPhotos photos;
  PlanPhotos plan;
  bool openPhotos = false;   // E2-Z35: the turn opened with photos in view (its e item then carries "sent")
  std::vector<std::string> unseen;   // E2-FBK1: the photos in view of a turn whose own head takes none, for a backup that does
  bool longCache = false;    // E2-CCH1: the stable marks keep 1 hour (TurnSetup::longCache, read at the open)
  uint32_t cacheLife = kCacheShortS;   // E2-PHO2: how long the provider keeps what this head cached (cacheLifeS), seconds
  FirstRequest first;        // E2-DRM1: the turn's first clean request
  ExchangeResult ex;
  int16_t tz = 0;
  uint32_t startMs = 0;
  uint16_t rounds = 0;                 // answered requests
  bool answeredBefore = false;         // the run before a restart had one (lane E2-SML4: a stored result says so)
  uint16_t toolRounds = 0;             // rounds whose calls ran (the round guard counts these)
  uint16_t cutRound = 0;               // E2-MCT1: `rounds` when a cut answer was gone on from (goOn), once a turn; 0: none
  size_t ranShown = 0;                 // E2-MCT1: the bytes of provider-run connector results this turn's requests show
  std::vector<uint64_t> roundStart;    // the first q of each answered round (ladder rung 2)
  size_t roundBytes = 0;               // what the newest round's calls brought so far (lane E2-CURE: dispatchOne)
  bool lastRound = false;              // a guard tripped: this request goes with tool choice none
  bool photoRefusalResent = false;     // the round was re-sent once without photos a provider refused
  bool inlineOnly = false;             // E2-PHO1: a fall-back head took over, or the home takes no uploads: the inline budget
  int8_t home = -1;                    // E2-PHO2: where the head's photo copies live (providers::photoHomeOf, at the open)
  // E2-PHO1: the photos the behavior check sent as their line (a 400, 413 or 422 on a request with photos): for this
  // turn only; persisted as refused only those new to the head, and only when that resend was answered.
  std::vector<std::string> photosDemoted;
  std::vector<std::string> photosNew;
  std::vector<std::string> suspectIds;   // E2-PHO2: the ids a 404 named on a head whose model was gone (lostIds)
  std::string refusedHead;               // the head ("host/model") whose refusal demoted them
  std::vector<std::string> photosOverLimit;   // the photo rung's: their line says over the model limit (this turn)
  bool sizeShed = false;                 // a size refusal shed every photo already this turn
  uint32_t openPhotoBytes = 0;           // the stored bytes of the photos in view at the open
  uint32_t newestEarlierBytes = 0;       // of them, the newest earlier photo's (the size bound's floor)
  uint32_t pendingBound = 0;             // the size bound a size refusal proposes, set if its resend proves the photos
  uint16_t historyClimbs = 0, historyAtShed = 0;   // history rungs and compactions this turn (at the shed)
  std::vector<std::string> refusedNow;   // the chat's refused photos and the demoted ones, while any is demoted
  std::vector<std::string> arrivals;     // the open turn's own photos (its message's image parts)
  std::vector<std::string> own;          // E2-FBK1: of its message, after a restart too: ownPhotos
  std::vector<std::string> headSaw;      // E2-FBK1: what the requests carried that the head answering now has answered
  bool brought = false;                  // E2-FBK1: bringsPhotos of the same message
  bool held = false;                   // beforeDeliver held the reply once
  std::string heldText;                // the held reply: delivered if the extra round fails
  std::string interim;                 // text the model wrote beside its calls this turn (RB-H81)
  std::vector<uint64_t> callQ;         // the q of each call of the round being run (pairing)
  uint64_t curCallQ = 0;               // the q of the call whose result is being stored
  bool storeFailed = false;            // the arena refused an item: the turn ends
  uint32_t reportsRefused = 0;         // TurnOutcome::reportsRefused (E2-RPT2)
  uint32_t lostAtOpen = 0;             // TxLog::lostCount() at the open (E2-BFIX1: an item given up this turn)
  bool storageLineDue = false;
  bool fileSetChanged = false;
  bool sawOutside = false;
  std::vector<std::string> connectorFrom;   // lane E2-C2: providers whose connector answers this turn holds
  bool sawMeta = false;
  bool longArgs = false;               // a call kept a long argument whole: its stub shows from the close
  // Lane E2-FIX6: what this turn's own calls did, for the frozen system part (seeOwnChanges). notStored:
  // an item of this turn did not reach the card (its own changes are not taken as held by the
  // conversation). ownTexts: the successful, stored results (short ones: a note's stored line);
  // ownPaths: the paths their calls named; ownFromQ: the turn's first item.
  bool notStored = false;
  std::vector<std::string> ownTexts;
  std::vector<std::string> ownPaths;
  bool callRan = false;                // the call being stored ran here (a hook's answer never ran it: not own)
  // Lane E2-FIX10: the paths the device stored for the message that opens this turn (TurnInput::stored),
  // kept only once that message is stored; taken as the turn's own at the open, once.
  std::vector<std::string> inbound;
  bool inboundSeen = false;
  bool inboundMoved = false;           // the open moved the seen list: undone at the close if an item was refused
  std::string inboundSeenBefore;       // the seen list before that move
  uint64_t inboundOwnFromBefore = 0;
  uint8_t compactAsks = 0;             // compaction first, asked once a turn per urgency (lane RB-C3)
  uint32_t sizeTokens = 0;             // the size guard's input: request sizes summed, cache included
  DeferredEffects deferred;            // effects to run after the turn (TurnOutcome::deferred)
  GuardTrip trip = GuardTrip::None;
  bool reply = false;                  // replyText is the model's reply
  bool answered = false;               // a final answer came back (possibly empty)
  bool emptyRefusal = false;           // that answer was an empty refusal
  // The final answer's text, moved out of the exchange before anything is stored: the reply
  // is never copied on its way to the owner (ruling 59 item 1).
  std::string answer;
  const std::string* replyText = nullptr;   // what goes out: answer, else the held reply
  DeliverOutcome out;                  // delivery progress, recorded at each send
  bool deliverDone = false;            // delivery finished
  // Lane E2-LAT2: the reply's check (Seam::AfterReply), run once the reply is out: what it is asked about.
  bool checkDue = false, checkCut = false;
  const std::string* checked = nullptr;
  uint64_t checkBelow = 0;             // the turn's next q when that reply was made (DeliverCtx::belowQ)
  bool textTried = false;              // the reply had its delivery, whatever came of it
  bool storageGone = false;            // storage gave an item of this turn up before the reply went out
  Status dStatus;                      // storing the d item
  bool dAttempted = false;             // the d item was tried (never twice)
  bool afterRan = false;               // afterDeliver ran (once, whatever the d item did)
  bool endStored = false;              // the e item is stored
  bool endAttempted = false;           // the e item was tried (never twice)
  uint64_t firstQ = 0;                 // the open turn's first own item (a full arena never drops it)
  Err storeErr = Err::None;            // why the arena refused an item (storeFailed)
  const char* storeWhere = "";
  tx::ItemKind refusedKind = tx::ItemKind::User;
  StatusLine status = StatusLine::None;
  std::string statusText;
  std::string statusStored;            // statusText as it may be kept (no provider words); empty: the same
  std::string truthNote, truthNoteStored;   // E2-Z51: the truth note once joined under a reason line (sent, stored)
  std::string truthNoteKept;                // E2-FIX610: and without a service's words, when a fail-over line before it quotes some
  // Lane E2-FIX610, what the conversation keeps (DeliverInput): the line without the service's own words when it quotes
  // them (empty: it quotes none, kept as it went); whether it quotes a result from outside.
  std::string statusKept;
  bool statusOutside = false;
  const std::string* statusRef = nullptr;   // the line that goes out: statusText or a kept line
  const std::string* storedRef = nullptr;   // a kept line's stored form (the memory line's), when statusRef is kept
  // The line as it may be stored or reach a model (TurnOutcome::statusStored); statusRef set.
  const std::string& storedLine() const {
    if (statusRef != &statusText) return storedRef ? *storedRef : *statusRef;
    return statusStored.empty() ? *statusRef : statusStored;
  }
  bool parkHost = false, failOver = false;
  bool localMemory = false;   // E2-M1: a request of the turn failed for the device's own memory
  bool modelUnusable = false;          // the provider does not know the model (E2-R8a: the store marks it)
  std::string unusableProvider, unusableModel;   // which head did not know it (review R2)
  // Lane E2-P-FO: rounds moved to another head, the heads tried (slot/model), the answering head's slot
  // (set at the first switch), the person's line per switch, what each head left was billed, and the
  // turn's totals when the head now answering took over (its share is the rest).
  uint8_t switches = 0;
  std::string routerPicked, routerUsed;   // E2-Z6 G30: the router ladder's pick and the selector it moved to
  size_t routerLineAt = 0, routerStoredAt = 0;   // E2-Z13: where the ladder's notice starts in the switch lines
  bool routerMovesPick = false;
  std::vector<std::string> tried;
  // Lane E2-FBK1: moves to another service (not the router ladder's), how long the turn waited for heads that gave nothing,
  // what each of them ended with, and that no other was left to ask (or none was asked for the time: late).
  uint8_t moves = 0;
  uint32_t waitedMs = 0;
  std::vector<ServiceState> misses;
  bool noneLeft = false, late = false;
  std::string slot;
  std::string switchLines;
  std::string switchStored;   // switchLines without a provider's reason (E2-CFIX1): what may be kept
  std::string switchKept;     // switchLines with each quoted reason left out (E2-FIX610), and whether any was quoted
  size_t routerKeptAt = 0;
  bool switchQuotes = false;
  bool switchShown = false;   // E2-COPYA: the switch lines reached the person (the fallback answered)
  // E2-COPYA (second read B7): the head's refusal failed over and the fallback failed too: its line never went out.
  bool parkUntold() const { return parkHost && switches && !switchShown; }
  std::vector<HeadShare> shares;
  HeadShare base;
  int parkStatus = 0;                  // the park's refusal: its status and body (E2-FIX14)
  bool parkBilling = false;            // and billing by the classifier (E2-CFIX1)
  bool parkModel = false;              // and the account check was refused too (E2-PARK1)
  bool neutralSwitch = false;          // a member's chat: the switch line names only the model (R11)
  bool memberLines = false;            // a member's chat: a refusal's member form (the copy pass's third read)
  std::string parkText;
  std::vector<TurnOutcome::FallbackRefusal> fallbackRefusals;   // E2-REP1
  std::string cause;
  tx::TurnEndFacts end;
  std::vector<tx::Item> writes;        // c, r pairs of successful effect calls (supersede rule)
  // Scratch items, reused: an Item is about 0.5 KB, too big for the task stack's frames.
  tx::Item item;                       // the item being built and stored
  tx::Item read;                       // an item decoded from the arena
  tx::StubFacts stub;
  std::string again;                   // the long arguments' way back (tx::wayBack), while tierArgs runs
  uint32_t paidPrompt = 0;             // E2-BIG1: TurnOutcome::paidPrompt (last: no other field's offset moves)
};

class TurnRun {
 public:
  TurnRun(const EngineDeps& d, PlainEngine::ChatState& c, Turn& t) : d_(d), c_(c), t_(t) {}

  // The loop. Everything around it is durability: each answer and each result is stored
  // before the next request leaves. Kept out of line: runTurn's own frame stays small.
  __attribute__((noinline)) Status run(const TurnInput& in) {
    t_.lostAtOpen = d_.log->lostCount();
    Status st = open(in);
    while (st.ok() && !t_.storeFailed) {
      if ((st = boundary()).ok()) st = ask();                              // render, post, read
      if (!st.ok() || t_.ex.err != ExchangeErr::None) break;               // failed or cut: ended
      const ParsedStep& step = t_.ex.step;
      if (step.outside) t_.sawOutside = t_.ctx.tainted = true;            // a provider-side connector answered
      if ((step.calls.empty() && !waits(step)) || t_.lastRound) {          // no call: the text is the reply
        if (!(st = finalAnswer(step)).ok() || t_.answered) break;
        continue;                                                          // held once: one more round
      }
      if (!step.text.empty()) keepInterim(step.text);                      // delivered if no reply follows
      if ((st = storeAnswer(step, false)).ok()) st = runCalls(step);       // each result stored in turn
    }
    const Status closed = close();
    return st.ok() ? closed : st;
  }

 private:
  // Lane E2-MCT1: a connector call the provider had not run when its answer ended: one more round, as after a device call.
  static bool waits(const ParsedStep& step) {
    return std::any_of(step.ran.begin(), step.ran.end(), [](const RanCall& c) { return c.notRun; });
  }
  // Lane E2-MCT1: a cut answer whose connector calls the provider ran is never asked again without them (exchange.h) and never
  // handed to another head without them (failOver). It is stored as a round and the same head goes on from what came back, with
  // the cut retry's larger limit: once a turn, and not on a guard's last round. The next cut answer goes out as it stands.
  bool goesOn() const {
    return t_.ex.err == ExchangeErr::Cut && !t_.ex.step.ran.empty() && !t_.cutRound && !t_.lastRound;
  }
  bool afterCut() const { return t_.cutRound && t_.cutRound == t_.rounds; }   // that round has no answer yet
  // `again`: the round boundary allows the request.
  __attribute__((noinline)) Status goOn(bool& again) {
    ParsedStep& step = t_.ex.step;
    t_.cutRound = ++t_.rounds;
    std::vector<MetaPart>& m = step.meta;   // thinking the cut left unfinished, or with half a text behind it
    while (!m.empty() && m.back().ranBefore == step.ran.size() && m.back().beforeCall == step.calls.size()) m.pop_back();
    if (!step.text.empty()) keepInterim(step.text);
    Status st = storeAnswer(step, false);
    if (st.ok()) st = answerCut();
    ++t_.toolRounds;
    t_.progress.endRound();
    if (!st.ok() || t_.storeFailed) return st;
    again = (st = boundary()).ok();
    return st;
  }
  // The device calls of a cut answer never run.
  Status answerCut() {
    Status st = Status::success();
    for (size_t i = 0; st.ok() && i < t_.ex.step.calls.size(); ++i) {
      t_.curCallQ = callQOf(i);
      st = answerUnrun(t_.ex.step.calls[i], texts::tool_results::kNotRunCut);
    }
    return st;
  }
  // Text the model already wrote in this turn beside its calls: when the last round answers with
  // nothing, it is the reply, never lost behind a provider line (RB-W1b's report, lane RB-H81).
  void keepInterim(const std::string& text) {
    t_.progress.noteText(text);   // new text is progress (RB-X3)
    if (!t_.interim.empty()) t_.interim += "\n\n";
    t_.interim += text;
  }

  // ---- storage --------------------------------------------------------------------------
  uint64_t epoch() const { return d_.platform->nowEpoch ? d_.platform->nowEpoch() : 0; }
  uint32_t elapsedMs() const { return d_.platform->nowMs() - t_.startMs; }
  void event(const std::string& e) { t_.end.events.push_back(e); }
  // A scratch value emptied in place: no temporary on the stack.
  template <class T>
  static T& renew(T& v) {
    v.~T();
    return *new (&v) T();
  }
  // The scratch item as a fresh item of `kind`.
  tx::Item& blank(tx::ItemKind kind) {
    renew(t_.item).kind = kind;
    return t_.item;
  }

  // Store one item: it takes the next q; an item the card refused stays in RAM and the
  // episode is named once (the model at the next round boundary, the owner at the end).
  Status put(tx::Item& it, bool* stored = nullptr) {
    it.q = c_.nextQ++;
    if (!it.turn) it.turn = t_.ctx.turn;
    it.t = epoch();
    tx::StoreState state = tx::StoreState::Stored;
    Status st = d_.log->store(it, *d_.arena, state);
    while (arenaFull(st) && (dropOldestClosed() || shedReference(it))) st = d_.log->store(it, *d_.arena, state);   // ruling 60; RB-E3
    if (!st.ok()) {
      t_.storeFailed = true;
      t_.storeErr = st.err;
      t_.storeWhere = st.where;
      t_.refusedKind = it.kind;
      return st;
    }
    const bool ok = state == tx::StoreState::Stored;
    if (stored) *stored = ok;
    if (!ok) t_.notStored = true;
    if (!ok && !c_.storageEpisode) {
      c_.storageEpisode = c_.noteDue = t_.storageLineDue = true;
      c_.noteShown = false;
      c_.lostAtEpisode = d_.log->lostCount();
      event("not-stored");
    }
    if (ok) c_.storageEpisode = false;
    heldWritten();
    return Status::success();
  }

  // Lane E2-BFIX1: the log wrote every item it held, in order, and gave none up: the episode left
  // no hole, so no gap note is owed for it.
  void heldWritten() {
    if (!d_.log->isOpen() || d_.log->heldCount()) return;
    c_.storageEpisode = false;   // storage took a line since the refusal
    // No hole: no note owed. A hole (items given up since the episode began): the "was not stored" note is owed,
    // also when the episode's note was stored before the give-up (E2-Z63 closing round).
    c_.noteDue = d_.log->lostCount() != c_.lostAtEpisode;
  }
  // The turn left an item off storage: one still held in RAM, or one given up this turn.
  bool turnUnstored() const { return d_.log->heldCount() || d_.log->lostCount() != t_.lostAtOpen || !d_.log->isOpen(); }

  // ---- E2-Z6 G09: the turn-open recall of older lines (ruling 90 item 4) -------------------------
  static constexpr size_t kRecallLines = 3, kRecallLineBytes = 320, kRecallWords = 3;
  static constexpr size_t kRecallWindowBytes = 512 * 1024;
  static constexpr uint32_t kRecallCardMs = 1500;
  // The query: the message's longest `n` counted words (every one must match, tx::search's rule).
  static std::string recallQuery(const std::vector<std::string>& words, size_t n) {
    std::vector<bool> used(words.size(), false);
    std::string q;
    for (size_t k = 0; k < n && k < words.size(); ++k) {   // the longest left, the first among equals
      size_t best = words.size();
      for (size_t i = 0; i < words.size(); ++i)
        if (!used[i] && (best == words.size() || words[i].size() > words[best].size())) best = i;
      used[best] = true;
      q += (q.empty() ? "" : " ") + words[best];
    }
    return q;
  }
  // A hit the request does not show already: a person's or the assistant's line at or below the summary's
  // thru, or an earlier-engine row; never outside content, a device line or a summary.
  bool recallable(const tx::SearchHit& h) const {
    if (h.outside) return false;
    const bool old = h.source == tx::HitSource::OldPerson || h.source == tx::HitSource::OldAssistant;
    if (!old && h.source != tx::HitSource::Person && h.source != tx::HitSource::Assistant) return false;
    if (old) return true;
    if (h.id.size() < 2 || h.id[0] != 'r') return false;
    const uint64_t q = std::strtoull(h.id.c_str() + 1, nullptr, 10);
    if (!q || q > c_.head.thru) return false;
    for (const tx::DigestEntry& d : c_.live)
      if (d.text.find(h.excerpt) != std::string::npos) return false;   // the summary has its words already
    return true;
  }
  std::string recallLine(const tx::SearchHit& h) const {
    namespace dn = texts::device_notes;
    const bool person = h.source == tx::HitSource::Person || h.source == tx::HitSource::OldPerson;
    const int64_t local = (int64_t)h.t + (int64_t)(h.hasTz ? h.tzMinutes : t_.tz) * 60;
    namespace tr = texts::tool_results;
    std::string l = "- " + (h.t ? nimbus::orch::isoDate((uint32_t)local) : std::string("?")) + " " +
                    (person ? tr::kSrcPerson : tr::kSrcAssistant) + dn::kReasonSep + h.excerpt;
    if (l.size() > kRecallLineBytes) {
      size_t n = kRecallLineBytes;
      while (n > 0 && (static_cast<unsigned char>(l[n]) & 0xC0) == 0x80) n--;
      l.resize(n);
    }
    return l;
  }
  // ---- E2-Z13 (G53 repaired): the channel's reply form as a per-turn note ---------------------------
  static const char* channelLine(const std::string& ch) {
    namespace core = texts::core;
    if (ch == "web") return core::kChannelWeb;
    if (ch == "voice") return core::kChannelVoice;
    if (ch == "console") return core::kChannelConsole;
    return core::kChannelTelegram;
  }
  // E2-Z17 (G53): the newest channel note the request still shows (below this turn), "" when none: a compaction or
  // the recent window may have taken it with the older turns.
  std::string channelNoteInView() const {
    for (size_t i = d_.arena->count(); i-- > 0;) {
      tx::ArenaEntry e;
      if (!d_.arena->header(i, e).ok() || e.kind != tx::ItemKind::DeviceNote || e.q >= t_.firstQ) continue;
      tx::Item it;
      if (!d_.arena->get(i, it).ok()) continue;
      for (const char* ch : {"web", "voice", "console", "tg"})
        if (it.x == channelLine(ch)) return it.x;
    }
    return std::string();
  }
  // A person's message carries its channel's form, stored after it, whenever the request does not already show
  // that form: the first message of a web, hold-to-talk or console chat, a switch of channel, and again after
  // the note left the request. Telegram is what the fixed core says, so it is noted only after another channel's.
  void channelNote(const TurnInput& in) {
    if (t_.ctx.trigger != Trigger::Owner && t_.ctx.trigger != Trigger::Console) return;
    const std::string now = in.ch.empty() ? std::string("tg") : in.ch;
    const std::string want = channelLine(now), seen = channelNoteInView();
    if (seen == want) return;
    if (want == texts::core::kChannelTelegram && seen.empty()) return;
    event("channel:" + now);
    (void)note(want, tx::NoteClass::Notice);
  }

  // E2-OWN1 (B2c): the device's facts for this chat since its last turn, stored as Notice notes after the message.
  // E2-NTC1: an owed notice's note carries its row (h.m); the log counts it delivered once storage holds it.
  void deviceFacts(const TurnInput& in) {
    for (size_t i = 0; i < in.notes.size(); ++i) {
      tx::Item& h = blank(tx::ItemKind::DeviceNote);
      h.x = in.notes[i];
      h.note = tx::NoteClass::Notice;
      h.m = i < in.noteRows.size() ? in.noteRows[i] : 0;
      (void)put(h);
    }
  }

  // A person's own message (never a routine, a report, a notice or a resumed run), without the device's note that it
  // crossed an answer: the words to look for are the ones the person wrote.
  void recallAtOpen(const std::string& text) {
    if (d_.recallAtOpen && (t_.ctx.trigger == Trigger::Owner || t_.ctx.trigger == Trigger::Console))
      recallOlder(text.substr(0, nimbus::net::withoutCrossedNote(text.data(), text.size())));
  }
  // E2-Z13 item 2: a line an earlier recall note the request still shows (resident, above the summary's
  // thru) carries already is not added again.
  bool recalledAlready(const std::string& line) const {
    for (size_t i = d_.arena->count(); i-- > 0;) {
      tx::ArenaEntry e;
      if (!d_.arena->header(i, e).ok() || e.q <= c_.head.thru) break;
      if (e.kind != tx::ItemKind::DeviceNote) continue;
      tx::Item it;
      if (d_.arena->get(i, it).ok() && it.x.rfind(texts::tool_results::kRecallOpen, 0) == 0 &&
          it.x.find(line) != std::string::npos)
        return true;
    }
    return false;
  }
  void recallOlder(const std::string& text) {
    if (!d_.files || !c_.head.thru) return;   // nothing is summarised yet: the request shows it all
    const nimbus::orch::LexQuery lq = nimbus::orch::lexParse(text);   // stop words out, as engine 1's recall
    std::vector<std::string> words;
    for (uint8_t i = 0; i < lq.count; ++i) words.emplace_back(lq.term[i], lq.len[i]);
    if (words.empty()) return;
    tx::SearchDeps sd;
    sd.files = d_.files;
    sd.chatKey = d_.chatKey;
    sd.itemOutside = [](const tx::Item& it) { return itemOutside(it); };
    sd.saidOnly = true;   // E2-SML5: what recallable() takes; look-ups and reports took the window and the places of his own line
    sd.nowMs = d_.platform->nowMs;
    sd.pace = d_.pace;   // E2-Z72: the recall's scan yields at its chunk boundaries too
    sd.limits.maxHits = 8;
    sd.limits.windowBytes = kRecallWindowBytes;
    sd.limits.cardMs = kRecallCardMs;
    sd.limits.excerptBytes = kRecallLineBytes - 32;
    std::vector<std::string> lines;
    const size_t n0 = std::min(kRecallWords, words.size());
    for (size_t n = n0; n >= 1 && n + 1 >= n0 && lines.empty(); --n) {   // at most two searches
      tx::SearchAsk ask;
      ask.query = recallQuery(words, n);
      ask.openTurn = t_.ctx.turn;
      tx::SearchOutcome o;
      (void)tx::search(sd, ask, o);
      for (const tx::SearchHit& h : o.hits)
        if (lines.size() < kRecallLines && recallable(h) && !recalledAlready(recallLine(h))) lines.push_back(recallLine(h));
      if (n == 1) break;
    }
    if (lines.empty()) return;
    std::string x = texts::tool_results::kRecallOpen;
    for (const std::string& l : lines) x += "\n" + l;
    event("recall:" + std::to_string(lines.size()));
    (void)note(x, tx::NoteClass::Notice);
  }

  Status note(const std::string& text, tx::NoteClass cls, bool* stored = nullptr, bool outside = false) {
    tx::Item& h = blank(tx::ItemKind::DeviceNote);
    h.x = text;
    h.note = cls;
    if (outside) h.cls = tx::ResultClass::Outside;
    return put(h, stored);
  }

  // ---- the full arena (ruling 60) -------------------------------------------------------
  // The loop never calls the summarizer to make room. At turn open (free bytes under the turn's
  // reserve) and between rounds (the arena refused a store) the oldest closed resident turn
  // leaves RAM; storage keeps it, the omission line names it, omittedThru rises to its last q,
  // and the compaction driver (idle step only) folds it from storage later.
  static constexpr size_t kTurnArenaReserve = 32 * 1024;
  size_t arenaReserve() const { return std::min(kTurnArenaReserve, d_.arena->capacity() / 2); }
  static bool arenaFull(const Status& st) {
    return st.err == Err::TooLarge && std::strcmp(st.where, "tx::TxArena::append") == 0;
  }

  // The prefix through the oldest turn's last item, a late result of its calls with it (it stands in that turn).
  // Never an item of the open turn (q at or above firstQ; before the turn stores anything, every resident
  // item is closed). False when nothing closed is resident.
  bool dropOldestClosed() {
    if (c_.unloaded) return false;   // RAM is the only copy: nothing leaves it (ruling 81)
    const size_t end = dropEnd(closedPrefix());
    uint64_t lastQ = 0;
    tx::ArenaEntry e;
    if (!end || !d_.arena->header(end - 1, e).ok() || !(lastQ = e.q)) return false;
    countDropped(end);   // before the drop: it reads the items' headers
    if (!d_.arena->dropThrough(lastQ).ok()) return false;
    c_.droppedThru = std::max(c_.droppedThru, lastQ);
    nameDropped();
    return true;
  }
  // How many resident items belong to closed turns (a prefix).
  size_t closedPrefix() const {
    const uint64_t keepFrom = std::min(t_.firstQ ? t_.firstQ : c_.nextQ, t_.untold ? t_.untold : c_.nextQ);
    size_t n = 0;
    tx::ArenaEntry e;
    while (n < d_.arena->count() && d_.arena->header(n, e).ok() && e.q < keepFrom) ++n;
    return n;
  }
  // The drop's end within the closed prefix: the oldest turn as it stands there (tx::TurnWalk), with what the device stored
  // before it; all of the prefix when it holds no turn.
  size_t dropEnd(size_t n) const {
    size_t end = 0;
    tx::ArenaEntry e;
    for (size_t i = 0; i < n && d_.arena->header(i, e).ok() && !(end && e.begins); ++i)
      if (!tx::ofNoTurn(e.kind, e.turn)) end = i + 1;
    return end ? end : n;
  }
  // The dropped turns' count and dates, for the omission line. A turn left in two drops counts once: its rest begins none.
  void countDropped(size_t end) {
    tx::ArenaEntry e;
    bool first = false;
    for (size_t i = 0; i < end; ++i) {
      if (!d_.arena->header(i, e).ok()) continue;
      first |= e.begins;
      if (!first || tx::ofNoTurn(e.kind, e.turn)) continue;
      first = false;
      ++c_.droppedTurns;
      if (!c_.droppedFirstAt) c_.droppedFirstAt = e.t;
      c_.droppedLastAt = e.t;
    }
  }

  // The ladder starts from the dropped turns: whole turns through droppedThru are left out (they
  // are not resident) and the omission line names them; rung 3 adds resident turns to it.
  void nameDropped() {
    if (c_.droppedTurns) (void)omit(std::max(t_.ladder.omitThrough, c_.droppedThru));
  }

  // One omission line for all that is left out through `through`: the dropped turns (no longer
  // resident) and the resident whole turns at or below it.
  bool omit(uint64_t through) {
    uint32_t n = c_.droppedTurns;
    uint64_t first = n ? c_.droppedFirstAt : 0, lastAt = c_.droppedLastAt;
    tx::ArenaEntry e;
    bool begins = true;
    for (size_t i = 0; i < d_.arena->count() && d_.arena->header(i, e).ok() && e.q <= through; ++i) {
      begins |= e.begins;
      if (!begins || tx::ofNoTurn(e.kind, e.turn)) continue;
      begins = false;
      ++n;
      if (!first) first = e.t;
      lastAt = e.t;
    }
    std::string dates;
    (void)tx::omissionDates(first, lastAt, t_.tz, dates);
    if (!n || !tx::omissionLine(n, dates, t_.ladder.omissionLine, bound()).ok()) return false;
    t_.ladder.omitThrough = through;
    return true;
  }

  // At turn open: what earlier drops left out is named, and room is made for this turn.
  void makeRoom() {
    if (c_.droppedTurns && c_.head.thru >= c_.droppedThru) {   // a digest names them now
      c_.droppedTurns = 0;
      c_.droppedFirstAt = c_.droppedLastAt = 0;
    }
    nameDropped();
    while (d_.arena->freeBytes() < arenaReserve() && dropOldestClosed()) {
    }
  }

  // ---- turn open ----------------------------------------------------------------------
  Status open(const TurnInput& in) {
    t_.ctx = in.ctx;
    t_.photos = TurnPhotos{};
    t_.plan = PlanPhotos{};
    t_.openPhotos = false;
    if (!t_.ctx.turn) t_.ctx.turn = c_.lastTurn + 1;
    c_.lastTurn = std::max(c_.lastTurn, t_.ctx.turn);
    t_.ctx.startedAt = epoch();
    t_.ctx.startedMs = t_.startMs = d_.platform->nowMs();
    t_.tz = in.tzMinutes;
    t_.untold = in.untold;
    t_.neutralSwitch = in.neutralSwitch;
    t_.memberLines = in.memberLines;
    // A resumed run's turn is open from its first item (its owner message, calls and results of the
    // run a cut stopped): a drop to make room never takes them (lane RB-X1).
    const uint64_t own = t_.ctx.trigger == Trigger::Resume ? firstQOfTurn(t_.ctx.turn) : 0;
    t_.firstQ = own;
    Status st = closeDangling();   // first: a drop never takes a call before its late result is stored
    t_.firstQ = own;
    if (st.ok()) makeRoom();
    if (own) resumedTurn(), resumedRounds();
    else t_.firstQ = c_.nextQ;
    if (st.ok()) st = storeInput(in);
    if (!st.ok()) return st;
    channelNote(in);         // E2-Z13: the channel's form, after the cache point, when it changed
    deviceFacts(in);         // E2-OWN1: facts the device kept for this chat (a download's outcome)
    recallAtOpen(in.text);   // E2-Z6 G09
    if (!d_.setup) return fail(Status::fail(Err::InvalidArgument, "plain::PlainEngine::runTurn.setup"));
    if (!(st = d_.setup(t_.ctx, t_.setup)).ok() || !(st = sized()).ok()) return fail(st);
    resolveRouted(t_.writes);   // lane E2-FBK1: resumedTurn's; what `more` reached is known from here on
    t_.cacheLife = cacheLifeS(t_.setup.head, t_.ctx, longCacheMarks(d_, t_.setup.longCache));
    restoreIds();   // E2-PHO1: before the photo hook names any id this turn
    if (!(st = storeOpen(in)).ok() || !(st = openChanges()).ok()) return st;
    if (in.startPast.held && !(st = startPast(in)).ok()) return fail(st);   // E2-PARK1
    connectorStart();   // lane E2-C2 round 3: a resumed turn's connector answers reach only a head that may get them
    if (!(st = compose()).ok() || !(st = wired()).ok()) return fail(st);
    clampLimits();
    return Status::success();
  }

  void itsPhotos(const std::vector<tx::Part>& parts) {
    t_.own = ownPhotos(parts);
    t_.brought = bringsPhotos(parts);
  }
  // Whatever the scale, every round has a bound and the last round has time before the hard wall.
  // An attended turn (a person's message started it) has the soft and hard guards; any other keeps
  // today's limits (ruling 84 items 2 and 9).
  void clampLimits() {
    const bool attended = personTrigger(t_.ctx.trigger);
    if (!guardLimitsFor(t_.setup.storedRounds, t_.setup.cost, attended, t_.limits).ok()) t_.limits = GuardLimits{};
    GuardLimits& l = t_.limits;
    // An unattended turn's own bounds (RB-U1a; a routine's ceiling), applied over the head's limits;
    // the clamps below only bound them further.
    applyCeiling(t_.setup.ceiling, l, l.lastRoundWallMs);
    // E2-PAR1: a routine's own deadline may pass the unattended 420 s (v5.2.1 ran it to orchLoopDlS).
    const uint32_t wall = attended ? kAttendedHardWallMs
                                   : t_.setup.ceiling.ownTime ? std::max(kHardWallMs, t_.setup.ceiling.hardWallMs) : kHardWallMs;
    l.lastRoundWallMs = std::max<uint32_t>(std::min<uint32_t>(l.lastRoundWallMs, wall), 3 * kMinRequestMs);
    l.rounds = std::max<uint16_t>(1, std::min<uint16_t>(l.rounds, kMaxRounds));
    l.hardRounds = std::max<uint16_t>(l.rounds, std::min<uint16_t>(l.hardRounds, kHardRounds));
    l.timeLimitMs = std::min<uint32_t>(l.timeLimitMs, l.lastRoundWallMs - 2 * kMinRequestMs);
    l.softWallMs = std::min<uint32_t>(l.softWallMs, l.timeLimitMs);
  }

  // A turn that cannot start (setup, composition or the wire refused) is closed with one
  // plain line: a binding fault, never a partial request.
  Status fail(const Status& st) {
    t_.cause = std::string("setup:") + tx::errSlug(st.err);
    failLine(ExchangeErr::Other);
    return st;
  }

  // A call stored with no result (the turn stopped while it ran: a cut, a refused
  // allocation) gets an "outcome unknown" result before anything else of this turn, so every
  // request stays paired; it is never run again.
  Status closeDangling() {
    std::vector<tx::Item> open;
    tx::Item& it = t_.read;
    for (size_t i = 0; i < d_.arena->count(); ++i) {
      tx::ArenaEntry e;
      if (!d_.arena->header(i, e).ok()) continue;
      if (e.kind != tx::ItemKind::Call && e.kind != tx::ItemKind::Result) continue;
      if (!d_.arena->get(i, it).ok()) continue;
      if (it.kind == tx::ItemKind::Call) open.push_back(it);
      else
        for (size_t k = 0; k < open.size(); ++k)   // the oldest open call of that id, as the wire pairs
          if (open[k].id == it.id) {
            open.erase(open.begin() + (long)k);
            break;
          }
    }
    // A full arena may drop closed turns while these results are stored, never a call still
    // waiting for its result: the oldest dangling call bounds the drop until all are answered.
    if (!open.empty()) t_.firstQ = firstQOfTurn(open.front().turn);
    for (const tx::Item& call : open) {
      tx::Item& r = blank(tx::ItemKind::Result);
      r.turn = call.turn;
      r.id = call.id;
      r.n = call.n;
      r.ok = false;
      r.x = texts::tool_results::kOutcomeUnknown;
      Status st = capture(r, r.x, nullptr);
      if (!st.ok()) return st;
    }
    t_.firstQ = 0;
    return Status::success();
  }

  // The first resident item of a turn: a drop bounded by a dangling call keeps that call's whole turn,
  // so a round of parallel calls is never split (ruling 79 item 4).
  uint64_t firstQOfTurn(uint32_t turn) const {
    tx::ArenaEntry e;
    for (size_t i = 0; i < d_.arena->count(); ++i)
      if (d_.arena->header(i, e).ok() && e.turn == turn) return e.q;
    return c_.nextQ;
  }

  // Lane E2-CURE: where the rounds of a resumed turn's cut run began, for the ladder: a turn cut while it read a long document
  // could shorten none of the pages it had.
  void resumedRounds() {
    tx::ArenaEntry e;
    bool inRound = false;
    for (size_t i = 0; i < d_.arena->count(); ++i) {
      if (!d_.arena->header(i, e).ok() || e.turn != t_.ctx.turn) continue;
      const bool said = e.kind == tx::ItemKind::RoundMeta || e.kind == tx::ItemKind::Assistant || e.kind == tx::ItemKind::Call;
      if (said && !inRound) t_.roundStart.push_back(e.q);
      inRound = said || (inRound && e.kind != tx::ItemKind::Result);
    }
  }

  // What a resumed turn's cut run stored: the connector answers, which the fail-over guard knows again from the results'
  // provider marks (lane E2-C2, ruling 158 A3); its message's photos, and the changes its calls made (lane E2-FBK1).
  __attribute__((noinline)) void resumedTurn() {
    tx::ArenaEntry e;
    tx::Item& it = t_.read;
    std::vector<tx::Item> open;   // a result is the oldest open call's of its id (resolveRouted)
    for (size_t i = 0; i < d_.arena->count(); ++i) {
      if (!d_.arena->header(i, e).ok() || e.turn != t_.ctx.turn) continue;
      const bool result = e.kind == tx::ItemKind::Result;
      t_.answeredBefore |= result;
      if (!d_.arena->get(i, it).ok()) continue;
      if (e.kind == tx::ItemKind::User) itsPhotos(it.parts);
      if (e.kind == tx::ItemKind::Call) open.push_back(it);
      if (!result) continue;
      noteConnector(it.cp);
      const auto c = std::find_if(open.begin(), open.end(), [&it](const tx::Item& o) { return o.id == it.id; });
      if (c == open.end()) continue;
      if (c->eff && it.ok) t_.writes.push_back(*c), t_.writes.push_back(it);
      open.erase(c);
    }
  }

  // An outside item stored since the last turn that ran (a routine's reply after outside content,
  // appended between turns; a message he forwarded while the head was held, which the import brings in:
  // E2-SML2 W1): this turn is the first whose request carries it, so it is tainted, as
  // the turn a sub-agent's report arrives in is (lane RB-RL: plain/rails.h itemOutside).
  bool outsideSinceLastTurn() const {
    return holdsOutside(*d_.arena, c_.lastRunQ, /*results=*/false, t_.read);
  }

  // The owner message (u) before any model call; another trigger's text as its device note.
  Status storeInput(const TurnInput& in) {
    const bool marked = t_.ctx.tainted;   // by the caller: the entry this turn runs was written after outside content (E2-SML3)
    t_.ctx.tainted = t_.ctx.tainted || inputOutside(t_.ctx.trigger, in.text, in.parts) || outsideSinceLastTurn();   // RB-RL
    if (!in.reports.empty()) return storeReports(in);
    if (in.text.empty() && in.parts.empty()) return Status::success();
    const Trigger tr = t_.ctx.trigger;
    if (tr == Trigger::Routine) return note(in.text, tx::NoteClass::Routine, nullptr, marked);
    if (tr == Trigger::AgentResult) return note(in.text, tx::NoteClass::Agent);
    if (tr == Trigger::Notice) return note(in.text, tx::NoteClass::Notice);
    tx::Item& u = blank(tx::ItemKind::User);
    u.x = in.text;
    u.tzMinutes = in.tzMinutes;
    u.ch = in.ch;
    u.src = in.src;
    u.m = in.m;
    u.parts = in.parts;
    bool stored = false;
    const Status st = put(u, &stored);
    if (!st.ok()) return st;
    if (stored) t_.inbound = in.stored;   // a message the card refused carries nothing in (ruling 116)
    for (uint64_t s : in.src) c_.head.hw = std::max(c_.head.hw, s);
    c_.head.mHi = std::max(c_.head.mHi, in.m);
    return st;
  }

  // Lane E2-RPT2: one the conversation cannot keep costs itself alone: the outcome names it, and it goes out as it is. None kept:
  // the turn ends with no request and no line about it.
  Status storeReports(const TurnInput& in) {
    t_.inbound = in.stored;   // lane E2-INT630: the files its results were saved to are the turn's own, as a message's
    Status st = Status::success();
    bool any = in.untold != 0;
    for (size_t i = 0; i < in.reports.size(); ++i) {
      if (in.reports[i].empty()) continue;
      const Status put = note(in.reports[i], tx::NoteClass::Agent);
      any = any || put.ok();
      if (put.ok()) continue;
      st = put;
      t_.storeFailed = false;
      t_.reportsRefused |= 1u << (i & 31);
    }
    return any ? Status::success() : st;
  }

  // The head's budget (tx::budgetFor). The head is what the setup configured: its provider slug, else
  // a known API host, else its dialect (one log line: lane RB-T4b). A turn whose setup names no host
  // or no model is a binding fault, refused loudly (rulings 89 item 3 and 91), never sized as a custom
  // floor head. budgetFor fails only on such a key, so there is no other fallback.
  // The turn's wire: the setup's, else the dialect's.
  Status wired() {
    if (t_.wire) return Status::success();
    const Status st = wireFor(t_.ctx.dialect, t_.wire);
    if (!st.ok()) return st;
    return t_.wire ? Status::success() : Status::fail(Err::NotFound, "plain::wireFor");
  }

  // After the setup: the day start the wires stamp every message with, then the head's budget, then
  // compaction first when it is due (rulings 98 item 1, 105 item 3, 106 item 3; lane RB-C3): before the
  // system text is composed, so the request carries the new summary.
  Status sized() {
    t_.ctx.dayStartMin = t_.setup.dayStartMin;
    t_.ladder.closedThrough = t_.untold ? std::min(c_.ladderLine, t_.untold - 1) : c_.ladderLine;   // rung 1's line from the turns before (lane E2-FIX9)
    const Status st = budget();
    if (st.ok()) (void)compactFirst(Urgency::IfDue);
    return st.ok() && summedUp() ? Status::fail(Err::TooLarge, "plain::PlainEngine::sized") : st;
  }
  // Lane E2-RPT2 (review W7): a summary took the report this turn is to tell (six messages came since it was cut): no request goes out
  // about what it does not hold, and the result goes out as it is.
  bool keepsWhole(uint64_t q) const { return t_.untold && q >= t_.untold; }
  bool summedUp() const { return t_.untold && c_.head.thru >= t_.untold; }

  // Compaction first: the chat's compaction slot asked by the engine itself (never another idle slot),
  // at most once a turn. IfDue at turn open (a summary prepared ahead is swapped in with no wait), Now
  // when a request does not fit; a wait for a request shows the status line. True when thru moved.
  bool compactFirst(Urgency urgency) {
    const uint8_t bit = (uint8_t)(1u << (uint8_t)urgency);
    if (!d_.hooks || (t_.compactAsks & bit)) return false;
    t_.compactAsks |= bit;
    IdleCtx ctx;
    ctx.now = epoch();
    ctx.nowMs = d_.platform->nowMs();
    ctx.tzMinutes = t_.tz;
    ctx.clockSet = ctx.now != 0;
    ctx.urgency = urgency;
    ctx.waiting = [this] {
      event("wait:summary");
      report(ProgressKind::Summary, "");
    };
    const bool worked = d_.hooks->runIdleSlot(HookSlot::Compaction, ctx).worked;
    // What it stored took a q past everything stored (a summary, or a list of results that show as stubs, which is no new
    // summary): this turn's next items go after it. Lane E2-CURG: after such a list the answer was refused and lost.
    c_.nextQ = std::max({c_.nextQ, c_.head.nextQ, d_.arena->lastQ() + 1});
    if (!worked) return false;
    c_.ladderLine = t_.ladder.closedThrough = 0;   // a new summary: the request is rebuilt, nothing stays stubbed for it
    event("change:compaction");
    event(urgency == Urgency::IfDue ? "compact:open" : "compact:turn");   // where it ran (lane RB-C3)
    return true;
  }

  // The body cap of a head (the test rig's limit applied), and the two facts of it a turn keeps.
  uint32_t capOf(const tx::HeadBudget& b) const {
    return t_.setup.bodyCapLimit ? std::min(b.bodyCap, t_.setup.bodyCapLimit) : b.bodyCap;
  }
  void sizedBy(const tx::HeadBudget& b) {
    t_.bodyCap = capOf(b);
    t_.floorHead = b.floorHead;
  }
  // The cap of the next request. What a routed head's body has over the floor is for what this turn's own calls bring (a long
  // document); the conversation beside it is held to the floor's body as before, so a message that reads nothing costs what it
  // did (ruling 750), also where a larger head's history or its reports are in the chat.
  uint32_t capNow(uint32_t cap, bool floorHead) const {
    if (!floorHead || cap <= tx::kFloorHeadBodyCap) return cap;
    return (uint32_t)std::min<size_t>(cap, tx::kFloorHeadBodyCap + openBytes());
  }
  // The open turn's calls and results on the wire, near enough: a stored line has its escapes already, a text kept in the bulk
  // file gets a third for them (a table of very short lines); what the ladder shortened counts as its short form.
  size_t openBytes() const {
    size_t n = 0;
    tx::Item& it = t_.read;
    for (size_t i = d_.arena->count(); i-- > 0;) {
      tx::ArenaEntry e;
      if (!d_.arena->header(i, e).ok() || e.turn != t_.ctx.turn) break;
      if ((e.kind != tx::ItemKind::Result && e.kind != tx::ItemKind::Call) || !d_.arena->get(i, it).ok()) continue;
      if (e.q <= t_.ladder.stubThrough && openShortens(it)) n += it.st.size();
      else n += e.lineBytes + (it.handle.empty() ? 0 : it.bytes + it.bytes / 3);
    }
    return n;
  }

  Status budget() {
    bool byDialect = false;
    tx::HeadKey key;
    key.host = headSlugOf(t_.ctx, t_.setup.head, &byDialect);
    key.model = t_.ctx.model;
    key.routed = t_.setup.head.routed;
    tx::HeadBudget b;
    if (key.host.empty() || key.model.empty() || !tx::budgetFor(key, t_.ctx.profile, b).ok()) {
      agent::hlog::logf("plain(%s): no head named for the turn: refused", t_.ctx.chatKey.c_str());
      return Status::fail(Err::InvalidArgument, "plain::PlainEngine::budget.head");
    }
    if (byDialect)
      agent::hlog::logf("plain(%s): host %s is not a known provider: sized by its dialect as %s", t_.ctx.chatKey.c_str(),
                        (t_.setup.head.host.empty() ? t_.ctx.host : t_.setup.head.host).c_str(), key.host.c_str());
    sizedBy(b);
    t_.messageCap = std::max<uint32_t>(b.messageCap, tx::kInlineMessageCap);
    if (b.bulkWholeCap) t_.bulkWholeCap = b.bulkWholeCap;
    t_.ctx.profile = b.profile;
    return Status::success();
  }

  // The earlier messages' photos the request shows (resident, after compaction's pointer, as the
  // wire renders them), newest first, until the caps could take no more (lane E2-FIX4). Only user
  // items are read; a resumed turn's own stored message counts as this turn's (since 0).
  void earlierPhotos(tx::PhotoFacts& f) const {
    // E2-PHO1 (review i): an item that cannot be read now ends the scan: its room never goes to an older photo, which
    // could be one that left view.
    (void)shownPhotos(*d_.arena, c_.head.thru, t_.ctx.turn, f);
  }

  // E2-Z64 (ruling 145 item 4): the earlier photos in the order the conversation used them last: the photos a view
  // held at the end of the newest closed turn first, then older turns', then the rest in their order (newest message
  // first, a message's photos in its order). On the device's small view a photo viewed a turn ago stays in view, so the
  // head need not find it again (the board's "look at jar 7 again" turn, lanes/E2-Z64/PROGRESS.md).
  void lastUsedFirst(tx::PhotoFacts& f) const {
    const std::vector<std::string> used = heldPhotos();
    if (!used.empty()) reorderPhotos(f, used);
  }
  // The photos the closed turns held at their end, newest turn first (their "held:" events).
  std::vector<std::string> heldPhotos() const {
    std::vector<std::string> used;
    tx::Item it;
    for (size_t i = d_.arena->count(); i-- > 0;) {
      tx::ArenaEntry e;
      if (!d_.arena->header(i, e).ok()) continue;
      // E2-Z64 round two: a view made before the newest earlier message with photos does not lead past its photos.
      if (e.kind == tx::ItemKind::User && e.turn != t_.ctx.turn && d_.arena->get(i, it).ok() &&
          std::any_of(it.parts.begin(), it.parts.end(), [](const tx::Part& p) { return p.kind == tx::PartKind::Image; }))
        break;
      if (e.kind != tx::ItemKind::TurnEnd || !d_.arena->get(i, it).ok()) continue;
      for (const std::string& ev : it.end.events)
        if (ev.rfind("held:", 0) == 0 && std::find(used.begin(), used.end(), ev.substr(5)) == used.end())
          used.push_back(ev.substr(5));
    }
    return used;
  }
  // This turn's own photos stay first, then the used ones in use order, then the rest as they were.
  static void reorderPhotos(tx::PhotoFacts& f, const std::vector<std::string>& used) {
    std::vector<size_t> order;
    for (size_t i = 0; i < f.candidates.size(); ++i)
      if (f.ownerTurnsSince[i] == 0) order.push_back(i);
    for (const std::string& ref : used)
      for (size_t i = 0; i < f.candidates.size(); ++i)
        if (f.ownerTurnsSince[i] != 0 && f.candidates[i] == ref) order.push_back(i);
    for (size_t i = 0; i < f.candidates.size(); ++i)
      if (f.ownerTurnsSince[i] != 0 && std::find(used.begin(), used.end(), f.candidates[i]) == used.end()) order.push_back(i);
    tx::PhotoFacts g;
    for (size_t i : order) {
      g.candidates.push_back(f.candidates[i]);
      g.ownerTurnsSince.push_back(f.ownerTurnsSince[i]);
      if (!f.bytes.empty()) g.bytes.push_back(f.bytes[i]);
    }
    f.candidates.swap(g.candidates);
    f.ownerTurnsSince.swap(g.ownerTurnsSince);
    f.bytes.swap(g.bytes);
  }

  // The photos this turn shows as pixels (tx::visiblePhotos, PRD section 5): its own, and those of
  // the earlier person turns still in the conversation the request shows, newest first, within the
  // caps (Inline: base64, no provider file ids yet). No clock and no restart take part (lane
  // E2-FIX4). Any other photo renders as its line.
  // E2-PHO1: the earlier photos' own budget when the host gives one (ViewCapacity::earlierCount). By file id on a head
  // that uploads (a direct Anthropic or OpenAI key): a count, no byte bound; while the cache is warm the photos in
  // view at the last open stay (none leaves, none comes back) up to the warm maximum, and a cold open trims to the
  // budget; another head than the last turn's is cold too (E2-PHO2: its provider has cached nothing of this chat, and the
  // copies it lacks go up with this message: 20 at most, not 30). Inline: the owner's budget (on a routed head also the
  // bytes the router always takes beside a whole album, and after a size refusal half the bytes that were refused, for that
  // head until a restart); the oldest leave it the turn after an album.
  void earlierBudget(tx::PhotoFacts& f, std::vector<std::string>& keep) const {
    const ViewCapacity& v = t_.setup.viewCap;
    if (!v.earlierCount) return;
    f.arrivalsApart = true;
    f.capsGiven = true;   // review c: 0 means none
    if (fileIdForm()) {
      const int prev = previousOpen(keep);   // review a: an open that cannot be read is taken as warm (no trim)
      const bool warm = cacheWarm() && prev != 0;
      f.inViewMax = warm ? v.fileRefWarmCount : v.fileRefCount;
      f.inViewBytesMax = std::numeric_limits<uint32_t>::max();
      if (warm && prev > 0) f.keep = &keep;
    } else {
      f.inViewMax = v.earlierCount;
      f.inViewBytesMax = t_.setup.head.routed && v.routedBytes ? std::min(v.earlierBytes, v.routedBytes) : v.earlierBytes;
    }
    if (c_.sizeBoundBytes && c_.sizeBoundHead == headKey())   // review (a): after a size refusal
      f.inViewBytesMax = std::min<size_t>(f.inViewBytesMax, c_.sizeBoundBytes);
  }
  // The cache of this chat may still be warm: plain/prefix.h insideCacheLife, the frozen prefix's own rule (an unset or
  // stepped-back clock, or no request yet: warm, so no photo changes form; the lifetime plus its margin).
  bool cacheWarm() const {
    return insideCacheLife(epoch(), c_.head.lastReqAt, t_.cacheLife);
  }
  // The photos in view at the newest earlier turn's open: 1 found, 0 none resident or on another head, -1 resident but not
  // readable now.
  int previousOpen(std::vector<std::string>& photos) const {
    tx::Item it;
    for (size_t i = d_.arena->count(); i-- > 0;) {
      tx::ArenaEntry e;
      if (!d_.arena->header(i, e).ok() || e.kind != tx::ItemKind::TurnOpen || e.turn == t_.ctx.turn) continue;
      if (!d_.arena->get(i, it).ok()) return -1;
      if (it.head != headKey()) return 0;
      photos = it.photos;
      return 1;
    }
    return 0;
  }
  // This head's requests may name photos by their copies.
  bool namesIds() const { return t_.home >= 0 && !t_.inlineOnly && t_.setup.photo; }
  // And, through the Cumulo router, by their numbers there: a copy held there is named also while no upload is taken.
  bool namesRouted() const { return t_.setup.head.routed && t_.home >= 0; }
  // And show as many earlier ones as copies allow (a direct key; through the router the photos in view stay as they were).
  bool fileIdForm() const {
    return namesIds() && !t_.setup.head.routed && t_.setup.viewCap.fileRefCount && (!t_.bodyCap || t_.bodyCap > tx::kFloorHeadBodyCap);
  }

  // E2-PHO1: once a boot, the ids head.json kept for this chat (a restart loses the RAM table, not the provider's files).
  // The clock unset (before SNTP): not yet, tried again next turn, and the stored list is left as it is.
  // E2-PHO2: on every head, so a summary ends the copies at every home whichever model answers now; a head with a home of its
  // own then opens the ids for its account, clock or not: its uploads go there (after the restore: what head.json named of
  // another account goes here).
  void restoreIds() {
    namespace ip = providers::imageparts;
    const uint32_t nowMs = d_.platform->nowMs();
    if (epoch() && !c_.idsRestored) {
      ip::restoreKeptIds(d_.chatKey, c_.head.keptIds, nowMs, epoch());
      c_.copiesThru = UINT64_MAX;   // its ids are back: looked at once more
      c_.idsRestored = true;
    }
    const HeadEndpoint& h = t_.setup.head;
    t_.home = h.routed && !t_.setup.viewCap.routedIds ? -1 : (int8_t)photoHomeOfHead(headSlugOf(t_.ctx, h), t_.ctx.model, h.routed, t_.ctx.dialect);
    if (t_.home >= 0) {
      const std::string key = h.key ? h.key() : std::string();
      // E2-PHO4: through the router the account is the router's host (and the home: which provider), not the key: a copy's
      // number is good for every key of its Cumulo account, and another account's is answered 404.
      ip::openIds(ip::OpenIds{(uint8_t)t_.home, ip::accountOf(h.host, h.basePath, h.routed ? h.host : key),
                              t_.cacheLife * 1000u, nowMs, epoch(), &key});
      t_.inlineOnly = ip::uploadsClosed();   // an inline turn from its open: the window, the budget and the views
    }
    if (epoch()) endLeftCopies(d_, c_);
  }
  // E2-PHO3: the forms of the turn's photos, fixed here for the whole turn, and which of them want a copy after its reply:
  // all in view, unless this head keeps them bytes. (Those that have one are passed over: imageparts::copyStep.)
  void photoForms(const std::vector<std::string>& inView) {
    dropWanted(c_);
    if (t_.home < 0 || t_.inlineOnly || providers::imageparts::openForms(t_.openPhotoBytes)) return;
    c_.want.home = (uint8_t)t_.home;
    c_.want.refs = inView;
  }

  // A photo's stored bytes; where its message does not know them (0), the host's answer, else a whole place: never nothing.
  size_t bytesOf(const std::string& ref, size_t stored) const {
    std::string mime;
    if (!stored && (!t_.setup.photoSize || !t_.setup.photoSize(ref, stored, mime).ok() || !stored)) return tx::kPhotoPlaceBytes;
    return stored;
  }

  std::vector<std::string> photosAtOpen(const TurnInput& in, uint32_t& bytes, uint32_t& newest) const {
    tx::PhotoFacts f;
    bytes = newest = 0;
    f.noCard = !d_.log->isOpen();
    f.inViewMax = t_.setup.viewCap.inView;   // E2-Z35: the host's in-view caps (device 4 / 600,000 B)
    f.inViewBytesMax = t_.setup.viewCap.inViewBytes;
    std::vector<std::string> keep;
    earlierBudget(f, keep);   // E2-PHO1: the host's earlier-photo budget by the photos' form on this head
    for (const tx::Part& p : in.parts) photoCandidate(f, p, 0);
    floorShare(f);
    earlierPhotos(f);
    dropRefused(f, c_.head.refusedPhotos);
    if (!f.arrivalsApart) lastUsedFirst(f);   // E2-PHO1: a reorder would swap an in-view photo for an older one
    std::vector<std::string> out;
    if (tx::visiblePhotos(f, out).ok()) {
      for (size_t i = 0; i < f.candidates.size(); ++i)
        if (std::find(out.begin(), out.end(), f.candidates[i]) != out.end()) bytes += bytesOf(f.candidates[i], f.bytes[i]);
      for (size_t i = 0; i < f.candidates.size() && !newest; ++i)   // the newest earlier candidate (the bound's floor)
        if (f.ownerTurnsSince[i] != 0) newest = f.bytes[i];
      return out;
    }
    out.clear();
    for (const tx::Part& p : in.parts)
      if (p.kind == tx::PartKind::Image) out.push_back(p.ref);
    return out;
  }

  // E2-Z35 (ruling 138 item 2): a floor head (85,000 B) keeps four earlier photos in view, as before; E2-PHO1: with an
  // earlier budget, the album's photos and the earlier ones together stay within tx::kFloorPhotosMax.
  void floorShare(tx::PhotoFacts& f) const {
    if (!t_.bodyCap || (!t_.floorHead && t_.bodyCap > tx::kFloorHeadBodyCap)) return;
    f.inViewMax = std::min<size_t>(f.inViewMax ? f.inViewMax : 4, 4);
    if (!f.arrivalsApart) return;
    const size_t own = std::min(f.candidates.size(), tx::kFloorPhotosMax);   // only the arrival's are candidates yet
    f.inViewMax = std::min(f.inViewMax, tx::kFloorPhotosMax - own);
  }

  Status storeOpen(const TurnInput& in) {
    tx::Item& t = blank(tx::ItemKind::TurnOpen);
    t.trigger = triggerSlug(t_.ctx.trigger);
    t.head = t_.ctx.host + "/" + t_.ctx.model;
    t.profile = tx::headProfileSlug(t_.ctx.profile);   // a smaller profile is the owner's pin (RB-H81)
    t.attempt = t_.ctx.attempt;
    t_.unseen.clear();
    // E2-P-PHOTO: a head without image input sees none as pixels.
    (t_.ctx.photosBlind ? t_.unseen : t.photos) = photosAtOpen(in, t_.openPhotoBytes, t_.newestEarlierBytes);
    providers::imageparts::pinFor(d_.chatKey, t.photos);   // E2-PHO1 (review 1): before any render names one
    photoForms(t.photos);
    for (const tx::Part& p : in.parts)
      if (p.kind == tx::PartKind::Image) t_.arrivals.push_back(p.ref);
    if (t_.ctx.trigger != Trigger::Resume) itsPhotos(in.parts);   // a resumed one's: resumedTurn
    t_.openPhotos = !t.photos.empty();
    c_.head.openTurn = t_.ctx.turn;
    c_.head.attempts = t_.ctx.attempt;
    c_.head.profile = t.profile;
    return put(t);
  }

  bool cold() const {
    const uint64_t now = epoch(), last = c_.head.lastReqAt;
    return c_.afterRestart || now == 0 || last == 0 || now < last || now - last > tx::kColdGapS;
  }

  // The turn open's change points, stored before the first request. The stub pointer does not move
  // here (lane E2-VERB, rulings 81, 82 and 106): only the overflow path makes stubs.
  Status openChanges() {
    const bool wasCold = cold();
    c_.afterRestart = false;
    // E2-CCH1: the owner's cache lifetime, read once here for the whole turn: every compose() of it (the first, a
    // fail-over's, a refreeze, a compaction inside it) and the rebuild keep this value, so a change made inside the
    // turn (the assistant's own device.control) moves only the next turn's marks.
    t_.longCache = longCacheMarks(d_, t_.setup.longCache);
    if (d_.recentFiles && !d_.stablePrefix) {   // stablePrefix: compose() reads the list itself
      const std::string before = c_.recent.text();
      (void)c_.recent.atOpen(wasCold, d_.recentFiles, t_.tz);
      if (c_.recent.text() != before) event("change:recent-files");
    }
    return Status::success();
  }

  // The system text and the tools, composed once and kept for every round of the turn.
  Status compose() {
    RequestFacts& f = t_.setup.facts;
    f.turn = &t_.ctx;
    std::vector<tx::DigestEntry> archive;
    f.digestBlock.clear();
    if (!c_.live.empty()) (void)tx::digestBlock(c_.live, t_.ctx.profile, f.digestBlock, archive);
    if (d_.stablePrefix) loadFrozen();   // first: an unanswered file list falls back to what it saw
    f.recentFiles = d_.stablePrefix ? filesNow() : c_.recent.text();
    Status st = composeSystem(f, t_.system);
    if (st.ok()) st = toolManifest(f, t_.tools);
    if (!st.ok()) return st;
    t_.wire = t_.setup.wire;
    uint32_t h = 2166136261u;
    for (const ToolSpec& s : t_.tools) h = fnv1a(fnv1a(fnv1a(h, s.name), s.description), s.schemaJson);
    t_.end.manifestHash = h;
    if (d_.stablePrefix) freeze(f, h);
    t_.end.promptHash = fnv1a(fnv1a(fnv1a(2166136261u, t_.system.core), t_.system.notes), t_.system.digests);
    return Status::success();
  }

  // ---- the frozen system part (lane E2-CACHE, plain/prefix.h) -------------------------
  // The recent-files list as the store holds it now ("" with no list). A store that does not answer is
  // never an empty list: the list last seen stands for it (ruling 116 item 2).
  std::string filesNow() const {
    if (!d_.recentFiles) return std::string();
    tx::RecentFilesBlock b;
    if (!b.atOpen(true, d_.recentFiles, t_.tz).ok()) return c_.prefix.valid ? c_.prefix.seenFiles : c_.recent.text();
    return b.text();
  }
  PrefixNow prefixNow(const RequestFacts& f, uint32_t manifest) const {
    PrefixNow n;
    n.blocks = t_.system;
    n.manifestHash = manifest;
    n.digestText = f.digestBlock;
    n.files = f.recentFiles;
    n.stub = c_.head.stub;
    n.dropped = c_.droppedThru;
    n.omitted = std::max(c_.droppedThru, t_.ladder.omitThrough);
    n.now = epoch();
    n.lastReqAt = c_.head.lastReqAt;
    n.lifetimeS = t_.cacheLife;   // E2-CCH1, E2-PHO2: the lifetime the marks ask for, or the provider's own
    return n;
  }
  bool prefixStorable() const { return d_.files && d_.log->isOpen() && !c_.unloaded; }
  // The record, read once it can be: a record read back is what was sent before a chat switch or a
  // restart; one that does not decode is a torn write, replaced; an unanswered read is never "absent".
  void loadFrozen() {
    if (c_.prefixStore == PlainEngine::ChatState::PrefixStore::Known || !prefixStorable()) return;
    FrozenPrefix stored;
    const Status st = loadPrefix(*d_.files, d_.chatKey, stored);
    if (st.err == Err::Io) {
      if (c_.prefixStore != PlainEngine::ChatState::PrefixStore::Unread)
        hlog::logf("plain(%s): the prefix record could not be read (%s): not written until it can be", d_.chatKey.c_str(),
                   st.where);
      c_.prefixStore = PlainEngine::ChatState::PrefixStore::Unread;
      return;
    }
    if (st.err == Err::Torn) hlog::logf("plain(%s): the prefix record does not decode: rendered afresh", d_.chatKey.c_str());
    c_.prefixStore = PlainEngine::ChatState::PrefixStore::Known;
    if (c_.prefix.valid) c_.prefixDirty = true;   // RAM went out after it: RAM is what the provider holds
    else if (st.ok()) c_.prefix = std::move(stored);
  }
  void saveFrozen() {
    if (!c_.prefixDirty || c_.prefixStore != PlainEngine::ChatState::PrefixStore::Known || !prefixStorable()) return;
    const Status st = savePrefix(*d_.files, d_.chatKey, c_.prefix);
    if (st.ok()) c_.prefixDirty = false;   // else kept dirty: written again at the next turn open
    else hlog::logf("plain(%s): the prefix record was not written (%s): tried again next turn", d_.chatKey.c_str(), st.where);
  }
  // The turn sends the frozen blocks unless a listed event happened; then they are rendered afresh,
  // named as a change point.
  void freeze(const RequestFacts& f, uint32_t manifest) {
    const PrefixNow now = prefixNow(f, manifest);
    PrefixRender why = decidePrefix(c_.prefix, now);
    if (why == PrefixRender::Files && tellFiles(now)) why = PrefixRender::None;
    t_.inboundSeen = true;   // the turn's first composition only (later ones are mid-turn)
    if (why != PrefixRender::None) {
      renderPrefix(c_.prefix, now);
      c_.prefixDirty = true;
      event(std::string("change:") + prefixRenderSlug(why));
    }
    t_.system = c_.prefix.blocks;
    saveFrozen();
  }
  // At the close of a turn that ran calls: a change the turn's own calls made (a pinned note added, a
  // new file) is seen now, so the next open does not take it for an outside change; the blocks stay
  // as sent. Only a pure addition that this turn's own stored results account for is taken
  // (plain/prefix.h, lane E2-FIX6); anything else leaves the seen marks, and the next open renders.
  // Notes changed in a turn whose long arguments show as stubs from now are not taken either: the
  // conversation may not hold the note's words whole (ruling 81).
  void seeOwnChanges() {
    if (!d_.stablePrefix || !c_.prefix.valid || !t_.end.tools || !d_.setup) return;
    if (t_.storeFailed || t_.notStored) {   // ruling 116: what did not land moves nothing
      hlog::logf("plain(%s): an item of this turn was not stored: its own changes render at the next open",
                 d_.chatKey.c_str());
      return;
    }
    std::string notesNow, files;
    if (!notesBlockNow(notesNow)) return;
    const bool notes = ownNotes(notesNow);
    const bool filesOwn = ownFiles(files);
    if (!notes && !filesOwn) return;
    if (notes) c_.prefix.seenNotes = notesNow;
    if (filesOwn) c_.prefix.seenFiles = files;
    if (!c_.prefix.ownFrom || t_.firstQ < c_.prefix.ownFrom) c_.prefix.ownFrom = t_.firstQ;
    c_.prefixDirty = true;
    saveFrozen();
  }
  // Lane E2-FIX10, at the open: the files the device stored for the message that opens this turn are
  // the turn's own (the conversation holds that message), by the same path rule as a call's. So are the files
  // a report turn's results were saved to (lane E2-INT630). What else changed in the list is told in one device
  // note behind the message (lane E2-CCH2). The seen list moves and the turn's first item becomes what the blocks
  // lean on (ownFrom). False: the list is rendered anew: the provider holds nothing any more, a file was deleted, more
  // changed than a note should say, an item of this turn was not stored, or the store gave no whole answer.
  bool tellFiles(const PrefixNow& now) {
    if (t_.inboundSeen || t_.storeFailed || t_.notStored || t_.ctx.trigger == Trigger::Resume) return false;
    if (!insideCacheLife(now.now, now.lastReqAt, now.lifetimeS)) return false;
    std::string text;
    std::vector<ListedFile> listing;
    if (!filesListing(text, listing) || text != now.files) return false;
    if (!outsideFiles(c_.prefix.seenFiles, now.files, listing, t_.inbound, /*since=*/0, text)) return false;
    if (text.size() > kFilesNoteMax || (!text.empty() && !note(text, tx::NoteClass::Notice).ok())) return false;
    if (!text.empty()) event("files:told");
    t_.inboundMoved = true;
    t_.inboundSeenBefore = c_.prefix.seenFiles;
    t_.inboundOwnFromBefore = c_.prefix.ownFrom;
    c_.prefix.seenFiles = now.files;
    if (!c_.prefix.ownFrom || t_.firstQ < c_.prefix.ownFrom) c_.prefix.ownFrom = t_.firstQ;
    c_.prefixDirty = true;
    return true;
  }
  // At the close: a turn with an item the card refused moves nothing (ruling 116), the open's move
  // included; the next open renders the list afresh.
  void undoInboundIfRefused() {
    if (!t_.inboundMoved || !(t_.storeFailed || t_.notStored)) return;
    c_.prefix.seenFiles = t_.inboundSeenBefore;
    c_.prefix.ownFrom = t_.inboundOwnFromBefore;
    c_.prefixDirty = true;
    saveFrozen();
  }
  // The file list changed only in entries of paths this turn's own calls named (`files`: the list now).
  bool ownFiles(std::string& files) const {
    std::vector<ListedFile> listing;
    if (!filesListing(files, listing) || files == c_.prefix.seenFiles) return false;
    std::string fresh;
    return outsideFiles(c_.prefix.seenFiles, files, listing, t_.ownPaths, t_.ctx.startedAt, fresh) && fresh.empty();
  }
  // The notes block as the binding composes it now (false when it cannot be read).
  bool notesBlockNow(std::string& out) const {
    std::unique_ptr<TurnSetup> s(new (std::nothrow) TurnSetup());
    if (!s || !d_.setup(t_.ctx, *s).ok()) return false;
    s->facts.turn = &t_.ctx;
    s->facts.digestBlock.clear();
    s->facts.recentFiles.clear();
    SystemBlocks b;
    if (!composeSystem(s->facts, b).ok()) return false;
    out = b.notes;
    return true;
  }
  // The notes changed only by this turn's own additions (and none of its long arguments became a stub).
  bool ownNotes(const std::string& now) const {
    if (now == c_.prefix.seenNotes) return false;
    const bool own = !t_.longArgs && ownNotesAddition(c_.prefix.blocks.notes, c_.prefix.seenNotes, now, t_.ownTexts,
                                                       {texts::core::kNotes, texts::core::kRules, texts::core::kSkills});
    if (!own)
      hlog::logf("plain(%s): the notes changed beyond this turn's own additions: rendered at the next open", d_.chatKey.c_str());
    return own;
  }
  // The recent-files list now and, for each file the store holds, its line, path and write time.
  // False when the store does not answer (nothing is taken as seen then).
  bool filesListing(std::string& text, std::vector<ListedFile>& listing) const {
    text.clear();
    listing.clear();
    if (!d_.recentFiles) return true;
    std::vector<tx::RecentFile> all;
    if (!d_.recentFiles(all)) return false;
    if (!tx::recentFilesList(all, t_.tz, text).ok()) return false;
    std::string one;
    for (const tx::RecentFile& f : all)
      if (tx::recentFilesList({f}, t_.tz, one).ok() && !one.empty()) listing.push_back(ListedFile{one, f.path, f.lastWrite});
    return true;
  }
  // Mid-turn: the ladder or a full arena left out the turn the frozen blocks lean on; the rest of the
  // turn goes with blocks rendered afresh (lane E2-FIX6, plain/prefix.h ownFrom).
  void refreezeIfOmitted() {
    if (!d_.stablePrefix || !c_.prefix.valid || !c_.prefix.ownFrom) return;
    if (std::max(c_.droppedThru, t_.ladder.omitThrough) < c_.prefix.ownFrom) return;
    (void)(compose().ok() && wired().ok());
  }

  // ---- one request ----------------------------------------------------------------------
  // The round boundary: the not-stored note, then the guards (one device item and one last
  // round with tool choice none on a trip).
  Status boundary() {
    t_.ctx.roundNo = t_.rounds;
    refreezeIfOmitted();   // a full arena let the turn the frozen blocks lean on go (E2-FIX6)
    // The gap note: shown once when an episode starts, and owed until one is stored, so the
    // stored transcript names the hole once storage is back.
    if (c_.noteDue && !c_.noteShown) {   // the model sees it once, in RAM if need be
      bool stored = false;
      Status st = note(texts::device_notes::kNotStored, tx::NoteClass::Gap, &stored);
      if (!st.ok()) return st;
      c_.noteShown = true;
      c_.noteDue = !stored || c_.noteDue;   // a give-up inside this store owes the "was not stored" note (holeWritten)
    } else if (c_.noteDue && !c_.storageEpisode) {   // storage is back: the owed note to storage only
      tx::Item& h = blank(tx::ItemKind::DeviceNote);
      h.x = texts::device_notes::kNotStoredLost;   // E2-Z63: reached only after a give-up: the hole is not stored
      h.note = tx::NoteClass::Gap;
      h.q = c_.nextQ++;
      h.turn = t_.ctx.turn;
      h.t = epoch();
      tx::StoreState state = tx::StoreState::NotStored;
      if (d_.log->append(h, state).ok() && state == tx::StoreState::Stored) {
        c_.noteDue = false;
        c_.lostAtEpisode = d_.log->lostCount();   // this hole is named now
      }
    }
    if (t_.lastRound) return Status::success();
    const GuardTrip trip = guardTrip();
    if (trip == GuardTrip::None) {
      report(ProgressKind::ProviderWait, "");
      return Status::success();
    }
    t_.trip = trip;
    t_.lastRound = true;
    event(std::string("trip:") + guardTripSlug(trip));
    return note(std::string(texts::device_notes::kLimitReached) + guardTripSlug(trip) +
                    texts::device_notes::kLimitReachedEnd,
                tx::NoteClass::Limit);
  }

  GuardState guardState() const {
    GuardState g;
    g.rounds = t_.toolRounds;
    g.elapsedMs = elapsedMs();
    g.promptTokens = t_.sizeTokens;
    g.spendMicroUsd = t_.end.microUsd;
    g.idleRounds = t_.progress.idle;
    return g;
  }
  // The hard guards and the loop first; then, on an attended turn, the soft check: a progressing
  // turn shows a status line and goes on, one that is not stops at the soft guard it reached.
  GuardTrip guardTrip() {
    const GuardState g = guardState();
    GuardTrip trip = GuardTrip::None;
    (void)checkGuards(t_.limits, g, trip);   // the limits are clamped at open: never InvalidArgument
    if (trip != GuardTrip::None) return trip;
    GuardTrip soft = GuardTrip::None;
    const SoftCheck c = checkSoftGuards(t_.limits, g, t_.progress, soft);
    if (c == SoftCheck::Stop) return soft;
    if (c == SoftCheck::GoOn) {
      event(std::string("soft:") + guardTripSlug(soft));
      report(ProgressKind::SoftGuard, guardTripSlug(soft));
    }
    return GuardTrip::None;
  }
  // Progress the engine reports itself (EngineDeps::progress; RB-E3's status-line class).
  void report(ProgressKind kind, const char* detail) const {
    if (!d_.progress) return;
    ProgressEvent e;
    e.kind = kind;
    e.nowMs = d_.platform->nowMs();
    e.detail = detail;
    d_.progress(e);
  }

  // A loop and no call of itself (E2-PHO2): each resend, and each head a round moves to, lay on the poll task's stack on
  // top of the request it followed.
  Status ask() {
    t_.ctx.outsideBefore = t_.ctx.tainted;   // before the answer's own calls
    for (;;) {
      bool again = false;
      const Status st = askNow(again);
      if (!again) return st;
    }
  }
  // One request of the round. `again`: it was refused for a reason the turn just changed, so the round asks once more.
  // Lane E2-FBK1: the photos of a turn whose own head takes none, for the backup that answers; null: the stored open's. And
  // the wait for a head that gave nothing.
  const std::vector<std::string>* unseenNow() const { return t_.ctx.photosBlind || t_.unseen.empty() ? nullptr : &t_.unseen; }
  void waitedFor(uint32_t askedAt) {
    if (t_.ex.err != ExchangeErr::None) t_.waitedMs += d_.platform->nowMs() - askedAt;
  }
  __attribute__((noinline)) Status askNow(bool& again) {
    if (paidStopped()) return Status::success();
    RenderInput& r = t_.render;
    r.turn = &t_.ctx;
    r.head = &t_.setup.head;
    r.system = &t_.system;
    r.tools = &t_.tools;
    r.items = d_.arena;
    r.stubPointer = c_.head.stub;
    r.toolChoiceNone = t_.lastRound;
    r.photo = t_.setup.photo;
    r.photoSize = t_.setup.photoSize;
    r.bound = bound();
    t_.refusedNow = c_.head.refusedPhotos;   // E2-P-PHOTO; E2-PHO1: and this turn's demoted ones (a resend inside the
    t_.refusedNow.insert(t_.refusedNow.end(), t_.photosDemoted.begin(), t_.photosDemoted.end());   // exchange too)
    r.refusedPhotos = &t_.refusedNow;
    r.photosOff = t_.photoRefusalResent;   // E2-FIX650 (107): the head's own refusal; takeHead ends it
    r.openPhotos = unseenNow();   // E2-FBK1
    r.overLimitPhotos = &t_.photosOverLimit;   // E2-PHO1: the photo rung's
    r.viewCap = t_.setup.viewCap;               // E2-Z35: the host's photo caps
    r.inlineOnly = t_.inlineOnly;
    r.routedIds = namesRouted();
    r.turnPhotos = &t_.photos;
    r.planPhotos = &t_.plan;
    r.ladder = &t_.ladder;
    r.longCache = t_.longCache;   // the stable points keep the owner's lifetime (lanes E2-CACHE, E2-CCH1)
    tx::TxLog* log = d_.log;
    r.bulk = [log](const std::string& handle, std::string& out) { return log->readBulk(handle, 0, tx::kBulkMaxBytes, out); };
    // The time limit for every round; the guard's last round may run to the turn's hard wall.
    const uint32_t wall = t_.lastRound ? t_.limits.lastRoundWallMs : t_.limits.timeLimitMs, used = elapsedMs();
    ExchangeRequest req;
    req.wire = t_.wire;
    req.render = &r;
    req.deadlineMs = std::min<uint32_t>(used < wall ? wall - used : 1, kExchangeMaxMs);
    req.bodyCap = capNow(t_.bodyCap, t_.floorHead);
    r.floorHead = t_.floorHead;
    req.climb = [this](const ClimbAsk& ask) { return climb(ask); };
    req.last = &c_.lastRequest[t_.switches != 0];
    req.afterCut = afterCut();
    if (r.photo) {   // a photo's file id the provider no longer holds: forgotten, sent once more without it
      req.refusedRef = [this](int st, const std::string&) { return lostIds(st); };
      req.fileIds = &t_.plan.fileIds;
    }
    t_.ex = ExchangeResult{};
    const uint32_t askedAt = d_.platform->nowMs();
    const Status st = runExchange(ExchangeDeps{d_.transport, d_.platform}, req, t_.ex);
    waitedFor(askedAt);
    noteGoneHead();
    askAccount(t_.ex);   // E2-PARK1: a refusal no status, type or code explains asks the account first
    account(t_.ex);
    if (memoryFailed()) return noMemory();   // E2-M1: before any fail-over
    if (!st.ok()) return failed(ExchangeErr::Other, st);
    if ((again = refusedParts())) return Status::success();   // E2-P-PHOTO, E2-MDL1: once more without what was refused
    if (routerFallback() || failOver()) {   // E2-Z6 G30 first, then E2-P-FO: the same round on the next head
      const Status cs = compose();
      if (!cs.ok() || !wired().ok()) return failed(ExchangeErr::Other, cs.ok() ? Status::fail(Err::NotFound, "plain::wireFor") : cs);
      again = true;
      return Status::success();
    }
    if (t_.ex.err == ExchangeErr::Cut) {   // E2-Z45 item 5: a cut answer is an answered request
      commitPhotos();
      return cut(again);
    }
    if (t_.ex.err != ExchangeErr::None) return failed(t_.ex.err, Status::success());
    ++t_.rounds;
    commitPhotos();
    return Status::success();
  }

  // E2-Z35 (ruling 138 item 3): the answered request's photos: a viewed photo that gains a place (it held none in
  // the request before) is one placement; the turn's e item names every photo an answered request of the turn
  // carried ("sent:p<ref>"), so a closed turn's view results read as seen from then on, after a restart too.
  void commitPhotos() {
    TurnPhotos& tp = t_.photos;
    connectorsAnswered();
    for (const std::string& ref : t_.plan.viewPlaced) {
      if (std::find(tp.placedLast.begin(), tp.placedLast.end(), ref) != tp.placedLast.end()) continue;
      bool found = false;
      for (auto& p : tp.placements)
        if (p.first == ref) ++p.second, found = true;
      if (!found) tp.placements.emplace_back(ref, 1);
      ++tp.total;
      if (std::find(tp.everPlaced.begin(), tp.everPlaced.end(), ref) == tp.everPlaced.end()) tp.everPlaced.push_back(ref);
    }
    t_.headSaw.insert(t_.headSaw.end(), t_.plan.attached.begin(), t_.plan.attached.end());
    for (const std::string& ref : t_.plan.attached)   // went out in an answered request of this turn: seen
      if (std::find(tp.everSent.begin(), tp.everSent.end(), ref) == tp.everSent.end()) {
        tp.everSent.push_back(ref);
        event("sent:" + ref);
      }
    tp.placedLast = t_.plan.viewPlaced;
    tp.attachedLast = t_.plan.attached;
    tp.viewPlaces = t_.plan.viewPlaces;
    tp.formCount = t_.plan.formCount, tp.formHash = t_.plan.formHash;
    if (t_.plan.formsChanged && !tp.thinkingOff)
      hlog::logf("plain(%s): a photo changed its form (or a restart cut the turn): no thinking for the rest of the turn",
                 d_.chatKey.c_str());
    tp.thinkingOff = tp.thinkingOff || t_.plan.formsChanged;
    settleRefused();   // E2-PHO1: an answered resend names the photos that were the cause
    if (!t_.suspectIds.empty()) providers::imageparts::forgetFileIds(t_.ctx.chatKey, t_.suspectIds);   // E2-PHO2: lostIds
    t_.suspectIds.clear();
    if (t_.setup.photosHeld) t_.setup.photosHeld(t_.plan.attached);   // the host frees what no request holds
    if (providers::imageparts::takeFreshIds()) recordCopies(d_, c_);   // E2-PHO2: a restart inside the turn loses no copy it made
  }

  // ---- lane E2-PARK1: is the request refused, or the account? ---------------------------------------
  // A 4xx no structured signal explains (a bad request or a refusal by class, or a billing class read from the
  // message words alone) asks the account with one small known-good request to the same provider and key (the
  // park's re-check request, at the provider's default effort), at most once per provider per ten minutes
  // (EngineDeps::accountCheckDue). Never for a 429, a 408, a 5xx, a timeout or a network failure; never twice in
  // an exchange. A billing class read from text keeps its park unless the check is answered (review R1); a
  // refusal with no class is parked only when the check is refused with a 4xx too, on the chat seam alone: this
  // head model's requests are refused (review R6). Answered: the fault is this request's, the bad-request path.
  enum class Check : uint8_t { NotAsked, Answered, Refused, NoVerdict };
  static bool clientRefusal(int status) { return status >= 400 && status < 500 && status != 429 && status != 408; }
  bool unexplained(const ExchangeResult& ex) const {
    if (ex.parkHost) return ex.byText && clientRefusal(ex.httpStatus);
    // E2-Z13 item 4: a routed refusal the router's ladder answers (it names its reason) is the model's, never
    // the account's: no check, no park of the router's chat seam.
    if (d_.routerFallback && !ex.routerReason.empty()) return false;
    return ex.err == ExchangeErr::Other && clientRefusal(ex.httpStatus) && !ex.modelUnusable && !ex.failOver &&
           !connectorCheckDue(ex) && !photoCheckDue(ex) && !thinkingCheckDue(ex);   // E2-CON1, E2-PHO1, E2-MDL1: what the
                                                          // request carried is checked first (by behavior, not by the message)
  }
  void askAccount(ExchangeResult& ex) {
    if (!d_.accountCheckDue || !unexplained(ex)) return;
    const Check c = d_.accountCheckDue(slotNow()) ? accountCheck() : Check::NotAsked;
    event(c == Check::Refused ? "account:refused" : c == Check::Answered ? "account:answered" : "account:none");
    hlog::logf("plain(%s): %s refused a request (HTTP %d): account check %s", d_.chatKey.c_str(), slotNow().c_str(),
               ex.httpStatus, c == Check::Refused ? "refused too" : c == Check::Answered ? "answered" : "not asked or no verdict");
    if (ex.parkHost) {   // a billing class read from text: only an answered check lifts it
      ex.byText = false;
      if (c == Check::Answered) asRequestFault(ex);
      return;
    }
    if (c == Check::Refused) asModelRefused(ex);
  }
  // The answered check: this request's fault, the bad-request path (nothing parked).
  void asRequestFault(ExchangeResult& ex) {
    const std::string body = ex.parkBody;
    ex.parkHost = ex.billing = false;
    ex.err = ExchangeErr::Other;
    ex.parkBody.clear();
    ex.providerBody = body;
    refreshLines(ex);
  }
  // A refusal with no class, the check refused too: parked on the chat seam as this model's refusal.
  void asModelRefused(ExchangeResult& ex) {
    ex.parkHost = ex.refusesModel = true;
    ex.billing = false;
    ex.err = ExchangeErr::KeyRefused;
    ex.parkBody = ex.providerBody;
    ex.providerBody.clear();
    refreshLines(ex);
  }
  void refreshLines(ExchangeResult& ex) {
    const std::string slug = providerSlugOf(t_.ctx, t_.setup.head);
    if (ex.reason.empty()) ex.reason = refusalReason(ex.parkHost ? ex.parkBody : ex.providerBody);
    ex.words = refusalWordsOf(slug, ex.billing, ex.refusesModel, ex.httpStatus, ex.parkBody);
    ex.quotes = false;
    ex.errorLine = exchangeLine(ex.err, slug, ex.httpStatus, ex.words, ex.reason, LineFor{false, false, &ex.quotes});
    ex.errorLineStored = exchangeLineStored(ex.err, slug, ex.httpStatus);   // no provider words stored (E2-FIX11)
  }
  // The one small request (plain::recheckAsk) on the answering head; its usage is the turn's. A frame of its own (lane
  // E2-BIG1): the rung and the result below are near 800 B, which every other request of the turn had under it in askNow's.
  __attribute__((noinline)) Check accountCheck() {
    SummarizerRung rung;
    rung.endpoint = t_.setup.head;
    rung.endpoint.effort.clear();   // R6: the provider's default effort, never the refused request's setting
    rung.host = slotNow();
    rung.model = t_.ctx.model;
    rung.dialect = t_.ctx.dialect;
    ExchangeResult check;
    (void)recheckAsk(*d_.platform, *d_.transport, rung, check);
    const orch::TokenUsage& u = check.step.usage;
    t_.end.headRequests += check.requests;
    t_.end.promptTokens += u.promptTokens;
    t_.end.outputTokens += u.completionTokens;
    RequestTokens rt{u.promptTokens, u.completionTokens, u.cacheReadTokens, u.cacheWriteTokens, u.cacheWrite1hTokens};
    t_.end.microUsd = (uint32_t)std::min<uint64_t>((uint64_t)t_.end.microUsd + requestMicroUsd(t_.setup.cost, rt), UINT32_MAX);
    if (!check.requests) return Check::NoVerdict;
    if (check.err == ExchangeErr::None || check.err == ExchangeErr::Cut) return Check::Answered;
    return clientRefusal(check.httpStatus) ? Check::Refused : Check::NoVerdict;
  }

  // Lane E2-REP1 (review F): a monthly limit crossed by this turn's own answered requests (or reached
  // meanwhile) stops the turn before its next request, with the device's true line; what it did stays.
  bool paidStopped() {
    if (!d_.paidHeld || !t_.end.headRequests) return false;   // the turn's first request: the message gate asked
    const std::string line = d_.paidHeld(slotNow());
    if (line.empty()) return false;
    heldRoundFailed();
    t_.ex = ExchangeResult{};
    t_.ex.err = ExchangeErr::Other;
    t_.cause = kCausePaused;
    event("paused:" + slotNow());
    // E2-CFIX1, E2-CFIX3: under the provider's own dollar limit the freeze notice is the pause's one line where it
    // lands (nothing sent there); any other chat is told here, once per pause (a dollar limit is not a token budget).
    const LimitChat where = limitChatOr(d_.limitChat, t_.ctx.chatId);
    setStatus(StatusLine::PausedSpend, limitTurnLine(slotNow(), t_.ctx.chatId, where, line));
    return true;
  }

  // ---- fail-over at the round boundary (lane E2-P-FO, router design section 9) ------------------
  // The answering head's slot: the setup's, else the target's once a round moved.
  std::string slotNow() const { return t_.slot.empty() ? headSlugOf(t_.ctx, t_.setup.head) : t_.slot; }
  // A round that failed on a class engine 1 switches on moves to the first head of the binding's order
  // that was not tried this turn and whose body budget holds the request it replaces (design 6 item 7);
  // at most kMaxFailovers a turn. Nothing stored changes: the round is rendered again for the new head
  // (its own reasoning tag and call ids: the planner), and the person gets one line per switch.
  bool mayMove(const ExchangeResult& ex) const {
    if (!d_.failover || ex.err == ExchangeErr::None) return false;
    // E2-FBK1: what a backup alone refuses (the size, the request) the next one may take.
    const bool backupRefused = t_.moves && ex.err == ExchangeErr::ContextRefused;
    if (!ex.failOver && !backupRefused && !switchesHost(ex.err, ex.httpStatus, ex.providerBody)) return false;
    return ex.err != ExchangeErr::Cut || (!afterCut() && ex.step.ran.empty());   // E2-MCT1: goesOn, cut
  }
  bool failOver() {
    const ExchangeResult& ex = t_.ex;
    if (!mayMove(ex)) return false;
    FailoverAsk ask;
    ask.provider = slotNow();
    ask.model = t_.ctx.model;
    ask.err = ex.err;
    ask.httpStatus = ex.httpStatus;
    ask.photos = t_.brought;
    std::vector<FailoverTarget> order;
    miss(ask.provider, noAnswerOf(ex.err), ex.words);
    t_.late = t_.waitedMs >= kServicesWaitMs;
    if (!t_.late && t_.moves < kMaxFailovers) d_.failover(ask, order);
    if (t_.tried.empty()) t_.tried.push_back(ask.provider + "/" + ask.model);
    for (FailoverTarget& tg : order) {
      const std::string id = tg.provider + "/" + tg.model;
      if (std::find(t_.tried.begin(), t_.tried.end(), id) != t_.tried.end()) continue;
      if (!connectorResultsMayGo(tg.provider)) {   // lane E2-C2 (objection 2): never without consent
        miss(tg.provider, NoAnswer::NotShared);
        continue;
      }
      tx::HeadBudget b;
      if (!tx::budgetFor(tx::HeadKey{tg.provider, tg.model, tg.head.routed}, t_.ctx.profile, b).ok()) continue;
      if (!holdsBody(b, id)) {   // never to a smaller body
        miss(tg.provider, NoAnswer::TooLarge);
        continue;
      }
      dropRouterMove();   // E2-Z13 item 3: the ladder's selector failed too: it neither answered nor moves the pick
      ++t_.moves;
      moveTo(tg, b, ask);
      return true;
    }
    t_.noneLeft = true;
    hlog::logf("plain(%s): %s failed (%s): no head to fail over to", d_.chatKey.c_str(), ask.provider.c_str(),
               exchangeErrSlug(ex.err));
    return false;
  }
  // Lane E2-FBK1: what this turn met at `provider` (the last word on it counts).
  __attribute__((noinline)) void miss(const std::string& provider, NoAnswer why,
                                      orch::RefusalWords words = orch::RefusalWords::Key) {
    ServiceState s;
    s.provider = provider;
    s.why = why;
    s.words = words;
    putService(t_.misses, s);
  }
  // Nobody answered and no reply is in hand: behind the line of the service asked last, why each of his others gave nothing
  // (the owner's chat alone; that one too where its line does not name it), then what the turn had done (its stored writes).
  // "" when there is neither.
  __attribute__((noinline)) std::string wholeFailure() const {
    if (replyOf()) return std::string();
    std::vector<ServiceState> all;
    if (t_.noneLeft && !t_.memberLines) {
      if (d_.services) d_.services(all);
      for (ServiceState& s : all)
        if (t_.late && s.why == NoAnswer::NotAsked) s.why = NoAnswer::Late;
      for (const ServiceState& m : t_.misses) putService(all, m);
    }
    const bool named = t_.ex.err != ExchangeErr::None && t_.ex.err != ExchangeErr::ContextRefused && t_.ex.err != ExchangeErr::Malformed;
    return noOtherAnswered(all, named ? slotNow() : std::string()) + doneLine(t_.writes);
  }
  // Lane E2-C2: the providers whose connector answers this turn holds (each once).
  // Not those of a connector the provider ran itself: another provider's head reads their stubs (tx::ShowFacts::reaches).
  void noteConnector(const std::string& provider) {
    if (provider.empty() || tx::ranThere(provider)) return;
    if (std::find(t_.connectorFrom.begin(), t_.connectorFrom.end(), provider) == t_.connectorFrom.end())
      t_.connectorFrom.push_back(provider);
  }
  // Lane E2-C2 round 3 (ruling 158 A1, the closing check): the first request of a turn that already holds connector
  // answers (a resumed turn) passes the fail-over's check. A head that may not get them hands the turn to the first
  // open head of the binding's order that may (the fail-over's path, takeHead); with none, the answers go as stubs
  // in every request of the turn (their stub's view is refused by the history tools' own gate).
  void connectorStart() {
    if (t_.connectorFrom.empty() || connectorResultsMayGo(slotNow())) return;
    if (d_.failover) {
      FailoverAsk ask;
      ask.provider = slotNow();
      ask.model = t_.ctx.model;
      ask.err = ExchangeErr::Other;
      ask.photos = t_.brought;
      std::vector<FailoverTarget> order;
      d_.failover(ask, order);
      for (FailoverTarget& tg : order) {
        tx::HeadBudget b;
        if (!connectorResultsMayGo(tg.provider) ||
            !tx::budgetFor(tx::HeadKey{tg.provider, tg.model, tg.head.routed}, t_.ctx.profile, b).ok())
          continue;
        t_.tried.push_back(ask.provider + "/" + ask.model);
        miss(ask.provider, NoAnswer::NotShared);
        ++t_.moves;
        takeHead(tg, b);
        return;
      }
    }
    const std::string head = slotNow();
    for (const std::string& from : t_.connectorFrom)
      if (from != head && !(d_.connectorShare && d_.connectorShare(from))) t_.ladder.stubConnectors.push_back(from);
  }
  // Lane E2-C2 (ruling 152 item 2, objection 2): a turn that holds a connector's answer moves only to a head of
  // that connector's provider, or to another provider's with the owner's consent (connectorShare). A routed head
  // counts as another provider.
  bool connectorResultsMayGo(const std::string& provider) const {
    for (const std::string& from : t_.connectorFrom) {
      if (provider == from) continue;
      if (!d_.connectorShare || !d_.connectorShare(from)) {
        hlog::logf("plain(%s): fail-over skips %s: the turn holds a %s connector answer", d_.chatKey.c_str(),
                   provider.c_str(), from.c_str());
        return false;
      }
    }
    return true;
  }
  // E2-Z6 G30 (engine 1's CUM-539 ladder): a routed head the router refused for its model or upstream moves the
  // same round to the selector the binding names on the same slot (the last good one, else the router default;
  // then the default once more), before any other provider. Nothing stored changes, as in failOver.
  bool routerFallback() {
    const ExchangeResult& ex = t_.ex;
    if (!d_.routerFallback || ex.err == ExchangeErr::None || ex.routerReason.empty() ||
        t_.switches - t_.moves >= kMaxRouterMoves)
      return false;
    FailoverAsk ask;
    ask.provider = slotNow();
    ask.model = t_.ctx.model;
    ask.err = ex.err;
    ask.httpStatus = ex.httpStatus;
    ask.routerReason = ex.routerReason;
    ask.routerMessage = ex.routerMessage;
    ask.routerPicked = t_.routerPicked.empty() ? t_.ctx.model : t_.routerPicked;
    std::vector<FailoverTarget> order;
    d_.routerFallback(ask, order);
    if (t_.tried.empty()) t_.tried.push_back(ask.provider + "/" + ask.model);
    for (FailoverTarget& tg : order) {
      if (std::find(t_.tried.begin(), t_.tried.end(), tg.provider + "/" + tg.model) != t_.tried.end()) continue;
      tx::HeadBudget b;
      if (!tx::budgetFor(tx::HeadKey{tg.provider, tg.model, tg.head.routed}, t_.ctx.profile, b).ok()) continue;
      if (!holdsBody(b, tg.provider + "/" + tg.model)) continue;   // E2-Z13 item 5: the ladder never moves to a smaller body either
      t_.routerPicked = ask.routerPicked;
      t_.routerUsed = tg.model;
      t_.routerMovesPick = tg.movesPick;
      t_.routerLineAt = t_.switchLines.size();
      t_.routerStoredAt = t_.switchStored.size();
      t_.routerKeptAt = t_.switchKept.size();
      event("router:" + ex.routerReason + ">" + tg.model);
      moveTo(tg, b, ask);
      return true;
    }
    return false;
  }
  // A target's body cap (the test rig's limit applied) holds the request it replaces (design 6 item 7). E2-CFIX3:
  // by the cap's own measure (a photo's share, not its base64); the target's real limits hold when it renders its
  // own request. Shared by fail-over and the router ladder (E2-Z13 item 5).
  bool holdsBody(const tx::HeadBudget& b, const std::string& id) const {
    const uint32_t cap = capNow(capOf(b), b.floorHead);
    if (cap >= t_.ex.capBytes) return true;
    hlog::logf("plain(%s): fail-over skips %s: body %u B over its cap %u B", d_.chatKey.c_str(), id.c_str(),
               (unsigned)t_.ex.capBytes, (unsigned)cap);
    return false;
  }
  // E2-Z13 item 3: a round the ladder moved failed again and goes to another provider: its "... answered
  // instead" line is taken back (the failover line names the model that answers), and the turn reports no
  // ladder answer, so the binding keeps its last good selector and the pick (engine 1 moves the pick only when
  // the fall-back itself answered).
  void dropRouterMove() {
    if (t_.routerUsed.empty()) return;
    t_.switchLines.resize(t_.routerLineAt);
    t_.switchStored.resize(t_.routerStoredAt);
    t_.switchKept.resize(t_.routerKeptAt);   // a router move quotes nothing: switchQuotes stands
    t_.routerUsed.clear();
    t_.routerMovesPick = false;
  }
  void moveTo(FailoverTarget& tg, const tx::HeadBudget& b, const FailoverAsk& ask) {
    closeShare(ask.provider, ask.model);
    // The owner's copy pass (E2-COPYA): a fail-over for a passing fault says nothing to the person (the screen's
    // strip, the turn log and Usage show the backup); a refused key or credit is the person's to fix, so it is said,
    // by the one cause decision. The stored line is as before the pass, so "which model answered?" has an answer.
    std::string line = tg.notice, kept;
    if (line.empty() && ask.err == ExchangeErr::KeyRefused) {
      const orch::RefusalWords w =
          refusalWordsOf(ask.provider, t_.ex.billing, t_.ex.refusesModel, ask.httpStatus, t_.ex.parkBody);
      bool quoted = false;
      line = failoverLine(ask.provider, ask.httpStatus, w, t_.ex.reason, &quoted);
      if (quoted) kept = failoverLine(ask.provider, ask.httpStatus, w);
    }
    const std::string stored =
        tg.notice.empty() ? failoverLineStored(ask.provider, ask.err, ask.httpStatus, std::string(), tg.model) : tg.notice;
    if (!t_.switchStored.empty()) {
      if (!t_.switchLines.empty() && !line.empty()) {
        t_.switchLines += "\n";
        t_.switchKept += "\n";
      }
      t_.switchStored += "\n";
    }
    t_.switchLines += line;
    t_.switchKept += kept.empty() ? line : kept;
    t_.switchQuotes = t_.switchQuotes || !kept.empty();
    t_.switchStored += stored;
    event("failover:" + ask.provider + ">" + tg.provider + ":" + exchangeErrSlug(ask.err));
    hlog::logf("plain(%s): %s/%s failed (%s): the round goes to %s/%s", d_.chatKey.c_str(), ask.provider.c_str(),
               ask.model.c_str(), exchangeErrSlug(ask.err), tg.provider.c_str(), tg.model.c_str());
    takeHead(tg, b);
  }
  // Lane E2-PARK1 (engine 1's startPastParkedHead): the head is held before the turn's first request, so the
  // turn starts on the first head of the binding's order (the owner's rules for the held cause) and nothing
  // is sent to the held one. The person's line is the binding's (the episode's one notice, or none).
  Status startPast(const TurnInput& in) {
    const FailoverAsk& ask = in.startPast;
    std::vector<FailoverTarget> order;
    if (d_.failover) d_.failover(ask, order);
    t_.tried.push_back(ask.provider + "/" + ask.model);
    for (FailoverTarget& tg : order) {
      tx::HeadBudget b;
      if (!tx::budgetFor(tx::HeadKey{tg.provider, tg.model, tg.head.routed}, t_.ctx.profile, b).ok()) continue;
      if (!connectorResultsMayGo(tg.provider)) {   // lane E2-C2 round 3: the same check as a fail-over
        miss(tg.provider, NoAnswer::NotShared);
        continue;
      }
      closeShare(ask.provider, ask.model);   // nothing billed: its share is empty
      t_.switchLines = in.startLine;
      t_.switchStored = in.startStored;
      t_.switchQuotes = !in.startKept.empty();
      t_.switchKept = t_.switchQuotes ? in.startKept : in.startLine;
      event("startpast:" + ask.provider + ">" + tg.provider);
      hlog::logf("plain(%s): %s is held: the turn starts on %s/%s", d_.chatKey.c_str(), ask.provider.c_str(),
                 tg.provider.c_str(), tg.model.c_str());
      ++t_.moves;
      takeHead(tg, b);
      return Status::success();
    }
    t_.noneLeft = true;
    hlog::logf("plain(%s): %s is held and no fall-back is open: no request", d_.chatKey.c_str(), ask.provider.c_str());
    return Status::fail(Err::NotFound, "plain::PlainEngine::startPast");
  }
  void takeHead(FailoverTarget& tg, const tx::HeadBudget& b) {
    t_.tried.push_back(tg.provider + "/" + tg.model);
    ++t_.switches;
    t_.slot = tg.provider;
    t_.ctx.host = tg.host;
    t_.ctx.model = tg.model;
    t_.ctx.dialect = tg.dialect;
    t_.ctx.photosBlind = !tg.seesPhotos;   // blind: each photo as its line, never pixels (design 9); E2-FBK1: else Turn::unseen
    t_.setup.head = std::move(tg.head);
    t_.setup.cost = tg.cost;   // the spend guard prices what follows at the new head's rates
    t_.setup.wire = nullptr;
    if (t_.setup.photoInline) t_.setup.photo = t_.setup.photoInline;   // E2-PARK1: no upload for a fall-back
    t_.inlineOnly = true;   // E2-PHO1: no file id on a fall-back head: the earlier photos keep the inline budget
    dropWanted(c_);         // E2-PHO3: and no copy at the head that does not answer; its next own turn notes them again
    t_.suspectIds.clear();
    t_.photosDemoted.clear();   // E2-FBK1: the refusal was the head's before, never this one's, which gets its own resend
    t_.photosOverLimit.clear();   // nor was its size limit
    t_.headSaw.clear();
    t_.photoRefusalResent = false;
    t_.photosNew.clear();   // E2-PHO1: a refusal of the head before is never settled by this one
    t_.photos.thinkingOff = false;   // E2-MDL1: nor does it keep this head's own thinking out
    t_.photos.connectors = TurnPhotos::Connectors::Later;   // E2-CON1: nor is a connector's verdict its own (it carries none)
    t_.pendingBound = 0;   // round 3: nor its size bound (set only for the head that refused)
    t_.paidPrompt = 0;     // E2-BIG1: nor the price of its long request
    t_.sizeShed = false;   // the new head's own size refusal gets the photo rung once too
    t_.historyAtShed = t_.historyClimbs;
    sizedBy(b);
  }
  // What the head left was billed since it took over (the turn's totals less `base`).
  void closeShare(const std::string& provider, const std::string& model) {
    HeadShare s;
    s.provider = provider;
    s.model = model;
    const tx::TurnEndFacts& e = t_.end;
    s.promptTokens = e.promptTokens - t_.base.promptTokens;
    s.outputTokens = e.outputTokens - t_.base.outputTokens;
    s.cacheReadTokens = e.cacheReadTokens - t_.base.cacheReadTokens;
    s.cacheWriteTokens = e.cacheWriteTokens - t_.base.cacheWriteTokens;
    s.cacheWrite1hTokens = e.cacheWrite1hTokens - t_.base.cacheWrite1hTokens;
    s.longest = t_.paidPrompt;   // lastPromptTokens may be the head's before it
    s.requests = (uint16_t)(e.headRequests - t_.base.requests);
    t_.base.promptTokens = e.promptTokens;
    t_.base.outputTokens = e.outputTokens;
    t_.base.cacheReadTokens = e.cacheReadTokens;
    t_.base.cacheWriteTokens = e.cacheWriteTokens;
    t_.base.cacheWrite1hTokens = e.cacheWrite1hTokens;
    t_.base.requests = e.headRequests;
    t_.shares.push_back(std::move(s));
  }

  // E2-PHO1 (owner rule: no decision by a message's words): a 400 or 422 on a request that carried photos is checked
  // by behavior: the round goes once more with every photo it carried as its line (this turn only, the turn's only
  // such resend; its cost counts like any request). Answered by the same head: the photos new to the head (this
  // turn's own, never answered before) are kept as refused; the earlier ones show again next turn. Refused again, or
  // another head answers after a fall-over: nothing kept, nor of what a backup refuses (E2-FBK1): while it serves, each
  // message with that photo in view pays one refused request. A provider's size refusal (a 413, a window marker) and a body
  // over its cap are the photo rung's (shedPhotos): their line says "over the model limit", nothing is kept, and the
  // history climb keeps its turn.
  bool photoCheckDue(const ExchangeResult& ex) const {
    return ex.err == ExchangeErr::Other && !t_.photoRefusalResent && !t_.plan.attached.empty() &&
           (ex.httpStatus == 400 || ex.httpStatus == 422);
  }
  bool refusedParts() { return connectorsRefused() || photosRefused() || thinkingRefused(); }   // the photos as lines first
  // Lane E2-CON1 (plain/connector_watch.h): a refusal of a request that carried the owner's connectors is checked first, as a
  // dead one refuses each message: once more without them (or without the one on trial). Refused again: they come back, and the
  // photos and the account are asked as before. A 422 and a 424 are other providers' words for the same refusal.
  bool connectorCheckDue(const ExchangeResult& ex) const {
    const int s = ex.httpStatus;
    return ex.err == ExchangeErr::Other && (s == 400 || s == 422 || s == 424) && !ex.modelUnusable &&
           t_.photos.connectors != TurnPhotos::Connectors::Checked && t_.plan.connectors;
  }
  void connectorsAnswered() {
    TurnPhotos::Connectors& c = t_.photos.connectors;
    if (t_.plan.connectors || c == TurnPhotos::Connectors::Open) connectorWatch.answered(t_.ctx.startedMs);
    if (c != TurnPhotos::Connectors::Checked) c = TurnPhotos::Connectors::Later;
  }
  bool connectorsRefused() {
    TurnPhotos& tp = t_.photos;
    if (!connectorCheckDue(t_.ex)) {
      if (t_.ex.err != ExchangeErr::Other || tp.connectors != TurnPhotos::Connectors::Open) return false;
      connectorWatch.undo();
      tp.connectors = TurnPhotos::Connectors::Checked;
      return false;
    }
    if (thinkingRefused()) return true;   // alone first: it is bound to the tools, so it could not go with them unseen
    tp.thinkingOff = tp.thinkingOff || t_.plan.thinking;
    tp.connectors = TurnPhotos::Connectors::Open;
    connectorWatch.refused(t_.ctx.startedMs);
    hlog::logf("plain(%s): refused %d with connectors: asked once more without", d_.chatKey.c_str(), t_.ex.httpStatus);
    return true;
  }
  bool photosRefused() {
    if (!photoCheckDue(t_.ex)) return false;
    demotePhotos();
    if (t_.photos.connectors == TurnPhotos::Connectors::Checked)   // E2-CON1: with the photos as lines they may be the cause too
      t_.photos.connectors = t_.rounds ? TurnPhotos::Connectors::Later : TurnPhotos::Connectors::First;
    if (t_.plan.thinking) t_.photosNew.clear();   // E2-MDL1: the thinking goes with them, so no photo is taken as the cause
    hlog::logf("plain(%s): photos refused %d: %u as lines", d_.chatKey.c_str(), t_.ex.httpStatus,
               (unsigned)t_.plan.attached.size());
    return true;
  }
  // Lane E2-MDL1 (the coordinator's ruling of 22 Dec 2026): a plain 400 on a request that carried bound thinking, after the
  // photo and file rules: the round goes once more without the turn's thinking, and so does the rest of the turn. By the
  // status and by what the request carried, never by the body's words (Anthropic gives this refusal no code). Refused
  // again, it is the person's line as any 400: the next request carries none, so this never asks twice.
  bool thinkingCheckDue(const ExchangeResult& ex) const {
    return ex.err == ExchangeErr::Other && ex.httpStatus == 400 && !ex.modelUnusable && t_.plan.thinking;
  }
  bool thinkingRefused() {
    if (!thinkingCheckDue(t_.ex)) return false;
    t_.photos.thinkingOff = true;
    hlog::logf("plain(%s): refused 400 with thinking: asked once more without it", d_.chatKey.c_str());
    return true;
  }
  // E2-PHO1, by status alone (404) on a request that named file ids: every id it named is forgotten, and the round goes
  // once more with fresh ones. E2-PHO2: not on a head that did not know its model at its last such request (Anthropic
  // answers a gone model and a gone file alike): the round goes once more with the photos as their lines. Refused again:
  // the model, and nothing was uploaded or forgotten for it; answered: the ids were the cause, and commitPhotos forgets them.
  // E2-PHO4: the Cumulo router says it by its reason: a number it does not know (404), or, a router of before the copies, no
  // file id at all (400). With another reason the refusal is not about a photo's copy.
  bool lostIds(int status) {
    const std::string& why = t_.ex.routerReason;
    const bool unknown = why == "image_file_unknown" || why == "image_source_not_allowed";
    if (!why.empty() && !unknown) return false;
    if (unknown) status = 404;
    if (status != 404 || providers::imageparts::goneHead != headMark())
      return providers::imageparts::forgetFileIdsOn404(t_.ctx.chatKey, t_.plan.fileIds, status);
    demotePhotos();
    t_.photosNew.clear();   // no photo is taken as refused
    t_.suspectIds = t_.plan.fileIds;
    return true;
  }
  // That memory: a head that names ids and whose provider does not know its model, until it answers (imageparts::goneHead;
  // one place, so a fall-back's own unknown model never takes it).
  void noteGoneHead() const {
    uint32_t& gone = providers::imageparts::goneHead;
    if (t_.ex.modelUnusable && namesIds()) gone = headMark();
    else if (t_.ex.err == ExchangeErr::None && gone == headMark()) gone = 0;
  }
  // The photos of the request that was refused go as their lines for the rest of the turn, and no other rides in it at this head:
  // one refused next would end the turn, as the round goes once more only once (lane E2-FIX650, item 107).
  void demotePhotos() {
    t_.photoRefusalResent = t_.render.photosOff = true;   // the resend inside this ask reads the render input
    t_.refusedHead = headKey();
    t_.photosNew.clear();
    for (const std::string& ref : t_.plan.attached) {
      t_.photosDemoted.push_back(ref);
      t_.refusedNow.push_back(ref);   // the render input's list: the resend inside this ask reads it
      if (std::find(t_.arrivals.begin(), t_.arrivals.end(), ref) != t_.arrivals.end() &&
          std::find(t_.photos.everSent.begin(), t_.photos.everSent.end(), ref) == t_.photos.everSent.end())
        t_.photosNew.push_back(ref);
    }
  }
  // The photo rung (exchange.h ClimbAsk::photoRung): a size refusal sheds every photo the request carried, once a turn (and
  // remembers, for this chat and head until a restart, half their stored bytes as the earlier photos' bound, so the
  // next turns do not send the same refused size); a body over its cap sheds the oldest one still carried.
  bool shedPhotos(Climb why) {
    if (why == Climb::Refused && t_.sizeShed) return false;
    std::vector<std::string>& over = t_.photosOverLimit;
    const size_t before = over.size();
    for (const std::string& ref : t_.plan.attached) {
      if (std::find(over.begin(), over.begin() + before, ref) != over.begin() + before) continue;
      over.push_back(ref);
      if (why == Climb::OverCap) break;   // the oldest first (the request's own order)
    }
    const size_t shed = over.size() - before;
    if (!shed) return false;
    if (why == Climb::Refused) {   // review 4: proposed now, set only when the resend proves the photos were the cause
      t_.sizeShed = true;
      t_.pendingBound = std::max<uint32_t>(t_.openPhotoBytes / 2, std::max(tx::kInlinePhotoBytesInViewMax, (size_t)t_.newestEarlierBytes));
      t_.historyAtShed = t_.historyClimbs;
    }
    hlog::logf("plain(%s): %u photos as lines (climb %d)", d_.chatKey.c_str(), (unsigned)shed, (int)why);
    return true;
  }
  // The resend was answered: by the head that refused, the photos new to the head were the cause; kept in head.json
  // (bounded, oldest out). None of them new: nothing is kept and no id is forgotten (lane E2-FIX612: a lost id is a 404,
  // forgetFileIdsOn404's; a 400 says nothing of the copies), so each message pays one refused request, no upload.
  // Review 4: an answered request settles the size bound: proposed by a size refusal and answered with the history as
  // it was (the photos were the cause): set; a turn that carried more photo bytes than the bound and was answered with
  // none shed: the bound is lifted.
  std::string headKey() const { return t_.ctx.host + "/" + t_.ctx.model; }   // the head that answers now
  uint32_t headMark() const { return fnv1a(2166136261u, headKey()); }
  void settleSizeBound() {
    const std::string head = headKey();
    if (t_.pendingBound && t_.historyClimbs == t_.historyAtShed) {
      c_.sizeBoundHead = head;
      c_.sizeBoundBytes = t_.pendingBound;
    } else if (!t_.sizeShed && c_.sizeBoundBytes && c_.sizeBoundHead == head && t_.plan.sentBytes > c_.sizeBoundBytes) {
      c_.sizeBoundBytes = 0;
    }
    t_.pendingBound = 0;
  }
  void settleRefused() {
    settleSizeBound();
    const bool sameHead = t_.refusedHead == headKey();
    // review d: several new ones: this turn only; E2-FBK1: so is a backup's refusal: his own head may take the photo.
    if (!sameHead || t_.switches || t_.photosNew.size() != 1) t_.photosNew.clear();
    for (const std::string& ref : t_.photosNew)
      if (std::find(c_.head.refusedPhotos.begin(), c_.head.refusedPhotos.end(), ref) == c_.head.refusedPhotos.end()) {
        if (c_.head.refusedPhotos.size() >= tx::kHeadMaxRefusedPhotos) c_.head.refusedPhotos.erase(c_.head.refusedPhotos.begin());
        c_.head.refusedPhotos.push_back(ref);
      }
    if (!t_.photosNew.empty()) {
      dropWanted(c_);   // E2-PHO3: a photo not shown again needs no copy; the next turn notes the others
      hlog::logf("plain(%s): %u photos kept refused", d_.chatKey.c_str(), (unsigned)t_.photosNew.size());
    }
    t_.photosNew.clear();
  }

  void account(const ExchangeResult& ex) {
    noteFirst(ex);   // E2-DRM1: before the count moves
    t_.end.headRequests += ex.requests;
    t_.lost.prompt += ex.lost.prompt, t_.lost.output += ex.lost.output;   // E2-UNA2
    if (ex.requests) {
      c_.head.lastReqAt = epoch();
      t_.end.exchanges.push_back(exchangeFacts(ex));   // with the request by reference (RB-E3)
    }
    const orch::TokenUsage& u = ex.step.usage;
    if (ex.requests)   // one line per answered request: the cache split as the provider billed it (E2-CACHE)
      hlog::logf("plain(%s): usage in=%u cacheR=%u cacheW=%u cacheW1h=%u out=%u", d_.chatKey.c_str(), (unsigned)u.promptTokens,
                 (unsigned)u.cacheReadTokens, (unsigned)u.cacheWriteTokens, (unsigned)u.cacheWrite1hTokens,
                 (unsigned)u.completionTokens);
    t_.end.promptTokens += u.promptTokens;
    t_.end.outputTokens += u.completionTokens;
    t_.end.cacheReadTokens += u.cacheReadTokens;
    t_.end.cacheWriteTokens += u.cacheWriteTokens;
    t_.end.cacheWrite1hTokens += std::min(u.cacheWrite1hTokens, u.cacheWriteTokens);
    keepServed(t_.end.servedModel, u.servedModel);   // E2-P-SURF: the usage rows name it
    // The guards' inputs: size counts every prompt token (cached ones too); spend prices them. An
    // answer that reports no usage at all still counts: by its bytes (about 3.5 B a token,
    // kDefaultRequestTokens' rule; the exchange's noUsage, E2-UNA1), named by an event (ruling 79 item 1).
    RequestTokens rt{u.promptTokens, u.completionTokens, u.cacheReadTokens, u.cacheWriteTokens, u.cacheWrite1hTokens, u.maxRequestIn};
    const bool answered = ex.requests && (ex.err == ExchangeErr::None || ex.err == ExchangeErr::Cut);
    // Compaction's hot trigger reads the last answered request's whole prompt, never the turn's sum
    // (ruling 91 T4-ADV-01): maxRequestIn is input plus cache in every provider's meaning.
    // Lane E2-BIG1: nor what connectors gave the model inside the answer: the next request shows a head of it, or nothing.
    // Lane E2-SML5: nor a lost try or a refused answer beside it: the conversation's last request is the one that was answered.
    const bool own = answered && ex.step.ran.empty() && !ex.usageMissing;
    if (own && u.maxRequestIn) t_.end.lastPromptTokens = c_.lastRequest[t_.switches != 0].whole;
    t_.paidPrompt = std::max(t_.paidPrompt, u.maxRequestIn);
    if (ex.usageMissing) event("usage:missing");
    const uint64_t size = (uint64_t)t_.sizeTokens + rt.prompt + rt.cacheRead + rt.cacheWrite;
    t_.sizeTokens = (uint32_t)std::min<uint64_t>(size, UINT32_MAX);
    t_.end.microUsd = (uint32_t)std::min<uint64_t>((uint64_t)t_.end.microUsd + requestMicroUsd(t_.setup.cost, rt), UINT32_MAX);
    takePark(ex);
    notePending(ex);
    t_.failOver |= ex.failOver;
    noteUnusable(ex);
  }

  // E2-DRM1: the turn's first request, when it went out once and clean on stable marks, for the daily check's
  // record: the prefix it found cached or wrote, and the lifetime its marks asked for.
  void noteFirst(const ExchangeResult& ex) {
    t_.first.hour = t_.longCache;   // the lifetime in force, clean or not (a touch's record carries it too)
    if (!cleanFirstRequest(ex, t_.end.headRequests, t_.switches, d_.stablePrefix)) return;
    const orch::TokenUsage& u = ex.step.usage;
    t_.first.read = u.cacheReadTokens;
    t_.first.prefix = (uint32_t)std::min<uint64_t>((uint64_t)u.cacheReadTokens + u.cacheWriteTokens, UINT32_MAX);
  }

  // R2: the head that said it does not know its model, never the configured one.
  void noteUnusable(const ExchangeResult& ex) {
    if (ex.modelUnusable && !t_.modelUnusable) {
      t_.unusableProvider = slotNow();
      t_.unusableModel = t_.ctx.model;
    }
    t_.modelUnusable |= ex.modelUnusable;
  }

  // E2-REP1 (review F): an answered exchange's spend counts toward the limits now (EngineDeps::pendingSpend).
  void notePending(const ExchangeResult& ex) {
    const orch::TokenUsage& u = ex.step.usage;
    if (!d_.pendingSpend || !ex.requests || (u.empty() && !u.cacheReadTokens && !u.cacheWriteTokens)) return;
    d_.pendingSpend(slotNow(), t_.ctx.model, u);
  }

  // E2-FIX14: the refusal the binding hands the shared park. E2-P-FO: the first head's in parkHost;
  // E2-REP1: a fallback head's in fallbackRefusals, so the binding parks it too.
  void takePark(const ExchangeResult& ex) {
    if (!ex.parkHost) return;
    if (t_.switches) {
      event("park:fallback");
      TurnOutcome::FallbackRefusal r;
      r.provider = slotNow();
      r.keyFp = t_.setup.head.key ? orch::parkKeyFingerprint(t_.setup.head.key()) : 0;
      r.status = ex.httpStatus;
      r.text = ex.parkBody;
      r.billing = ex.billing;
      r.model = ex.refusesModel;
      t_.fallbackRefusals.push_back(std::move(r));
      return;
    }
    t_.parkHost = true;
    t_.parkStatus = ex.httpStatus;
    t_.parkBilling = ex.billing;
    t_.parkModel = ex.refusesModel;
    t_.parkText = ex.parkBody;
  }

  // Nothing came from the model: the exchange's one plain line ends the turn.
  Status failed(ExchangeErr err, const Status& st) {
    // Lane E2-BIG1: said behind the message, or the model reads it as unanswered and fetches the same again at every later one.
    // Not when words the model already wrote go out: then he has a reply (review B9).
    if (err == ExchangeErr::TooLong && !replyOf()) (void)note(texts::device_notes::kAnswerTooLong, tx::NoteClass::Limit);
    heldRoundFailed();
    if (t_.lastRound && t_.trip != GuardTrip::None) {   // the guard stopped the turn, not the provider
      t_.cause = std::string("limit:") + guardTripSlug(t_.trip);
      setLimitLine();
      if (err != t_.ex.err) t_.ex.err = err;
      return st;
    }
    t_.cause = std::string("provider:") + exchangeErrSlug(err);   // a held reply goes out: settle()
    if (afterCut() && !t_.held) {
      cutReply(t_.interim);
    } else if (t_.ex.errorLine.empty()) {
      failLine(err);
    } else {
      std::string kept, line = personLine(err, kept);
      const std::string rest = wholeFailure();
      if (!rest.empty() && !kept.empty()) line.swap(kept), kept.clear();   // no service's own words in the whole account
      setStatus(StatusLine::ProviderError, line + rest, &t_.ex.errorLineStored, kept);
    }
    if (err != t_.ex.err) t_.ex.err = err;
    return st;
  }

  // Lane E2-M1: the device could not make, send or read the request for its own memory. Every head
  // would fail the same way, so the turn moves to none: it ends with the memory line (kept since boot,
  // no allocation), and its e item says "memory", never a provider.
  bool memoryFailed() const { return t_.ex.localMemory && t_.ex.err != ExchangeErr::Cut; }   // a cut answer in hand goes
  // Round 2: a held reply that goes out is the turn's answer (ruling 59 item 5), with no resend line (finding F7);
  // after effects that landed, the memory line carries the existing "only this was changed" note (finding F7).
  Status noMemory() {
    heldRoundFailed();
    t_.localMemory = true;
    event("memory");
    if (t_.ex.err == ExchangeErr::None) t_.ex.err = ExchangeErr::Transport;   // the exchange's own state refused: no answer
    if (replyOf()) {   // round 3 (finding A): only a reply that will really go out (replyOf, as settle reads it)
      t_.cause = kCauseReply;
      if (afterCut() && !t_.held) cutReply(t_.interim);
      return Status::success();
    }
    t_.cause = "memory";
    // E2-COPYA (review C8): after an effect landed the memory line says no "send again"; the heads-up says to check
    // (when the slot is free for it: a truth note or a receipt may hold it already).
    const bool noted = landedNote();
    setStatusRef(StatusLine::CrashNotice, noted || effectsLanded() ? c_.memoryLandedLine : c_.memoryLine);
    return Status::success();
  }
  // An effect of this turn landed (a call in the turn's writes).
  bool effectsLanded() const {
    for (const tx::Item& it : t_.writes)
      if (it.kind == tx::ItemKind::Call) return true;
    return false;
  }
  // The person's line for a failed exchange with no line of its own, and its stored form as before the pass (no
  // provider words). After an effect landed no class's line says to resend; a member's chat gets the member forms
  // (the copy pass's third read: by the class, the effects and the chat, never by the line's text).
  void failLine(ExchangeErr err) {
    const std::string slug = providerSlugOf(t_.ctx, t_.setup.head);
    const std::string stored = exchangeLineStored(err, slug, 0);
    setStatus(StatusLine::ProviderError,
              exchangeLine(err, slug, 0, orch::RefusalWords::Key, std::string(), LineFor{effectsLanded(), t_.memberLines}) +
                  wholeFailure(),
              &stored);
  }
  // The exchange's own line, or the same class's landed or member form; an unknown model keeps its line for the owner
  // and gets the member form in a member's chat. `kept`: filled when the line quotes the service's own words (the fact,
  // from where they are put in): the same line without them.
  std::string personLine(ExchangeErr err, std::string& kept) const {
    const ExchangeResult& ex = t_.ex;
    const bool landed = effectsLanded();
    if (t_.memberLines) hlog::accountHidden(t_.ctx.chatId, ex.errorLine);   // E2-SML2: the owner's form, for his log
    if (ex.modelUnusable)   // the provider no longer knows the model: a member gets no owner-only step
      return t_.memberLines ? person_lines::memberRefused(servicePhraseOf(providerSlugOf(t_.ctx, t_.setup.head)))
                            : ex.errorLine;
    const std::string slug = providerSlugOf(t_.ctx, t_.setup.head);
    const bool own = !landed && !t_.memberLines;   // the exchange's own line
    bool quoted = own && ex.quotes;
    const LineFor f{landed, t_.memberLines, &quoted};
    const std::string line = own ? ex.errorLine : exchangeLine(err, slug, ex.httpStatus, ex.words, ex.reason, f);
    if (quoted) kept = exchangeLine(own ? ex.err : err, slug, ex.httpStatus, ex.words, std::string(), f);
    return line;
  }
  // An effect landed this turn before the memory line ended it: said after the memory line in the same message,
  // in the truth check's words with no tool name (the owner's copy pass, E2-COPYA); the log names the tools.
  // The stored form keeps the tools that landed (texts.h, as before the pass), so the model can say what was done.
  bool landedNote() {
    if (t_.status != StatusLine::None) return false;   // a truth note or a receipt already holds the slot
    namespace dn = texts::device_notes;
    std::string what;
    size_t calls = 0;
    for (const tx::Item& it : t_.writes) {
      if (it.kind != tx::ItemKind::Call) continue;
      if (++calls <= 3) what += (what.empty() ? "" : "; ") + it.n;
    }
    if (!calls) return false;
    if (calls > 3) what += dn::kAndMore + std::to_string(calls - 3) + dn::kMore;
    const std::string stored = std::string(dn::kNotePrefix) + dn::kOnlyDone + what;
    setStatus(StatusLine::NothingSaved, landedNoteLine(), &stored);
    return true;
  }

  // A held reply whose extra round failed goes out (settle()): the holding seam sees it once more, as
  // the reply that is delivered, so a failed-write receipt it owes still rides out (RB-G1).
  void heldRoundFailed() {
    if (!t_.held || !d_.hooks) return;
    DeliverCtx dc;
    dc.turn = &t_.ctx;
    dc.text = &t_.heldText;
    dc.held = true;
    dc.cut = true;
    takeStatus(d_.hooks->runBeforeDeliver(dc));
    checkLater(true);
  }
  // The reply's check is due once it went out: the text that does (replyOf: with a blank answer a held reply or the words beside
  // the calls, E2-INT630). It judges the turn as it stands here, before the reply's own step is stored: a call that step still
  // held never ran, and is no write that failed.
  void checkLater(bool wasCut) {
    const std::string* goes = replyOf();
    t_.checkDue = true;
    t_.checkCut = wasCut;
    t_.checked = goes ? goes : &t_.answer;
    t_.checkBelow = c_.nextQ;
  }

  // A cut answer: its text is delivered with the cut line; its calls are never run. Unless it is gone on from.
  Status cut(bool& again) {
    if (goesOn()) return goOn(again);
    ++t_.rounds;
    t_.answer.swap(t_.ex.step.text);   // in hand before anything is stored, never copied
    cutReply(t_.answer);
    const Status st = storeAnswer(t_.ex.step, true, t_.answer);
    return st.ok() ? answerCut() : st;
  }

  // A cut answer's words are the reply: the cut line behind them (his "continue" goes on from there), and the seams.
  void cutReply(const std::string& words) {
    t_.cause = "cut";
    const std::string stored = exchangeLineStored(ExchangeErr::Cut, std::string(), 0);
    setStatus(StatusLine::CutAnswer, exchangeLine(ExchangeErr::Cut, std::string(), 0), &stored);
    checkLater(true);
    if (!d_.hooks) return;   // the holding seam sees a cut answer too; it cannot hold one
    DeliverCtx dc;
    dc.turn = &t_.ctx;
    dc.text = &words;
    dc.held = t_.held;
    dc.cut = true;
    takeStatus(d_.hooks->runBeforeDeliver(dc));
  }

  // The overflow ladder (tx::nextRung), one rung per call; false when no rung is left. Rung 1
  // and 2 climb only when they change what renders. Rung 3 omits the fewest oldest turns that
  // free what the body is over its cap (and the omission line's own bytes), and climbs again
  // with more turns while the body is still over and omissible turns remain; a refusal knows
  // no size, so there it omits every omissible turn.
  bool climb(const ClimbAsk& ask) {
    LadderState& l = t_.ladder;
    if (ask.photoRung) return shedPhotos(ask.why);   // E2-PHO1: the photo rung (exchange.h ClimbAsk::photoRung)
    if (ask.lastRung) return omitNewer(ask);         // E2-CURG: after the photos too
    const bool over = ask.why == Climb::OverCap;
    // Compaction first, once a turn, then the prioritized trim (ruling 105 item 3); on a provider's
    // "too long" it is the one compaction before the one retry (ruling 106 item 4).
    if (compactInTurn()) {
      ++t_.historyClimbs;   // E2-PHO1 review 4: the history changed
      return !summedUp();
    }
    bool climbed = false;
    const uint64_t closedTo = over ? closedStubThrough(ask) : 0;
    if (closedTo > l.closedThrough) {
      l.closedThrough = closedTo;   // (1) the closed turns' bulk as stubs, oldest first, as far as needed
      c_.ladderLine = std::max(c_.ladderLine, closedTo);   // a turn that keeps an untold note whole stands below it
      climbed = true;
    } else if (over && openBulkBelow(rungTwoThrough())) {
      l.stubThrough = rungTwoThrough();   // (2) this turn's bulk and outside results older than the newest two rounds
      climbed = true;
    } else {
      const size_t need = over && ask.bodyBytes > ask.bodyCap ? ask.bodyBytes - ask.bodyCap + kOmissionLineRoom
                                                             : std::numeric_limits<size_t>::max();
      climbed = omitOldest(need);   // (3) one omission line, never the newest 6 owner turns
      if (climbed) refreezeIfOmitted();
      // (4) lane E2-CURE: nothing else is left: this turn's results oldest first, as far as needed, never the newest round's.
      if (!climbed && over) climbed = stubOpenTurn(need);
    }
    if (climbed) event("change:ladder");
    t_.historyClimbs += climbed;
    return climbed;
  }
  static constexpr size_t kOmissionLineRoom = 160;   // the line and its block (under 120 B of text)

  // Inside a turn: compaction first, once, before rung 3 omits turns or a provider's "too long" is
  // retried; the system text is composed again with the new summary (a change point, logged).
  bool compactInTurn() {
    if (!compactFirst(Urgency::Now)) return false;
    return compose().ok() && wired().ok();
  }

  // Rung 2's line: the item before the newest two rounds of the open turn (0: none yet).
  uint64_t rungTwoThrough() const {
    const size_t n = t_.roundStart.size();
    return n > 2 ? t_.roundStart[n - 2] - 1 : 0;
  }
  // Lane E2-CURE: whether the ladder shortens an item of the open turn: a long argument (RB-H81), a bulk result, and an outside
  // one (a page of a document, a web page), whose stub names the call and how to see it again.
  static bool openShortens(const tx::Item& it) {
    return it.kind == tx::ItemKind::Call ? !it.st.empty() : it.cls != tx::ResultClass::Receipt && !it.st.empty();
  }
  static size_t shortFrees(const tx::Item& it) {   // what its short form saves
    const size_t whole = it.kind == tx::ItemKind::Call ? it.args.size() : it.handle.empty() ? it.x.size() : it.bytes;
    return openShortens(it) && whole > it.st.size() ? whole - it.st.size() : 0;
  }
  // Rung 4: the line moves over the open turn's results until `need` bytes are free. The newest round's stay whole: the model
  // has not read them yet, and a short form says that it has.
  bool stubOpenTurn(size_t need) {
    const uint64_t unread = t_.roundStart.empty() ? 0 : t_.roundStart.back();
    uint64_t to = t_.ladder.stubThrough;
    size_t freed = 0;
    tx::Item& it = t_.read;
    for (size_t i = 0; i < d_.arena->count() && freed < need; ++i) {
      tx::ArenaEntry e;
      if (!d_.arena->header(i, e).ok() || e.turn != t_.ctx.turn || e.q <= t_.ladder.stubThrough || e.q >= unread) continue;
      if ((e.kind != tx::ItemKind::Result && e.kind != tx::ItemKind::Call) || !d_.arena->get(i, it).ok()) continue;
      if (const size_t n = shortFrees(it)) freed += n, to = e.q;
    }
    if (!freed) return false;
    t_.ladder.stubThrough = to;
    return true;
  }
  // Open-turn bulk still whole between rung 2's line and `through`: what rung 2 would stub now.
  bool openBulkBelow(uint64_t through) const {
    if (through <= t_.ladder.stubThrough) return false;
    tx::Item& it = t_.read;
    for (size_t i = 0; i < d_.arena->count(); ++i) {
      tx::ArenaEntry e;
      if (!d_.arena->header(i, e).ok() || e.turn != t_.ctx.turn) continue;
      if (e.kind != tx::ItemKind::Result && e.kind != tx::ItemKind::Call) continue;
      if (e.q <= t_.ladder.stubThrough || e.q > through || !d_.arena->get(i, it).ok()) continue;
      if (openShortens(it)) return true;
    }
    return false;
  }

  // Rung 1's line (lane E2-FIX9, ruling 81: nothing leaves the request that does not have to): the closed turns'
  // bulk results and long arguments become stubs oldest first, only until what they free brings the body down to
  // kLadderLowPercent of its cap (each counted as its text, a lower bound of what the wire frees: escapes only add);
  // the next climb goes further when that was not enough. The line then stays (ChatState::ladderLine) while the
  // turns after it grow back to the cap, so they share one cached prefix instead of a line that moves every turn.
  // Every one of them when the size is not known; the line as it stands when none is left. Lane E2-RPT2: a helper's report too
  // (noteShown), above the line alone: the stub pointer does not shorten one. Never from the note on that this turn is to tell.
  static constexpr size_t kLadderLowPercent = 75;
  uint64_t closedStubThrough(const ClimbAsk& ask) const {
    const size_t need = ask.bodyBytes > ask.bodyCap ? ask.bodyBytes - ask.bodyCap * kLadderLowPercent / 100 : kNotBulk;
    const std::vector<uint64_t> listed = foldListed();
    size_t freed = 0;
    uint64_t to = t_.ladder.closedThrough;
    for (size_t i = 0; i < d_.arena->count() && freed < need; ++i) {
      tx::ArenaEntry e;
      if (!d_.arena->header(i, e).ok() || e.q <= t_.ladder.closedThrough || e.q > c_.lastClosedQ) continue;
      if (keepsWhole(e.q)) break;
      const size_t frees = stubFrees(i, e, listed);
      if (frees == kNotBulk) continue;
      freed += frees;
      to = e.q;
    }
    return to;
  }
  static constexpr size_t kNotBulk = std::numeric_limits<size_t>::max();
  // The items a tool fold's list already shows as stubs, sorted: stubbing them again frees nothing.
  std::vector<uint64_t> foldListed() const {
    std::vector<uint64_t> listed;
    tx::Item& it = t_.read;
    for (size_t i = 0; i < d_.arena->count(); ++i) {
      tx::ArenaEntry e;
      if (d_.arena->header(i, e).ok() && e.kind == tx::ItemKind::PointerMove && d_.arena->get(i, it).ok() && tx::stubList(it))
        listed.insert(listed.end(), it.sup.begin(), it.sup.end());
    }
    std::sort(listed.begin(), listed.end());
    return listed;
  }
  // What rendering one closed item as its stub frees (its whole text less the stub); kNotBulk for an item rung 1 does
  // not stub (no bulk result, no long argument, no saved report, or one that a fold lists or the pointer covers already).
  size_t stubFrees(size_t index, const tx::ArenaEntry& e, const std::vector<uint64_t>& listed) const {
    tx::Item& it = t_.read;
    if (e.kind == tx::ItemKind::DeviceNote) {
      const size_t shown = d_.arena->get(index, it).ok() ? noteShown(it, e.q) : 0;
      return shown && shown < it.x.size() ? it.x.size() - shown : kNotBulk;
    }
    if ((e.kind != tx::ItemKind::Result && e.kind != tx::ItemKind::Call) || e.q <= c_.head.stub) return kNotBulk;
    if (!d_.arena->get(index, it).ok() || std::binary_search(listed.begin(), listed.end(), e.q)) return kNotBulk;
    const bool bulk = e.kind == tx::ItemKind::Call ? !it.st.empty() : it.cls == tx::ResultClass::Bulk;
    if (!bulk) return kNotBulk;
    const size_t whole = e.kind == tx::ItemKind::Call ? it.args.size() : shownBytes(it);
    return whole > it.st.size() ? whole - it.st.size() : 0;
  }

  // What one stored item adds to the request, at least: the text it shows, with no wire's
  // framing (an owner text with its stamp, an assistant text, a device note, a call's id, name
  // and arguments, a result as it shows: its stub when stubbed or outside, else the receipt or
  // the whole bulk), nothing for the items no wire renders (t, i, x, d, e, s; k of a closed
  // turn). Rung 3 sizes its omission with it: a lower bound on every wire, so the turns it omits
  // always free what the body is over (framing and JSON escapes only add), and never a sum of
  // stored lines, whose keys and stub copies count bytes the request does not carry.
  size_t renderedBytes(size_t index, const tx::ArenaEntry& e) const {
    if (!rendersText(e.kind)) return 0;
    tx::Item& it = t_.read;
    if (!d_.arena->get(index, it).ok()) return 0;
    if (e.kind == tx::ItemKind::User) return it.x.size() + stampBytes(it);
    if (e.kind == tx::ItemKind::Call) return it.id.size() + it.n.size() + tx::shownArgs(it, showFacts()).size();
    if (e.kind == tx::ItemKind::Result) return shownBytes(it);
    return e.kind == tx::ItemKind::DeviceNote ? noteShown(it, t_.ladder.closedThrough) : it.x.size();
  }
  static bool rendersText(tx::ItemKind k) {
    return k == tx::ItemKind::User || k == tx::ItemKind::Assistant || k == tx::ItemKind::Call ||
           k == tx::ItemKind::DeviceNote || k == tx::ItemKind::Result;
  }
  size_t stampBytes(const tx::Item& u) const {
    char stamp[tx::kStampMaxBytes];
    return tx::messageStamp(u.t, u.tzMinutes, t_.ctx.dayStartMin, stamp, sizeof stamp).ok() ? std::strlen(stamp) : 0;
  }
  // The stub rule's facts for this request as the ladder stands (the stub lists are not read: a
  // folded item counts whole, as the results always did here).
  tx::ShowFacts showFacts() const {
    tx::ShowFacts f;
    f.pointer = std::max(c_.head.stub, t_.ladder.closedThrough);
    f.openTurn = t_.ctx.turn;
    f.ladderStubThrough = t_.ladder.stubThrough;
    f.stubConnectors = &t_.ladder.stubConnectors;   // lane E2-C2 round 3
    return f;
  }
  // A result as it shows: its stub when stubbed or outside, else the receipt or the whole bulk.
  size_t shownBytes(const tx::Item& r) const {
    const bool stub = r.cls == tx::ResultClass::Outside ||
                      (r.cls == tx::ResultClass::Bulk && (r.q <= c_.head.stub || r.q <= t_.ladder.closedThrough));
    if (stub) return r.st.size();
    return r.cls == tx::ResultClass::Receipt || r.handle.empty() ? r.x.size() : r.bytes;
  }

  // The turns in RAM as they stand, oldest first (tx::TurnWalk), numbered by place: what each adds to the request, and the last
  // item of each. Their own numbers decide nothing here: one that stood behind its neighbours once left nothing to leave out.
  void turnsHere(std::vector<tx::TurnSpan>& spans, std::vector<uint64_t>& lastQ) const {
    tx::ArenaEntry e;
    bool begins = true;
    for (size_t i = 0; i < d_.arena->count(); ++i) {
      if (!d_.arena->header(i, e).ok()) continue;
      begins |= e.begins;
      if (tx::ofNoTurn(e.kind, e.turn)) continue;
      if (begins) {
        spans.push_back(tx::TurnSpan{(uint32_t)spans.size() + 1, false, 0, e.t});
        lastQ.push_back(0);
      }
      begins = false;
      spans.back().owner |= e.kind == tx::ItemKind::User;
      spans.back().bytes += renderedBytes(i, e);
      lastQ.back() = e.q;
    }
  }
  // Rung 3: the oldest whole turns that free at least `need` more bytes than the turns it
  // already left out; false when no further turn may go. `newest`: the last rung (omitNewer).
  bool omitOldest(size_t need, bool newest = false) {
    std::vector<tx::TurnSpan> spans;
    std::vector<uint64_t> lastQ;
    turnsHere(spans, lastQ);
    uint32_t done = 0;   // turns already left out: the body no longer carries them
    for (; done < spans.size() && lastQ[done] <= t_.ladder.omitThrough; ++done)
      if (need != std::numeric_limits<size_t>::max()) need += spans[done].bytes;
    uint32_t n = 0;
    if (newest) {
      for (size_t freed = 0; n < spans.size() && lastQ[n] < t_.firstQ && freed < need; ++n) freed += spans[n].bytes;
    } else if (!tx::omissionSpan(spans, need, n).ok()) {
      return false;
    }
    while (n > done && keepsWhole(lastQ[n - 1])) --n;
    if (n <= done) return false;
    return omit(lastQ[n - 1]);
  }
  // Lane E2-CURG, the last rung (exchange.h ClimbAsk::lastRung): nothing else can go and this message would stay unanswered.
  // Earlier turns whatever they are, his newest six messages too, oldest first and no more than needed, never this turn. After
  // a provider's refusal the size it takes is not known: all of them, unless what they hold is next to nothing. Not for a report
  // told a second time (TurnInput::untold): that result goes out as it is then, and his newest messages stay.
  bool omitNewer(const ClimbAsk& ask) {
    if (t_.untold) return false;
    size_t need = ask.bodyBytes > ask.bodyCap ? ask.bodyBytes - ask.bodyCap + kOmissionLineRoom : 1;
    if (ask.why == Climb::Refused) {
      std::vector<tx::TurnSpan> spans;
      std::vector<uint64_t> lastQ;
      turnsHere(spans, lastQ);
      size_t frees = 0;
      for (size_t i = 0; i < spans.size() && lastQ[i] < t_.firstQ; ++i)
        if (lastQ[i] > t_.ladder.omitThrough) frees += spans[i].bytes;
      if (frees < ask.bodyBytes / 10) return false;
      need = std::numeric_limits<size_t>::max();
    }
    if (!omitOldest(need, true)) return false;
    refreezeIfOmitted();
    event("change:ladder");
    event("omit:newest");
    ++t_.historyClimbs;
    return true;
  }

  // ---- what the model said ----------------------------------------------------------------
  // The reply, after the holding seam: held once, it is stored as an interim text with the
  // device's facts item after it and the loop asks once more.
  Status finalAnswer(const ParsedStep& step) {
    t_.answer.swap(t_.ex.step.text);   // the reply in hand before anything is stored, never copied
    DeliverDecision dd;
    if (d_.hooks) {
      DeliverCtx dc;
      dc.turn = &t_.ctx;
      dc.text = &t_.answer;
      dc.held = t_.held;
      dc.last = t_.lastRound;
      dd = d_.hooks->runBeforeDeliver(dc);
    }
    // At most one hold a turn, and none on a guard's last round: a hold asks one more request.
    const bool hold = dd.verdict == DeliverVerdict::Hold && !t_.held && !t_.lastRound;
    takeStatus(dd);
    if (hold) {
      t_.held = true;
      t_.heldText.swap(t_.answer);
    } else {
      t_.answered = true;
      t_.emptyRefusal = step.stop == StopReason::Refusal;
      answerCause(step);
      checkLater(false);
    }
    Status st = storeAnswer(step, !hold, hold ? t_.heldText : t_.answer);
    for (size_t i = 0; st.ok() && i < step.calls.size(); ++i) {   // the last round still called
      t_.curCallQ = callQOf(i);
      st = answerUnrun(step.calls[i], texts::tool_results::kNotRunLimit);
    }
    if (!st.ok()) return st;
    if (!hold) return Status::success();
    event("hold");
    return note(dd.deviceNote, tx::NoteClass::Notice);
  }

  // The final answer's cause: the reply, the guard that ended the turn, or an empty answer a person
  // gets a plain line for (a held reply that goes out is a reply: ruling 59 item 5).
  void answerCause(const ParsedStep& step) {
    t_.cause = t_.trip == GuardTrip::None ? kCauseReply : std::string("limit:") + guardTripSlug(t_.trip);
    const bool heldGoesOut = (t_.held && !blankText(t_.heldText)) || !blankText(t_.interim);
    if (blankText(t_.answer) && step.calls.empty() && personTrigger(t_.ctx.trigger) && !heldGoesOut) t_.cause = "empty";
  }

  // At most one status line a turn, by precedence: a failed-write receipt (a seam's) is never
  // replaced; then the device's own failure (memory, a part too long); then the turn's end (a
  // provider line, the cut line, the limit line); then the storage line. Equal ranks keep the
  // first.
  static int rank(StatusLine s) {
    switch (s) {
      case StatusLine::None: return 0;
      case StatusLine::NothingSaved: return 1;   // E2-Z36: a probe's judgement never displaces a true reason
      case StatusLine::FailedWrite: return 5;
      case StatusLine::CrashNotice: return 4;
      case StatusLine::StorageState: return 2;
      default: return 3;
    }
  }
  // `stored`: the line as the history row or a log keeps it when it differs from `text` (a provider's
  // reason rides only in the sent line, E2-FIX11). `kept` and `outside`: t_.statusKept, t_.statusOutside.
  void setStatus(StatusLine s, const std::string& text, const std::string* stored = nullptr,
                 const std::string& kept = std::string(), bool outside = false) {
    if (joinTruthNote(s, text, stored, kept)) return;
    if (rank(s) <= rank(t_.status)) return;
    std::string other = stored && *stored != text ? *stored : std::string(), without = kept;
    t_.statusText = text;   // copied first: a refused copy leaves the earlier line whole
    t_.statusStored.swap(other);
    t_.statusKept.swap(without);
    t_.statusOutside = outside;
    t_.status = s;
    t_.statusRef = &t_.statusText;
    t_.storedRef = nullptr;
  }
  // A kept line (the memory line) over a held truth note: joined when the memory allows, else the kept line alone.
  bool keptJoined(StatusLine s, const std::string& kept) noexcept {
    if ((t_.status != StatusLine::NothingSaved && t_.truthNote.empty()) || !reasonLine(s)) return false;
    try {
      const bool memory = &kept == &c_.memoryLine || &kept == &c_.memoryLandedLine;
      return joinTruthNote(s, kept, memory ? &c_.memoryStored : nullptr);
    } catch (const std::bad_alloc&) {
      return false;
    }
  }
  // E2-Z43 (ruling 139 item 4): the truth check's note is never dropped and never displaces. With a reason line in
  // the slot (cut, limit, storage, memory, ...) the note follows it in the same message, the reason first; a real
  // failed-write receipt keeps the slot alone. True when the two lines were joined here.
  static bool reasonLine(StatusLine s) {
    return s != StatusLine::None && s != StatusLine::NothingSaved && s != StatusLine::FailedWrite;
  }
  // How a status line meets the truth note: the note now under a reason line in the slot (Now), a reason line over
  // the held note (Held), or (E2-Z51) a later, higher reason line over a note already joined (Again).
  enum class NoteJoin : uint8_t { None, Now, Held, Again };
  NoteJoin noteJoinOf(StatusLine s) const {
    if (s == StatusLine::NothingSaved && reasonLine(t_.status)) return NoteJoin::Now;
    if (t_.status == StatusLine::NothingSaved && reasonLine(s)) return NoteJoin::Held;
    if (!t_.truthNote.empty() && reasonLine(s) && rank(s) > rank(t_.status)) return NoteJoin::Again;
    return NoteJoin::None;
  }
  // The note's sent and kept forms (E2-Z51, claim 11: a held note's kept form, so a provider's own reason in a
  // fail-over line rides only in the sent line).
  void noteForms(NoteJoin j, const std::string& text, const std::string* stored, std::string& note,
                 std::string& noteStored) const {
    if (j == NoteJoin::Now) {   // the third read: the note's own stored form ("Note: ..."), never its person wording
      note = text;
      noteStored = stored && !stored->empty() ? *stored : text;
    } else if (j == NoteJoin::Again) {
      note = t_.truthNote;
      noteStored = t_.truthNoteStored;
    } else {
      note = *t_.statusRef;
      noteStored = t_.statusStored.empty() ? note : t_.statusStored;
    }
  }
  // Two joined lines without the service's words: `left` and `right` are each line's form without them ("": it quotes
  // none and stands as sent). "" when neither quotes any.
  static std::string joinedKeptOf(const std::string& sent, const std::string& left, const std::string& note,
                                  const std::string& right) {
    if (left.empty() && right.empty()) return std::string();
    return (left.empty() ? sent : left) + "\n" + (right.empty() ? note : right);
  }
  bool joinTruthNote(StatusLine s, const std::string& text, const std::string* stored,
                     const std::string& kept = std::string()) {
    const NoteJoin j = noteJoinOf(s);
    if (j == NoteJoin::None) return false;
    const bool now = j == NoteJoin::Now;
    const std::string sent = now ? *t_.statusRef : text;
    const std::string reasonStored =
        now ? (t_.statusStored.empty() ? sent : t_.statusStored) : (stored && *stored != text ? *stored : text);
    std::string note, noteStored;
    noteForms(j, text, stored, note, noteStored);
    std::string noteKept;   // a held note's: a fail-over line that quotes the service may stand before it
    if (!now) noteKept = j == NoteJoin::Held ? t_.statusKept : t_.truthNoteKept;
    std::string joinedKept = joinedKeptOf(sent, now ? t_.statusKept : kept, note, noteKept);
    std::string joined = sent + "\n" + note, joinedStored = reasonStored + "\n" + noteStored;
    t_.statusText.swap(joined);
    t_.statusStored = joinedStored == t_.statusText ? std::string() : joinedStored;
    t_.statusKept.swap(joinedKept);
    t_.truthNote.swap(note);
    t_.truthNoteStored.swap(noteStored);
    t_.truthNoteKept.swap(noteKept);
    if (!now) t_.status = s;
    t_.statusRef = &t_.statusText;
    return true;
  }
  // E2-P-FO: the answering head's share, once (settle, also on the refused path).
  void lastShare() {
    if (t_.switches && t_.shares.size() == t_.switches) closeShare(slotNow(), t_.ctx.model);
  }
  // R11: the catalogued "; this answer came from " as its own sentence, nothing else.
  void neutralSwitched() {
    std::string s = std::string(texts::stubs::kAnswerFrom).substr(2);
    s[0] = 'T';
    t_.switchStored = s + t_.ctx.model + ".";
    t_.switchLines.clear();   // E2-COPYA (review B): a member is shown no fail-over line at all
    t_.switchQuotes = false;
  }
  // Lane E2-FBK1: the backup that answered did not get every photo of his message: the device says so itself, a member too,
  // whatever the model wrote. By what the requests it answered carried, all of them.
  void missedPhotos() {
    const std::vector<std::string>& sent = t_.headSaw;
    size_t got = 0;
    for (const std::string& ref : t_.own) got += std::find(sent.begin(), sent.end(), ref) != sent.end();
    if (got >= t_.own.size()) return;
    const std::string line = missedPhotosLine(got, t_.own.size(), t_.neutralSwitch);
    for (std::string* s : {&t_.switchLines, &t_.switchKept, &t_.switchStored}) *s += (s->empty() ? "" : "\n") + line;
    event("photos-missed:" + std::to_string(t_.own.size() - got));
  }
  // E2-P-FO: a reply that came from a fallback head carries one line per switch, before any other line
  // of the turn (a cut's, a guard's): the status line is one message. A failed last head: the plain
  // failure line alone.
  void switchedLine() {
    const bool fromFallback = t_.ex.err == ExchangeErr::None || t_.ex.err == ExchangeErr::Cut;
    if (!t_.switches || !t_.reply || !fromFallback) return;
    if (t_.neutralSwitch && !t_.switchStored.empty()) neutralSwitched();
    const bool told = !t_.switchLines.empty();
    missedPhotos();
    if (t_.switchStored.empty()) return;
    const bool none = t_.status == StatusLine::None;
    if (!none && t_.statusRef != &t_.statusText) return;   // a line kept outside the turn goes alone: the switch is not shown
    t_.switchShown = told;
    if (none)
      return setStatus(StatusLine::ProviderError, t_.switchLines, &t_.switchStored,
                       t_.switchQuotes ? t_.switchKept : std::string());
    switchBeforeLine();
  }
  // The switch in front of the line that is there, in each of its forms.
  void switchBeforeLine() {
    if (t_.switchQuotes)
      t_.statusKept = t_.switchKept + "\n" + (t_.statusKept.empty() ? t_.statusText : t_.statusKept);
    else if (!t_.statusKept.empty() && !t_.switchLines.empty())
      t_.statusKept.insert(0, t_.switchLines + "\n");
    if (t_.statusStored.empty()) t_.statusStored = t_.statusText;
    if (!t_.switchLines.empty()) t_.statusText.insert(0, t_.switchLines + "\n");
    t_.statusStored.insert(0, t_.switchStored + "\n");
  }
  // A line kept outside the turn (the memory line): taken with no allocation.
  void setStatusRef(StatusLine s, const std::string& kept) noexcept {
    if (keptJoined(s, kept)) return;
    if (rank(s) <= rank(t_.status)) return;
    t_.status = s;
    t_.statusStored.clear();
    t_.statusRef = &kept;
    t_.statusKept.clear();
    t_.statusOutside = false;
    t_.storedRef = &kept == &c_.memoryLine || &kept == &c_.memoryLandedLine ? &c_.memoryStored : nullptr;
  }
  void takeStatus(const DeliverDecision& dd) {
    t_.end.probeRequests = (uint16_t)std::min<unsigned>(UINT16_MAX, (unsigned)t_.end.probeRequests + dd.probes);
    setStatus(dd.status, dd.statusText, dd.statusStored.empty() ? nullptr : &dd.statusStored, std::string(),
              dd.statusOutside);
  }
  // The line for a turn a guard ended before a reply: it names the guard (ruling 79 item 4).
  std::string limitLine() const { return limitStopLine(guardTripWords(t_.trip)); }
  // Its stored form, as before the owner's copy pass: "This turn stopped at its rounds limit. Go on ...?"
  std::string limitStored() const {
    return std::string(texts::device_notes::kStoppedAt) + guardTripSlug(t_.trip) + texts::device_notes::kStoppedAtEnd;
  }
  void setLimitLine() {
    const std::string stored = limitStored();
    setStatus(StatusLine::LimitReached, limitLine(), &stored);
  }

  // What the owner gets, decided in one place (close and the refusal path): the model's reply
  // if there is one, else the reply held before a failed or empty extra round, else a plain
  // line: the limit line when the last allowed round only called tools, the provider's line
  // for an empty answer. A routine's empty text stays its silence.
  void settle() {
    settleReply();
    settleLine();
  }
  void settleReply() {
    t_.replyText = replyOf();
    t_.reply = t_.replyText != nullptr;   // a pointer: the reply is never copied to go out
    lastShare();
  }
  void settleLine() {
    if (t_.reply && t_.trip != GuardTrip::None && personTrigger(t_.ctx.trigger))   // the guard that stopped it
      setLimitLine();
    if (t_.reply || !personTrigger(t_.ctx.trigger)) return;
    if (t_.answered && t_.trip != GuardTrip::None) setLimitLine();
    else if (t_.answered || t_.status == StatusLine::None) {   // never silent: an answer the turn could not use
      if (t_.emptyRefusal) {   // review C4: refused for its content: the content line; stored as before the pass
        const std::string stored = exchangeLineStored(ExchangeErr::Other, providerSlugOf(t_.ctx, t_.setup.head), 0);
        setStatus(StatusLine::ProviderError,
                  exchangeLine(ExchangeErr::Blocked, std::string(), 0, orch::RefusalWords::Key, std::string(),
                               LineFor{effectsLanded(), t_.memberLines}),
                  &stored);
      } else {
        failLine(ExchangeErr::Malformed);
      }
    }
  }

  // The reply in hand: the answer, else the held reply, else the text the model wrote beside its
  // calls when the last round said nothing (RB-H81) or the round after a cut answer failed (E2-MCT1). Spaces and line breaks
  // alone are nothing said (lane E2-EVP2: such an answer was sent as the reply, the person got nothing, and the words beside
  // the calls were lost); its item is stored as it came.
  const std::string* replyOf() const {
    if (!blankText(t_.answer)) return &t_.answer;
    if (t_.held && !blankText(t_.heldText)) return &t_.heldText;
    return (t_.answered || afterCut()) && !blankText(t_.interim) ? &t_.interim : nullptr;
  }

  // k, a and c items in the order the model gave them, before any call runs.
  Status storeAnswer(const ParsedStep& step, bool fin) { return storeAnswer(step, fin, step.text); }
  Status storeAnswer(const ParsedStep& step, bool fin, const std::string& text) {
    t_.roundStart.push_back(c_.nextQ);
    t_.roundBytes = 0;
    size_t said = 0;   // the text stored so far: what stood before the provider's own calls
    Status st = step.ran.empty() ? Status::success() : storeRan(step, text, said);
    if (st.ok()) st = meta(step, 0, step.ran.size());
    if (st.ok()) st = storeRest(step, text, said, fin);
    t_.callQ.clear();
    for (size_t i = 0; st.ok() && i < step.calls.size(); ++i) {
      if (i && !(st = meta(step, (uint16_t)i)).ok()) break;
      tx::Item& c = blank(tx::ItemKind::Call);
      c.id = step.calls[i].id;
      c.n = step.calls[i].name;
      if (!(st = tierArgs(c.n, step.calls[i].argsJson, c.args, c.st)).ok()) break;
      t_.longArgs |= !c.st.empty();
      c.eff = !marksRanCall(c.n) && viewOf(step.calls[i]).cls.effect == orch::EffectClass::Effect;
      c.rd = a_round();
      st = put(c);
      t_.callQ.push_back(c.q);
      if (st.ok()) t_.writes.push_back(c);   // pruned to successful effects when their result lands
    }
    if (st.ok() && !step.calls.empty()) st = meta(step, (uint16_t)step.calls.size());
    return st;
  }
  // What the answer said after `said`; an answer without a call of the device's has such an item, blank or not.
  Status storeRest(const ParsedStep& step, const std::string& text, size_t said, bool fin) {
    if (text.size() <= said && (!step.calls.empty() || (!fin && !step.ran.empty()))) return Status::success();
    return storeText(said ? text.substr(said) : text, fin);
  }
  Status storeText(const std::string& text, bool fin) {
    tx::Item& a = blank(tx::ItemKind::Assistant);
    a.rd = a_round();
    a.fin = fin;
    Status st = tierText(text, a);   // over tier 1: bulk and a stub; the delivered text stays whole
    return st.ok() ? put(a) : st;
  }

  // Lane E2-MCT1: the connector calls the provider ran inside this answer, each as a call and its result where it stood
  // between the texts, so that every later request shows them. They ran already: no intent, no effect of ours, no round.
  __attribute__((noinline)) Status storeRan(const ParsedStep& step, const std::string& text, size_t& said) {
    Status st = Status::success();
    std::string from = slotNow();
    if (from.empty()) from = "?";   // not known: no model reads the result
    for (size_t i = 0; st.ok() && i < step.ran.size(); ++i) {
      const RanCall& ran = step.ran[i];
      if (!(st = meta(step, 0, i)).ok()) break;
      const size_t upTo = std::min(ran.textBefore, text.size());
      if (upTo > said) st = storeText(text.substr(said, upTo - said), false);
      said = std::max(said, upTo);
      if (!st.ok()) break;
      tx::Item& c = blank(tx::ItemKind::Call);
      c.id = ran.id;
      c.n = ran.name;
      c.cp = from;   // one that did not run too: its name calls nothing here (marksRanCall)
      if (!(st = tierArgs(c.n, ran.argsJson, c.args, c.st)).ok()) break;
      t_.longArgs |= !c.st.empty();
      c.rd = a_round();
      if ((st = put(c)).ok()) st = ranResult(ran, from);
    }
    return st;
  }
  // The result: the connector's words as outside content, its provider with it. None came: our own line, no outside content.
  Status ranResult(const RanCall& ran, const std::string& from) {
    tx::Item& r = blank(tx::ItemKind::Result);
    r.id = ran.id;
    r.n = ran.name;
    r.ok = ran.ok && ran.answered;
    if (t_.ctx.outsideBefore && !ran.notRun && d_.ranAfterOutside) d_.ranAfterOutside(ran.name);
    t_.ctx.outsideBefore |= ran.answered;   // the provider wrote the rest of its answer after it
    if (!ran.answered) return capture(r, ran.notRun ? texts::tool_results::kRanNotRun
                                                    : texts::tool_results::kRanUnanswered, &ran);
    tookOutside(ran.name);   // a cut answer's too: the turn's end says it
    t_.progress.noteCall(ran.name, ran.argsJson, false, !ran.ok, ran.result);   // work done, as a call of the device's
    r.cls = tx::ResultClass::Outside;
    r.cp = from;
    return capture(r, agent::fenceOutsideContent(ran.result), &ran, nullptr, &ran);
  }
  // A result of such a call over what its open turn shows whole: the item holds the head of the words and names view, as a
  // long assistant text does; the whole is in the bulk file. With no bulk file everything stands on the item's line, where any
  // byte may take six: this many always fit it, and the head says that the rest is not kept.
  // One answer can hold many results: once a turn's requests show a quarter of the body cap of them, the next are short heads
  // (else the turn ends as too large, or the summary comes early). Settled when stored: no later request changes.
  static constexpr size_t kRanShownMax = 9000, kRanShownLeast = 1500;
  void ranHead(const RanCall& ran, tx::Item& r) {
    const std::string& words = ran.result;
    const bool kept = !r.handle.empty();
    // Lane E2-CURE: these heads stay in the chat's requests, so a floor head's room is the floor's, whatever one request takes.
    const size_t whole = kept ? t_.bulkWholeCap : kRanShownMax;
    const size_t room = (t_.floorHead ? std::min(t_.bodyCap, tx::kFloorHeadBodyCap) : t_.bodyCap) / 4;
    const auto fits = [&](size_t n) { return n <= kRanShownLeast || t_.ranShown + n <= room; };
    const size_t shown = words.size() <= whole && fits(words.size()) ? words.size() : fits(kRanShownMax) ? kRanShownMax : kRanShownLeast;
    t_.ranShown += shown;
    std::string head;
    if (shown < words.size() &&
        tx::longTextHead(words, shown, kept ? tx::viewPointer(r.q, bound()) : std::string(), head, kept).ok())
      r.x = agent::fenceOutsideContent(head.append(words, words.size() - ran.tail, std::string::npos));   // E2-BIG1
  }
  uint8_t a_round() const { return (uint8_t)std::min<uint16_t>(t_.rounds, 255); }
  uint64_t callQOf(size_t i) const { return i < t_.callQ.size() ? t_.callQ[i] : 0; }

  // Tier 2 for a call's arguments (PRD section 2 as amended by rulings 81 to 83): a string argument
  // over kTier1CallArgs is whole in every request, bounded like tier-2 bulk (the head's
  // bulkWholeCap), and shows as its long-argument stub only on the overflow path (lane E2-VERB,
  // tx::shownArgs): the c item keeps the model's arguments in `out` and their stub form in
  // `stub`. The whole arguments go to the bulk file first (the stub's view pointer). Over the
  // bound, or when the line would not hold both, `out` is the stub form (arguments that do not
  // parse, cut by the output limit, as one stub). When the bulk file refuses, the arguments stay
  // inline whole if their line fits, else the stub makes no promise of view. The call itself runs
  // with the model's arguments.
  Status tierArgs(const std::string& name, const std::string& args, std::string& out, std::string& stub) {
    out = args;
    stub.clear();
    if (args.size() <= tx::kTier1CallArgs) return Status::success();
    ArduinoJson::JsonDocument doc;
    const bool parsed = !deserializeJson(doc, args, ArduinoJson::DeserializationOption::NestingLimit(64));
    if (parsed && !hasLongString(doc.as<ArduinoJson::JsonVariantConst>())) return Status::success();
    std::string handle;
    const bool kept = d_.log->appendBulk(t_.ctx.turn, args, handle).ok();
    if (!kept && args.size() + kLineRoom <= tx::kMaxLineBytes) return Status::success();   // inline whole
    std::string stubbed;
    t_.again = parsed ? tx::wayBack(name, args) : std::string();   // a file write: the file it wrote
    if (!parsed) {
      if (!longStub(name, args, kept, stubbed).ok()) return Status::fail(Err::InvalidArgument, "plain::tierArgs");
    } else {
      stubLongStrings(name, doc.as<ArduinoJson::JsonVariant>(), kept);
      serializeJson(doc, stubbed);
    }
    const bool whole = args.size() <= t_.bulkWholeCap && args.size() + stubbed.size() + kLineRoom <= tx::kMaxLineBytes;
    if (whole) stub.swap(stubbed);   // whole in its open turn, the stub from its close
    else out.swap(stubbed);          // over the bound: the stub at once
    return Status::success();
  }
  static constexpr size_t kLineRoom = 1024;   // a line's keys and crc beside its text

  // Both walks keep their own work list in the working set instead of recursing: the arguments nest
  // as deep as the parse allows (64), and a frame per level landed on the Telegram task's deepest
  // chain (lane E2-STACK2). stubLongStrings visits the strings in the order the recursion did.
  static bool hasLongString(ArduinoJson::JsonVariantConst root) {
    orch::WorkingVector<ArduinoJson::JsonVariantConst> todo{root};
    while (!todo.empty()) {
      const ArduinoJson::JsonVariantConst v = todo.back();
      todo.pop_back();
      if (v.is<ArduinoJson::JsonObjectConst>()) {
        for (ArduinoJson::JsonPairConst kv : v.as<ArduinoJson::JsonObjectConst>()) todo.push_back(kv.value());
      } else if (v.is<ArduinoJson::JsonArrayConst>()) {
        for (ArduinoJson::JsonVariantConst e : v.as<ArduinoJson::JsonArrayConst>()) todo.push_back(e);
      } else if (v.is<const char*>() && std::strlen(v.as<const char*>()) > tx::kTier1CallArgs) {
        return true;
      }
    }
    return false;
  }
  void stubLongStrings(const std::string& name, ArduinoJson::JsonVariant root, bool kept) {
    orch::WorkingVector<ArduinoJson::JsonVariant> todo{root};
    while (!todo.empty()) {
      ArduinoJson::JsonVariant v = todo.back();
      todo.pop_back();
      const size_t at = todo.size();
      if (v.is<ArduinoJson::JsonObject>()) {
        for (ArduinoJson::JsonPair kv : v.as<ArduinoJson::JsonObject>()) todo.push_back(kv.value());
      } else if (v.is<ArduinoJson::JsonArray>()) {
        for (ArduinoJson::JsonVariant e : v.as<ArduinoJson::JsonArray>()) todo.push_back(e);
      } else if (v.is<const char*>() && std::strlen(v.as<const char*>()) > tx::kTier1CallArgs) {
        std::string stub;
        if (longStub(name, v.as<const char*>(), kept, stub).ok()) v.set(stub);
      }
      std::reverse(todo.begin() + (std::ptrdiff_t)at, todo.end());   // first child on top
    }
  }
  // A long text's stub: with the bulk file kept, the long-argument stub (view); without it,
  // the internal stub's no-card form, which promises nothing.
  Status longStub(const std::string& name, const std::string& text, bool kept, std::string& out) {
    if (kept) return tx::longArgStub((uint32_t)text.size(), hex8(text), c_.nextQ, out, t_.again, bound());
    return stubOf(name, text, false, out);
  }
  Status stubOf(const std::string& tool, const std::string& text, bool kept, std::string& out) {
    tx::StubFacts& f = renew(t_.stub);
    f.tool = tool;
    f.q = c_.nextQ;
    f.bytes = (uint32_t)text.size();
    f.lines = 1 + (uint32_t)std::count(text.begin(), text.end(), '\n');
    (void)tx::stubTime(epoch(), t_.tz, f.hhmm);
    f.preview = text.substr(0, tx::kStubPreviewBytes + 4);
    f.cls = tx::ResultClass::Bulk;
    f.noCard = !kept;
    f.bound = bound();
    return tx::stubText(f, out);
  }
  static std::string hex8(const std::string& s) {
    static const char kHex[] = "0123456789abcdef";
    uint32_t h = fnv1a(2166136261u, s);
    std::string out(8, '0');
    for (int i = 7; i >= 0; --i, h >>= 4) out[(size_t)i] = kHex[h & 15];
    return out;
  }

  // Tier 1 for assistant text (owner rulings 81 to 83): whole up to the head's v5.1.2 message cap
  // (tx::HeadBudget::messageCap, never under 12,288 B). Over it the whole goes to the bulk file
  // first, the a item names it (handle: a later view and a resume after a crash read the whole) and
  // keeps the first messageCap bytes with a line pointing at the rest (tx::longTextHead), never a
  // 200 B preview. When the bulk file refuses, the text stays whole if its line fits, else the
  // head says the rest was not kept. The delivered text stays whole.
  Status tierText(const std::string& text, tx::Item& a) {
    a.x = text;
    const size_t cap = std::max<size_t>(tx::kTier1AssistantText, t_.messageCap);
    if (text.size() <= cap) return Status::success();
    const bool kept = d_.log->appendBulk(t_.ctx.turn, text, a.handle).ok();
    if (!kept) a.handle.clear();
    if (!kept && text.size() + kLineRoom <= tx::kMaxLineBytes) return Status::success();
    return tx::longTextHead(text, cap, kept ? tx::viewPointer(c_.nextQ, bound()) : std::string(), a.x, kept);
  }

  // `ran`: before the first call, how many of the provider's own calls stood ahead of the part (lane E2-MCT1).
  Status meta(const ParsedStep& step, uint16_t beforeCall, size_t ran = 0) {
    for (const MetaPart& m : step.meta) {
      if (m.beforeCall != beforeCall || (!beforeCall && m.ranBefore != ran)) continue;
      tx::Item& k = blank(tx::ItemKind::RoundMeta);
      k.x = m.bytes;
      k.rd = a_round();
      k.wr = replayTag(t_.ctx.dialect, t_.setup.head.routed, t_.ctx.model);   // replayed only to its writer (E2-R4b)
      t_.sawMeta = true;
      Status st = put(k);
      if (!st.ok()) return st;
    }
    return Status::success();
  }

  // One call as every rule keyed on the tool must see it (class, taint, the file-set change,
  // superseded reads): a `more` call is the tool it reaches with that tool's arguments
  // (moreTarget). The stored c item keeps the model's own call (`more` and its arguments):
  // that is what the next request renders and what its result pairs with.
  // E2-Z35 (ruling 138 item 3): a view of a photo of this conversation, decided before it runs. Past two placements
  // of the photo or twenty of the turn (or once the turn's places froze at its first refusal) it is refused and the
  // places freeze; it is progress only when it can gain a new place: not when this request carries the photo already
  // (state c) or no place on this route can take it (state d, the last plan's finding).
  struct PhotoView {
    std::string ref;   // empty: not a view of a photo
    bool progress = true;
    bool refused = false;
    std::string answer;   // non-empty: the call is answered with it, the tool not run
  };
  struct CallView {
    std::string name;      // the tool the call reaches
    std::string args;      // its arguments (JSON)
    orch::ToolClass cls;   // its class; a router that reaches nothing knowable: the fail-closed default
    bool unresolved = false;   // a router call with no target (a listing, an unknown or refused name)
    bool lists = false;        // ... a listing
  };
  // E2-FIX5: the tools this turn's texts may name: registered for the turn (none without a registry).
  tx::BoundTools bound() const { return boundTools(t_.setup.facts.reg); }
  CallView viewOf(const std::string& name, const std::string& argsJson) const {
    CallView v;
    v.name = name;
    v.args = argsJson;
    const orch::ToolRegistry* reg = t_.setup.facts.reg;
    if (!reg) {
      v.cls = orch::toolClassFor(name);
      return v;
    }
    const std::string regName = reg->resolveName(name);
    if (regName.empty() || !reg->isRouter(regName)) {
      v.cls = reg->classOf(regName.empty() ? name : regName);
      // A tool server's tool spelled directly (mcp_x_y) is judged by its registry name, as through `more` (E2-REP2).
      if (!regName.empty() && !orch::mcp::serverOf(regName).empty()) v.name = regName;
      return v;
    }
    v.unresolved = true;   // until the target is known: the fail-closed class (outside, effect)
    ArduinoJson::JsonDocument args;
    if (deserializeJson(args, argsJson, ArduinoJson::DeserializationOption::NestingLimit(64)) ||
        !args.is<ArduinoJson::JsonObjectConst>() || !t_.ctx.who)
      return v;
    const orch::MoreTarget mt = orch::moreTarget(*reg, args.as<ArduinoJson::JsonObjectConst>(), *t_.ctx.who);
    v.cls = mt.cls;
    v.lists = mt.lists;
    if (mt.name.empty()) return v;
    v.unresolved = false;
    v.name = mt.name;
    v.args.clear();
    if (args["args"].is<ArduinoJson::JsonObjectConst>()) serializeJson(args["args"], v.args);
    else v.args = "{}";
    return v;
  }
  CallView viewOf(const ToolCall& call) const { return viewOf(call.name, call.argsJson); }
  // Outside content by class: a tool with a taint row that says so, a tool nothing classes at
  // all, or a router call that reaches nothing knowable (each reads as outside). The engine-2
  // names have class rows but no taint rows yet: their own result says whether it is outside
  // (ToolOutput::outside). A read of a device-written folder (inbox/, chat/, agents/) is outside
  // whatever its class; a write there is not (RB-RL, E2-IN1: plain/rails.h).
  // Lane E2-ASK2: nor is what the owner vouched for: the tool lists he approved, an app in which only he writes.
  bool outsideByClass(const CallView& v) const {
    if (readsOutsidePath(v.name, v.args)) return true;
    if (v.cls.taint != orch::Taint::External) return false;
    if (d_.vouched && (v.lists || !orch::mcp::serverOf(v.name).empty()) && d_.vouched(v.lists ? std::string() : v.name)) return false;
    return v.unresolved || orch::toolTaintRow(v.name) != nullptr || orch::toolClassRow(v.name) == nullptr;
  }

  // The photo ref a view's arguments name ('"id":"p<hex>"'), else "" (a scan: no JSON reader for one field).
  static std::string photoIdOf(const std::string& args) {
    const size_t at = args.find("\"id\"");
    const size_t q = at == std::string::npos ? at : args.find('"', args.find(':', at));
    if (q == std::string::npos || q + 2 >= args.size() || args[q + 1] != 'p') return std::string();
    size_t e = q + 2;
    while (e < args.size() && std::isxdigit((unsigned char)args[e])) ++e;
    return e < args.size() && args[e] == '"' && e > q + 2 ? args.substr(q + 1, e - q - 1) : std::string();
  }

  PhotoView photoViewPolicy(const CallView& v) {
    PhotoView pv;
    if (v.name != "view") return pv;
    const std::string id = photoIdOf(v.args);
    if (id.empty()) return pv;
    pv.ref = id;
    TurnPhotos& tp = t_.photos;
    const bool twice = tp.placementsOf(id) >= kPlacementsPerPhoto;
    if (twice || tp.total >= kPlacementsPerTurn || tp.frozen) {
      tp.frozen = true;
      pv.progress = false;
      pv.refused = true;
      pv.answer = std::string(texts::tool_results::kViewPhoto) + id +
                  (twice ? texts::tool_results::kViewTwice : texts::tool_results::kViewTurnFull);
      return pv;
    }
    const auto has = [&id](const std::vector<std::string>& v) { return std::find(v.begin(), v.end(), id) != v.end(); };
    pv.progress = !has(tp.attachedLast) && !has(t_.plan.never);
    return pv;
  }

  // ---- one call -----------------------------------------------------------------------------
  // The round's calls in order; past the time limit no further call starts.
  Status runCalls(const ParsedStep& step) {
    Status st = Status::success();
    for (size_t i = 0; st.ok() && i < step.calls.size(); ++i) {
      t_.curCallQ = callQOf(i);
      st = elapsedMs() < t_.limits.timeLimitMs ? runCall(step.calls[i])
                                               : answerUnrun(step.calls[i], texts::tool_results::kNotRunLimit);
      if (d_.pace) d_.pace();   // E2-Z72: after a call, before the next call or the next request
    }
    ++t_.toolRounds;
    t_.progress.endRound();
    return st;
  }

  // Lane E2-MCT1: whether `name` is no tool here and marks a connector call of this conversation, which its provider ran.
  __attribute__((noinline)) bool marksRanCall(const std::string& name) {
    if (t_.setup.facts.reg && t_.setup.facts.reg->has(name)) return false;
    for (size_t i = 0; i < d_.arena->count(); ++i) {
      tx::ArenaEntry e;
      if (d_.arena->header(i, e).ok() && e.kind == tx::ItemKind::Call && d_.arena->get(i, t_.read).ok() &&
          tx::ranThere(t_.read.cp) && t_.read.n == name)
        return true;
    }
    return false;
  }

  Status runCall(const ToolCall& call) {
    if (marksRanCall(call.name)) {   // no run: no approval, no outside content; only the same call again is no progress
      t_.progress.noteCall(call.name, call.argsJson, false, true, texts::tool_results::kRanNoTool);
      return answerUnrun(call, texts::tool_results::kRanNoTool);
    }
    const CallView view = viewOf(call);
    const orch::ToolClass& cls = view.cls;
    const PhotoView photoView = photoViewPolicy(view);   // E2-Z35: a view of a photo, decided before it runs
    DispatchDecision dd;
    if (!photoView.answer.empty()) {   // refused or no view can attach it: answered here, the tool not run
      dd.verdict = photoView.refused ? DispatchVerdict::Refuse : DispatchVerdict::Answer;
      dd.text = photoView.answer;
    } else if (d_.hooks) {
      ToolCall target;   // the tool a `more` call reaches, as the seams' rules see it
      const bool routed = view.name != call.name;
      if (routed) {
        target.id = call.id;
        target.name = view.name;
        target.argsJson = view.args;
        target.complete = call.complete;
      }
      DispatchCtx dc;
      t_.ctx.shown = d_.arena, t_.ctx.kept = d_.log;
      dc.turn = &t_.ctx;
      dc.call = &call;
      dc.target = routed ? &target : nullptr;
      dc.pure = cls.effect == orch::EffectClass::Pure;
      dc.effect = cls.effect == orch::EffectClass::Effect;
      dc.stubThrough = std::max(t_.ladder.stubThrough, rungTwoThrough());   // as rung 2 may stand after this round
      dd = d_.hooks->runBeforeDispatch(dc);
    }
    ToolOutput out;
    t_.callRan = false;
    if (dd.verdict != DispatchVerdict::Run) {
      out.text = dd.text;
      out.isError = dd.verdict == DispatchVerdict::Refuse;
    } else if (!call.complete) {
      out.text = texts::tool_results::kNotRunCut;
      out.isError = true;
    } else {
      bool recorded = true;   // an effect runs only when its intent is stored
      if (cls.effect == orch::EffectClass::Effect) {
        tx::Item& i = blank(tx::ItemKind::Intent);
        i.id = call.id;
        i.n = call.name;
        Status st = put(i, &recorded);
        if (!st.ok()) return st;
      }
      if (recorded) {
        dispatchOne(call, out);
        t_.callRan = true;
        ++t_.end.tools;
      } else {
        out.text = texts::tool_results::kNotRunUnrecorded;
        out.isError = true;
      }
    }
    out.id = call.id;
    out.name = call.name;
    // Lane E2-CURH: a call that waits for the owner's yes ran nothing, and what it reads back is the device's own line.
    const bool waits = dd.verdict == DispatchVerdict::Answer && dd.by == HookSlot::Rails;
    out.outside |= !waits && outsideByClass(view);
    noteProgress(view, photoView, dd, out);
    return storeResult(call, out, view);
  }

  // E2-Z35 (ruling 138 item 3): a view's progress is the photo policy's verdict, never inferred from its text; E2-Z45
  // item 2: and only when the view ran and succeeded (its error status, never its text).
  void noteProgress(const CallView& view, const PhotoView& photoView, const DispatchDecision& dd, const ToolOutput& out) {
    if (!photoView.ref.empty()) {
      t_.progress.noteVerdict(photoView.progress && dd.verdict == DispatchVerdict::Run && t_.callRan && !out.isError);
      return;
    }
    t_.progress.noteCall(view.name, view.args, dd.verdict == DispatchVerdict::Answer && dd.by == HookSlot::Suppression,
                         out.isError, out.text);
  }

  // One dispatch. A handler that throws (anything but a refused allocation, which is the
  // turn's designed state) is an error result for this one call; the turn goes on. Nothing
  // wider is caught.
  void dispatchOne(const ToolCall& call, ToolOutput& out) {
    // Lane E2-CURE: a page of a file is at most a quarter of the body the head in force takes, and the pages one round asks
    // for together at most half of it (then the tool's smallest), so that they fit beside the rest. The tool reads it with the
    // caller, and its next_offset is where that page ended.
    struct AsReader {
      TurnCtx& ctx;
      const nimbus::orch::Principal* who;
      ~AsReader() { ctx.who = who; }
    } back{t_.ctx, t_.ctx.who};
    if (t_.ctx.who) {
      t_.reader = *t_.ctx.who;
      const size_t half = t_.bodyCap / 2;
      t_.reader.readPage = (uint32_t)std::max<size_t>(1, std::min<size_t>(t_.bodyCap / 4, half > t_.roundBytes ? half - t_.roundBytes : 0));
      t_.ctx.who = &t_.reader;
    }
    try {
      out = d_.dispatch(call, t_.ctx);
    } catch (const std::bad_alloc&) {
      throw;
    } catch (const std::exception&) {
      out = ToolOutput{};
      out.isError = true;
      out.text = texts::tool_results::kToolFailed;
    }
    t_.roundBytes += out.text.size();
  }

  Status answerUnrun(const ToolCall& call, const char* why) {
    ToolOutput out;
    out.id = call.id;
    out.name = call.name;
    out.text = why;
    out.isError = true;
    CallView view;
    view.name = call.name;
    view.cls = orch::ToolClass{"", orch::Taint::Internal, orch::EffectClass::Read};
    return storeResult(call, out, view);
  }

  // The request now carries an outside result whole; `tool` brought it.
  void tookOutside(const std::string& tool) {
    t_.sawOutside = t_.ctx.tainted = true;
    if (t_.ctx.outsideBy) return;
    t_.outsideBy = tool;
    t_.ctx.outsideBy = t_.outsideBy.c_str();
  }

  Status storeResult(const ToolCall& call, const ToolOutput& out, const CallView& view) {
    tx::Item& r = blank(tx::ItemKind::Result);
    r.id = call.id;
    r.n = call.name;
    r.ok = !out.isError;
    r.cls = out.outside ? tx::ResultClass::Outside : tx::ResultClass::Receipt;
    r.cp = out.connector;   // lane E2-C2: a connector's answer keeps its provider (ruling 158 A1)
    bool stored = true;
    Status st = capture(r, out.text, &call, &stored);
    if (!st.ok()) return st;
    if (out.outside) tookOutside(view.name);
    noteConnector(out.connector);
    if (r.ok && orch::tx::changesFileSet(view.name)) t_.fileSetChanged = true;
    if (r.ok && stored && t_.callRan && view.cls.effect == orch::EffectClass::Effect) keepOwn(out.text, view.args);
    if (r.ok && stored && out.deferred != Deferred::None) {   // a stored success only; run once the turn is closed
      const size_t kind = static_cast<size_t>(out.deferred);
      if (kind < kDeferredKinds) {
        t_.deferred.arg[kind] = out.deferredArg;
        t_.deferred.mask |= (uint8_t)(1u << kind);
      }
    }
    keepWrite(call, r, view);
    if (d_.hooks) {
      ResultCtx rc;
      rc.turn = &t_.ctx;
      rc.call = &call;
      rc.output = &out;
      rc.q = r.q;
      rc.stored = stored;
      d_.hooks->runAfterResult(rc);
    }
    return Status::success();
  }

  // Tier 1 inline (a receipt of at most 2,048 B), tier 2 to the bulk file (larger internal
  // results, every outside result); the stub is computed once here and stored on the line.
  // `words`: a provider's own connector call's, without the fence `text` has (lane E2-MCT1).
  Status capture(tx::Item& r, const std::string& text, const ToolCall* call, bool* stored = nullptr,
                 const RanCall* ran = nullptr) {
    r.q = c_.nextQ;   // the stub names it; put() assigns the same q
    r.bytes = (uint32_t)text.size();
    r.lines = text.empty() ? 0 : 1 + (uint32_t)std::count(text.begin(), text.end(), '\n');
    if (r.cls == tx::ResultClass::Outside || text.size() > tx::kTier1Receipt) {
      if (r.cls != tx::ResultClass::Outside) r.cls = tx::ResultClass::Bulk;
      if (text.empty() || !d_.log->appendBulk(r.turn ? r.turn : t_.ctx.turn, text, r.handle).ok()) {
        r.handle.clear();   // no bulk storage: kept inline, up to the whole-result cap
        r.x = text.substr(0, tx::kBulkWholeMax);
      }
      if (ran) ranHead(*ran, r);
    } else {
      r.x = text;
    }
    tx::StubFacts& f = renew(t_.stub);
    f.tool = r.n;
    f.q = r.q;
    f.bytes = r.bytes;
    f.lines = r.lines;
    (void)tx::stubTime(epoch(), t_.tz, f.hhmm);
    f.preview = text.substr(0, tx::kStubPreviewBytes + 4);
    f.args = call ? call->argsJson : std::string();
    // A file read: read_file again (E2-VERB). Lane E2-FIX9: a write's result is not brought back by reading the file
    // (it shows the file as it is, not what the write answered), so only a read's result names it.
    if (r.cls != tx::ResultClass::Outside && r.n == "read_file") f.again = tx::wayBack(r.n, f.args);
    f.cls = r.cls;
    f.failed = !r.ok;
    f.leftOut = ran ? ran->leftOut : 0;
    f.noCard = r.cls != tx::ResultClass::Receipt && r.handle.empty();
    f.bound = bound();
    if (!tx::stubText(f, r.st).ok()) r.st.clear();
    sizeOfHead(r);
    return put(r, stored);
  }
  // Lane E2-SML5: a connector's long answer, the one result with a head beside its file, is stored as long as that head. v6.3.0
  // reserves each request by the sum of these sizes: after a way back some long look-ups left no room for a photo, and more of
  // them no memory.
  static void sizeOfHead(tx::Item& r) {
    if (!r.handle.empty() && !r.x.empty()) r.bytes = (uint32_t)r.x.size();
  }

  // A successful, stored effect call's evidence for the frozen system part (seeOwnChanges): its result
  // when short (a note's stored line; a long result is never a note line) and the path it wrote. A read
  // or a listing is never evidence: it can show what another writer added.
  static constexpr size_t kOwnTextMax = 1024;
  void keepOwn(const std::string& text, const std::string& args) {
    if (!d_.stablePrefix) return;
    if (text.size() <= kOwnTextMax) t_.ownTexts.push_back(text);
    ArduinoJson::JsonDocument doc;
    if (deserializeJson(doc, args, ArduinoJson::DeserializationOption::NestingLimit(8))) return;
    const char* path = doc["path"] | (const char*)nullptr;
    if (!path || !*path) return;
    t_.ownPaths.push_back(path);
    const nimbus::orch::StorePath stored = nimbus::orch::storePathFor(path);   // the path as the store lists it
    if (stored.ok() && stored.str() != path) t_.ownPaths.push_back(stored.str());
  }

  // A successful effect's call and result, kept for the superseded-read rule in the view of
  // the tool they reached (a `more` call as its target, with the target's arguments).
  void keepWrite(const ToolCall& call, const tx::Item& r, const CallView& view) {
    const uint64_t q = t_.curCallQ;   // by the call's q: dialects reuse or omit call ids
    auto it = std::find_if(t_.writes.begin(), t_.writes.end(),
                           [&](const tx::Item& c) { return c.kind == tx::ItemKind::Call && c.q == q; });
    if (it == t_.writes.end()) return;
    if (!r.ok || view.cls.effect != orch::EffectClass::Effect) {
      t_.writes.erase(it);
      return;
    }
    it->n = view.name;
    it->args = view.args;
    it = t_.writes.insert(it + 1, r);
    it->n = view.name;
  }

  // ---- turn close -----------------------------------------------------------------------------
  // Delivery first: nothing that allocates much (the superseded-read scan) runs before the
  // reply in hand has gone out.
  __attribute__((noinline)) Status close() {   // E2-PHO2: out of run's frame, which every round of the turn pays for
    settleReply();
    (void)d_.log->flushHeld(*d_.arena);   // E2-BFIX1: the turn's buffers are gone; what storage refused goes now, in order
    heldWritten();
    t_.storageGone = t_.storageLineDue && !c_.unloaded && turnUnstored() && d_.log->lostCount() != t_.lostAtOpen;
    const bool refused = t_.storeFailed;
    replyThenCheck();
    settleLine();
    closingFacts(refused);
    // Last (E2-ALB1, E2-SML2): before the closing facts it held the turn's one line, and what storage lost was not told.
    // It joins the line that is there, so a fail-over he is told of and the loss go out together, the fail-over first.
    switchedLine();
    // notice-route: the reply (stored by the turn) and the status line (recorded by ChatBinding::deliverRecorded)
    deliver();
    Status st = storeDelivery();   // the d item and afterDeliver, before the scan below allocates
    afterDeliver();
    if (!t_.storeFailed) supersede();
    if (!t_.storeFailed) st = storeEnd();
    undoInboundIfRefused();
    seeOwnChanges();   // after delivery: it reads the notes and the file list once more
    if (!t_.storeFailed) c_.head.openTurn = 0;   // a turn with no e item stays open
    c_.head.nextQ = c_.nextQ;
    recordCopies(d_, c_);
    // E2-FIX610: a summary stored inside this turn (on the device no idle step runs between turns). After the record, so
    // head.json still names what is deleted now: a restart that loses the queue finds them again.
    endLeftCopies(d_, c_);
    return st;
  }

  // Lane E2-LAT2: the reply goes out first, then it is checked (a paid request of one to eight seconds on some heads),
  // then the turn's one status message goes, the check's line in it as before: the person gets the same words in the
  // same order, and the reply waits for nothing. The d item is stored between the two: a restart inside the check finds
  // the reply delivered and never sends it again. The check's line is set before the lines of the turn's end, so ranks
  // and joins fall as they did when it was asked first.
  void replyThenCheck() {
    if (!t_.checkDue || !d_.hooks || !d_.hooks->registered(Seam::AfterReply)) return;
    deliverReply();
    if (t_.out.sent) (void)storeDelivery();
    DeliverCtx dc;
    dc.turn = &t_.ctx;
    dc.text = t_.checked;
    dc.held = t_.held;
    dc.cut = t_.checkCut;
    dc.last = t_.lastRound;
    dc.belowQ = t_.checkBelow;
    takeStatus(d_.hooks->runAfterReply(dc));
  }

  // The turn's status line, the superseded reads and the change points, before the last delivery. `refused`: the arena
  // refused an item before the reply went out (the d item's own refusal is no line, as when it came last).
  void closingFacts(bool refused) {
    if (t_.cause.empty()) t_.cause = "stopped";
    const std::string storedLost = texts::device_notes::kStorageLostLine;   // the stored form, as before the pass
    if (refused) refusedLine();
    // E2-Z63: given up this turn. Items still held are stored by the held step when storage takes them again, so
    // the person is told nothing for them (the owner's copy pass, E2-COPYA).
    else if (t_.storageGone)
      setStatus(StatusLine::StorageState, storageLostLine(), &storedLost);
    if (t_.sawOutside) event("change:outside");
    if (t_.sawMeta) event("change:thinking");   // closed-turn thinking is not replayed (ruling 13)
    if (t_.longArgs) event("change:long-args");   // its long arguments show as stubs from now (RB-H81)
    if (d_.recentFiles && t_.fileSetChanged && !d_.stablePrefix) {
      const std::string before = c_.recent.text();
      (void)c_.recent.atClose(true, d_.recentFiles, t_.tz);
      if (c_.recent.text() != before) event("change:recent-files");
    }
  }

  // The arena refused an item: a true line for why. Over the line limit: an owner message has
  // its own line, any other part the too-long line; otherwise the arena is full.
  // The memory line only for a full arena (nothing closed left to drop); an owner message with
  // more parts or update ids than a line holds (InvalidArgument from the encoder) has its own
  // line; anything else the arena refused is a part too long to keep (ruling 59 item 4).
  void refusedLine() {
    if (t_.storeErr == Err::TooLarge && std::strcmp(t_.storeWhere, "tx::TxArena::append") == 0) {
      t_.cause = "memory";
      setStatusRef(StatusLine::CrashNotice, c_.memoryLine);
      return;
    }
    const bool user = t_.refusedKind == tx::ItemKind::User;
    const bool parts = t_.storeErr == Err::InvalidArgument && std::strcmp(t_.storeWhere, "tx::encodeLine") == 0;
    t_.cause = parts ? "too-many-parts" : "too-long";
    namespace dn = texts::device_notes;
    const std::string many = dn::kTooManyParts, longMsg = dn::kMessageTooLong, longPart = dn::kTooLong;
    if (user && parts) setStatus(StatusLine::CrashNotice, tooManyPartsLine(), &many);
    else if (user) setStatus(StatusLine::CrashNotice, messageTooLongLine(), &longMsg);
    else setStatus(StatusLine::CrashNotice, tooLongLine(t_.refusedKind == tx::ItemKind::Assistant), &longPart);
  }

  // The d item, tried once: a refusal while it is stored never stores it twice.
  Status storeDelivery() {
    if (t_.dAttempted) return t_.dStatus;
    t_.dAttempted = true;
    if (t_.storeFailed || !t_.out.sent) return Status::success();
    tx::Item& dItem = blank(tx::ItemKind::Delivery);
    dItem.msgIds = t_.out.msgIds;
    return t_.dStatus = put(dItem);
  }

  // afterDeliver, once, whether or not the d item could be stored (ruling 59 item 2).
  void afterDeliver() {
    if (t_.afterRan || !d_.hooks) return;
    t_.afterRan = true;
    static const std::string kNoText;
    DeliveredCtx dc;
    dc.turn = &t_.ctx;
    dc.text = t_.replyText ? t_.replyText : &kNoText;
    dc.msgIds = &t_.out.msgIds;
    dc.sent = t_.out.sent;
    d_.hooks->runAfterDeliver(dc);
  }

  // Rule (4): a successful write supersedes the earlier whole reads it made stale.
  void supersede() {
    if (t_.writes.empty()) return;
    std::vector<tx::Item> earlier(d_.arena->count());
    for (size_t i = 0; i < earlier.size(); ++i) (void)d_.arena->get(i, earlier[i]);
    resolveRouted(earlier);
    std::vector<uint64_t> sup, one;
    for (size_t i = 0; i + 1 < t_.writes.size(); ++i) {
      if (t_.writes[i].kind != tx::ItemKind::Call || t_.writes[i + 1].kind != tx::ItemKind::Result) continue;
      if (tx::supersededBy(t_.writes[i], t_.writes[i + 1], earlier, one).ok()) sup.insert(sup.end(), one.begin(), one.end());
    }
    std::sort(sup.begin(), sup.end());
    sup.erase(std::unique(sup.begin(), sup.end()), sup.end());
    if (sup.empty()) return;
    tx::Item& x = blank(tx::ItemKind::PointerMove);
    x.stub = c_.head.stub;
    x.why = tx::moveWhySlug(tx::MoveWhy::Superseded);
    x.sup = sup;
    if (put(x).ok()) event("change:superseded");
  }

  // Earlier calls through a router, and their results, as the tools they reached.
  // A result is the oldest open call's of its id, as the wire pairs them.
  void resolveRouted(std::vector<tx::Item>& items) const {
    std::vector<std::pair<std::string, std::string>> open;   // call id -> the name it reached
    for (tx::Item& it : items) {
      if (it.kind == tx::ItemKind::Call) {
        const CallView v = viewOf(it.n, it.args);
        open.emplace_back(it.id, v.name);
        it.n = v.name;
        it.args = v.args;
      } else if (it.kind == tx::ItemKind::Result) {
        for (size_t k = 0; k < open.size(); ++k)
          if (open[k].first == it.id) {
            it.n = open[k].second;
            open.erase(open.begin() + (long)k);
            break;
          }
      }
    }
  }

  // One portable deliver function (RB-E3's deliverTurn, or the binding's EngineDeps::deliver);
  // until it lands, the channel's send, the reply first and the status line as its own message.
  // Nothing is copied: the reply and the line are read where they are. Progress lands in t_.out
  // the moment each send succeeds, so the refusal path never sends a part again. withText false:
  // the status line alone (the refusal path, when the reply's own step was refused again).
  void deliver(bool withText = true) {
    if (t_.deliverDone) return;
    DeliverInput in;
    in.turn = &t_.ctx;
    if (withText && !t_.textTried) replyInto(in);
    if (!t_.out.statusSent && t_.statusRef) {
      in.status = t_.status;
      in.statusText = t_.statusRef;
      if (!t_.statusKept.empty()) in.statusKept = &t_.statusKept;
      in.statusOutside = t_.statusOutside;
    }
    handOver(in);
    t_.deliverDone = withText;
  }
  void handOver(const DeliverInput& in) {
    // notice-route: the reply (stored by the turn) and the status line (recorded by ChatBinding::deliverRecorded)
    const Status st = d_.deliver ? d_.deliver(in, t_.out) : deliverTurn(DeliverDeps{d_.channel, d_.hooks, d_.log}, in, t_.out);
    if (st.notImplemented()) sendEach(in);
  }
  void replyInto(DeliverInput& in) const {
    if (!t_.replyText || t_.out.replyDone) return;
    in.text = t_.replyText;
    in.fromPart = t_.out.parts;
  }
  // The reply alone, ahead of its check. One delivery, as ever: a reply the channel refused is not tried again when the
  // status line goes. (A refused allocation leaves here with textTried unset: the refusal path goes on from the part.)
  void deliverReply() {
    DeliverInput in;
    in.turn = &t_.ctx;
    in.more = true;
    replyInto(in);
    if (!in.text) return;
    handOver(in);
    t_.textTried = true;
  }
  void sendEach(const DeliverInput& in) {
    if (!d_.channel || !d_.channel->send) return;
    // notice-route: the model reply: stored by the turn
    if (in.text && !in.text->empty() && d_.channel->send(t_.ctx.chatId, *in.text)) {
      t_.out.sent = t_.out.replyDone = true;
      t_.out.parts = 1;
      t_.out.bytes = (uint32_t)in.text->size();
    }
    // The status line here only when the host's deliver answers notImplemented (the binding's never does).
    // notice-route: device line: an engine without a binding (tests, the harness lab) records nothing
    if (in.statusText && !in.statusText->empty() && d_.channel->send(t_.ctx.chatId, *in.statusText))
      t_.out.statusSent = true;
  }

  Status storeEnd() {
    if (t_.endAttempted) return t_.endStored ? Status::success() : Status::fail(Err::NotStored, "plain::storeEnd");
    t_.endAttempted = true;   // tried once: a refusal inside the store never leaves two e items
    t_.end.cause = t_.cause;
    t_.end.rounds = std::max<uint16_t>(t_.rounds, t_.answeredBefore);   // the turn's, both runs (outcome.rounds: this one's)
    t_.end.ms = elapsedMs();
    // E2-Z35 (ruling 138 item 1): the turn records that its "sent:p<ref>" events are the whole truth of what went out
    // ("sent" alone: none did); a later request reads its photos' lines from them.
    event("sent");   // E2-Z47 claim 18: every turn the engine closes has a whole record
    // E2-Z64: the photos a view placed in the turn's last answered request ("held:p<ref>"): a later turn's open puts
    // them first among the earlier photos in view (the photos the conversation used last); the rest keep their order.
    for (const std::string& ref : t_.photos.placedLast) event("held:" + ref);
    tx::Item& e = blank(tx::ItemKind::TurnEnd);
    if (!turnEndItem(t_.ctx, t_.end, e).ok()) {   // RB-E3; until then the facts as they are
      blank(tx::ItemKind::TurnEnd);
      e.end = t_.end;
    }
    Status st = put(e);
    if (st.ok()) c_.lastClosedQ = e.q;
    if (st.ok() && t_.end.rounds) c_.lastRunQ = e.q;
    t_.endStored = st.ok();
    if (st.ok()) keepForInspector(e);
    return st;
  }

  // Lane E2-P-SURF: what a render of this turn's requests needs, kept until the next turn closes. A
  // refused allocation keeps nothing (the inspector then says there is no turn): never a failed turn.
  void keepForInspector(const tx::Item& e) {
    c_.last.reset();
    try {
      std::unique_ptr<LastTurn> l(new LastTurn());
      l->ctx = t_.ctx;
      l->ctx.who = nullptr;
      l->ctx.outsideBy = nullptr;
      l->system = t_.system;
      l->tools = t_.tools;
      l->head = t_.setup.head;
      l->head.key = [] { return std::string(); };   // the key is never copied
      l->head.bearer = nullptr;   // nor a connector's token (lane E2-P-CONN2)
      l->wire = t_.wire;
      l->end = e.end;
      l->end.promptHash = t_.end.promptHash;
      l->end.manifestHash = t_.end.manifestHash;
      l->endQ = e.q;
      l->bound = bound();
      l->photo = t_.setup.photo;
      l->longCache = t_.longCache;
      l->refusedPhotos = c_.head.refusedPhotos;
      c_.last = std::move(l);
    } catch (const std::bad_alloc&) {
      c_.last.reset();
    }
  }

 public:
  // A refused allocation stopped the turn (ruling 30), a designed state: the owner gets the
  // reply in hand (the answer, else the held reply) and the memory line, unless delivery had
  // already finished or the whole reply is with him (E2-LAT2: "send your message again" under a
  // complete answer runs a finished request twice; a line that was due goes out as it is);
  // nothing already sent is sent again; then the d item and afterDeliver,
  // the e item and head.json where storage allows. Each step stands alone: a second refusal
  // skips only that step, and nothing here lets a refusal leave.
  // Only std::bad_alloc is caught here; anything else leaves as it would from the turn.
  void refused() {
    try {
      settle();
    } catch (const std::bad_alloc&) {
    }
    if (!t_.deliverDone && !(t_.textTried && t_.out.replyDone)) {   // the memory line, kept since boot: it needs no allocation
      t_.cause.clear();
      t_.cause.append("memory");   // within the string's own buffer
      setStatusRef(StatusLine::CrashNotice, c_.memoryLine);
    }
    deliverAfterRefusal();
    try {
      (void)storeDelivery();
    } catch (const std::bad_alloc&) {
    }
    try {
      afterDeliver();
    } catch (const std::bad_alloc&) {
    }
    try {
      if (!t_.storeFailed && storeEnd().ok()) c_.head.openTurn = 0;
      c_.head.nextQ = c_.nextQ;
      if (d_.log->isOpen()) (void)d_.log->writeHead(c_.head);
    } catch (const std::bad_alloc&) {
    }
  }

 private:
  // The reply and the line as far as they had not gone out; when the reply's own step is
  // refused again, the memory line alone (the status step stands apart from the text step).
  void deliverAfterRefusal() {
    try {
      // notice-route: the reply (stored by the turn) and the status line (recorded by ChatBinding::deliverRecorded)
      deliver();
      return;
    } catch (const std::bad_alloc&) {
    }
    if (!t_.out.replyDone && !t_.out.statusSent && rank(t_.status) < rank(StatusLine::FailedWrite) &&
        !keptJoined(StatusLine::CrashNotice, c_.memoryLine)) {
      t_.status = StatusLine::CrashNotice;   // the reply is lost: the memory line, never a weaker one
      t_.statusRef = &c_.memoryLine;
      t_.storedRef = &c_.memoryStored;
      t_.statusKept.clear();
      t_.statusOutside = false;
    }
    try {
      // notice-route: the reply (stored by the turn) and the status line (recorded by ChatBinding::deliverRecorded)
      deliver(false);
    } catch (const std::bad_alloc&) {
    }
  }

 private:
  const EngineDeps& d_;
  PlainEngine::ChatState& c_;
  Turn& t_;
};

bool depsReady(const EngineDeps& d) {
  return d.platform && d.platform->nowMs && d.platform->delayMs && d.transport && d.log && d.arena && d.dispatch;
}

}  // namespace

namespace {

// The end of the last turn a request of which was answered (lane E2-SML4: what a failed or cut turn brought in, a report too, no
// answered request carried yet). The rows an import brings in close as turns with none.
uint64_t lastRun(const tx::TxArena& arena) {
  tx::Item it;
  for (size_t i = arena.count(); i-- > 0;) {
    tx::ArenaEntry e;
    if (!arena.header(i, e).ok() || e.kind != tx::ItemKind::TurnEnd) continue;
    if (arena.get(i, it).ok() && it.end.rounds) return e.q;
  }
  return 0;
}

// A turn end stored between turns (the resume seam closes a turn at boot, lane RB-X1): the last
// closed turn is the newest e item the engine has not seen, wherever it came from.
void syncClosed(PlainEngine::ChatState& c, const tx::TxArena& arena) {
  for (size_t i = arena.count(); i-- > 0;) {
    tx::ArenaEntry e;
    if (!arena.header(i, e).ok() || e.q < c.nextQ) return;
    if (e.kind == tx::ItemKind::TurnEnd) {
      c.lastClosedQ = std::max(c.lastClosedQ, e.q);
      c.lastRunQ = std::max(c.lastRunQ, lastRun(arena));
      return;
    }
  }
}

}  // namespace

PlainEngine::PlainEngine(const EngineDeps& deps) : deps_(deps), chat_(new (std::nothrow) ChatState()) {}

bool PlainEngine::unloaded() const { return chat_ && chat_->booted && chat_->unloaded; }
bool bringsPhotos(const std::vector<tx::Part>& parts) {
  return std::any_of(parts.begin(), parts.end(), [](const tx::Part& p) { return p.kind == tx::PartKind::Image; });
}
std::vector<std::string> ownPhotos(const std::vector<tx::Part>& parts) {
  std::vector<std::string> out;
  for (const tx::Part& p : parts)
    if (p.kind == tx::PartKind::Image && p.note.empty()) out.push_back(p.ref);
  return out;
}
bool cleanFirstRequest(const ExchangeResult& ex, uint16_t requestsBefore, uint8_t switches, bool stablePrefix) {
  return !requestsBefore && !switches && ex.requests == 1 && !ex.climbs &&
         !(ex.dropped & (dropped::kPhotos | dropped::kFileRef)) && !ex.failOver && ex.err == ExchangeErr::None &&
         stablePrefix;
}

bool PlainEngine::longCacheMarks(bool ownerLong) const { return plain::longCacheMarks(deps_, ownerLong); }
PlainEngine::~PlainEngine() = default;

tx::HeadState* PlainEngine::head() { return chat_ && chat_->booted ? &chat_->head : nullptr; }
std::vector<tx::DigestEntry>* PlainEngine::digests() { return chat_ && chat_->booted ? &chat_->live : nullptr; }
uint64_t PlainEngine::omittedThru() const { return chat_ && chat_->booted ? chat_->droppedThru : 0; }
uint32_t PlainEngine::newestTurn() const { return chat_ ? chat_->lastTurn : 0; }
void PlainEngine::noteKept(uint32_t turn) {
  if (chat_) chat_->lastTurn = std::max(chat_->lastTurn, turn);
}

const LastTurn* PlainEngine::lastTurn() const { return chat_ && chat_->booted ? chat_->last.get() : nullptr; }

Status PlainEngine::rebuildLast(size_t exchange, HttpRequest& out, tx::ArenaAllocFn alloc, tx::ArenaFreeFn release) const {
  const LastTurn* l = lastTurn();
  if (!l || !l->wire || !deps_.arena || !deps_.log) return Status::fail(Err::NotFound, "plain::PlainEngine::rebuildLast");
  RebuildInput in;
  in.end = &l->end;
  in.exchange = exchange;
  in.turn = &l->ctx;
  in.head = &l->head;
  in.wire = l->wire;
  in.system = &l->system;
  in.tools = &l->tools;
  in.items = deps_.arena;
  tx::TxLog* log = deps_.log;
  in.bulk = [log](const std::string& handle, std::string& o) { return log->readBulk(handle, 0, tx::kBulkMaxBytes, o); };
  in.photo = l->photo;
  in.bound = l->bound;
  in.longCache = l->longCache;
  in.refusedPhotos = &l->refusedPhotos;
  in.alloc = alloc;
  in.release = release;
  return rebuildRequest(in, out);
}

namespace {
// No memory for a turn's state: the person still hears the memory line, through the host's deliver (E2-NTC1: the
// binding's records what went out), else the bare channel.
void noMemoryNotice(const EngineDeps& deps, const TurnCtx& ctx, const std::string& line) {
  try {
    DeliverInput d;
    d.turn = &ctx;
    d.status = StatusLine::CrashNotice;
    d.statusText = &line;
    DeliverOutcome o;
    // notice-route: device line: recorded by the host's deliver (ChatBinding::deliverRecorded)
    if (deps.deliver) (void)deps.deliver(d, o);
    // notice-route: device line: no host deliver (an engine without a binding: tests, the harness lab), not recorded
    else if (deps.channel && deps.channel->send) (void)deps.channel->send(ctx.chatId, line);
  } catch (const std::bad_alloc&) {
  }
}
}  // namespace

TurnInput::TurnInput() noexcept = default;
TurnOutcome::TurnOutcome() noexcept = default;

Status PlainEngine::runTurn(const TurnInput& in, TurnOutcome& out) {
  renew(out);
  if (!depsReady(deps_) || !chat_ || !chat_->booted) return Status::fail(Err::InvalidArgument, "plain::PlainEngine::runTurn");
  std::unique_ptr<Turn> t(new (std::nothrow) Turn());
  if (!t) {   // not even the turn's state: the owner still hears it (nothing was stored)
    out.status = StatusLine::CrashNotice;
    noMemoryNotice(deps_, in.ctx, chat_->memoryLine);
    return Status::fail(Err::TooLarge, "plain::PlainEngine::runTurn.memory");
  }
  // Items stored between turns (the compaction driver's digests, the resume seam's items at
  // boot) take their q from head.nextQ: the turn's first item comes after them, and a turn the
  // resume seam closed counts as the last closed turn.
  syncClosed(*chat_, *deps_.arena);
  chat_->nextQ = std::max({chat_->nextQ, chat_->head.nextQ, deps_.arena->lastQ() + 1});
  Status st = Status::success();
  try {
    st = TurnRun(deps_, *chat_, *t).run(in);
  } catch (const std::bad_alloc&) {
    // A refused allocation is a designed state: what was stored stays, the owner is told, a
    // call left without its result is answered "outcome unknown" at the next turn open.
    TurnRun(deps_, *chat_, *t).refused();
    st = Status::fail(Err::TooLarge, "plain::PlainEngine::runTurn.memory");
  }
  // The plain fields first; the copies that allocate each stand alone (a refusal leaves them
  // empty, never the call).
  out.delivered = t->out.sent;
  out.reportsRefused = t->reportsRefused;
  out.rounds = t->rounds;
  out.toolCalls = t->end.tools;
  out.headRequests = t->end.headRequests;
  out.lost = t->lost;
  out.trip = t->trip;
  out.status = t->status;
  out.parkHost = t->parkHost;
  out.parkUntold = t->parkUntold();
  out.parkStatus = t->parkStatus;
  out.parkBilling = t->parkBilling;
  out.parkModel = t->parkModel;
  out.failOver = t->failOver;
  out.localMemory = t->localMemory;
  out.modelUnusable = t->modelUnusable;
  out.unusableProvider = t->unusableProvider;
  out.unusableModel = t->unusableModel;
  out.switches = t->switches;
  out.first = t->first;   // E2-DRM1
  out.paidPrompt = t->paidPrompt;
  out.routerMovesPick = t->routerMovesPick;
  // A deferred effect's bit is set only once its argument is copied: never a head switch without its head.
  for (size_t k = 0; k < kDeferredKinds; ++k) {
    if (!((t->deferred.mask >> k) & 1u)) continue;
    try {
      out.deferred.arg[k] = t->deferred.arg[k];
      out.deferred.mask |= (uint8_t)(1u << k);
    } catch (const std::bad_alloc&) {
    }
  }
  try {
    if (t->replyText) out.text = *t->replyText;
    if (t->statusRef) {
      out.statusText = *t->statusRef;
      out.statusStored = t->storedLine();
    }
    out.end = t->end;
    out.end.cause = t->cause;   // also when no e item could be stored
    out.parkText = t->parkText;
    out.shares = t->shares;
    out.routerPicked = t->routerPicked;   // E2-Z6 G30
    out.routerUsed = t->routerUsed;
    out.fallbackRefusals = t->fallbackRefusals;
  } catch (const std::bad_alloc&) {
  }
  return st;
}

Status PlainEngine::flushHeld() {
  if (!chat_ || !chat_->booted || !deps_.log || !deps_.arena || !deps_.log->heldCount()) return Status::success();
  const Status st = deps_.log->flushHeld(*deps_.arena);
  if (deps_.log->isOpen() && !deps_.log->heldCount()) {   // written whole: the episode is over, no hole to name
    chat_->storageEpisode = false;
    chat_->noteDue = deps_.log->lostCount() != chat_->lostAtEpisode;   // a hole owes its note (E2-Z63)
  }
  return st;
}

uint32_t PlainEngine::heldItems() const { return deps_.log ? deps_.log->heldCount() : 0; }

Status PlainEngine::idle(const IdleCtx& ctx, IdleOutcome& out) {
  out = IdleOutcome{};
  if (!chat_ || !chat_->booted) return Status::fail(Err::InvalidArgument, "plain::PlainEngine::idle");
  if (chat_->unloaded) return Status::success();   // no compaction over RAM-only numbers
  (void)flushHeld();   // E2-BFIX1: what storage refused goes first, in order
  if (deps_.hooks) out = deps_.hooks->runIdleStep(ctx);
  endLeftCopies(deps_, *chat_);   // E2-FIX610: a summary stored by this step
  return Status::success();
}

bool PlainEngine::photoCopyDue() const {
  // Not before head.json's ids are back in the table (the clock was set at a turn's open): a photo may have its copy there.
  return chat_ && chat_->idsRestored && providers::imageparts::copyDue(chat_->want, deps_.platform->nowMs());
}

void PlainEngine::dropWantedCopies() {
  if (chat_) dropWanted(*chat_);
}

bool PlainEngine::photoCopyStep(const providers::PhotoIo& io) {
  try {
    if (!photoCopyDue()) return false;
    if (!providers::imageparts::copyStep(chat_->want, deps_.chatKey, io, deps_.platform->nowMs())) return false;
    recordCopies(deps_, *chat_);   // now, so a restart loses no copy it made
    return true;
  } catch (const std::bad_alloc&) {   // that photo is passed over: the next message sends it as bytes and wants its copy again
    return false;
  }
}

namespace {

// What the filled arena says about the chat: the next q, the last turn, the last closed turn
// and the digests in force.
void settleLoaded(const EngineDeps& deps, PlainEngine::ChatState& c) {
  c.nextQ = std::max<uint64_t>(std::max<uint64_t>(c.head.nextQ, deps.arena->lastQ() + 1), 1);
  bool any = false;   // a turn of its own, not a note alone
  for (size_t i = 0; i < deps.arena->count(); ++i) {
    tx::ArenaEntry e;
    if (!deps.arena->header(i, e).ok()) continue;
    c.lastTurn = std::max(c.lastTurn, e.turn);
    any |= e.turn && e.kind != tx::ItemKind::DeviceNote;
    if (e.kind == tx::ItemKind::TurnEnd) c.lastClosedQ = e.q;
  }
  // Everything is in the summary: the numbers go on from the card (E2-CURG), never from 1 again.
  if (!any && c.head.thru && deps.log->isOpen()) c.lastTurn = std::max(c.lastTurn, deps.log->coveredTurn(c.head));
  c.lastRunQ = lastRun(*deps.arena);
  c.live.clear();
  if (deps.files && deps.log->isOpen() && tx::loadDigests(*deps.files, deps.chatKey, c.head, c.live).ok()) {
    std::string block;
    tx::SettleReport rep;
    (void)tx::settleDigests(*deps.files, deps.chatKey, tx::profileOfHead(c.head.profile), c.live, block, rep);
  }
}

// The chat from storage at boot: the log opened, the arena filled after thru, then
// settleLoaded. Io: on a device with no card fitted (EngineDeps::noCard) the chat runs from RAM
// by design; with a card fitted the chat is marked unloaded (the stored conversation exists or
// cannot be ruled out) and reopen() loads it later.
Status loadChat(const EngineDeps& deps, PlainEngine::ChatState& c) {
  c = PlainEngine::ChatState{};
  c.memoryLine = noMemoryLine();
  c.memoryLandedLine = noMemoryLandedLine();
  c.memoryStored = texts::device_notes::kNoMemory;
  if (deps.holdUnloaded && deps.holdUnloaded()) {   // P3: nothing is stored before the import's Done
    c.unloaded = true;
    hlog::logf("plain(%s): the earlier conversation is not imported yet: held in RAM", deps.chatKey.c_str());
    settleLoaded(deps, c);
    c.booted = true;
    return Status::success();
  }
  Status st = deps.log->open(c.head);
  if (!st.ok() && st.err != Err::Io) return st;
  if (st.ok()) {
    tx::FillReport report;
    if (!(st = deps.log->fill(c.head, *deps.arena, report)).ok()) return st;
    c.droppedThru = report.droppedThru;
  } else {
    c.unloaded = !(deps.noCard && deps.noCard());
    if (c.unloaded) hlog::logf("plain(%s): the stored conversation could not be loaded: held in RAM", deps.chatKey.c_str());
  }
  settleLoaded(deps, c);
  c.booted = true;
  return Status::success();
}

// A RAM item's own numbers moved past the stored ones, and the pointers its stub or long-text
// head wrote ("r<q>", "view id=r<q>") moved with them. Only device-written fields are touched;
// the owner's and the model's words are never rewritten.
bool isDigit(char ch) { return ch >= '0' && ch <= '9'; }

// "r<digits>" at `i`, after a space, '=' or '(' and not followed by a digit: its number and end.
bool pointerAt(const std::string& s, size_t i, size_t& end, uint64_t& q) {
  if (s[i] != 'r' || i == 0 || (s[i - 1] != ' ' && s[i - 1] != '=' && s[i - 1] != '(')) return false;
  end = i + 1;
  while (end < s.size() && isDigit(s[end])) ++end;
  if (end == i + 1 || end - i > 20) return false;
  q = std::strtoull(s.substr(i + 1, end - i - 1).c_str(), nullptr, 10);
  return true;
}

void shiftPointers(std::string& s, uint64_t lastRamQ, uint64_t shift) {
  if (!shift || s.empty()) return;
  std::string out;
  out.reserve(s.size() + 16);
  for (size_t i = 0; i < s.size();) {
    size_t end = 0;
    uint64_t q = 0;
    if (pointerAt(s, i, end, q) && q >= 1 && q <= lastRamQ) {
      out += 'r';
      out += std::to_string(q + shift);
      i = end;
      continue;
    }
    out += s[i++];
  }
  s.swap(out);
}

uint32_t turnRoom(uint64_t shift) { return static_cast<uint32_t>(std::min<uint64_t>(shift, UINT32_MAX / 2)); }

// The first append fixes the shifts; a later line the log counted that is not ours moves them on.
void shiftFor(PlainEngine::ChatState& c, const tx::Item& it, uint64_t storedNext) {
  if (!c.shiftSet) {
    c.qShift = storedNext > it.q ? storedNext - it.q : 0;
    c.turnShift = it.turn && storedNext > it.turn ? turnRoom(storedNext - it.turn) : 0;
    c.shiftSet = true;
  } else if (it.q + c.qShift < storedNext) {   // a line the log counted that is not ours
    const uint64_t extra = storedNext - (it.q + c.qShift);
    c.qShift += extra;
    c.turnShift = turnRoom(c.turnShift + extra);
  }
}

// E2-NTC1: a notice note the stored conversation holds already (its row in the log's delivered set).
bool heldOnCard(const tx::Item& it, const tx::TxLog& log) {
  return it.kind == tx::ItemKind::DeviceNote && it.note == tx::NoteClass::Notice && it.m && log.delivered(it.m);
}

// The RAM items after the stored conversation, in order, each once (lane E2-STORE, finding S5).
// The first append fixes the shifts: q past the stored next q, turn past it too (a turn number
// is never above its items' q). A refusal stops the merge with what is left still in RAM; the
// next reopen() resumes after mergedThru.
Status mergeRam(const EngineDeps& deps, PlainEngine::ChatState& c) {
  const uint64_t lastRamQ = c.nextQ ? c.nextQ - 1 : 0;
  for (size_t i = 0; i < deps.arena->count(); ++i) {
    tx::Item it;
    Status st = deps.arena->get(i, it);
    if (!st.ok()) return st;
    if (it.q <= c.mergedThru) continue;
    if (heldOnCard(it, *deps.log)) {
      c.mergedThru = it.q;
      continue;
    }
    shiftFor(c, it, deps.log->lastQ() + 1);
    const uint64_t ramQ = it.q;
    it.q += c.qShift;
    if (it.turn) it.turn += c.turnShift;
    shiftPointers(it.st, lastRamQ, c.qShift);
    if (it.kind == tx::ItemKind::Assistant && !it.handle.empty()) shiftPointers(it.x, lastRamQ, c.qShift);
    tx::StoreState state = tx::StoreState::NotStored;
    st = deps.log->append(it, state);
    if (!st.ok()) return st;
    if (state != tx::StoreState::Stored) return Status::fail(Err::NotStored, "plain::reopen.merge");
    c.mergedThru = ramQ;
  }
  return Status::success();
}

// reopen(): open the log, merge, refill the arena from the log. Any refusal closes the log again
// (nothing more is written until the merge can finish) and leaves the chat unloaded.
Status reopenChat(const EngineDeps& deps, PlainEngine::ChatState& c) {
  tx::HeadState h;
  Status st = deps.log->open(h);
  if (st.ok()) st = mergeRam(deps, c);
  if (!st.ok()) {
    deps.log->close();
    return st;
  }
  // Every RAM item is on the card now: the arena is refilled from the log, so it holds the
  // stored conversation and the merged turns under their stored numbers.
  const uint32_t lastTurn = c.lastTurn + c.turnShift;
  h.nextQ = std::max<uint64_t>(h.nextQ, deps.log->lastQ() + 1);
  deps.arena->clear();
  tx::FillReport report;
  try {
    st = deps.log->fill(h, *deps.arena, report);
  } catch (const std::bad_alloc&) {
    st = Status::fail(Err::TooLarge, "plain::reopen.fill");
  }
  if (!st.ok()) {
    // A partial fill: what the arena holds is stored, what it misses is on the card. The chat
    // stays unloaded (closed log) with every q up to the log's last counted as merged.
    deps.log->close();
    c.mergedThru = std::max(deps.log->lastQ(), deps.arena->lastQ());
    c.qShift = 0;
    c.turnShift = 0;
    c.shiftSet = false;
    c.lastTurn = lastTurn;
    c.nextQ = std::max<uint64_t>(c.nextQ, c.mergedThru + 1);
    return st;
  }
  const std::string memoryLine = c.memoryLine, memoryLanded = c.memoryLandedLine, memoryStored = c.memoryStored;
  tx::RecentFilesBlock recent = c.recent;
  for (const std::string& ref : c.head.refusedPhotos)   // E2-REP4: refused in RAM, kept (bounded, oldest out)
    if (std::find(h.refusedPhotos.begin(), h.refusedPhotos.end(), ref) == h.refusedPhotos.end()) h.refusedPhotos.push_back(ref);
  while (h.refusedPhotos.size() > tx::kHeadMaxRefusedPhotos) h.refusedPhotos.erase(h.refusedPhotos.begin());
  c = PlainEngine::ChatState{};   // afterRestart: the next turn opens cold over the whole conversation
  c.memoryLine = memoryLine;
  c.memoryLandedLine = memoryLanded;
  c.memoryStored = memoryStored;
  c.recent = recent;
  c.head = h;
  c.droppedThru = report.droppedThru;
  settleLoaded(deps, c);
  c.lastTurn = std::max(c.lastTurn, lastTurn);
  c.booted = true;
  (void)deps.log->writeHead(c.head);   // a cache: Io loses nothing
  hlog::logf("plain(%s): the stored conversation is loaded again; the RAM turns follow it", deps.chatKey.c_str());
  return Status::success();
}

}  // namespace

// A refused allocation anywhere in boot, the resume seam included, is a status.
Status PlainEngine::boot(const BootCtx& ctx) {
  if (!depsReady(deps_) || !chat_) return Status::fail(Err::InvalidArgument, "plain::PlainEngine::boot");
  // Ruling 91 blockers/F6: no compaction installed is never silent.
  if (!deps_.noCompaction && (!deps_.hooks || !deps_.hooks->has(Seam::IdleStep, HookSlot::Compaction))) {
    hlog::logf("plain(%s): no compaction installed (HookSlot::Compaction): boot refused", deps_.chatKey.c_str());
    return Status::fail(Err::InvalidArgument, "plain::PlainEngine::boot.compaction");
  }
  if (deps_.noCompaction) hlog::logf("plain(%s): no compaction, by the binding: %s", deps_.chatKey.c_str(), deps_.noCompaction);
  try {
    const Status st = loadChat(deps_, *chat_);
    if (!st.ok()) return st;
    return deps_.hooks ? deps_.hooks->runBootResume(ctx) : Status::success();
  } catch (const std::bad_alloc&) {
    return Status::fail(Err::TooLarge, "plain::PlainEngine::boot.memory");
  }
}

Status PlainEngine::reopen() {
  if (!depsReady(deps_) || !chat_ || !chat_->booted) return Status::fail(Err::InvalidArgument, "plain::PlainEngine::reopen");
  if (!chat_->unloaded) return Status::success();
  try {
    return reopenChat(deps_, *chat_);
  } catch (const std::bad_alloc&) {
    deps_.log->close();   // a refusal before the refill: the arena still holds every RAM item
    return Status::fail(Err::TooLarge, "plain::PlainEngine::reopen.memory");
  }
}

Status PlainEngine::reopenAs(tx::TxLog& log, const std::string& chatKey) {
  if (!depsReady(deps_) || !chat_ || !chat_->booted || !chat_->unloaded || !tx::chatKeyOk(chatKey) || chatKey == deps_.chatKey)
    return Status::fail(Err::InvalidArgument, "plain::PlainEngine::reopenAs");
  std::unique_ptr<EngineDeps> d(new (std::nothrow) EngineDeps(deps_));   // off the poll task's stack
  if (!d) return Status::fail(Err::TooLarge, "plain::PlainEngine::reopenAs.memory");
  d->log = &log;
  d->chatKey = chatKey;
  try {
    return reopenChat(*d, *chat_);
  } catch (const std::bad_alloc&) {
    log.close();
    return Status::fail(Err::TooLarge, "plain::PlainEngine::reopenAs.memory");
  }
}

}  // namespace plain
}  // namespace agent
