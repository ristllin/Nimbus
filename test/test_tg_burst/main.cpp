// The shipped engine's receive cycle (lane E2-LAT2): tg_settle.h's text window is the one value the two engines
// do not share, and the native env names no engine.
#define NIMBUS_ENGINE 2
#include <unity.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "nimbus/net/tg_poll_sched.h"   // tgIdleEnds
#include "nimbus/net/tg_receive.h"
#include "nimbus/orch/media_label.h"

// The Telegram receive cycle (nimbus/net/tg_receive.h, the code src/agent/telegram.cpp
// runs) against a fake Telegram, a fake card and a millisecond clock, over random
// bursts: 1-3 chats, albums of 2-10 photos with the caption on a random item, voice
// notes, commands and texts, gaps of 0-10 s, turns of 5-120 s, restarts of every kind
// at a random step, and a full settings store. The MASTER properties:
//   - each update lands in exactly one turn, or twice only if it was in the page in
//     flight at a restart (at most one replayed page);
//   - arrival order per chat is kept;
//   - no item is acked (the cursor past it, or Telegram told) before its turn returns;
//   - at most one TLS session is open at a time;
//   - the modelled PSRAM stays within budget;
//   - no settings (NVS) write happens during a hold;
//   - a held page re-polls at most ceil(quiet / 1000) + 1 times while it does not grow,
//     and no hold outlives the maximum;
//   - the poison guard acks a page after 2 crash resets on it;
//   - the 15 Oct sequence: the turn that contains the follow-up text also contains all
//     three photo segments, and no turn with that text runs before photo 3 is rendered;
//   - every window rule end to end: a text and the photo (or album) sent inside the text
//     window (1.5 s on the new engine) are one turn, the text first; a photo past the
//     window is the next turn and is told the text's answer is already in the chat; a
//     photo and the text 2 s after it are one turn; a text between an album's photos does
//     not split the album; a plain text waits the text window and no longer; a command
//     never waits; a burst is capped in items and in time.

using nimbus::core::TgOffsetCursor;
using nimbus::net::BootKind;
using nimbus::net::TgCycle;
using nimbus::net::TgFetch;
using nimbus::net::TgGuard;
using nimbus::net::TgGuardStore;
using nimbus::net::TgNotice;
using nimbus::net::TgReceiver;
using nimbus::orch::ClassifiedUpdate;
using nimbus::orch::MessageBatcher;
using nimbus::tg::Attachment;
using nimbus::tg::Update;

void setUp() {}
void tearDown() {}

static constexpr uint32_t kBuild = 0x1234ABCDu;
static constexpr int64_t kEpoch0 = 1792400000;   // the device clock at t = 0 (set)
static constexpr size_t kSlots = nimbus::orch::kBatchMaxMediaPerDrain;
// PSRAM model (wf2 section 1.7): the 128 KB poll body, the slot array, one image's
// base64 while it is described, the vision reply, and the descriptions held.
static constexpr size_t kPollBody = 128 * 1024, kSlotBytes = 600, kB64 = 699056, kVisionReply = 16384;
// The fake Telegram's timing: a fresh TLS handshake and a getUpdates round trip.
static constexpr uint32_t kHandshakeMs = 1200, kRoundTripMs = 150;
static constexpr size_t kPsramBudget = 1024 * 1024;

struct Restart {
  BootKind kind;
};

// ---- the fake world ---------------------------------------------------------------

struct Msg {
  int32_t uid;
  std::string chat;
  int64_t mid;
  int64_t date;
  Attachment::Kind kind = Attachment::Kind::None;
  std::string text;          // text or caption
  std::string group;         // media_group_id
  uint32_t arriveMs = 0;
  bool poison = false;       // processing it crashes the device (panic)
  bool turnPoison = false;   // a turn carrying it crashes the device
  bool classifyPoison = false;   // classifying it crashes the device
  bool answerCrash = false;  // its turn's answer goes out, then the turn's later work crashes
  bool fetchFails = false;   // its download fails (the label says why)
  bool forwarded = false;    // somebody else wrote it first
};

struct World {
  uint32_t now = 0;
  std::vector<Msg> all;      // every update ever sent, ascending uid
  int32_t confirmed = 0;     // Telegram has deleted every uid below this
  int nextUid = 5000;
  // Device-side facts.
  bool pollOpen = false;
  bool answerEarly = true;   // the device records a turn as answered when its reply goes out (RB-TS1)
  int answersSent = 0;       // replies that reached the chat
  int workSessions = 0;      // open non-poll TLS sessions (must stay 0 or 1, never with the poll socket)
  size_t psram = kPollBody, psramPeak = kPollBody;
  // The settings store: the offset key.
  bool storeFull = false;
  int32_t stored = 0;
  int writes = 0;
  bool holding = false;
  int writesDuringHold = 0;
  // Who may write, changed on the web page at `accessAt`: before it `before`, from it on `after` (a chat's id, or none).
  uint32_t accessAt = 0;
  std::string onlyBefore, onlyAfter;
  std::map<std::string, int> brought;   // photos and voice notes fetched, by chat
  std::map<int32_t, BootKind> stopsOnce;   // an update whose processing restarts the device one single time, and how
  bool mayWrite(const std::string& chat) const {
    if (chat == "666") return false;   // a stranger
    if (chat == onlyBefore) return now < accessAt;
    return chat != onlyAfter || now >= accessAt;
  }
  // RTC no-init memory: survives every restart but a power-on.
  TgGuardStore rtc{};

  int64_t epoch() const { return kEpoch0 + now / 1000; }
  // When the first update from id `from` on arrives (UINT32_MAX: none was sent).
  uint32_t firstFrom(int32_t from) const {
    uint32_t at = UINT32_MAX;
    for (const Msg& m : all)
      if (m.uid >= from) at = std::min(at, m.arriveMs);
    return at;
  }
  void psramAdd(size_t n) {
    psram += n;
    psramPeak = std::max(psramPeak, psram);
  }
  void psramSub(size_t n) { psram -= n; }
  bool writeOffset(int32_t v) {
    ++writes;
    if (holding) ++writesDuringHold;
    if (v != 0 && storeFull) return false;
    stored = v;
    return true;
  }
  Msg& send(const std::string& chat, Attachment::Kind kind, const std::string& text, uint32_t at,
            const std::string& group = "") {
    // Telegram numbers updates in the order they arrive: a message never gets a higher
    // update id than one that arrives after it (a later id never jumps the queue).
    if (!all.empty() && at < all.back().arriveMs) at = all.back().arriveMs;
    Msg m;
    m.uid = nextUid++;
    m.chat = chat;
    m.mid = m.uid * 3;
    m.date = kEpoch0 + at / 1000;
    m.kind = kind;
    m.text = text;
    m.group = group;
    m.arriveMs = at;
    all.push_back(m);
    return all.back();
  }
  const Msg* byUid(int32_t uid) const {
    for (const Msg& m : all)
      if (m.uid == uid) return &m;
    return nullptr;
  }
};

// What the turns carried, for the properties.
struct Turn {
  std::string chat;
  std::string text;
  bool command = false;
  uint32_t startMs = 0;
  std::vector<int32_t> uids;   // every "#<uid>#" in the text, in order
  std::vector<int32_t> photos;   // what stood in the device's one photo set when it began, by update id
};

static std::vector<int32_t> uidsIn(const std::string& t) {
  std::vector<int32_t> out;
  for (size_t p = t.find('#'); p != std::string::npos; p = t.find('#', p + 1)) {
    const size_t e = t.find('#', p + 1);
    if (e == std::string::npos) break;
    const std::string mid = t.substr(p + 1, e - p - 1);
    if (!mid.empty() && mid.find_first_not_of("0123456789") == std::string::npos) {
      out.push_back(std::stoi(mid));
      p = e;
    }
  }
  return out;
}

// The device: every RAM object a restart loses, and the Io the receiver calls.
struct Device {
  World& w;
  std::mt19937& rng;
  TgOffsetCursor cursor;
  MessageBatcher batch;
  TgGuard guard;
  TgReceiver rx;
  std::vector<Turn>& turns;
  std::map<int, int32_t> slots;   // slot -> uid
  std::vector<int32_t> inFlight;  // uids of the page being processed
  std::vector<int32_t> photoSet;  // the photos taken in: ONE set, as the device keeps it (agent::vision::turnSet)
  int restartPct = 0;             // chance (per mille) of a restart at each step
  uint32_t turnMinMs = 5000, turnMaxMs = 120000;
  uint32_t replyAfterMs = 0;      // the turn's work before its reply goes out (turnMinMs..turnMaxMs is what follows it)
  std::vector<uint32_t> sendsAtMs;   // what the turn sends (ms from its start; the last one ends its answer); empty: one
                                     // reply after replyAfterMs
  int dupNotices = 0, ceilingNotices = 0, poisonNotices = 0, failedReplies = 0;
  std::vector<int32_t> lastPage;   // uids of the page fetched last
  std::vector<std::pair<uint32_t, std::string>>* typingsOut = nullptr;   // the run's typing log
  std::vector<std::pair<uint32_t, std::string>> typings;
  std::set<int32_t>* poisoned = nullptr;   // uids acked unprocessed by the poison guard

  Device(World& world, std::mt19937& r, std::vector<Turn>& t, BootKind boot)
      : w(world), rng(r), guard(world.rtc), rx(cursor, batch, guard), turns(t) {
    guard.boot(boot, kBuild);
    cursor.seed(w.stored);
  }

