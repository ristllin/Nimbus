// test_card1_sequences - lane E2-CARD1 (CUM-1037): the class of starts with and without the memory card, as the
// device runs engine 2. A start without the card runs on the flash tier; it waits with the import when the device has
// evidence that a card holds the memories (the banner, or the record an earlier such start left: storage_tier.h
// importWaitsForCard). A start with the card first carries the flash tier to it (plain::carryConversations), each chat
// deciding from the card itself whether its import is due (the card's earlier-engine store holds rows of it), then
// boots the chat on its current conversation. Over generated sequences from six initial states (a card with the
// earlier engine's rows: never imported, imported at 0, imported and cleared to 2, an import cut halfway; a device
// that never had a card: with a flash store, without), each with /clear, failed and part-way carries, the invariants:
// one import, by the first start that reaches the card, with the note a start with the card leaves; no marker that the
// flash tier wrote on the card (one an evidence-less start left there stays behind; a /clear on the card writes the
// card's own: E2-SML3); every
// word said is stored once and found by a search from the current conversation; the card's current conversation stays
// current and whole. Then the review's cases (refused record write, the record removed, no banner, nothing to import)
// and a cursor above the highest closed conversation. Derived from the independent verifier's generator (16 Dec).
#include <unity.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <random>
#include <utility>

#include "../support/scripted_provider/scripted_provider.h"
#include "nimbus/harness/plain/chat_binding.h"
#include "nimbus/harness/plain/chat_commands.h"   // /clear's number (E2-FIX3)
#include "nimbus/harness/plain/flash_carry.h"     // carryConversations (E2-CARD1)
#include "nimbus/harness/plain/history.h"         // search (E2-CARD1)
#include "nimbus/orch/compact.h"
#include "nimbus/orch/episodic.h"
#include "nimbus/orch/episodic_log.h"
#include "nimbus/orch/tx/card_files.h"
#include "nimbus/orch/tx/digest.h"
#include "nimbus/orch/owner_prefs.h"
#include "nimbus/orch/tx/old_engine.h"

namespace plain = agent::plain;
namespace sp = harness_test::scripted;
namespace tx = nimbus::orch::tx;
namespace orch = nimbus::orch;

namespace {

constexpr uint64_t kEpoch0 = 1794920520ULL;   // Tue 17 Nov 2026 13:02 UTC
constexpr uint32_t kHour0 = (uint32_t)(kEpoch0 / 3600) - 30;   // the history starts 30 h before
const char kChat[] = "1001";
const char kHead[] = "claude-sonnet-5-5";
const char kSummarizer[] = "claude-haiku-5-5";

const char kDigest[] =
    "The person set up the week, noted that the bike is blue and asked for short answers; the assistant "
    "answered and kept the plan. Nothing is left open.";

// A card that keeps files and folders (test_plain_chat_binding's).
class Card : public tx::CardOps {
 public:
  std::map<std::string, std::string> files;
  std::set<std::string> dirs{"/"};
  bool down = false;            // the card is fitted but does not answer (lane E2-FIX2B, P3)
  bool refuseMarker = false;    // the migration marker's save is refused (P3, sequence B)
  int markerWrites = 0;          // marker writes seen
  int markerWritesLeft = -1;     // marker writes allowed before a cut (-1: no cut)
  int removesLeft = -1;          // removals before one is refused, as all after it (-1: none is)
  int writesLeft = -1;           // writes allowed before the card stops taking them (-1: no limit)
  bool present() override { return !down; }
  bool mayWrite() override { return true; }
  uint32_t largestInternal() override { return 64 * 1024; }
  uint32_t nowMs() override { return 0; }
  void lock() override {}
  void unlock() override {}
  bool exists(const std::string& p) override { return files.count(p) || dirs.count(p); }
  bool isDir(const std::string& p) override { return dirs.count(p) > 0; }
  bool mkdir(const std::string& p) override { return dirs.insert(p).second; }
  size_t append(const std::string& p, const char* d, size_t n) override {
    if (writesLeft == 0) return 0;
    if (writesLeft > 0) --writesLeft;
    files[p].append(d, n);
    return n;
  }
  bool readAt(const std::string& p, size_t off, char* buf, size_t want, size_t& got) override {
    got = 0;
    auto it = files.find(p);
    if (it == files.end()) return false;
    if (off < it->second.size()) got = it->second.copy(buf, want, off);
    return true;
  }
  bool fileSize(const std::string& p, size_t& out) override {
    auto it = files.find(p);
    if (it == files.end()) return false;
    out = it->second.size();
    return true;
  }
  size_t writeWhole(const std::string& p, const char* d, size_t n) override {
    if (refuseMarker && p.find("migrated.json") != std::string::npos) return 0;
    if (writesLeft == 0) return 0;
    if (writesLeft > 0) --writesLeft;
    if (p.find("migrated.json") != std::string::npos) {
      ++markerWrites;
      if (markerWritesLeft == 0) return 0;
      if (markerWritesLeft > 0) --markerWritesLeft;
    }
    files[p].assign(d, n);
    return n;
  }
  bool rename(const std::string& a, const std::string& b) override {
    if (!files.count(a) || files.count(b)) return false;
    files[b] = files[a];
    files.erase(a);
    return true;
  }
  bool remove(const std::string& p) override {
    if (removesLeft == 0) return false;
    if (removesLeft > 0) --removesLeft;
    return files.erase(p) > 0;
  }
  bool listFiles(const std::string& dir, std::vector<std::string>& names) override {
    const std::string pre = dir + "/";
    for (const auto& kv : files)
      if (kv.first.rfind(pre, 0) == 0 && kv.first.find('/', pre.size()) == std::string::npos)
        names.push_back(kv.first.substr(pre.size()));
    return true;
  }
  bool listNames(const std::string& dir, std::vector<std::string>& names) override {   // E2-STORE's CardOps
    names.clear();
    if (!dirs.count(dir)) return false;
    const std::string pre = dir == "/" ? std::string("/") : dir + "/";
    auto child = [&](const std::string& p) {
      if (p.size() > pre.size() && p.rfind(pre, 0) == 0 && p.find('/', pre.size()) == std::string::npos)
        names.push_back(p.substr(pre.size()));
    };
    for (const auto& kv : files) child(kv.first);
    for (const std::string& d : dirs) child(d);
    return true;
  }
};

// The fold record as the earlier engine left it; a save would be a write to the old store.
class FoldFile : public orch::FoldStoreIO {
 public:
  std::string blob;
  int saves = 0;
  std::string load() override { return blob; }
  void save(const std::string&) override { ++saves; }
};

// The owner's notes in RAM.
class MemNotes : public orch::notes::NotesIo {
 public:
  std::map<int, std::string> shelf;
  bool available(const std::string& person) override { return person == "owner"; }
  bool read(const std::string&, orch::notes::Shelf s, std::string& out) override {
    out = shelf[(int)s];
    return true;
  }
  bool write(const std::string&, orch::notes::Shelf s, const std::string& bytes) override {
    shelf[(int)s] = bytes;
    return true;
  }
  orch::notes::Caps caps(const std::string&) override { return orch::notes::kOwnerCaps; }
};

// The earlier engine's day streams: `n` rows of one chat, owner and assistant in turn, with a tool
// row and a photo among them. Row i has id 0x100 + i.
struct OldEngine {
  orch::InMemoryEpisodicStore store{5000};
  FoldFile fold;
  uint32_t next = 0x100;