  void maybeRestart() {
    if (restartPct && (int)(rng() % 1000) < restartPct) throw Restart{(BootKind)(rng() % 3)};
  }
  void closePoll() { w.pollOpen = false; }
  void work(uint32_t ms) {   // one non-poll TLS session: the poll socket closes first
    closePoll();
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, w.workSessions, "two TLS sessions at once");
    ++w.workSessions;
    w.now += ms;
    --w.workSessions;
  }

  static Update toUpdate(const Msg& m) {
    Update u;
    u.updateId = m.uid;
    u.chatId = m.chat;
    u.from = "u" + m.chat;
    u.messageId = m.mid;
    u.date = m.date;
    u.mediaGroupId = m.group;
    u.forwarded = m.forwarded;
    u.text = m.text;
    u.attachment.kind = m.kind;
    if (m.kind != Attachment::Kind::None) {
      u.attachment.fileId = "f" + std::to_string(m.uid);
      u.attachment.fileUniqueId = "U" + std::to_string(m.uid);
      u.textIsCaption = !m.text.empty();
    }
    return u;
  }

  // ---- Io ----
  TgFetch fetch(int32_t offset, int timeoutS, std::vector<Update>& out) {
    maybeRestart();
    TgFetch f;
    f.rp.limit = 10;
    if (!w.pollOpen) w.now += kHandshakeMs;
    w.pollOpen = true;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, w.workSessions, "poll while a work session is open");
    w.confirmed = std::max(w.confirmed, offset);   // getUpdates confirms below its offset
    // Telegram serves what it still holds: nothing below the confirmed point.
    const int32_t from = std::max(offset, w.confirmed);
    if (timeoutS > 0 && w.firstFrom(from) > w.now) {
      const uint32_t next = std::min(w.now + (uint32_t)timeoutS * 1000, w.firstFrom(from));
      // A change of who may write ends the wait, as what a page staged does (telegram.cpp idleWaitEnds).
      if (w.accessAt > w.now && w.accessAt < next && nimbus::net::tgIdleEnds(false, false, true, true)) {
        w.now = w.accessAt;
        w.pollOpen = false;
        f.yielded = true;
        return f;
      }
      w.now = next;
    }
    w.now += kRoundTripMs;
    for (const Msg& m : w.all)
      if (m.uid >= from && m.arriveMs <= w.now && (int)out.size() < f.rp.limit) out.push_back(toUpdate(m));
    f.rp.count = (int)out.size();
    lastPage.clear();
    for (const Update& u : out) lastPage.push_back(u.updateId);
    return f;
  }
  uint32_t nowMs() const { return w.now; }
  int64_t nowEpoch() const { return w.epoch(); }
  uint32_t bestEpoch() const { return (uint32_t)w.epoch(); }
  bool allowed(const std::string& chat) const { return w.mayWrite(chat); }   // the list in force now (telegram.cpp takeAccess)
  bool isOwnerChat(const std::string& chat) const { return chat != "300"; }   // 300: a member
  ClassifiedUpdate classify(const Update& u) {
    const Msg* src = w.byUid(u.updateId);
    if (src && src->classifyPoison) throw Restart{BootKind::Crash};
    ClassifiedUpdate cu;
    cu.updateId = u.updateId;
    cu.action = ClassifiedUpdate::Action::AckOnly;
    if (!allowed(u.chatId)) return cu;
    cu.chatId = u.chatId;
    cu.from = u.from;
    cu.text = u.forwarded ? "Forwarded message (not run as a command):\n" + u.text : u.text;   // telegram.cpp turnWords
    const Attachment::Kind k = u.attachment.kind;
    if (k == Attachment::Kind::Photo || k == Attachment::Kind::Voice) {
      if (slots.size() >= kSlots) {
        cu.action = ClassifiedUpdate::Action::StopNoAck;
        return cu;
      }
      int s = 0;
      while (slots.count(s)) ++s;
      slots[s] = u.updateId;
      if (slots.size() == 1) w.psramAdd(kSlots * kSlotBytes);   // the lazy slot array
      cu.slot = s;
      cu.action = k == Attachment::Kind::Photo ? ClassifiedUpdate::Action::BatchMedia
                                               : ClassifiedUpdate::Action::BatchVoice;
      return cu;
    }
    cu.action = ClassifiedUpdate::Action::BatchText;
    return cu;
  }
  bool processMedia(size_t, size_t k, size_t n, int slot, std::string& seg) {
    const int32_t uid = slots.at(slot);
    ++w.brought[w.byUid(uid)->chat];
    const Msg* m = w.byUid(uid);
    maybeRestart();
    work(1500 + rng() % 2000);   // getFile + download
    if (m && m->poison) throw Restart{BootKind::Crash};
    if (const auto once = w.stopsOnce.find(uid); once != w.stopsOnce.end()) {
      const BootKind kind = once->second;
      w.stopsOnce.erase(once);
      throw Restart{kind};
    }
    if (m && m->fetchFails) {
      nimbus::orch::MediaLabel f;
      f.k = (int)k + 1;
      f.n = (int)n;
      f.cls = nimbus::orch::MediaClass::FetchFailed;
      f.detail = "download failed #" + std::to_string(uid) + "#";
      seg = nimbus::orch::mediaSegment(f);
      return false;
    }
    w.psramAdd(kB64 + kVisionReply);
    work(4000 + rng() % 4000);   // vision
    w.psramSub(kB64 + kVisionReply);
    w.psramAdd(nimbus::orch::kMediaTextMax);   // the description, held until the page ends
    maybeRestart();
    nimbus::orch::MediaLabel l;
    l.k = (int)k + 1;
    l.n = (int)n;
    char ref[17];
    std::snprintf(ref, sizeof ref, "%016x", (unsigned)uid);
    l.ref = ref;
    l.detail = "photo #" + std::to_string(uid) + "#";
    seg = nimbus::orch::mediaSegment(l);
    photoSet.push_back(uid);
    return true;
  }
  void mediaFailed(const std::string&, size_t) { ++failedReplies; }
  void dropMedia() { photoSet.clear(); }
  void skipMedia(size_t, size_t k, size_t n, int slot, std::string& seg) {
    nimbus::orch::MediaLabel l;
    l.k = (int)k + 1;
    l.n = (int)n;
    l.cls = nimbus::orch::MediaClass::FetchFailed;
    l.detail = "skipped #" + std::to_string(slots.at(slot)) + "#";
    seg = nimbus::orch::mediaSegment(l);
  }
  bool processVoice(int slot, std::string& transcript) {
    const int32_t uid = slots.at(slot);
    ++w.brought[w.byUid(uid)->chat];
    maybeRestart();
    work(3000);
    const Msg* m = w.byUid(uid);
    if (m && m->fetchFails) return false;   // not fetched or not transcribed: the sender is told
    transcript = "voice #" + std::to_string(uid) + "#";
    return true;
  }
  void runTurn(const std::string&, const std::string& chat, const nimbus::orch::PsString& text, bool command) {
    Turn t;
    t.chat = chat;
    t.text = text.c_str();
    t.command = command;
    t.startMs = w.now;
    t.uids = uidsIn(t.text);
    t.photos = photoSet;
    // Nothing in this turn is acked yet: the cursor is not past it, and Telegram has
    // not been told (it confirms only what a later poll's offset passes).
    for (int32_t id : t.uids) {
      TEST_ASSERT_TRUE_MESSAGE(id >= cursor.offset(), "an item was acked before its turn ran");
      TEST_ASSERT_TRUE_MESSAGE(id >= w.confirmed, "Telegram was told before the turn ran");
    }
    turns.push_back(t);
    maybeRestart();
    for (int32_t id : t.uids)
      if (const Msg* m = w.byUid(id))
        if (m->turnPoison) throw Restart{BootKind::Crash};
    sendReply();
    for (int32_t id : t.uids)
      if (const Msg* m = w.byUid(id))
        if (m->answerCrash) throw Restart{BootKind::Crash};
    work(turnMinMs + rng() % (turnMaxMs - turnMinMs + 1));
    maybeRestart();
  }
  // The reply goes out inside the turn (lane RB-TS1), before its remaining writes: one message after replyAfterMs, or
  // a line before the turn and the parts of a long reply (sendsAtMs), each told to the receiver as the device does.
  void sendReply() {
    const std::vector<uint32_t> one{replyAfterMs};
    uint32_t at = 0;
    for (uint32_t s : sendsAtMs.empty() ? one : sendsAtMs) {
      if (s > at) work(s - at);
      at = s;
      if (w.answerEarly) rx.noteCurrentAnswered(bestEpoch());
    }
    ++w.answersSent;
  }
  void typing(const std::string& chat) { typings.push_back({w.now, chat}); }
  void notice(const TgNotice& n) {
    if (n.kind == TgNotice::Kind::Duplicate) ++dupNotices;
    if (n.kind == TgNotice::Kind::Ceiling) ++ceilingNotices;
    if (n.kind == TgNotice::Kind::Poison) {
      ++poisonNotices;
      TEST_ASSERT_TRUE(n.items >= 1 && n.items <= (int)lastPage.size());
      if (poisoned) poisoned->insert(lastPage.begin(), lastPage.end());
    }
  }
  void checkpoint() {
    cursor.checkpoint(w.now, [&](int32_t v) { return w.writeOffset(v); });
  }
  void endPage() {
    if (!slots.empty()) w.psramSub(kSlots * kSlotBytes);
    slots.clear();
    w.psram = kPollBody;   // descriptions and slots freed with the page
  }

  // One poll-task cycle's Telegram part, as pollTask runs it.
  TgCycle cycleOnce() {
    w.holding = false;   // a dispatch may checkpoint a command page: not a hold
    const TgCycle c = rx.cycle(*this, 30);
    w.holding = rx.holding();
    if (!rx.holding()) cursor.persist(w.now, [&](int32_t v) { return w.writeOffset(v); });
    // The inter-cycle pause: a held page re-polls after the settle pace (shorter at the
    // end of its window), anything else after the normal pause.
    w.now += rx.holding() ? rx.settle().repollInMs(w.now) : nimbus::net::kSettleRepollMs;
    return c;
  }
};

// Run the world until every message has arrived and the device is idle, restarting
// the device whenever a step throws.
struct Run {
  World w;
  std::mt19937 rng;
  std::vector<Turn> turns;
  int restarts = 0, powerOns = 0;
  int restartPct = 0;
  uint32_t turnMinMs = 5000, turnMaxMs = 120000;   // each turn's duration (uniform)
  uint32_t replyAfterMs = 0;                       // Device::replyAfterMs
  std::vector<uint32_t> sendsAtMs;                 // Device::sendsAtMs
  int maxHeldRun = 0;
  std::vector<std::pair<uint32_t, int>>* cycles = nullptr;   // each cycle's end and its kind, when a test asks
  std::set<int32_t> replayable;   // uids of pages in flight at a restart
  std::set<int32_t> poisoned;     // uids of pages the poison guard acked unprocessed
  int dupNotices = 0, ceilingNotices = 0, poisonNotices = 0, failedReplies = 0;

  explicit Run(uint32_t seed) : rng(seed) {}