  void row(const char* role, orch::MsgKind kind, const std::string& text, uint32_t hours,
           const std::string& tags = std::string(), const char* chat = kChat) {
    orch::EpisodicMessage m;
    m.id = tx::rowIdString(next++);
    m.sessionId = chat;
    m.tsHours = hours;
    m.role = role;
    m.kind = kind;
    m.text = text;
    m.tags = tags;
    store.addMessage(m);
  }
  void history(int pairs) {
    for (int i = 0; i < pairs; ++i) {
      const uint32_t h = kHour0 + (uint32_t)(i * 27 / pairs);
      std::string owner = "owner line " + std::to_string(i) + " about the day";
      if (i == 30) owner = "my locker code is 4417, keep it in mind";
      if (i == 60) {
        row("user", orch::MsgKind::Image, "a photo of a red door with a brass knocker", h, "from:Owner");
        row("assistant", orch::MsgKind::Message, "That is a red door.", h);
        continue;
      }
      row("user", orch::MsgKind::Message, owner, h, "from:Owner");
      if (i % 10 == 5) row("tool", orch::MsgKind::ToolOutput, "{\"result\":\"tool row " + std::to_string(i) + "\"}", h);
      row("assistant", orch::MsgKind::Message, "reply " + std::to_string(i) + ", noted.", h);
    }
    row("user", orch::MsgKind::Message, "a row of another chat", kHour0, "", "2002");
  }
};

// A fold record written by the earlier engine's own FoldStore.
struct SavingFold : public orch::FoldStoreIO {
  std::string* into;
  explicit SavingFold(std::string* p) : into(p) {}
  std::string load() override { return std::string(); }
  void save(const std::string& b) override { *into = b; }
};

std::string foldBlob(uint64_t thruId) {
  std::string blob;
  SavingFold io(&blob);
  orch::FoldStore fs;
  fs.begin(&io);
  fs.applyFold(kChat, "Earlier: the owner said the bike is blue and asked for short answers.",
               (uint32_t)(kEpoch0 - 20 * 3600), tx::rowIdString(thruId));
  return blob;
}

struct Device {
  Device() : files(card), flashFiles(flash), notebook(notesIo) {
    platform.nowMs = [this] { return ms; };
    platform.nowEpoch = [this] { return kEpoch0 + ms / 1000u; };
    platform.delayMs = [this](uint32_t n) { ms += n; };
    platform.freeHeap = [] { return 200000u; };
    platform.allocLarge = [](size_t n) { return std::malloc(n); };
    platform.freeLarge = [](void* p) { std::free(p); };
    model.clock = &ms;
    // The summarizer (digest 0) and the head answer by model.
    model.respondWith([this](const sp::Recorded& r, size_t) {
      if (r.body.find(kSummarizer) != std::string::npos) {
        ++digestAsks;
        return sp::say(summarized);
      }
      return sp::say(answer);
    });
  }
  // The device's fill (migrate_device.cpp) over the host fakes.
  bool fill(tx::MigrateDeps& m) {
    OldEngine& src = onFlash ? flashOld : old;   // E2-CARD1: the flash tier's own (empty) store on a card-less start
    rows.reset(new tx::EpisodicRowSource(m.chatId, [&src](const orch::MsgQuery& q, orch::EpiQueryInfo& info) {
      return src.store.query(q, &info);
    }));
    orch::FoldStore folds;
    folds.begin(&src.fold);
    if (!m.cleared) m.fold = tx::oldFoldOf(folds.get(m.chatKey));   // E2-SML3, as migrate_device.cpp
    m.rows = rows.get();
    bool mirrored = false;
    (void)tx::dropMirroredPointer(*rows, m.fold, mirrored);
    m.exportText = [this](const std::string& path, const std::string& text) {
      exported[path] = text;
      return true;
    };
    return true;
  }
  plain::Status boot(const std::string& key = kChat) {
    plain::ChatBindingConfig c;
    c.provider = "anthropic";   // E2-R8a: the head slot has no default
    c.host = "api.anthropic.com";
    c.chatKey = key;
    c.chatId = kChat;
    c.model = kHead;
    c.summarizerModel = kSummarizer;
    c.timeZone = "Europe/London";
    plain::ChatBindingDeps d;
    d.platform = &platform;
    d.transport = &model;
    d.files = onFlash ? &flashFiles : &files;   // E2-CARD1: the device's txFiles() (G61)
    d.registry = &reg;
    d.importHeld = [this] { return onFlash && held; };   // the device's hold (storage_tier.h importWaitsForCard)
    d.sendPart = [this](const std::string&, const std::string& part) {
      sent.push_back(part);
      return true;
    };
    d.key = [] { return std::string("sk-fake-migration"); };
    d.pinnedNotes = [this](const orch::Principal& who) { return notebook.pinnedBlock(who); };
    d.oldEngine = [this](tx::MigrateDeps& m) { return fill(m); };
    if (noCard) d.noCard = [] { return true; };
    d.parkHead = parkHead;   // E2-REP1: engine 1's gates on the summarizer too
    binding.reset();
    binding.reset(new plain::ChatBinding(c, d));
    return binding->boot();
  }
  plain::Status say(const std::string& text, uint64_t row = 0) {   // `row`: the message's day row (0: none)
    plain::ChatMessage m;
    m.text = text;
    m.m = row;
    m.ch = "web";
    out = plain::TurnOutcome{};
    return binding->turn(m, out);
  }
  std::string lastBody() const { return model.requests().back().body; }