  void go(uint32_t untilMs, BootKind firstBoot = BootKind::PowerOn) {
    BootKind boot = firstBoot;
    for (int lives = 0; lives < 200 && (w.now < untilMs || pending()); ++lives) {
      Device d(w, rng, turns, boot);
      d.restartPct = restartPct;
      d.turnMinMs = turnMinMs;
      d.turnMaxMs = turnMaxMs;
      d.replyAfterMs = replyAfterMs;
      d.sendsAtMs = sendsAtMs;
      d.poisoned = &poisoned;
      try {
        int held = 0;
        for (int guard = 0; guard < 20000 && (w.now < untilMs || pending()); ++guard) {
          const int32_t first = d.cursor.offset();
          const TgCycle c = d.cycleOnce();
          held = c.kind == TgCycle::Kind::Held ? held + 1 : 0;
          if (cycles) cycles->push_back({w.now, (int)c.kind});
          maxHeldRun = std::max(maxHeldRun, held);
          (void)first;
        }
        tally(d);
        return;
      } catch (const Restart& r) {
        ++restarts;
        if (r.kind == BootKind::PowerOn) ++powerOns;
        for (const Msg& m : w.all)
          if (m.uid >= w.confirmed) replayable.insert(m.uid);   // unconfirmed: may run again
        tally(d);
        w.pollOpen = false;
        w.workSessions = 0;
        w.psram = kPollBody;
        boot = r.kind;
      }
    }
  }
  bool pending() const {
    for (const Msg& m : w.all)
      if (m.uid >= w.confirmed) return true;
    return false;
  }
  std::vector<std::pair<uint32_t, std::string>> typings;   // (when, chat) of every typing indicator
  void tally(const Device& d) {
    typings.insert(typings.end(), d.typings.begin(), d.typings.end());
    dupNotices += d.dupNotices;
    ceilingNotices += d.ceilingNotices;
    poisonNotices += d.poisonNotices;
    failedReplies += d.failedReplies;
  }
};

// ---- properties ------------------------------------------------------------------

static bool turnCandidate(const Msg& m) { return m.chat != "666"; }

static void checkExactlyOnce(const Run& r, bool restartsOk) {
  std::map<int32_t, int> seen;
  for (const Turn& t : r.turns)
    for (int32_t id : t.uids) ++seen[id];
  for (const Msg& m : r.w.all) {
    if (!turnCandidate(m)) {
      TEST_ASSERT_EQUAL_INT_MESSAGE(0, seen[m.uid], "a stranger's message ran a turn");
      continue;
    }
    if (m.poison) continue;
    const int n = seen[m.uid];
    if (r.poisoned.count(m.uid)) {   // two crash resets on its page: acked, owner told
      TEST_ASSERT_TRUE(r.poisonNotices > 0);
      TEST_ASSERT_TRUE(n <= 2 + r.restarts);
      continue;
    }
    char msg[96];
    std::snprintf(msg, sizeof msg, "uid %d ran %d times (restarts %d)", m.uid, n, r.restarts);
    if (!restartsOk || !r.replayable.count(m.uid)) TEST_ASSERT_EQUAL_INT_MESSAGE(1, n, msg);
    else TEST_ASSERT_TRUE_MESSAGE(n >= 1 && n <= 2 + r.restarts, msg);
  }
}

static void checkOrderPerChat(const Run& r) {
  std::map<std::string, int32_t> last;
  std::set<int32_t> done;
  for (const Turn& t : r.turns)
    for (int32_t id : t.uids) {
      if (done.count(id)) continue;   // a replay after a restart
      done.insert(id);
      TEST_ASSERT_TRUE_MESSAGE(id > last[t.chat], "arrival order lost within a chat");
      last[t.chat] = id;
    }
}

static void sendBurst(World& w, std::mt19937& rng, uint32_t& at, const std::string& chat) {
  const int shape = (int)(rng() % 5);
  if (shape <= 1) {   // an album of 2-10 with the caption on a random item
    const int n = 2 + (int)(rng() % 9);
    const int capAt = (int)(rng() % n);
    const std::string g = "G" + std::to_string(at);
    for (int i = 0; i < n; ++i) {
      w.send(chat, Attachment::Kind::Photo, i == capAt ? "dinner, all of it" : "", at, g);
      at += rng() % 700;   // the phone uploads the items one by one
    }
    if (rng() % 2) w.send(chat, Attachment::Kind::None, "did you see them all?", at + 1500);
  } else if (shape == 2) {
    w.send(chat, Attachment::Kind::Voice, "", at);
  } else if (shape == 3) {
    w.send(chat, Attachment::Kind::None, "/status", at);
  } else {
    for (int i = 0, n = 1 + (int)(rng() % 4); i < n; ++i) {
      Msg& m = w.send(chat, Attachment::Kind::None, "", at);
      m.text = "text #" + std::to_string(m.uid) + "# " + std::to_string(rng() % 1000);
      at += rng() % 1200;
    }
  }
  at += rng() % 10000;
}

// Text messages and commands carry their uid marker in the text; photos and voice
// notes get it in their segment text (the fake processMedia / processVoice).
static void markTexts(World& w) {
  for (Msg& m : w.all)
    if (m.kind == Attachment::Kind::None && m.text.find('#') == std::string::npos)
      m.text += " #" + std::to_string(m.uid) + "#";
}

// The MASTER property over random bursts with no restarts: exactly once, in order, no
// early ack, one TLS session, PSRAM within budget, no write during a hold, bounded holds.
static void test_random_bursts_exactly_once_in_order() {
  size_t turnsTotal = 0, multiTurns = 0;
  int heldMax = 0;
  for (uint32_t seed = 1; seed <= 60; ++seed) {
    Run r(seed);
    uint32_t at = 2000;
    const int chats = 1 + (int)(r.rng() % 3);
    for (int b = 0; b < 8; ++b) sendBurst(r.w, r.rng, at, std::to_string(100 + (int)(r.rng() % chats)));
    markTexts(r.w);
    r.w.storeFull = seed % 3 == 0;   // a full settings store on every third run
    r.go(at + 5000);
    checkExactlyOnce(r, false);
    checkOrderPerChat(r);
    TEST_ASSERT_TRUE_MESSAGE(r.w.psramPeak <= kPsramBudget, "PSRAM over budget");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, r.w.writesDuringHold, "a settings write during a hold");
    const int maxHolds = (int)(nimbus::net::kSettleMaxHoldMs / nimbus::net::kSettleRepollMs) + 1;
    TEST_ASSERT_TRUE_MESSAGE(r.maxHeldRun <= maxHolds, "a hold outlived the maximum");
    TEST_ASSERT_EQUAL_INT(0, r.dupNotices);
    turnsTotal += r.turns.size();
    for (const Turn& t : r.turns) multiTurns += t.uids.size() > 1;
    heldMax = std::max(heldMax, r.maxHeldRun);
  }
  // Not vacuous: the runs batched real bursts and held pages along the way.
  TEST_ASSERT_TRUE(turnsTotal > 200);
  TEST_ASSERT_TRUE(multiTurns > 50);
  TEST_ASSERT_TRUE(heldMax >= 2);
}

// With restarts of every kind at random steps: still every update runs, at most the
// pages in flight at a restart run twice, order holds, and the device never wedges.
static void test_random_bursts_with_restarts() {
  int restarts = 0, replayedSeeds = 0, poisonedSeeds = 0;
  for (uint32_t seed = 100; seed <= 160; ++seed) {
    Run r(seed);
    r.restartPct = 15;   // 1.5% of steps
    uint32_t at = 2000;
    for (int b = 0; b < 6; ++b) sendBurst(r.w, r.rng, at, std::to_string(200 + (int)(r.rng() % 2)));
    markTexts(r.w);
    r.w.storeFull = seed % 2 == 0;
    r.go(at + 5000);
    checkExactlyOnce(r, true);
    checkOrderPerChat(r);
    TEST_ASSERT_TRUE(r.w.psramPeak <= kPsramBudget);
    TEST_ASSERT_EQUAL_INT(0, r.w.writesDuringHold);
    restarts += r.restarts;
    replayedSeeds += !r.replayable.empty();
    poisonedSeeds += !r.poisoned.empty();
  }
  TEST_ASSERT_TRUE(restarts > 30);   // the restarts really happened, at many points
  TEST_ASSERT_TRUE(replayedSeeds > 10);
  (void)poisonedSeeds;
}

// An album that fully arrived before the dispatch decision lands in one turn (unless
// the page is full), with every photo numbered k/N.
static void test_album_lands_in_one_turn() {
  for (int n = 1; n <= 10; ++n) {
    Run r(7);
    uint32_t at = 1000;
    for (int i = 0; i < n; ++i) r.w.send("77", Attachment::Kind::Photo, i == 0 ? "lunch" : "", at += 400, "G1");
    r.go(at + 30000);
    TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
    TEST_ASSERT_EQUAL_UINT((size_t)n, r.turns[0].uids.size());
    char want[32];
    std::snprintf(want, sizeof want, "[image %d/%d ref=", n, n);
    TEST_ASSERT_TRUE(r.turns[0].text.find(want) != std::string::npos);
    TEST_ASSERT_TRUE(r.turns[0].text.find("They wrote: lunch") != std::string::npos);
  }
  // A 10-photo album plus one more photo: two turns, nothing lost (the 10/11 cap).
  Run r(9);
  uint32_t at = 1000;
  for (int i = 0; i < 11; ++i) r.w.send("77", Attachment::Kind::Photo, "", at += 300, i < 10 ? "G2" : "");
  r.go(at + 60000);
  TEST_ASSERT_EQUAL_UINT(2, r.turns.size());
  TEST_ASSERT_EQUAL_UINT(10, r.turns[0].uids.size());
  TEST_ASSERT_EQUAL_UINT(1, r.turns[1].uids.size());
}