  agent::Platform platform;
  uint32_t ms = 1000;
  sp::ScriptedProvider model;
  std::string answer = "Your locker code is 4417.";
  int digestAsks = 0;
  std::string summarized = kDigest;   // the summarizer's answer (digest 0, then compaction's changes)
  bool noCard = false;
  bool parkHead = false;
  Card card;
  tx::CardTxFiles files;
  Card flash;               // E2-CARD1: the internal flash tier
  tx::CardTxFiles flashFiles;
  OldEngine flashOld;       // the flash tier's episodic store (empty on a device whose memories are on the card)
  bool onFlash = false;     // this start runs on the flash tier
  bool held = false;        // this start waits with the import (the banner, or the record)
  orch::ToolRegistry reg;
  OldEngine old;
  MemNotes notesIo;
  orch::notes::Notebook notebook;
  std::unique_ptr<tx::EpisodicRowSource> rows;
  std::map<std::string, std::string> exported;
  std::vector<std::string> sent;
  std::unique_ptr<plain::ChatBinding> binding;
  plain::TurnOutcome out;
};

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }
size_t count(const std::string& hay, const std::string& needle) {
  size_t n = 0;
  for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + needle.size())) ++n;
  return n;
}

constexpr int kPairs = 180;   // about 370 rows over 27 hours

void seed(Device& dev) {
  dev.old.history(kPairs);
  dev.old.fold.blob = foldBlob(0x100 + 41);   // the summary covers the first 20 pairs
}


}  // namespace
void setUp() {}
void tearDown() {}