// The 15 Oct sequence: photo 1 with the caption, photos 2 and 3, then "did you see all
// three?" 2 s after photo 3 (inside the quiet window): ONE turn holds the text and all
// three photo segments, the text after photo 3. Sent after the page was dispatched
// (during processing), the text is a later turn: never before photo 3 is rendered.
static void test_fifteen_october_sequence() {
  for (uint32_t textGap : {2000u, 40000u}) {
    Run r(15);
    r.w.send("77", Attachment::Kind::Photo, "All of this for dinner", 1000, "G9");
    r.w.send("77", Attachment::Kind::Photo, "", 1600, "G9");
    Msg& p3 = r.w.send("77", Attachment::Kind::Photo, "", 2300, "G9");
    const int32_t p3uid = p3.uid;
    Msg& q = r.w.send("77", Attachment::Kind::None, "", 2300 + textGap);
    q.text = "I sent 3 images. Did you see all? #" + std::to_string(q.uid) + "#";
    const int32_t quid = q.uid;
    r.go(200000);
    const Turn* withText = nullptr;
    size_t at = 0;
    for (size_t i = 0; i < r.turns.size(); ++i)
      if (std::count(r.turns[i].uids.begin(), r.turns[i].uids.end(), quid)) {
        withText = &r.turns[i];
        at = i;
        break;
      }
    TEST_ASSERT_NOT_NULL(withText);
    bool p3Rendered = false;
    for (size_t i = 0; i <= at; ++i)
      p3Rendered = p3Rendered || std::count(r.turns[i].uids.begin(), r.turns[i].uids.end(), p3uid);
    TEST_ASSERT_TRUE_MESSAGE(p3Rendered, "the text ran before photo 3 was rendered");
    if (textGap == 2000u) {
      TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
      for (const char* k : {"[image 1/3", "[image 2/3", "[image 3/3"})
        TEST_ASSERT_TRUE(withText->text.find(k) != std::string::npos);
      TEST_ASSERT_TRUE(withText->text.find("[image 3/3") < withText->text.find("I sent 3 images"));
    } else {
      TEST_ASSERT_EQUAL_UINT(2, r.turns.size());
    }
  }
}

// The poison guard: a photo whose processing crashes the device every time. After two
// crash resets on that page it is acked unprocessed, the owner is told once, and the
// messages after it run normally.
// Lane RB-TS1: the reply leaves inside the turn, so a crash in the turn's later work
// (its history and memory writes) comes after the owner has the answer. The message is
// recorded as answered when the reply went out: the re-served page is a duplicate, not a
// second turn and a second answer. Counter: recorded only after the turn returned, the
// same crash answers twice.
static void test_a_crash_after_the_answer_never_answers_twice() {
  for (const bool early : {true, false}) {
    Run r(91);
    r.w.answerEarly = early;
    Msg& m = r.w.send("77", Attachment::Kind::None, "", 1000);
    m.text = "answered, then a crash #" + std::to_string(m.uid) + "#";
    m.answerCrash = true;
    r.go(300000);
    if (early) {
      TEST_ASSERT_EQUAL_INT(1, r.restarts);
      TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
      TEST_ASSERT_EQUAL_INT(1, r.w.answersSent);
      TEST_ASSERT_EQUAL_INT(1, r.dupNotices);   // the owner is told the message was already answered
    } else {
      TEST_ASSERT_TRUE(r.w.answersSent >= 2);
    }
    TEST_ASSERT_FALSE(r.pending());
  }
}

static void test_poison_page_acked_after_two_crash_resets() {
  Run r(21);
  Msg& bad = r.w.send("77", Attachment::Kind::Photo, "this one crashes", 1000);
  bad.poison = true;
  Msg& later = r.w.send("77", Attachment::Kind::None, "", 60000);
  later.text = "still there? #" + std::to_string(later.uid) + "#";
  const int32_t laterUid = later.uid;
  r.go(120000);
  TEST_ASSERT_EQUAL_INT(2, r.restarts);
  TEST_ASSERT_EQUAL_INT(1, r.poisonNotices);
  // The photo's turn still runs, its label saying it could not be processed; the later
  // message runs too.
  TEST_ASSERT_EQUAL_UINT(2, r.turns.size());
  TEST_ASSERT_TRUE(r.turns[0].text.find("(could not be fetched: skipped") != std::string::npos);
  TEST_ASSERT_TRUE(r.turns[0].text.find("this one crashes") != std::string::npos);
  TEST_ASSERT_EQUAL_INT32(laterUid, r.turns[1].uids[0]);
  TEST_ASSERT_FALSE(r.pending());
}

// The 19 Oct storm shape on this cycle: the same page served again and again (a full
// settings store and a restart after every turn, so the stored offset never moves and
// every boot re-serves it). One paid turn, one owner notice.
static void test_reserved_page_after_restarts_costs_one_turn() {
  Run r(31);
  r.w.storeFull = true;
  Msg& m = r.w.send("77", Attachment::Kind::None, "", 1000);
  m.text = "what's the weather? #" + std::to_string(m.uid) + "#";
  // Restart right after the turn returned, before the next poll could confirm it.
  for (int k = 0; k < 12; ++k) {
    Device d(r.w, r.rng, r.turns, k == 0 ? BootKind::PowerOn : BootKind::Crash);
    d.turnMinMs = d.turnMaxMs = 6000;
    for (int c = 0; c < 6; ++c) d.cycleOnce();
    r.tally(d);
    r.w.confirmed = 0;   // the stale stored offset: Telegram serves the page again
    r.w.pollOpen = false;
  }
  TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
  TEST_ASSERT_EQUAL_INT(1, r.dupNotices);
}

// A fresh device (no stored offset, garbage RTC bytes) and a single photo with no
// group id: one turn, "[image 1/1 ref=...]".
static void test_fresh_device_single_photo() {
  Run r(41);
  std::memset(&r.w.rtc, 0xA5, sizeof r.w.rtc);
  r.w.stored = 0;
  r.w.send("5", Attachment::Kind::Photo, "", 1500);
  r.go(40000, BootKind::Other);
  TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
  TEST_ASSERT_TRUE(r.turns[0].text.rfind("[image 1/1 ref=", 0) == 0);
}

// A stranger's album never reaches a turn, takes no media slot and needs no notice.
static void test_stranger_media_never_runs() {
  Run r(51);
  for (int i = 0; i < 3; ++i) r.w.send("666", Attachment::Kind::Photo, "", 1000 + 300 * i, "GX");
  Msg& t = r.w.send("77", Attachment::Kind::None, "", 2500);
  t.text = "hi #" + std::to_string(t.uid) + "#";
  r.go(40000);
  checkExactlyOnce(r, false);
  TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
}

// The hourly ceiling through the receive cycle: a member chat's flood stops at the
// ceiling minus the owner's reserve, and the owner's own message after it still runs.
static void test_member_flood_leaves_the_owner_replies() {
  Run r(61);
  const int members = 80;
  for (int i = 0; i < members; ++i) {
    Msg& m = r.w.send("300", Attachment::Kind::None, "", 2000 + 30000u * (uint32_t)i);
    m.text = "member #" + std::to_string(m.uid) + "#";
  }
  Msg& own = r.w.send("77", Attachment::Kind::None, "", 2000 + 30000u * members + 5000);
  own.text = "owner #" + std::to_string(own.uid) + "#";
  const int32_t ownUid = own.uid;
  // Fast turns, so the whole flood lands inside one hour.
  for (int lives = 0; lives < 3 && r.pending(); ++lives) {
    Device d(r.w, r.rng, r.turns, BootKind::PowerOn);
    d.turnMinMs = d.turnMaxMs = 1000;
    for (int c = 0; c < 2000 && r.pending(); ++c) d.cycleOnce();
    r.tally(d);
  }
  const int memberTurns = (int)std::count_if(r.turns.begin(), r.turns.end(), [](const Turn& t) { return t.chat == "300"; });
  TEST_ASSERT_EQUAL_INT((int)(nimbus::net::kInboundTurnsPerHour - nimbus::net::kOwnerReserveTurns), memberTurns);
  TEST_ASSERT_TRUE_MESSAGE(std::any_of(r.turns.begin(), r.turns.end(),
                                       [&](const Turn& t) { return !t.uids.empty() && t.uids[0] == ownUid; }),
                           "the owner's message did not run");
  TEST_ASSERT_EQUAL_INT(1, r.ceilingNotices);
}

// The poison guard across a command page's checkpoint: "/status" then a photo whose
// processing crashes the device. The command runs once; the photo's bucket is skipped
// after exactly two crash restarts (whether or not the command's checkpoint landed);
// the text after it runs.
static void test_poison_after_a_command_needs_two_crashes() {
  for (bool full : {false, true}) {
    Run r(71);
    r.w.storeFull = full;
    Msg& cmd = r.w.send("77", Attachment::Kind::None, "", 1000);
    cmd.text = "/status #" + std::to_string(cmd.uid) + "#";
    const int32_t cmdUid = cmd.uid;
    Msg& bad = r.w.send("77", Attachment::Kind::Photo, "", 1100);
    bad.poison = true;
    Msg& after = r.w.send("77", Attachment::Kind::None, "", 1200);
    after.text = "and this #" + std::to_string(after.uid) + "#";
    const int32_t afterUid = after.uid;
    r.go(200000);
    TEST_ASSERT_EQUAL_INT(2, r.restarts);
    TEST_ASSERT_EQUAL_INT(1, r.poisonNotices);
    int cmdRuns = 0, afterRuns = 0;
    const Turn* skipped = nullptr;
    for (const Turn& t : r.turns) {
      cmdRuns += (int)std::count(t.uids.begin(), t.uids.end(), cmdUid);
      afterRuns += (int)std::count(t.uids.begin(), t.uids.end(), afterUid);
      if (t.text.find("(could not be fetched: skipped") != std::string::npos) skipped = &t;
    }
    TEST_ASSERT_EQUAL_INT(1, cmdRuns);
    TEST_ASSERT_EQUAL_INT(1, afterRuns);   // the text with the skipped photo still ran
    TEST_ASSERT_NOT_NULL(skipped);
    TEST_ASSERT_TRUE(skipped->text.find("and this") != std::string::npos);
    TEST_ASSERT_FALSE(r.pending());
  }
}