namespace {

std::vector<std::string> foldersOf(Card& f) {
  std::vector<std::string> names, out;
  if (f.listNames(tx::kTxRoot, names))
    for (const std::string& n : names)
      if (f.isDir(std::string(tx::kTxRoot) + "/" + n)) out.push_back(n);
  return out;
}

std::string keyOf(uint32_t g) { return g ? std::string(kChat) + "_c" + std::to_string(g) : std::string(kChat); }

// The seg files of one conversation folder, concatenated in name order.
std::string segsOf(const Card& c, const std::string& key) {
  const std::string pre = std::string(tx::kTxRoot) + "/" + key + "/seg-";
  std::string out;
  for (const auto& kv : c.files)
    if (kv.first.rfind(pre, 0) == 0) out += kv.second;
  return out;
}

// Conversation folders (of every chat) that hold `needle` in a seg file.
std::vector<std::string> foldersHolding(const Card& c, const std::string& needle) {
  std::set<std::string> got;
  const std::string root = std::string(tx::kTxRoot) + "/";
  for (const auto& kv : c.files) {
    if (kv.first.rfind(root, 0) != 0 || kv.first.find("/seg-") == std::string::npos) continue;
    if (!has(kv.second, needle)) continue;
    got.insert(kv.first.substr(root.size(), kv.first.find('/', root.size()) - root.size()));
  }
  return std::vector<std::string>(got.begin(), got.end());
}

size_t countIn(const Card& c, const std::string& needle, const std::string& onlyKey = std::string()) {
  size_t n = 0;
  const std::string root = std::string(tx::kTxRoot) + "/";
  for (const auto& kv : c.files) {
    if (kv.first.rfind(root, 0) != 0 || kv.first.find("/seg-") == std::string::npos) continue;
    if (!onlyKey.empty() && kv.first.rfind(root + onlyKey + "/", 0) != 0) continue;
    n += count(kv.second, needle);
  }
  return n;
}

plain::ToolOutput searchCall(tx::TxFiles& files, const std::string& key, const std::string& args,
                             const std::function<uint32_t()>& nowMs = nullptr) {
  plain::HistoryDeps d;
  d.files = &files;
  if (nowMs) {
    d.nowMs = nowMs;
    d.limits.wallMs = 2500;
    d.limits.totalMs = 15000;
  }
  plain::HistoryTools h(d);
  const orch::Principal owner = orch::principalForRole(kChat, orch::Role::Admin);
  plain::TurnCtx t;
  t.chatKey = key;
  t.chatId = kChat;
  t.turn = 999;
  t.startedAt = kEpoch0 + 3600;
  t.who = &owner;
  plain::ToolCall c;
  c.id = "s1";
  c.name = "search";
  c.argsJson = args;
  plain::ToolOutput o;
  TEST_ASSERT_TRUE(h.answer(c, t, o));
  return o;
}

bool searchOn(tx::TxFiles& files, const std::string& key, const std::string& word) {
  return has(searchCall(files, key, "{\"query\":\"" + word + "\"}").text, word);
}

struct StartSpec {
  bool card = false;
  int msgs = 0;
  bool clear = false;       // a /clear between (or before, with one message) the messages
  bool carryFails = false;  // the card stops answering during the carry
  int carryWrites = -1;     // the card stops taking writes after this many during the carry (a part-way carry)
};

std::string describe(const std::vector<StartSpec>& seq) {
  std::string s;
  for (const StartSpec& x : seq) {
    s += x.card ? "[C" : "[N";
    s += std::to_string(x.msgs);
    if (x.clear) s += "/";
    if (x.carryFails) s += x.carryWrites >= 0 ? "!" + std::to_string(x.carryWrites) : std::string("!");
    s += "]";
  }
  return s;
}

// The device's carry question (migratedev::importDue): the card's earlier-engine store holds rows of the chat.
plain::CarryImportDue dueOn(Device& dev) {
  return [&dev](const std::string& chat) {
    orch::MsgQuery q;
    q.sessionId = chat;
    q.limit = 1;
    return !dev.old.store.query(q).empty();
  };
}

// The host's answers and its /clear row, as carryFlashOnce gives them (`due`: the carry's question; unset: the card's rows).
plain::CarryAsk askOn(Device& dev, const plain::CarryImportDue& due = nullptr) {
  return plain::CarryAsk{due ? due : dueOn(dev),
                         [&dev](const std::string& chat) {
                           orch::MsgQuery q;
                           q.sessionId = chat;
                           q.limit = tx::kEarlierLook;
                           return tx::holdsEarlierRows(dev.old.store.query(q), tx::kEarlierLook);
                         },
                         [&dev](const std::string& chat) {
                           dev.old.row("system", orch::MsgKind::Message, "Conversation cleared.", (uint32_t)(kEpoch0 / 3600),
                                       "ev:clear,e2", chat.c_str());
                           return true;
                         }};
}

size_t g_refNote = 0;   // the earlier-engine note a start with the card leaves in the first conversation

struct Run {
  Device dev;
  int state = 0;
  bool cardData = true;        // a card that holds the memories exists
  bool prevSeen = true;        // sdSeen of the previous boot (the banner's NVS hint)
  bool record = false;         // /data/e2_card_hold
  bool recordWriteFails = false;
  bool evidenceLess = false;   // a card-less start ran with no banner and no record (its import ran on flash)
  int imports = 0;
  int cardStarts = 0;
  size_t refNote = 0;
  std::vector<std::string> errs;
  std::set<std::string> flashMarkers;   // the markers the flash tier held at each carry, by their text
  std::vector<std::string> words;
  std::string snapKey, snap;   // the card's current conversation after the last start with the card
  int wordNo = 0;
  uint64_t seqId = 0;
  plain::CarryImportDue due;   // the carry's question; unset: dueOn(dev), the card's rows