// Every phase of the poison guard through the receive cycle, two crashes each:
// - photo 2 of an album crashes while it is processed: only that photo is skipped
//   (its label says so), photos 1 and 3 and the text run in the same turn;
// - a turn crashes while it runs: that bucket is acked without its turn, the next
//   message runs;
// - classifying an update crashes: the whole page is acked unprocessed.
// One owner notice each, and nothing is left pending.
static Msg& sendText(World& w, const std::string& chat, const std::string& words, uint32_t at);
static void test_poison_every_phase() {
  {
    Run r(81);
    r.w.send("77", Attachment::Kind::Photo, "lunch", 1000, "GP");
    Msg& p2 = r.w.send("77", Attachment::Kind::Photo, "", 1300, "GP");
    p2.poison = true;
    const int32_t p2uid = p2.uid;
    r.w.send("77", Attachment::Kind::Photo, "", 1600, "GP");
    Msg& t = r.w.send("77", Attachment::Kind::None, "", 2000);
    t.text = "which is healthiest? #" + std::to_string(t.uid) + "#";
    r.go(300000);
    TEST_ASSERT_EQUAL_INT(2, r.restarts);
    TEST_ASSERT_EQUAL_INT(1, r.poisonNotices);
    const Turn& last = r.turns.back();
    TEST_ASSERT_TRUE(last.text.find("[image 1/3 ref=") != std::string::npos);
    TEST_ASSERT_TRUE(last.text.find("[image 2/3] (could not be fetched: skipped #" + std::to_string(p2uid)) !=
                     std::string::npos);
    TEST_ASSERT_TRUE(last.text.find("[image 3/3 ref=") != std::string::npos);
    TEST_ASSERT_TRUE(last.text.find("which is healthiest?") != std::string::npos);
    TEST_ASSERT_FALSE(r.pending());
  }
  {
    Run r(82);
    Msg& bad = r.w.send("77", Attachment::Kind::None, "", 1000);
    bad.text = "this turn crashes #" + std::to_string(bad.uid) + "#";
    bad.turnPoison = true;
    Msg& next = r.w.send("77", Attachment::Kind::None, "", 90000);
    next.text = "next #" + std::to_string(next.uid) + "#";
    r.go(300000);
    TEST_ASSERT_EQUAL_INT(2, r.restarts);
    TEST_ASSERT_EQUAL_INT(1, r.poisonNotices);
    TEST_ASSERT_TRUE(r.turns.back().text.find("next #") != std::string::npos);
    TEST_ASSERT_FALSE(r.pending());
  }
  {
    Run r(83);
    Msg& bad = r.w.send("77", Attachment::Kind::None, "", 1000);
    bad.text = "classify crashes #" + std::to_string(bad.uid) + "#";
    bad.classifyPoison = true;
    Msg& next = r.w.send("77", Attachment::Kind::None, "", 90000);
    next.text = "after #" + std::to_string(next.uid) + "#";
    r.go(300000);
    TEST_ASSERT_EQUAL_INT(2, r.restarts);
    TEST_ASSERT_EQUAL_INT(1, r.poisonNotices);
    TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
    TEST_ASSERT_TRUE(r.turns[0].text.find("after #") != std::string::npos);
    TEST_ASSERT_FALSE(r.pending());
  }
  // Review R1: the guard keeps one mark. A photo it had skipped was forgotten once the next one was marked, and crashed the
  // device again on every start: 200 restarts here (the harness's limit), nobody answered, the other chats included. A
  // few restarts now, then the album's chat gets its reply or the plain one, and the other chat its answer.
  struct Case {
    const char* what;
    std::vector<int> bad;   // the album's photos that crash the device each time
    int once;               // the one that restarts it a single time (-1: none), and how
    BootKind how;
    int restarts;
  };
  const Case cases[] = {{"two bad photos", {0, 2}, -1, BootKind::Crash, 5},
                        {"all three bad", {0, 1, 2}, -1, BootKind::Crash, 8},
                        {"one bad, the next crashes once", {0}, 1, BootKind::Crash, 5},
                        {"one bad, a plain restart in the next", {0}, 1, BootKind::Other, 6}};
  for (const Case& c : cases) {
    Run r(84);
    std::vector<int32_t> ids;
    for (int i = 0; i < 3; ++i) {
      Msg& m = r.w.send("88", Attachment::Kind::Photo, i ? "" : "lunch", 1000 + 100 * (uint32_t)i, "GQ");
      m.poison = std::count(c.bad.begin(), c.bad.end(), i) > 0;
      ids.push_back(m.uid);
    }
    if (c.once >= 0) r.w.stopsOnce[ids[(size_t)c.once]] = c.how;
    const int32_t other = sendText(r.w, "77", "are you there?", 1400).uid;
    r.go(600000);
    TEST_ASSERT_TRUE_MESSAGE(r.restarts <= c.restarts, c.what);
    TEST_ASSERT_FALSE_MESSAGE(r.pending(), c.what);
    bool answered = false;
    for (const Turn& t : r.turns) answered = answered || (t.chat == "77" && t.uids == std::vector<int32_t>{other});
    TEST_ASSERT_TRUE_MESSAGE(answered, c.what);
  }
}

// A turn with nothing to answer but failures (a lone photo whose download failed, no
// caption, no text) gets one plain reply, not a paid turn; with a caption, a text or
// another photo that was fetched, the failure is a label in the turn that runs.
static void test_failed_media_alone_gets_a_plain_reply() {
  Run r(91);
  Msg& lone = r.w.send("77", Attachment::Kind::Photo, "", 1000);
  lone.fetchFails = true;
  Msg& capt = r.w.send("77", Attachment::Kind::Photo, "what is it?", 40000);
  capt.fetchFails = true;
  Msg& a1 = r.w.send("77", Attachment::Kind::Photo, "", 80000, "GF");
  a1.fetchFails = true;
  r.w.send("77", Attachment::Kind::Photo, "", 80300, "GF");
  int failedReplies = 0;
  for (int lives = 0; lives < 3 && (r.w.now < 150000 || r.pending()); ++lives) {
    Device d(r.w, r.rng, r.turns, BootKind::PowerOn);
    for (int c = 0; c < 400 && (r.w.now < 150000 || r.pending()); ++c) d.cycleOnce();
    failedReplies += d.failedReplies;
  }
  TEST_ASSERT_EQUAL_INT(1, failedReplies);
  TEST_ASSERT_EQUAL_UINT(2, r.turns.size());   // the captioned photo, the album
  TEST_ASSERT_TRUE(r.turns[0].text.find("(could not be fetched: download failed") != std::string::npos);
  TEST_ASSERT_TRUE(r.turns[0].text.find("what is it?") != std::string::npos);
  TEST_ASSERT_TRUE(r.turns[1].text.find("[image 2/2 ref=") != std::string::npos);
  TEST_ASSERT_FALSE(r.pending());
}

// The injected test page (TGINJECT, the bench's no-phone path) runs the same cycle
// without settle, cursor or poison marks: an 11-photo page runs 10 in one turn and the
// 11th on the next call; the same page injected again and again (the bench storm leg)
// costs one turn and one notice, with a duplicate per repeat.
static void test_injected_pages() {
  Run r(101);
  std::vector<Update> page;
  for (int i = 0; i < 11; ++i) page.push_back(Device::toUpdate(r.w.send("77", Attachment::Kind::Photo, "", 1000, "GI")));
  Device d(r.w, r.rng, r.turns, BootKind::PowerOn);
  TgCycle c;
  const size_t next = d.rx.injected(d, page, 0, c);
  TEST_ASSERT_EQUAL_size_t(10, next);
  TEST_ASSERT_EQUAL_INT(10, c.messages);
  TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
  TgCycle c2;
  TEST_ASSERT_EQUAL_size_t(page.size(), d.rx.injected(d, page, next, c2));
  TEST_ASSERT_EQUAL_UINT(2, r.turns.size());
  TEST_ASSERT_TRUE(r.turns[1].text.find("[image 1/1 ref=") != std::string::npos);
  TEST_ASSERT_EQUAL_INT32(0, d.cursor.offset());   // never moves the cursor
  // The storm leg: one text page injected 50 times, a restart after the 25th.
  Msg& m = r.w.send("77", Attachment::Kind::None, "", 2000);
  m.text = "storm #" + std::to_string(m.uid) + "#";
  const std::vector<Update> storm{Device::toUpdate(m)};
  int dups = 0, notices = 0;
  for (int life = 0; life < 2; ++life) {
    Device dev(r.w, r.rng, r.turns, life ? BootKind::Other : BootKind::PowerOn);
    for (int k = 0; k < 25; ++k) {
      TgCycle cy;
      dev.rx.injected(dev, storm, 0, cy);
      dups += cy.duplicates;
    }
    notices += dev.dupNotices;
  }
  int stormTurns = 0;
  for (const Turn& t : r.turns) stormTurns += t.text.find("storm #") != std::string::npos;
  TEST_ASSERT_EQUAL_INT(1, stormTurns);
  TEST_ASSERT_EQUAL_INT(49, dups);
  TEST_ASSERT_EQUAL_INT(1, notices);
}

// ---- the coalesce window (25 Oct 2026) -------------------------------------------

static Msg& sendText(World& w, const std::string& chat, const std::string& words, uint32_t at) {
  Msg& m = w.send(chat, Attachment::Kind::None, "", at);
  m.text = words + " #" + std::to_string(m.uid) + "#";
  return m;
}

static bool crossed(const Turn& t) { return t.text.find(nimbus::net::kCrossedNote) != std::string::npos; }

// `a` and `b` are both in `text`, `a` first (a bare find(a) < find(b) passes when b is
// missing: npos is the largest offset).
static bool inOrder(const std::string& text, const char* a, const char* b) {
  const size_t pa = text.find(a), pb = text.find(b);
  return pa != std::string::npos && pb != std::string::npos && pa < pb;
}

// Long after any answer: a message sent then never crossed one.
static constexpr uint32_t kLongAfterMs = 200000;

// A text and a photo sent inside the text window after it are ONE turn, the text first, so
// the photo reads with the text as its context; an album after the text joins the same way.
static void test_text_then_photo_is_one_turn() {
  for (uint32_t gap = 0; gap <= nimbus::net::kSettleQuietTextMs; gap += 250) {
    Run r(25 + gap);
    const Msg& t = sendText(r.w, "77", "Without the mac and cheese. Just the Sunday roast", 30000);
    const int32_t tuid = t.uid;
    const int32_t puid = r.w.send("77", Attachment::Kind::Photo, "", 30000 + gap).uid;
    r.go(200000);
    char msg[64];
    std::snprintf(msg, sizeof msg, "text then photo %u ms apart", (unsigned)gap);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, r.turns.size(), msg);
    const Turn& one = r.turns[0];
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, one.uids.size(), msg);
    TEST_ASSERT_EQUAL_INT32(tuid, one.uids[0]);
    TEST_ASSERT_EQUAL_INT32(puid, one.uids[1]);
    TEST_ASSERT_TRUE(inOrder(one.text, "Sunday roast", "[image 1/1 ref="));
    TEST_ASSERT_FALSE(crossed(one));
  }
  // Text then a 3-photo album starting 1 s later: one turn, the text and all three.
  Run a(1026);
  sendText(a.w, "77", "lunch, both plates", 30000);
  for (int i = 0; i < 3; ++i) a.w.send("77", Attachment::Kind::Photo, "", 31000 + 400 * (uint32_t)i, "GA");
  a.go(200000);
  TEST_ASSERT_EQUAL_UINT(1, a.turns.size());
  TEST_ASSERT_EQUAL_UINT(4, a.turns[0].uids.size());
  TEST_ASSERT_TRUE(a.turns[0].text.find("[image 3/3 ref=") != std::string::npos);
}