  void err(const std::string& e) {
    if (errs.size() < 6) errs.push_back(e);
  }
  tx::TxFiles& tier() { return dev.onFlash ? (tx::TxFiles&)dev.flashFiles : (tx::TxFiles&)dev.files; }
  uint32_t gen(tx::TxFiles& f) {
    uint32_t g = 0;
    if (plain::readGeneration(f, kChat, g) == plain::GenRead::Unknown) err("generation unreadable");
    return g;
  }
  void boot() {
    const plain::Status st = dev.boot(keyOf(gen(tier())));
    if (!st.ok()) err(std::string("boot: ") + st.where);
  }
  void say() {
    const std::string w = "plum" + std::to_string(seqId) + "x" + std::to_string(wordNo++) + "q";
    words.push_back(w);
    dev.answer = "Noted.";
    const plain::Status st = dev.say("the note word is " + w);
    if (!st.ok()) err("say: " + std::string(st.where));
  }
  void clear() {
    tx::TxFiles& f = tier();
    uint32_t n = 0;
    if (!plain::freeGeneration(f, kChat, gen(f), n) || !plain::storeGeneration(f, kChat, n)) return err("/clear refused");
    const plain::Status st = dev.boot(keyOf(n));
    if (!st.ok()) err(std::string("boot after /clear: ") + st.where);
  }
  void messages(const StartSpec& s) {
    if (s.msgs == 0 && s.clear) clear();
    if (s.msgs == 1 && s.clear) clear();
    for (int i = 0; i < s.msgs; ++i) {
      if (i == 1 && s.clear) clear();
      say();
    }
  }
  // As memory begin() and importWaitsForCard: the banner when the previous boot saw a card that holds memories, the
  // record kept across later starts without the card.
  void startNoCard(const StartSpec& s) {
    dev.onFlash = true;
    const bool banner = cardData && prevSeen;
    if (banner && !recordWriteFails) record = true;
    dev.held = banner || record;
    evidenceLess = evidenceLess || (cardData && !dev.held);
    prevSeen = false;
    boot();
    if (dev.held && dev.binding->migrationRan()) err("an import ran on a start that waits for the card");
    messages(s);
  }
  void carry(const StartSpec& s, const std::vector<std::string>& folders) {
    for (const auto& kv : dev.flash.files)
      if (has(kv.first, "migrated.json")) flashMarkers.insert(kv.second);
    if (s.carryFails && s.carryWrites < 0) dev.card.down = true;
    if (s.carryFails && s.carryWrites >= 0) dev.card.writesLeft = s.carryWrites;
    const plain::CarryReport r = plain::carryConversations(dev.flashFiles, dev.files, folders, askOn(dev, due));
    dev.card.down = false;
    dev.card.writesLeft = -1;
    if (!r.kept) record = false;
    if (!s.carryFails && r.kept) err("carry kept " + std::to_string(r.kept));
  }
  // As carryFlashOnce: the carry (the record cleared when nothing stayed on flash), then the chat.
  void startCard(const StartSpec& s) {
    const std::vector<std::string> folders = foldersOf(dev.flash);
    if (folders.empty()) record = false;
    else carry(s, folders);
    dev.onFlash = false;
    dev.held = false;
    prevSeen = true;
    ++cardStarts;
    boot();
    imports += dev.binding->migrationRan() && dev.binding->migrationStatus().ok() && !dev.binding->migration().reentry;
    if (!snap.empty()) {   // the card's current conversation of the last start with it: still current, whole
      const std::string now = segsOf(dev.card, keyOf(gen(dev.files)));
      if (now.compare(0, snap.size(), snap) != 0) err("the card's current conversation " + snapKey + " is not current whole");
    }
    messages(s);
    snapKey = keyOf(gen(dev.files));
    snap = segsOf(dev.card, snapKey);
  }