// Lane E2-LAT2: a text, then an album 2 to 10 s after it, whatever the length of the text's
// turn before its reply and after it: each message is answered once, the album in one turn,
// and that turn is told the text's answer is already in the chat exactly when the first photo
// was sent before that answer went out (never for one sent while the turn's files are written).
static void test_text_then_a_later_album_is_two_whole_turns() {
  for (uint32_t gap = 2000; gap <= 10000; gap += 500)
    for (uint32_t turnMs : {1000u, 4000u, 12000u}) {
      Run r(2000 + gap + turnMs);
      r.replyAfterMs = turnMs;
      r.turnMinMs = r.turnMaxMs = 3500;
      const int32_t tuid = sendText(r.w, "77", "Without the mac and cheese. Just the Sunday roast", 30000).uid;
      for (int i = 0; i < 3; ++i)
        r.w.send("77", Attachment::Kind::Photo, "", 30000 + gap + 400 * (uint32_t)i, "GA");
      const int64_t photoSent = r.w.all[1].date;
      r.go(200000);
      checkExactlyOnce(r, false);
      TEST_ASSERT_EQUAL_UINT_MESSAGE(2, r.turns.size(), "the text's turn, then the album's");
      TEST_ASSERT_EQUAL_INT32(tuid, r.turns[0].uids[0]);
      TEST_ASSERT_EQUAL_UINT(3, r.turns[1].uids.size());
      const int64_t textAnswered = kEpoch0 + (r.turns[0].startMs + turnMs) / 1000;
      TEST_ASSERT_EQUAL_MESSAGE(photoSent < textAnswered, crossed(r.turns[1]), "the album's turn and the note");
    }
}

// Past the window: a photo sent while its text's turn already runs (3 s after it, the
// turn taking 6 s) is the next turn, and that turn is told the text's answer is already
// in the chat; a photo sent long after the answer is a plain new turn, no note.
static void test_late_photo_is_the_next_turn_and_knows_the_answer() {
  for (uint32_t gap : std::initializer_list<uint32_t>{3000, 4000, 5000, 6000, kLongAfterMs}) {
    Run r(26);
    r.replyAfterMs = 6000;
    r.turnMinMs = r.turnMaxMs = 2000;
    const int32_t tuid = sendText(r.w, "77", "Just the Sunday roast", 30000).uid;
    const int32_t puid = r.w.send("77", Attachment::Kind::Photo, "", 30000 + gap).uid;
    r.go(400000);
    TEST_ASSERT_EQUAL_UINT(2, r.turns.size());
    TEST_ASSERT_EQUAL_INT32(tuid, r.turns[0].uids[0]);
    TEST_ASSERT_EQUAL_INT32(puid, r.turns[1].uids[0]);
    TEST_ASSERT_FALSE(crossed(r.turns[0]));
    const bool late = gap < kLongAfterMs;
    TEST_ASSERT_EQUAL_MESSAGE(late, crossed(r.turns[1]), "the late photo's turn and the note");
    // The note closes the turn text, after the photo.
    if (late) TEST_ASSERT_TRUE(inOrder(r.turns[1].text, "[image 1/1 ref=", "\n\n[sent while"));
  }
}

// The answer is in the chat once its last message is: a photo sent between the parts of a
// long reply, or after a device line that went out before the turn's reply, is told of the
// answer it had not seen yet; one sent after the last message is not.
static void test_the_answer_ends_with_its_last_message() {
  struct Case {
    const char* what;
    std::vector<uint32_t> sends;
    uint32_t photoAt;   // after the text's turn began
    bool note;
  };
  const Case cases[] = {
      {"between the parts of a reply", {10000, 11500, 14000}, 12000, true},
      {"after a line before the turn", {0, 9000}, 5000, true},
      {"after the last part", {10000, 11500, 14000}, 16000, false},
      {"after the one message", {9000}, 12000, false},
  };
  for (const Case& c : cases) {
    Run r(2600);
    r.sendsAtMs = c.sends;
    r.turnMinMs = r.turnMaxMs = 6000;
    sendText(r.w, "77", "Just the Sunday roast", 30000);
    r.w.send("77", Attachment::Kind::Photo, "", 30000 + nimbus::net::kSettleQuietTextMs + c.photoAt);
    r.go(300000);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, r.turns.size(), c.what);
    TEST_ASSERT_EQUAL_MESSAGE(c.note, crossed(r.turns[1]), c.what);
  }
}

// Photo then text: a text inside the short window after the photo joins it (one turn, the photo
// first), one 2 s after an album's photo too; a text sent while the photo's turn runs is the
// next turn, with the note.
static void test_photo_then_text() {
  struct Case {
    const char* group;
    uint32_t gap;
  };
  for (const Case& c : {Case{"", 1000}, Case{"GP", 2000}}) {
    Run r(27);
    const int32_t puid = r.w.send("77", Attachment::Kind::Photo, "", 30000, c.group).uid;
    const int32_t tuid = sendText(r.w, "77", "without the gravy", 30000 + c.gap).uid;
    r.go(200000);
    TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
    TEST_ASSERT_EQUAL_INT32(puid, r.turns[0].uids[0]);
    TEST_ASSERT_EQUAL_INT32(tuid, r.turns[0].uids[1]);
  }
  {
    Run r(28);
    r.replyAfterMs = 6000;
    r.turnMinMs = r.turnMaxMs = 2000;
    r.w.send("77", Attachment::Kind::Photo, "", 30000);
    const int32_t tuid = sendText(r.w, "77", "without the gravy", 42000).uid;
    r.go(300000);
    TEST_ASSERT_EQUAL_UINT(2, r.turns.size());
    TEST_ASSERT_EQUAL_INT32(tuid, r.turns[1].uids[0]);
    TEST_ASSERT_TRUE(crossed(r.turns[1]));
  }
}

// A text that falls between the photos of an album, from the same chat or from another allowed
// one, does not cut the album's wait: the photos are one turn, whatever the pace of the upload
// (each photo inside the media window after the last thing sent) and wherever the text falls.
static void test_a_text_between_an_albums_photos_does_not_split_it() {
  for (const char* chat : {"77", "88"})
    for (uint32_t gap = 400; gap <= 2600; gap += 200)
      for (uint32_t after = 100; after < 2 * gap; after += 100) {
        Run r(4000 + gap + after);
        const uint32_t second = 60000 + gap, text = 60000 + after;
        std::vector<int32_t> photos;
        photos.push_back(r.w.send("77", Attachment::Kind::Photo, "", 60000, "GB").uid);
        if (text < second) sendText(r.w, chat, "this is lunch", text);
        photos.push_back(r.w.send("77", Attachment::Kind::Photo, "", second, "GB").uid);
        if (text >= second) sendText(r.w, chat, "this is lunch", text);
        photos.push_back(r.w.send("77", Attachment::Kind::Photo, "", 60000 + 2 * gap, "GB").uid);
        r.go(200000);
        checkExactlyOnce(r, false);
        char msg[96];
        std::snprintf(msg, sizeof msg, "photos %u ms apart, the text of %s %u ms after the first", (unsigned)gap, chat,
                      (unsigned)after);
        const bool same = std::strcmp(chat, "77") == 0;
        TEST_ASSERT_EQUAL_UINT_MESSAGE(same ? 1 : 2, r.turns.size(), msg);
        for (const Turn& t : r.turns) {
          if (t.chat != "77") continue;
          for (int32_t p : photos) TEST_ASSERT_EQUAL_INT_MESSAGE(1, std::count(t.uids.begin(), t.uids.end(), p), msg);
        }
      }
}

// When `id` started its turn (the first turn holding it), and when it arrived.
static uint32_t startOf(const Run& r, int32_t id) {
  for (const Turn& t : r.turns)
    if (std::count(t.uids.begin(), t.uids.end(), id)) return t.startMs;
  TEST_FAIL_MESSAGE("never ran");
  return 0;
}

// A plain text with nothing after it waits the text window and no longer: its turn
// starts no earlier than the window after it arrived and at most two round trips and
// the shortest pause after that (the poll that saw it, the last re-poll).
static void test_text_alone_waits_only_the_window() {
  for (uint32_t seed = 30; seed < 40; ++seed) {
    Run r(seed);
    const Msg& t = sendText(r.w, "77", "1 clementine", 30000 + 137 * seed);
    const uint32_t arrived = t.arriveMs;
    const int32_t uid = t.uid;
    r.go(200000);
    TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
    const uint32_t latency = startOf(r, uid) - arrived;
    TEST_ASSERT_TRUE(latency >= nimbus::net::kSettleQuietTextMs);
    TEST_ASSERT_TRUE_MESSAGE(
        latency <= nimbus::net::kSettleQuietTextMs + 2 * kRoundTripMs + nimbus::net::kSettleRepollMinMs,
        "a plain text waited beyond its window");
    if (seed == 30) std::printf("plain text: arrived -> turn start %u ms (window %u ms)\n", (unsigned)latency,
                                (unsigned)nimbus::net::kSettleQuietTextMs);
  }
}