  void checkMarkers(const std::string& w) {
    for (const auto& kv : dev.flash.files)
      if (has(kv.first, "migrated.json") && !evidenceLess) return err(w + ": a marker on flash " + kv.first);
    const std::string first = std::string(tx::kTxRoot) + "/" + kChat + "/";
    for (const auto& kv : dev.card.files)
      if (has(kv.first, "migrated.json") && kv.first.rfind(first, 0) != 0 && flashMarkers.count(kv.second))
        return err(w + ": the flash tier's marker on the card " + kv.first);
  }
  void checkImport(const std::string& w) {
    const int want = (state == 1 || state == 4) ? 1 : 0;
    if (imports != want) err(w + ": imports=" + std::to_string(imports) + " want " + std::to_string(want));
    const size_t inFirst = countIn(dev.card, tx::migrate_text::kEarlierKept, kChat),
                 all = countIn(dev.card, tx::migrate_text::kEarlierKept);
    if (inFirst != refNote || all != refNote)
      err(w + ": note count first=" + std::to_string(inFirst) + " all=" + std::to_string(all));
  }
  // `full`: every word is on the card.
  void check(bool full, const char* where) {
    const std::string w(where);
    if (cardData) checkMarkers(w);
    if (cardData && cardStarts > 0) checkImport(w);
    tx::TxFiles& f = cardData ? (tx::TxFiles&)dev.files : (tx::TxFiles&)dev.flashFiles;
    const std::string cur = keyOf(gen(f));
    for (const std::string& word : words) {
      const std::vector<std::string> onCard = foldersHolding(dev.card, word), onFlash = foldersHolding(dev.flash, word);
      // Once a clean start with the card finished every carry; before it, a carry the card cut part way may leave a
      // copy beside its source until the next start finishes it (flash_carry.h, restartable at every step).
      const size_t stored = onCard.size() + onFlash.size();
      if (stored == 0 || (full && stored != 1)) {
        std::string where;
        for (const std::string& f : onCard) where += " card:" + f;
        for (const std::string& f : onFlash) where += " flash:" + f;
        err(w + ": word " + word + " stored in" + where);
      }
      if (cardData && !onFlash.empty()) {
        if (full) err(w + ": word " + word + " still on flash");
        continue;
      }
      if (!searchOn(f, cur, word)) err(w + ": search from " + cur + " misses " + word);
    }
  }
};

// An import cut before its Done marker (state 4).
void stageHalfway(Run& run) {
  run.dev.card.markerWritesLeft = 3;
  (void)run.dev.boot(kChat);
  run.dev.card.markerWritesLeft = -1;
  run.dev.binding.reset();
}

std::vector<StartSpec> randomSeq(std::mt19937& rng, bool cardEver, bool partial) {
  const int n = 2 + (int)(rng() % 5);
  std::vector<StartSpec> seq;
  for (int i = 0; i < n; ++i) {
    StartSpec s;
    s.card = cardEver && (rng() % 2);
    s.msgs = (int)(rng() % 3);
    s.clear = (rng() % 4) == 0;
    s.carryFails = s.card && (rng() % 4) == 0;
    if (s.carryFails && partial) s.carryWrites = (int)(rng() % 12);
    seq.push_back(s);
  }
  return seq;
}

void stage(Run& run, int state) {
  run.state = state;
  run.refNote = g_refNote;
  run.cardData = state <= 4;
  run.prevSeen = run.cardData;
  if (state <= 4) seed(run.dev);
  if (state == 2 || state == 3) {   // imported, current at 0 (2) or at 2 after two /clear (3)
    TEST_ASSERT_TRUE(run.dev.boot(kChat).ok());
    run.say();
    for (int i = 0; state == 3 && i < 2; ++i) {
      run.clear();
      run.say();
    }
    run.snapKey = keyOf(run.gen(run.dev.files));
    run.snap = segsOf(run.dev.card, run.snapKey);
  }
  if (state == 4) stageHalfway(run);
  if (state == 5) {
    run.dev.flashOld.history(kPairs);
    run.dev.flashOld.fold.blob = foldBlob(0x100 + 41);
  }
}

// Every start of `seq`, the checks after the first start with the card and after the last start, then a final clean
// start with the card when one exists. Returns the errors (none on a pass).
std::vector<std::string> runSeq(Run& run, const std::vector<StartSpec>& seq,
                                const std::function<void(Run&, size_t)>& before = nullptr) {
  bool firstChecked = false;
  for (size_t i = 0; i < seq.size(); ++i) {
    if (before) before(run, i);
    if (seq[i].card) {
      run.startCard(seq[i]);
      if (!firstChecked) run.check(false, "after the first start with the card"), firstChecked = true;
    } else {
      run.startNoCard(seq[i]);
    }
  }
  run.check(false, "after the last start");
  if (run.cardData) {
    run.startCard(StartSpec{true});
    run.check(true, "after a clean start with the card");
  }
  return run.errs;
}

int runOne(int state, const std::vector<StartSpec>& seq, uint64_t id) {
  Run run;
  run.seqId = id;
  stage(run, state);
  const std::vector<std::string> errs = runSeq(run, seq);
  for (const std::string& e : errs) std::printf("  state %d seq %s: %s\n", state, describe(seq).c_str(), e.c_str());
  return errs.empty() ? 0 : 1;
}

}  // namespace

static void test_card1_reference_import_leaves_its_note() {
  Device ref;
  seed(ref);
  TEST_ASSERT_TRUE(ref.boot().ok());
  TEST_ASSERT_TRUE(ref.binding->migrationStatus().ok());
  g_refNote = countIn(ref.card, tx::migrate_text::kEarlierKept, kChat);
  TEST_ASSERT_TRUE(g_refNote >= 1);
}

// Generated sequences from the six initial states (the bench case first, verbatim), then part-way carries.
static void test_card1_generated_start_sequences_keep_every_invariant() {
  std::mt19937 rng(20261216u);
  int runs = 0, fails = 0;
  for (int state = 1; state <= 6; ++state) {
    const bool cardEver = state <= 4;
    for (int k = 0; k < (cardEver ? 40 : 15); ++k) {
      std::vector<StartSpec> seq = randomSeq(rng, cardEver, false);
      if (cardEver && k == 0) seq = {StartSpec{false, 1}, StartSpec{true}};
      fails += runOne(state, seq, (uint64_t)(state * 1000 + k));
      ++runs;
    }
  }
  for (int state = 1; state <= 4; ++state)
    for (int k = 0; k < 20; ++k, ++runs) fails += runOne(state, randomSeq(rng, true, true), (uint64_t)(state * 1000 + 500 + k));
  std::printf("CARD1 sequences=%d failed=%d\n", runs, fails);
  TEST_ASSERT_EQUAL_MESSAGE(0, fails, "every generated sequence keeps the invariants");
}

namespace {
StartSpec N(int m) { return StartSpec{false, m}; }
StartSpec C(int m) { return StartSpec{true, m}; }

void expectPass(int state, const std::vector<StartSpec>& seq, const std::function<void(Run&, size_t)>& before,
                const char* name) {
  Run run;
  run.seqId = 9000;
  stage(run, state);
  const std::vector<std::string> errs = runSeq(run, seq, before);
  TEST_ASSERT_TRUE_MESSAGE(errs.empty(), (std::string(name) + ": " + (errs.empty() ? "" : errs[0])).c_str());
}
}  // namespace