// Lane E2-LAT3: a photo, file or voice note that is no album's (Telegram marks every item of an album) waits what a
// text waits, 1.5 s, and not an album's 3 s; an album still waits 3 s after its last photo. Red on the base: 3 s for
// every one of them.
static void test_an_item_of_its_own_waits_only_the_short_window() {
  struct Case {
    const char* group;
    uint32_t window;
  };
  for (const Attachment::Kind kind : {Attachment::Kind::Photo, Attachment::Kind::Document, Attachment::Kind::Voice})
    for (const Case& c : {Case{"", 1500}, Case{"GS", 3000}}) {
      Run r(60 + (uint32_t)kind);
      std::vector<std::pair<uint32_t, int>> cycles;   // each cycle's end and its kind
      r.cycles = &cycles;
      Msg& m = r.w.send("77", kind, "", 30000, c.group);
      if (kind == Attachment::Kind::Document) m.text = "#" + std::to_string(m.uid) + "#";   // its turn text's marker
      r.go(100000);
      checkExactlyOnce(r, false);
      uint32_t taken = 0;   // when the page was no longer held
      for (const auto& cy : cycles)
        if (cy.second == (int)TgCycle::Kind::Held) taken = cy.first;
      TEST_ASSERT_TRUE_MESSAGE(taken > 30000, "the page was never held");
      TEST_ASSERT_TRUE_MESSAGE(taken - 30000 <= c.window + 2 * kRoundTripMs + nimbus::net::kSettleRepollMinMs,
                               "held beyond its window");
      TEST_ASSERT_TRUE_MESSAGE(taken - 30000 + nimbus::net::kSettleRepollMs >= c.window, "answered before its window");
    }
}

// Several single photos, one after the other: those sent within 1.5 s of the last are one turn as before; one sent
// later is a turn of its own, after the first. None is lost, none runs twice, whatever the pace.
static void test_single_photos_one_after_the_other() {
  for (uint32_t gap = 250; gap <= 6000; gap += 250) {
    Run r(6100 + gap);
    r.turnMinMs = r.turnMaxMs = 3000;
    for (int i = 0; i < 4; ++i) r.w.send("77", Attachment::Kind::Photo, "", 30000 + gap * (uint32_t)i);
    r.go(200000);
    checkExactlyOnce(r, false);
    checkOrderPerChat(r);
    char msg[64];
    std::snprintf(msg, sizeof msg, "single photos %u ms apart: %u turns", (unsigned)gap, (unsigned)r.turns.size());
    TEST_ASSERT_TRUE_MESSAGE(gap > nimbus::net::kSettleQuietSingleMs || r.turns.size() == 1, msg);
    TEST_ASSERT_TRUE_MESSAGE(gap < 3000 || r.turns.size() > 1, msg);
  }
}

// Lane E2-LAT3 (found on the board): a member added on the web page while a poll is open is answered from then on, albums
// too; what he had sent before that is a stranger's and is not.
static void test_a_member_added_while_a_poll_is_open_is_answered() {
  Run r(71);
  r.w.onlyAfter = "88", r.w.accessAt = 40000;
  const int32_t early = r.w.send("88", Attachment::Kind::Photo, "", 35000).uid;
  std::vector<int32_t> album;
  for (int i = 0; i < 3; ++i) album.push_back(r.w.send("88", Attachment::Kind::Photo, "", 40200 + 400 * (uint32_t)i, "GM").uid);
  r.go(200000);
  TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
  TEST_ASSERT_TRUE(r.turns[0].uids == album);
  TEST_ASSERT_EQUAL_INT(0, (int)std::count(r.turns[0].uids.begin(), r.turns[0].uids.end(), early));
}

// ... and a chat that is removed is not answered any more, also when its messages were taken before: they wait behind
// another chat's turn, or behind their own photos. Its later messages are a stranger's; the other chat loses nothing.
static void test_a_removed_chat_is_not_answered_whatever_was_taken_before() {
  enum Where { BehindATurn, BehindItsPhotos };
  for (const Where at : {BehindATurn, BehindItsPhotos}) {
    Run r(72 + at);
    r.turnMinMs = r.turnMaxMs = 20000;
    r.w.onlyBefore = "88";
    int32_t mine = 0;
    if (at == BehindATurn) mine = sendText(r.w, "77", "a long question", 30000).uid;
    sendText(r.w, "88", "me too", 30100);
    if (at == BehindATurn) r.w.send("88", Attachment::Kind::Voice, "", 30150);   // its transcript would be echoed to the chat
    if (at == BehindItsPhotos)
      for (int i = 0; i < 3; ++i) r.w.send("88", Attachment::Kind::Photo, "", 30200, "GR");
    r.w.accessAt = 36000;   // inside the first chat's turn, or inside the photos' download
    sendText(r.w, "88", "hello?", 90000);
    r.go(200000);
    for (const Turn& t : r.turns) TEST_ASSERT_EQUAL_STRING_MESSAGE("77", t.chat.c_str(), "a removed chat was answered");
    TEST_ASSERT_EQUAL_UINT(at == BehindATurn ? 1 : 0, r.turns.size());
    if (mine) TEST_ASSERT_EQUAL_INT32(mine, r.turns[0].uids[0]);
    if (mine) TEST_ASSERT_EQUAL_INT_MESSAGE(0, r.w.brought["88"], "a removed chat's voice note was heard and echoed");
  }
  // Review R2: the most common shape, one photo or one voice note, its chat removed while it is taken in: no next item asks
  // for the access, so the question after the last one is what holds.
  for (const Attachment::Kind kind : {Attachment::Kind::Photo, Attachment::Kind::Voice}) {
    Run r(75);
    r.w.onlyBefore = "88", r.w.accessAt = 33500;   // inside its download
    r.w.send("88", kind, "", 30000);
    r.go(100000);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, r.w.brought["88"], "removed before the item was taken in: not this case");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, r.turns.size(), "a removed chat was answered");
    TEST_ASSERT_FALSE(r.pending());
    TEST_ASSERT_FALSE_MESSAGE(r.pending(), "a message was never acked");
  }
}

// Review S1 (three readers): the device builds every turn's photos in one set. A chat removed while its photos were taken
// in left them there, and the next chat on the same page was answered with that person's pictures. Whatever way a bucket
// ends, the next one finds nothing of it; and the rest of a removed chat's album is not fetched. Red before: 77's text
// came with 88's photos.
static void test_no_chat_is_answered_with_anothers_photos() {
  enum Way { Removed, Answered, Refused };
  for (const Way way : {Removed, Answered, Refused})
    for (const bool ownPhoto : {false, true}) {
      Run r(80 + way);
      r.turnMinMs = r.turnMaxMs = 3000;
      std::vector<int32_t> theirs;
      for (int i = 0; i < 6; ++i) {
        Msg& m = r.w.send("88", Attachment::Kind::Photo, "", 30000, "GX");
        m.fetchFails = way == Refused;
        theirs.push_back(m.uid);
      }
      const int32_t mine = sendText(r.w, "77", "what is on today?", 30100).uid;
      int32_t own = 0;
      if (ownPhoto) own = r.w.send("77", Attachment::Kind::Photo, "", 30200).uid;
      if (way == Removed) r.w.onlyBefore = "88", r.w.accessAt = 45000;   // inside the album's photos
      r.go(300000);
      const Turn* t = nullptr;
      for (const Turn& x : r.turns)
        if (x.chat == "77") t = &x;
      TEST_ASSERT_NOT_NULL_MESSAGE(t, "the other chat was not answered");
      TEST_ASSERT_EQUAL_INT32(mine, t->uids[0]);
      const std::vector<int32_t> want = ownPhoto ? std::vector<int32_t>{own} : std::vector<int32_t>{};
      TEST_ASSERT_TRUE_MESSAGE(t->photos == want, "another person's photos in this chat's turn");
      for (const Turn& x : r.turns)
        if (x.chat == "88") TEST_ASSERT_TRUE(way == Answered && x.photos == theirs);
      TEST_ASSERT_EQUAL(way == Answered ? 2 : 1, (int)r.turns.size());
      if (way == Removed) TEST_ASSERT_TRUE_MESSAGE(r.w.brought["88"] < 6, "the rest of a removed chat's album was fetched");
    }
}

// Review S6: a forwarded photo with no caption that cannot be taken has no words of its sender's: the mark that says who
// it is from is none. It gets the one plain reply, not a paid turn that could only say the same. With a caption, or with
// a text beside it, it gets its turn.
static void test_a_forwarded_photo_that_failed_gets_the_plain_reply() {
  for (const char* caption : {"", "look at this"}) {
    Run r(90);
    Msg& m = r.w.send("77", Attachment::Kind::Photo, caption, 30000);
    m.forwarded = m.fetchFails = true;
    r.go(100000);
    TEST_ASSERT_EQUAL_UINT(caption[0] ? 1 : 0, r.turns.size());
    TEST_ASSERT_EQUAL_INT(caption[0] ? 0 : 1, r.failedReplies);
    TEST_ASSERT_FALSE(r.pending());
  }
}

// Review R3: the bot's token is taken away or changed while a page is held. No cycle ends that hold any more (without a token
// none runs), and an agent's report, the photos' copies and their deletions would wait for it until a restart.
static void test_a_hold_ends_with_its_bot() {
  Run r(76);
  sendText(r.w, "77", "hello", 30000);
  Device d(r.w, r.rng, r.turns, BootKind::PowerOn);
  for (int i = 0; i < 100 && !d.rx.holding(); ++i) d.cycleOnce();
  TEST_ASSERT_TRUE(d.rx.holding());
  nimbus::net::AfterTurnLook look;
  look.asked();
  TEST_ASSERT_TRUE(nimbus::net::messageWaits(false, d.rx.holding(), false, look));
  d.rx.forgetHold();
  TEST_ASSERT_FALSE(d.rx.holding());
  TEST_ASSERT_FALSE(nimbus::net::messageWaits(false, d.rx.holding(), false, look));
}

// Commands never wait: "/status" alone starts its turn on the poll that saw it. Sent
// while a text is held, it ends the hold at the next re-poll (the text runs first, in
// order, as its own turn).
static void test_command_alone_runs_at_once() {
  {
    Run r(41);
    const Msg& c = sendText(r.w, "77", "/status", 30000);
    const uint32_t arrived = c.arriveMs;
    const int32_t uid = c.uid;
    r.go(100000);
    TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
    TEST_ASSERT_TRUE(r.turns[0].command);
    TEST_ASSERT_TRUE_MESSAGE(startOf(r, uid) - arrived <= kRoundTripMs, "a command waited");
    TEST_ASSERT_FALSE(crossed(r.turns[0]));
  }
  {
    Run r(42);
    r.turnMinMs = r.turnMaxMs = 3000;
    const int32_t tuid = sendText(r.w, "77", "what's on today", 30000).uid;
    const Msg& c = sendText(r.w, "77", "/status", 30700);
    const uint32_t arrived = c.arriveMs;
    r.go(100000);
    TEST_ASSERT_EQUAL_UINT(2, r.turns.size());
    TEST_ASSERT_EQUAL_INT32(tuid, r.turns[0].uids[0]);
    TEST_ASSERT_TRUE(r.turns[1].command);
    TEST_ASSERT_TRUE_MESSAGE(startOf(r, tuid) - arrived <= nimbus::net::kSettleRepollMs + 2 * kRoundTripMs,
                             "the command waited for the text window");
    // A command renders byte for byte: never a note.
    TEST_ASSERT_FALSE(crossed(r.turns[1]));
  }
}