// The record's lifecycle as far as the host can stage it (review F1, F2, F3): its write refused on the first start
// without the card; the record removed by Erase Storage between two such starts (the flash tier wiped with it); a first
// start without the card and with no banner (a device whose "seen before" flag was lost), which runs an import over
// the flash tier's empty store and leaves a marker on flash. In each the import runs once at the start with the card.
static void test_card1_the_import_comes_whatever_happened_to_the_record() {
  expectPass(1, {N(1), C(0)}, [](Run& r, size_t i) { if (i == 0) r.recordWriteFails = true; }, "record refused");
  expectPass(1, {N(1), N(1), C(0)}, [](Run& r, size_t i) { if (i == 0) r.recordWriteFails = true; },
             "record refused, two starts without the card");
  expectPass(1, {N(1), N(0), N(1), C(0)}, [](Run& r, size_t i) {
    if (i != 2) return;
    r.dev.flash = Card();   // Erase Storage: the flash tier and /data
    r.record = false;
    r.words.clear();
  }, "record removed between starts");
  expectPass(1, {N(1), C(0)}, [](Run& r, size_t i) { if (i == 0) r.prevSeen = false; }, "no banner, no record");
}

// Review F4, F5: a chat with nothing to import (a card with no earlier store of it) keeps the conversation it had on
// flash as its current one, even with the record set.
static void test_card1_a_chat_with_nothing_to_import_keeps_its_conversation_current() {
  Run run;
  run.seqId = 9100;
  stage(run, 6);
  run.cardData = true;   // a card is fitted from the second start on; it holds nothing of this chat
  run.record = true;
  run.startNoCard(N(1));
  run.startCard(C(0));
  TEST_ASSERT_TRUE(run.errs.empty());
  run.dev.answer = "Noted.";
  TEST_ASSERT_TRUE(run.dev.say("what did I say last?").ok());
  TEST_ASSERT_TRUE_MESSAGE(has(run.dev.lastBody(), run.words[0]), "the card-less exchange is the current conversation");
}

// The coordinator's ruling (16 Dec): kept as it is. While the card's episodic index is still incomplete at the carry,
// migratedev::importDue answers yes for every chat. A chat new to the card with nothing to import (a member who first
// wrote on the card-less start) then has its card-less exchange closed into <chat>_c1; number 0 is current and holds
// no conversation, the import runs once there and finds nothing (no note); nothing is stored twice, and search from
// the current conversation finds the exchange.
static void test_card1_an_incomplete_index_closes_a_new_chats_exchange_and_search_finds_it() {
  Run run;
  run.seqId = 9300;
  stage(run, 6);
  run.cardData = true;   // a card is fitted from the second start on; it holds nothing of this chat
  run.record = true;
  run.due = [](const std::string&) { return true; };   // the index cannot tell yet
  run.startNoCard(N(1));
  run.startCard(C(0));
  TEST_ASSERT_TRUE_MESSAGE(run.errs.empty(), run.errs.empty() ? "" : run.errs[0].c_str());
  TEST_ASSERT_EQUAL_STRING(kChat, keyOf(run.gen(run.dev.files)).c_str());
  TEST_ASSERT_EQUAL(1, run.imports);
  TEST_ASSERT_EQUAL(0u, run.dev.binding->migration().turns);
  TEST_ASSERT_EQUAL(0u, run.dev.binding->migration().imported);
  TEST_ASSERT_EQUAL(0u, countIn(run.dev.card, tx::migrate_text::kEarlierKept));
  const std::string& w = run.words[0];
  const std::vector<std::string> at = foldersHolding(run.dev.card, w);
  TEST_ASSERT_EQUAL(1, (int)at.size());
  TEST_ASSERT_EQUAL_STRING("1001_c1", at[0].c_str());
  TEST_ASSERT_TRUE(foldersHolding(run.dev.flash, w).empty());
  TEST_ASSERT_TRUE(searchOn(run.dev.files, kChat, w));
  run.dev.answer = "Noted.";
  TEST_ASSERT_TRUE(run.dev.say("what did I say last?").ok());
  TEST_ASSERT_FALSE_MESSAGE(has(run.dev.lastBody(), w), "the exchange is a closed conversation, not the current one");
}

// One carry, two chats: one whose import is due keeps number 0 for it; one with nothing to import goes on in its
// newest flash conversation, as before E2-CARD1.
static void test_card1_one_carry_decides_per_chat() {
  Card flash, card;
  tx::CardTxFiles fl(flash), cd(card);
  for (const char* chat : {"1001", "2002"}) {
    flash.dirs.insert("/mem");
    flash.dirs.insert(tx::kTxRoot);
    flash.dirs.insert(std::string(tx::kTxRoot) + "/" + chat);
    flash.dirs.insert(std::string(tx::kTxRoot) + "/" + chat + "/b");
    flash.files[std::string(tx::kTxRoot) + "/" + chat + "/seg-000001.log"] = std::string("said on flash in ") + chat;
  }
  card.dirs.insert("/mem");
  card.dirs.insert(tx::kTxRoot);
  const plain::CarryReport r = plain::carryConversations(
      fl, cd, foldersOf(flash), plain::CarryAsk{[](const std::string& chat) { return chat == "1001"; }});
  TEST_ASSERT_EQUAL(2, (int)r.conversations);
  uint32_t g = 0;
  TEST_ASSERT_TRUE(plain::readGeneration(cd, "1001", g) == plain::GenRead::Absent);   // number 0 kept for the import
  TEST_ASSERT_TRUE(has(card.files[std::string(tx::kTxRoot) + "/1001_c1/seg-000001.log"], "said on flash in 1001"));
  TEST_ASSERT_TRUE(plain::readGeneration(cd, "2002", g) == plain::GenRead::Value);
  TEST_ASSERT_EQUAL(1, (int)g);   // nothing to import: the flash conversation goes on
  TEST_ASSERT_TRUE(has(card.files[std::string(tx::kTxRoot) + "/2002_c1/seg-000001.log"], "said on flash in 2002"));
}

// Ruling item 4: a chat v6.0.0 already left with <chat>_c1 current and number 0 never imported (the bench state). An
// import is due by the card's rows, yet the next carry neither imports nor closes or empties the conversation in use:
// it stays current and whole, the new card-less exchange is found by search, number 0 stays empty.
static void test_card1_a_chat_v600_left_on_c1_keeps_it_current() {
  Run run;
  run.seqId = 9200;
  stage(run, 1);
  // v6.0.0: no hold, the import ran over the flash tier's empty store, and the carry made the flash conversation c1.
  run.dev.onFlash = true;
  run.boot();
  run.say();
  TEST_ASSERT_EQUAL(1, (int)plain::carryConversations(run.dev.flashFiles, run.dev.files, foldersOf(run.dev.flash)).current);
  run.dev.onFlash = false;
  run.boot();
  TEST_ASSERT_EQUAL_STRING("1001_c1", keyOf(run.gen(run.dev.files)).c_str());
  run.say();
  const std::string before = segsOf(run.dev.card, "1001_c1");
  // v6.0.1: a start without the card (the banner), a message, then the card.
  run.startNoCard(N(1));
  run.startCard(C(0));
  TEST_ASSERT_TRUE_MESSAGE(run.errs.empty(), run.errs.empty() ? "" : run.errs[0].c_str());
  TEST_ASSERT_EQUAL(0, run.imports);
  const std::string cur = keyOf(run.gen(run.dev.files));
  TEST_ASSERT_TRUE_MESSAGE(cur != "1001", "the conversation in use is not replaced by number 0");
  TEST_ASSERT_TRUE(segsOf(run.dev.card, cur).compare(0, before.size(), before) == 0);
  TEST_ASSERT_TRUE(segsOf(run.dev.card, "1001").empty());
  for (const std::string& w : run.words) TEST_ASSERT_TRUE_MESSAGE(searchOn(run.dev.files, cur, w), w.c_str());
}

// Review F6: a cursor or a view id naming a conversation above the highest closed one is refused at once with the
// existing words, never walked up to (a made-up "c4000000:" spent the whole 15 s budget).
static void test_card1_a_cursor_above_every_closed_conversation_is_refused() {
  Device dev;
  dev.answer = "Noted.";
  TEST_ASSERT_TRUE(dev.boot(kChat).ok());
  TEST_ASSERT_TRUE(dev.say("the note word is plumcursor").ok());
  uint32_t clock = 0;
  for (const char* before : {"c1:", "c3:", "c4000000:"}) {
    clock = 0;
    const plain::ToolOutput o = searchCall(dev.files, kChat, std::string("{\"query\":\"zebra\",\"before\":\"") + before + "\"}",
                                           [&clock] { return clock += 1; });
    TEST_ASSERT_TRUE_MESSAGE(o.isError, o.text.c_str());
    TEST_ASSERT_TRUE_MESSAGE(clock < 10, before);
  }
  // A closed conversation that exists above the current one is reached by its cursor.
  Card& c = dev.card;
  c.dirs.insert(std::string(tx::kTxRoot) + "/1001_c1");
  c.files[std::string(tx::kTxRoot) + "/1001_c1/seg-000001.log"] = "x";
  TEST_ASSERT_FALSE(searchCall(dev.files, kChat, R"({"query":"zebra","before":"c1:"})").isError);
  TEST_ASSERT_TRUE(searchCall(dev.files, kChat, R"({"query":"zebra","before":"c2:"})").isError);
}

#include "steps_tests.h"   // lane E2-SML3: every short sequence of steps, with the day rows

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_card1_reference_import_leaves_its_note);
  RUN_TEST(test_card1_generated_start_sequences_keep_every_invariant);
  RUN_TEST(test_card1_the_import_comes_whatever_happened_to_the_record);
  RUN_TEST(test_card1_a_chat_with_nothing_to_import_keeps_its_conversation_current);
  RUN_TEST(test_card1_an_incomplete_index_closes_a_new_chats_exchange_and_search_finds_it);
  RUN_TEST(test_card1_one_carry_decides_per_chat);
  RUN_TEST(test_card1_a_chat_v600_left_on_c1_keeps_it_current);
  RUN_TEST(test_card1_a_cursor_above_every_closed_conversation_is_refused);
  steps::run();
  return UNITY_END();
}