// The burst caps through the cycle: a text followed by another chat's album, a photo every
// 2.5 s (each inside the media window), is answered at the maximum hold, never later; a
// chat that sends a text every second is answered when its page is full, every message once
// and in order; a fast burst of 12 texts is answered 10 at once (the page is full), then 2.
static void test_burst_caps() {
  {
    Run r(43);
    r.turnMinMs = r.turnMaxMs = 2000;
    const Msg& t = sendText(r.w, "77", "and another thing", 30000);
    const uint32_t arrived = t.arriveMs;
    const int32_t uid = t.uid;
    for (int i = 0; i < 9; ++i) r.w.send("88", Attachment::Kind::Photo, "", 31000 + 2500 * (uint32_t)i, "GC");
    r.go(300000);
    checkExactlyOnce(r, false);
    checkOrderPerChat(r);
    const uint32_t held = startOf(r, uid) - arrived;
    TEST_ASSERT_TRUE_MESSAGE(held >= nimbus::net::kSettleMaxHoldMs, "the cap is what ended the hold");
    TEST_ASSERT_TRUE_MESSAGE(held <= nimbus::net::kSettleMaxHoldMs + kHandshakeMs + 2 * kRoundTripMs +
                                         nimbus::net::kSettleRepollMs,
                             "a burst held a message beyond the maximum hold");
    TEST_ASSERT_TRUE(r.turns.size() >= 3);   // the cap split the endless burst
  }
  {
    Run r(143);
    r.turnMinMs = r.turnMaxMs = 2000;
    for (int i = 0; i < 25; ++i) sendText(r.w, "77", "and another thing", 30000 + 1000 * (uint32_t)i);
    r.go(300000);
    checkExactlyOnce(r, false);
    checkOrderPerChat(r);
    TEST_ASSERT_EQUAL_UINT(10, r.turns[0].uids.size());
  }
  {
    Run r(44);
    for (int i = 0; i < 12; ++i) sendText(r.w, "77", "x", 30000 + 100 * (uint32_t)i);
    r.go(200000);
    TEST_ASSERT_EQUAL_UINT(2, r.turns.size());
    TEST_ASSERT_EQUAL_UINT(10, r.turns[0].uids.size());
    TEST_ASSERT_EQUAL_UINT(2, r.turns[1].uids.size());
  }
}

// A voice note sent right after a text joins the text's turn like a photo (the text
// first, then its transcript), and a text sent right after a voice note joins it; a
// voice note past the window is the next turn and knows the text's answer exists.
static void test_text_and_voice_note_are_one_turn() {
  for (uint32_t gap : {500u, 1000u, 1400u}) {
    Run r(45 + gap);
    r.turnMinMs = r.turnMaxMs = 4000;
    const int32_t tuid = sendText(r.w, "77", "about dinner", 30000).uid;
    const int32_t vuid = r.w.send("77", Attachment::Kind::Voice, "", 30000 + gap).uid;
    r.go(200000);
    TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
    TEST_ASSERT_EQUAL_INT32(tuid, r.turns[0].uids[0]);
    TEST_ASSERT_EQUAL_INT32(vuid, r.turns[0].uids[1]);
    TEST_ASSERT_TRUE(inOrder(r.turns[0].text, "about dinner", "(voice note) voice #"));
  }
  Run v(46);
  const int32_t vuid = v.w.send("77", Attachment::Kind::Voice, "", 30000).uid;
  const int32_t tuid = sendText(v.w, "77", "and the rest", 31500).uid;
  v.go(200000);
  TEST_ASSERT_EQUAL_UINT(1, v.turns.size());
  TEST_ASSERT_EQUAL_INT32(vuid, v.turns[0].uids[0]);
  TEST_ASSERT_EQUAL_INT32(tuid, v.turns[0].uids[1]);
  Run late(48);
  late.replyAfterMs = 6000;
  late.turnMinMs = late.turnMaxMs = 2000;
  sendText(late.w, "77", "about dinner", 30000);
  late.w.send("77", Attachment::Kind::Voice, "", 33000);
  late.go(200000);
  TEST_ASSERT_EQUAL_UINT(2, late.turns.size());
  TEST_ASSERT_TRUE(crossed(late.turns[1]));
}

// A voice note that cannot be heard does not take its text down with it: the turn still
// runs, the voice note named as not heard (the sender was told); alone, it is no turn.
static void test_unheard_voice_note_keeps_its_text() {
  Run r(49);
  sendText(r.w, "77", "about dinner", 30000);
  Msg& v = r.w.send("77", Attachment::Kind::Voice, "", 31000);
  v.fetchFails = true;
  Msg& lone = r.w.send("77", Attachment::Kind::Voice, "", 120000);
  lone.fetchFails = true;
  r.go(300000);
  TEST_ASSERT_EQUAL_UINT(1, r.turns.size());
  TEST_ASSERT_TRUE(inOrder(r.turns[0].text, "about dinner", nimbus::net::kVoiceNotHeard));
  TEST_ASSERT_FALSE(r.pending());
}

// The typing indicator: a held plain text shows it once, at its first sight, to that text's
// chat only; a command, a photo alone and a stranger's text never do.
static void test_typing_while_a_text_is_held() {
  Run r(50);
  const Msg& t = sendText(r.w, "77", "what's for dinner", 30000);
  const uint32_t arrived = t.arriveMs;
  r.go(100000);
  TEST_ASSERT_EQUAL_UINT(1, r.typings.size());
  for (const auto& ty : r.typings) TEST_ASSERT_EQUAL_STRING("77", ty.second.c_str());
  TEST_ASSERT_TRUE(r.typings[0].first - arrived <= 2 * kRoundTripMs);   // at first sight
  Run q(51);
  sendText(q.w, "77", "/status", 30000);
  q.w.send("77", Attachment::Kind::Photo, "", 60000);
  sendText(q.w, "666", "a stranger", 90000);
  q.go(200000);
  TEST_ASSERT_EQUAL_UINT(0, q.typings.size());
}

// A stranger's message (or an edit) in the page never restarts the owner's hold: the
// owner's text is answered at the end of its own window, not a window after the
// stranger wrote.
static void test_strangers_never_extend_a_hold() {
  Run r(47);
  const Msg& t = sendText(r.w, "77", "what's for dinner", 30000);
  const uint32_t arrived = t.arriveMs;
  const int32_t uid = t.uid;
  sendText(r.w, "666", "hi, let me in", 31000);
  r.go(100000);
  const uint32_t latency = startOf(r, uid) - arrived;
  TEST_ASSERT_TRUE_MESSAGE(
      latency <= nimbus::net::kSettleQuietTextMs + 2 * kRoundTripMs + nimbus::net::kSettleRepollMinMs,
      "a stranger's message extended the owner's hold");
}

// The note is per chat: another chat's turn in between never makes a message crossed,
// and a chat's own answer does only for what was sent before it went out.
static void test_crossed_note_is_per_chat() {
  Run r(46);
  r.turnMinMs = r.turnMaxMs = 6000;
  sendText(r.w, "77", "first", 30000);
  const int32_t other = sendText(r.w, "88", "hello from another chat", 50000).uid;
  const int32_t again = sendText(r.w, "77", "much later", 90000).uid;
  r.go(300000);
  for (const Turn& t : r.turns)
    if (t.uids[0] == other || t.uids[0] == again) TEST_ASSERT_FALSE(crossed(t));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_random_bursts_exactly_once_in_order);
  RUN_TEST(test_random_bursts_with_restarts);
  RUN_TEST(test_album_lands_in_one_turn);
  RUN_TEST(test_fifteen_october_sequence);
  RUN_TEST(test_poison_page_acked_after_two_crash_resets);
  RUN_TEST(test_a_crash_after_the_answer_never_answers_twice);
  RUN_TEST(test_reserved_page_after_restarts_costs_one_turn);
  RUN_TEST(test_fresh_device_single_photo);
  RUN_TEST(test_stranger_media_never_runs);
  RUN_TEST(test_member_flood_leaves_the_owner_replies);
  RUN_TEST(test_poison_after_a_command_needs_two_crashes);
  RUN_TEST(test_poison_every_phase);
  RUN_TEST(test_failed_media_alone_gets_a_plain_reply);
  RUN_TEST(test_injected_pages);
  RUN_TEST(test_text_then_photo_is_one_turn);
  RUN_TEST(test_text_then_a_later_album_is_two_whole_turns);
  RUN_TEST(test_late_photo_is_the_next_turn_and_knows_the_answer);
  RUN_TEST(test_the_answer_ends_with_its_last_message);
  RUN_TEST(test_photo_then_text);
  RUN_TEST(test_a_text_between_an_albums_photos_does_not_split_it);
  RUN_TEST(test_text_alone_waits_only_the_window);
  RUN_TEST(test_an_item_of_its_own_waits_only_the_short_window);
  RUN_TEST(test_single_photos_one_after_the_other);
  RUN_TEST(test_a_member_added_while_a_poll_is_open_is_answered);
  RUN_TEST(test_a_removed_chat_is_not_answered_whatever_was_taken_before);
  RUN_TEST(test_no_chat_is_answered_with_anothers_photos);
  RUN_TEST(test_a_hold_ends_with_its_bot);
  RUN_TEST(test_a_forwarded_photo_that_failed_gets_the_plain_reply);
  RUN_TEST(test_command_alone_runs_at_once);
  RUN_TEST(test_burst_caps);
  RUN_TEST(test_text_and_voice_note_are_one_turn);
  RUN_TEST(test_unheard_voice_note_keeps_its_text);
  RUN_TEST(test_typing_while_a_text_is_held);
  RUN_TEST(test_crossed_note_is_per_chat);
  RUN_TEST(test_strangers_never_extend_a_hold);
  return UNITY_END();
}
