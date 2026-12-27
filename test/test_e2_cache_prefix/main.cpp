// test_e2_cache_prefix - lane E2-CACHE, rule A (plain/prefix.h): between two requests of one
// conversation the bytes ahead of its last closed turn are identical unless a listed event
// happened (compaction or a pointer move, the tool set, notes or files changed from outside the
// conversation, the provider's cache expired anyway, /clear).
//
// Driven through the device's own binding (plain::ChatBinding over a fake card, the real
// Anthropic wire, a scripted Claude head), so the same source runs on the tree before the lane
// (red: a pinned note the head saves, a file it writes followed by a chat switch, a restart or a
// pause, each rewrote the system part ahead of the whole conversation) and after it (green).
//
// The oracle is the test's own knowledge of what happened between two requests, never the
// engine's event names: an engine that excused a rewrite with a change point it logged itself
// would pass a check that trusted its events.
//   - the property over generated sequences of turns mixed with note saves by the head (pinned
//     and not), file writes, chat switches, restarts, pauses of any length and routines firing in
//     another chat;
//   - counter-tests: each listed event does change the bytes ahead of the conversation (the
//     outside note, the tool set, the expired cache, /clear), and the decision names compaction, the
//     stub pointer and a full-arena drop; a file changed from outside does not (lane E2-CCH2): the
//     next request tells of it behind the messages;
//   - whole request bodies over the kinds of turn that run in one chat (lane E2-CCH2);
//   - the 1-hour lifetime sits on the stable points only, in the order the API takes;
//   - the record: a torn record is rendered afresh, an unreadable card is never taken as absent.
#include <unity.h>

#include <ArduinoJson.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "../support/scripted_provider/scripted_provider.h"
#include "../support/tx_battery/driver.h"   // txb::Battery: a conversation that reaches its body cap (lane E2-FIX650)
#include "nimbus/harness/plain/agents.h"   // agentReportNote: a report turn's note (lane E2-INT630)
#include "nimbus/harness/plain/arg_types.h"   // registerMore: engine 2's `more` (lane E2-CCH2)
#include "nimbus/harness/plain/chat_binding.h"
#include "nimbus/harness/plain/connector_watch.h"   // lane E2-CON1
#if __has_include("nimbus/harness/plain/prefix.h")
#include "nimbus/harness/plain/prefix.h"
#define E2_CACHE_TREE 1   // the lane's tree; the tree before it runs the rule-A cases only (red)
#endif
#if __has_include("nimbus/harness/plain/engine.h")
#include "nimbus/harness/plain/engine.h"
#endif
#ifndef E2_FIX10_BASE
#define E2_FIX10_TREE 1   // TurnInput::stored exists (built with -DE2_FIX10_BASE on the tree before it: red)
#endif
#include "nimbus/harness/plain/head_slot.h"
#include "nimbus/harness/plain/request.h"
#include "nimbus/orch/action_rules.h"   // installActionRules: who may call what (lane E2-CCH2)
#include "nimbus/orch/truth.h"          // the reply check's helper (lane E2-CCH2)
#include "nimbus/orch/tx/budget.h"
#include "nimbus/orch/tx/card_files.h"
#ifndef E2_CCH1_BASE
#define E2_CCH1_TREE 1   // lane E2-CCH1: the cache lifetime setting exists (-DE2_CCH1_BASE on the tree before it: red)
#endif

namespace plain = agent::plain;
namespace sp = harness_test::scripted;
namespace tx = nimbus::orch::tx;

namespace {

constexpr uint64_t kEpoch0 = 1794920520ULL;   // Tue 17 Nov 2026 13:02 UTC
constexpr const char* kMark = ",\"cache_control\":{\"type\":\"ephemeral\"}";
// Lane E2-CCH1: the provider's cache is gone once a gap passes the lifetime the request's marks asked for plus the
// margin (plain::kCacheExpiryMarginS): 1 hour when the owner chose 60 minutes, else 5 minutes (an old NVS, no
// setting at all, or anything but 60 read as 5).
uint64_t expiredAfterS(uint32_t cacheMin) { return (cacheMin == 60 ? 3600u : 300u) + 60u; }
constexpr const char* kMarkLong = ",\"cache_control\":{\"type\":\"ephemeral\",\"ttl\":\"1h\"}";

// A card that keeps files and folders (test_plain_chat_binding's, with a switch that makes every
// listing and read fail).
class Card : public tx::CardOps {
 public:
  std::map<std::string, std::string> files;
  std::set<std::string> dirs{"/"};
  bool deaf = false;   // every list and read answers false (the card did not answer)
  bool refuseAppends = false;   // every append is refused (the transcript's items stay in RAM only)
  bool present() override { return true; }
  bool mayWrite() override { return true; }
  uint32_t largestInternal() override { return 64 * 1024; }
  uint32_t nowMs() override { return 0; }
  void lock() override {}
  void unlock() override {}
  bool exists(const std::string& p) override { return files.count(p) || dirs.count(p); }
  bool isDir(const std::string& p) override { return dirs.count(p) > 0; }
  bool mkdir(const std::string& p) override { return dirs.insert(p).second; }
  size_t append(const std::string& p, const char* d, size_t n) override {
    if (refuseAppends) return 0;
    files[p].append(d, n);
    return n;
  }
  bool readAt(const std::string& p, size_t off, char* buf, size_t want, size_t& got) override {
    got = 0;
    auto it = files.find(p);
    if (deaf || it == files.end()) return false;
    if (off < it->second.size()) got = it->second.copy(buf, want, off);
    return true;
  }
  bool fileSize(const std::string& p, size_t& out) override {
    auto it = files.find(p);
    if (deaf || it == files.end()) return false;
    out = it->second.size();
    return true;
  }
  size_t writeWhole(const std::string& p, const char* d, size_t n) override {
    files[p].assign(d, n);
    return n;
  }
  bool rename(const std::string& a, const std::string& b) override {
    if (!files.count(a)) return false;
    files[b] = files[a];
    files.erase(a);
    return true;
  }
  bool remove(const std::string& p) override { return files.erase(p) > 0; }
  bool listFiles(const std::string& dir, std::vector<std::string>& names) override {
    if (deaf) return false;
    const std::string pre = dir + "/";
    for (const auto& kv : files)
      if (kv.first.rfind(pre, 0) == 0 && kv.first.find('/', pre.size()) == std::string::npos)
        names.push_back(kv.first.substr(pre.size()));
    return true;
  }
  bool listNames(const std::string& dir, std::vector<std::string>& names) override {
    names.clear();
    if (deaf || !dirs.count(dir)) return false;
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

// One request of the conversation under test, with what happened before it.
struct Sent {
  std::string body;    // the raw body as sent
  std::string chat;    // the chat it belongs to
  uint64_t at = 0;     // epoch when it left
  int listed = 0;      // the oracle's count of listed events before this request
  uint32_t cacheMin = 60;   // the owner's cache lifetime setting when it left (E2-CCH1)
};

// The device: one resident chat, a notes store, a file store, a clock.
struct Device {
  Device() : files(card) {
    platform.nowMs = [this] { return ms; };
    platform.nowEpoch = [this] { return kEpoch0 + ms / 1000u; };
    platform.delayMs = [this](uint32_t n) { ms += n; };
    platform.freeHeap = [] { return 200000u; };
    platform.allocLarge = [](size_t n) { return std::malloc(n); };
    platform.freeLarge = [](void* p) { std::free(p); };
    model.clock = &ms;
    model.respondWith([](const sp::Recorded&, size_t) { return sp::say("ok"); });
    tools();
    pinned["rule-units"] = "metric units";
    store.push_back(tx::RecentFile{"journal/start.md", kEpoch0 - 86400});
    store.push_back(tx::RecentFile{"lists/shopping.md", kEpoch0 - 2 * 3600});
    store.push_back(tx::RecentFile{"log/daily.md", kEpoch0 - 3 * 3600});
  }

  // The head's own tools: note (pinned or not) and write_file change the stores they name.
  void tools() {
    const auto* n = plain::toolDecl("note");
    const auto* w = plain::toolDecl("write_file");
    TEST_ASSERT_NOT_NULL(n);
    TEST_ASSERT_NOT_NULL(w);
    reg.add(
        n->name, n->description,
        [this](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal&) {
          if (during) during();
          const std::string key = a["key"] | "", value = a["value"] | "", op = a["op"] | "set";
          if (op == "remove") {
            pinned.erase(key);
            unpinned.erase(key);
            return nimbus::orch::ToolResult::ok("removed " + key);
          }
          (a["pin"] | false ? pinned : unpinned)[key] = value;
          return nimbus::orch::ToolResult::ok("saved: " + key + ": " + value + " (12 of 4096 B)");
        },
        plain::declSchema(*n, false));
    reg.add(
        w->name, w->description,
        [this](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal&) {
          if (during) during();
          const std::string path = a["path"] | "";
          if (failFiles) return nimbus::orch::ToolResult::fail("not stored " + path);
          touch(path);
          return nimbus::orch::ToolResult::ok("stored " + path);
        },
        plain::declSchema(*w, false));
    // Lane E2-FIX8: an append, an edit and a delete of an existing file (a write to an existing path is an
    // overwrite). Each stamps the path's write time (the store's createdAt) or takes the path out; with
    // failFiles set each answers an error and changes nothing.
    for (const char* name : {"append_file", "edit_file", "delete_file"}) {
      const auto* d = plain::toolDecl(name);
      TEST_ASSERT_NOT_NULL(d);
      const bool del = std::string(name) == "delete_file";
      reg.add(
          d->name, d->description,
          [this, del](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal&) {
            if (during) during();
            const std::string path = a["path"] | "";
            if (failFiles || !has(path)) return nimbus::orch::ToolResult::fail("no change to " + path);
            if (del) drop(path);
            else touch(path);
            return nimbus::orch::ToolResult::ok((del ? "deleted " : "changed ") + path);
          },
          plain::declSchema(*d, false));
    }
    const auto* r = plain::toolDecl("read_file");   // a read: shows what is there, never the head's own change
    reg.add(
        r->name, r->description,
        [this](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
          if (during) during();
          std::string out;
          for (const auto& kv : pinned) out += kv.first + ": " + kv.second + " ";
          return nimbus::orch::ToolResult::ok(out);
        },
        plain::declSchema(*r, false));
  }

  bool has(const std::string& path) const {
    return std::any_of(store.begin(), store.end(), [&](const tx::RecentFile& f) { return f.path == path; });
  }
  void drop(const std::string& path) {
    store.erase(std::remove_if(store.begin(), store.end(), [&](const tx::RecentFile& f) { return f.path == path; }),
                store.end());
  }
  // A write to `path` now: created, or its write time stamped (the store keeps one entry per path).
  void touch(const std::string& path) {
    drop(path);
    store.push_back(tx::RecentFile{path, now()});
  }
  // Fills the store past the list's 600 B with files written a day or more ago, oldest last.
  void fill(int n) {
    for (int i = 0; i < n; ++i)
      store.push_back(tx::RecentFile{"archive/old-" + std::to_string(i) + ".md", kEpoch0 - 2 * 86400 - (uint64_t)i * 3600});
  }
  uint64_t now() const { return kEpoch0 + ms / 1000u; }
  // The receive path stores `paths` for the next message to `chat` before its turn opens (a photo, an
  // album, a document); `own` false: stored for another chat's message (not passed with this one).
  void arrive(const std::vector<std::string>& paths, bool own = true) {
    for (const std::string& p : paths) touch(p);
    if (own) arriving.insert(arriving.end(), paths.begin(), paths.end());
  }
  void pause(uint32_t s) { ms += s * 1000u; }
  // Lane E2-INT630: a helper of `chat` ended. The device saved its report (and a file it made), and parked the result.
  void helperEnds(const std::string& name, const std::vector<std::string>& saved) {
    agent::JobEngine::FreshResult f;
    f.tag = name;
    f.model = "look";
    f.text = "What " + name + " found.";
    f.saved = saved;
    f.whole = !saved.empty();
    f.chatId = "1001";
    f.byOwner = false;   // this engine knows no owner: a result is its chat's alone
    for (const std::string& p : saved) touch(p);
    jobs.restoreFresh({f});   // parked until its report turn
  }
  // The report turn: the parked results, a note for each, as deliverReports hands them over.
  void report(const std::string& chat) {
    std::vector<agent::JobEngine::FreshResult> parked = jobs.peekFreshFor(jobs.freshScopeFor(chat));
    reports = &parked;
    trigger = plain::Trigger::AgentResult;
    say(chat, "");
    trigger = plain::Trigger::Owner;
    reports = nullptr;
    (void)jobs.takeFreshResultsFor(jobs.freshScopeFor(chat), nullptr, nullptr, nullptr);
  }
  // Lane E2-CCH2: every tool the device keeps in the array and one of a group only the owner reaches, under the
  // device's own access rules (memory_subsystem.cpp), so a turn nobody writes is offered what it is offered there.
  void rules() {
    const auto add = [this](const std::string& name, const std::string& description, const std::string& schema) {
      reg.add(name, description,
              [this, name](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
                ran.push_back(name);
                return nimbus::orch::ToolResult::ok("ran " + name);
              },
              schema);
    };
    for (const auto& d : plain::texts::tool_descriptions::kTools) {
      const std::string name = d.name;
      if (!reg.has(name) && name != "more" && name.rfind("connector_", 0) != 0) add(name, d.description, plain::declSchema(d, false));
    }
    add("tenant.list", "The people of this device.", R"({"type":"object","properties":{}})");
    plain::registerMore(reg);
    nimbus::orch::installActionRules(
        reg, [this] { return facts.cls != nimbus::orch::TurnClass::Attended; }, [this] { return resident; },
        [this](const std::string& name, ArduinoJson::JsonObjectConst args, const nimbus::orch::ActionCaller& c) {
          return c.lan ? std::string() : nimbus::orch::unattendedRefusal(facts, name, args);
        });
    voice = true;
  }
  // A turn nobody writes, in the chat: a report (reportTurn) or a wake-up's or a reminder's fire (chatFireTurn).
  void unattended(const std::string& chat, nimbus::orch::TurnClass cls, const std::string& text, std::vector<sp::Step> steps = {},
                  uint8_t hops = 0) {
    const bool report = cls == nimbus::orch::TurnClass::SubagentReport;
    if (report) facts = plain::reportTurnFacts();
    else facts.cls = cls;
    facts.hops = hops;
    trigger = report ? plain::Trigger::AgentResult : plain::Trigger::Routine;
    say(chat, text, std::move(steps));
    trigger = plain::Trigger::Owner;
    facts = nimbus::orch::UnattendedFacts{};
  }
  nimbus::orch::UnattendedFacts facts;   // the running turn's class for the access rules
  std::vector<std::string> ran;          // the tools rules() added that ran
  std::vector<std::string> shelf;        // the calls the rails put on the approval shelf
  std::vector<std::string> told;         // what the rails told the Safety tab: "<tool> kept" or "<tool> blocked"
  int probeSays = -1;                    // the reply check's helper: -1 none for this head, 0 "claims nothing", 1 "claims it"
  std::string checkAsked;                // the request of the newest reply check
  bool hostedReport = false;             // a report as on the hosted twin: no class, so ChatMessage::closed is off
  std::vector<std::string> parts;        // what the person was sent
  std::string openQ;                     // his open questions, as the store renders them
  std::vector<nimbus::orch::ConnectorInfo> connectors;   // his, which the provider itself runs (lane E2-CON1)
  std::string answer;                    // the head's last words of a turn ("": "done: " and the message)
  bool voice = false;                    // voice replies are on
  std::vector<agent::JobEngine::FreshResult>* reports = nullptr;   // a report turn's results
  agent::JobEngine jobs{agent::JobEngine::Deps{}};
  plain::Trigger trigger = plain::Trigger::Owner;

  plain::Status boot(const std::string& chat) {
    resident = chat;
    plain::ChatBindingConfig c;
    c.provider = "anthropic";   // E2-R8a: the head slot has no default
    c.host = "api.anthropic.com";
    c.chatKey = chat;
    c.model = "claude-haiku-5-5";
    if (routed) {   // E2-CCH1: the same Anthropic head through the Cumulo router (the selector's upstream wire)
      plain::SlotSettings ss;
      ss.key = [](const std::string&) { return std::string("sk-fake-cache"); };
      ss.routerHost = "https://app.cumulo-nimbus.ai";
      plain::HeadSlot slot;
      TEST_ASSERT_TRUE(plain::headSlotFor(ss, "cumulo", "anthropic/claude-haiku-5-5", slot).ok());
      plain::useSlot(slot, c);
    }
    if (openai) {   // E2-PHO2: a direct OpenAI head
      plain::SlotSettings ss;
      ss.key = [](const std::string&) { return std::string("sk-fake-cache"); };
      plain::HeadSlot slot;
      TEST_ASSERT_TRUE(plain::headSlotFor(ss, "openai", "gpt-5.6", slot).ok());
      plain::useSlot(slot, c);
    }
    c.summarizerModel = "claude-haiku-5-5";
    c.timeZone = "Europe/London";
    plain::ChatBindingDeps d;
    d.platform = &platform;
    d.transport = &model;
    d.files = &files;
    d.registry = &reg;
    d.sendPart = [this](const std::string&, const std::string& text) { return parts.push_back(text), true; };
    d.openQuestions = [this] { return openQ; };
    if (voice) d.voiceReplies = [this] { return voice; };
    d.connectors = [this] { return connectors; };
    d.railPending = [this](const plain::TurnCtx&, const plain::ToolCall& c) { return shelf.push_back(c.name), plain::Status::success(); };
    d.railNoted = [this](const plain::TurnCtx&, const plain::ToolCall& c, bool kept) { told.push_back(c.name + (kept ? " kept" : " blocked")); };
    if (probeSays >= 0)
      d.truthProbe = [this](const nimbus::orch::truth::ProbeRequest& r) {
        namespace truth = nimbus::orch::truth;
        checkAsked = r.body;
        return truth::ProbeResult{probeSays ? truth::Verdict::Yes : truth::Verdict::No, 10};
      };
    d.key = [] { return std::string("sk-fake-cache"); };
    d.jobs = &jobs;
    d.pinnedNotes = [this](const nimbus::orch::Principal&) {
      std::string out;
      for (const auto& kv : pinned) out += (out.empty() ? "" : "\n") + kv.first + ": " + kv.second;
      return out;
    };
    d.recentFiles = [this](const nimbus::orch::Principal&) -> tx::RecentFilesBlock::Source {
      return [this](std::vector<tx::RecentFile>& out) {
        out = store;
        return !storeDeaf;
      };
    };
    if (!fallbacks.empty())   // the owner's fall-back heads, as the device's fallbacksFor (lane E2-P-FO)
      d.fallbacks = [this](const plain::FailoverAsk& ask, std::vector<plain::HeadSlot>& out) {
        plain::FallbackPlan plan;
        for (const auto& f : fallbacks) plan.priority.push_back(f.first);
        plan.model = [this](const std::string& p) {
          for (const auto& f : fallbacks)
            if (f.first == p) return f.second;
          return std::string();
        };
        plain::SlotSettings ss;
        ss.key = [](const std::string&) { return std::string("sk-fake-cache"); };
        ss.routerHost = "https://app.cumulo-nimbus.ai";
        plain::fallbackSlots(ss, plan, ask, out);
      };
#ifdef E2_CCH1_TREE
    // Lane E2-CCH1: the owner's settings as the device's store gives them (clamped; 0 is an NVS without the key).
    if (settingsDep)
      d.e2Settings = [this] {
        tx::EngineSettings s;
        s.cacheMin = (uint16_t)cacheMin;
        return tx::clampSettings(s);
      };
#endif
    binding.reset();   // the device lets the resident chat go before the next one boots
    binding.reset(new plain::ChatBinding(c, d));
    return binding->boot();
  }
  // The resident chat is `chat` (a switch boots it).
  void resident_(const std::string& chat) {
    if (binding && resident == chat) return;
    TEST_ASSERT_TRUE(boot(chat).ok());
  }

  // One message to `chat`, answered by `steps` (a call or two, then text).
  void say(const std::string& chat, const std::string& text, std::vector<sp::Step> steps = {}) {
    resident_(chat);
    for (const sp::Step& s : steps) model.push(s);
    model.push(!rawAnswer.empty() ? sp::raw(200, rawAnswer) : sp::say(answer.empty() ? "done: " + text : answer));
    const size_t before = model.requests().size();
    plain::ChatMessage m;
    m.text = text;
    m.trigger = trigger;
    m.reports = reports;
    m.closed = facts.cls != nimbus::orch::TurnClass::Attended && !hostedReport;   // as both hosts set it for a turn with a class
#ifdef E2_FIX10_TREE
    m.stored = arriving;   // lane E2-FIX10: what the receive path stored for this message
#endif
    arriving.clear();
    plain::TurnOutcome out;
    const plain::Status st = binding->turn(m, out);
    if (!tolerateFaults) TEST_ASSERT_TRUE(st.ok());
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)model.remaining(), "a turn left scripted steps unused");
    for (size_t i = before; i < model.requests().size(); ++i)
      sent.push_back(Sent{model.requests()[i].body, chat, now(), listed, liveMin()});
  }

  agent::Platform platform;
  uint32_t ms = 1000;
  sp::ScriptedProvider model;
  std::string rawAnswer;   // lane E2-MCT1: the answer's body, in place of a text
  Card card;
  tx::CardTxFiles files;
  nimbus::orch::ToolRegistry reg;
  std::map<std::string, std::string> pinned, unpinned;
  std::vector<tx::RecentFile> store;
  bool storeDeaf = false;   // the file store does not answer
  bool failFiles = false;   // every file call answers an error and changes nothing
  std::vector<std::string> arriving;   // paths stored for the next message (TurnInput::stored)
  std::unique_ptr<plain::ChatBinding> binding;
  std::string resident;
  std::vector<Sent> sent;
  int listed = 0;   // bumped by the test at every listed event it makes
  // Lane E2-CCH1: the owner's cache lifetime in minutes as the store holds it (60: 1 hour, the lifetime every
  // case above E2-CCH1's own was written for; 5; 0: an NVS from before the key), read at every turn open.
  uint32_t cacheMin = 60;
  bool settingsDep = true;   // false: the binding is given no settings at all (a rig, a fresh host)
  bool routed = false;       // the head through the Cumulo router
  bool openai = false;       // a direct OpenAI head (gpt-5.6)
  std::vector<std::pair<std::string, std::string>> fallbacks;   // (provider, model) a failed round moves to
  // The lifetime in force: 60 only when the store says 60, else 5.
  uint32_t liveMin() const { return settingsDep && cacheMin == 60 ? 60 : 5; }
  bool tolerateFaults = false;     // a card fault may end the turn with an error status
  std::function<void()> during;   // runs inside the head's tool call (an edit on the web page meanwhile)
};

size_t countOf(const std::string& hay, const std::string& needle) {
  size_t n = 0;
  for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + needle.size())) ++n;
  return n;
}

std::string stripMarks(std::string s) {
  for (const char* m : {kMarkLong, kMark}) {
    const std::string mark = m;
    for (size_t at = s.find(mark); at != std::string::npos; at = s.find(mark, at)) s.erase(at, mark.size());
  }
  return s;
}

// The bytes of a request ahead of its last closed turn, cache markers left out: through the
// previous turn's point when the messages carry two, else through the start of the messages.
std::string aheadOfClosed(const std::string& body) {
  const size_t msgs = body.find("\"messages\":[");
  TEST_ASSERT_TRUE(msgs != std::string::npos);
  std::vector<size_t> marks;
  for (size_t at = body.find(",\"cache_control\":", msgs); at != std::string::npos; at = body.find(",\"cache_control\":", at + 1))
    marks.push_back(at);
  const size_t end = marks.size() >= 2 ? marks.front() : msgs;
  return stripMarks(body.substr(0, end));
}

// The system part of a request (the "system" array, markers left out).
std::string systemOf(const std::string& body) {
  const size_t a = body.find("\"system\":["), b = body.find("],\"tools\":[");
  TEST_ASSERT_TRUE(a != std::string::npos && b != std::string::npos && a < b);
  return stripMarks(body.substr(a, b - a));
}

// A body from its "system" key on, and its model field.
std::string fromSystem(const std::string& body) {
  const size_t a = body.find("\"system\":[");
  return a == std::string::npos ? body : body.substr(a);
}
std::string modelOf(const std::string& body) {
  const size_t a = body.find("\"model\":\""), b = a == std::string::npos ? a : body.find('"', a + 9);
  return a == std::string::npos || b == std::string::npos ? std::string() : body.substr(a, b - a);
}

// Rule A over `chat`'s requests: each one's bytes ahead of its last closed turn open the next one,
// unless the oracle counted a listed event between them or the provider's cache expired anyway
// (more than an hour and the margin between them). The first broken pair, or "".
std::string ruleA(const Device& dev, const std::string& chat) {
  const Sent* prev = nullptr;
  int n = 0;
  for (const Sent& s : dev.sent) {
    if (s.chat != chat) continue;
    ++n;
    if (prev) {
      const bool excused = s.listed != prev->listed || s.at - prev->at > expiredAfterS(s.cacheMin);
      // From the system part on (E2-CCH1): the routed head's max_tokens moves with the room left each request and is
      // no part of what the provider caches; the model name is held the same.
      const std::string ahead = fromSystem(aheadOfClosed(prev->body)), now = fromSystem(stripMarks(s.body));
      if (!excused && (now.compare(0, ahead.size(), ahead) != 0 || modelOf(prev->body) != modelOf(s.body))) {
        const std::string a = systemOf(prev->body), b = systemOf(s.body);
        return "request " + std::to_string(n) + " of chat " + chat + " rewrote the bytes ahead of the closed turns" +
               (a != b ? " (the system part changed)" : " (inside the messages)");
      }
    }
    prev = &s;
  }
  return std::string();
}

// Lane E2-CCH2: "" when `chat`'s prefix stood and its last request tells of `path` in one device note behind the
// messages, else what is wrong.
std::string told(const Device& dev, const std::string& path) {
  const std::string broken = ruleA(dev, "1001");
  if (!broken.empty()) return broken;
  const std::string head = plain::texts::device_notes::kFilesNew;
  const std::string& body = dev.sent.back().body;
  int n = 0;
  for (size_t at = body.find(head); at != std::string::npos; at = body.find(head, at + 1)) {
    const std::string line = body.substr(at, std::min(body.find('"', at), body.find("\\n", at)) - at);
    n += line.find(" " + path + " (") != std::string::npos;   // the list's line: the path, then its time
  }
  return n == 1 ? std::string() : path + " was told " + std::to_string(n) + " times";
}

// One generated day: actions drawn from the list rule A must hold over.
enum class Act {
  Chat, PinnedNote, UnpinnedNote, WriteFile, Switch, Restart, Pause, RoutineElsewhere,
  AppendFile, EditFile, OverwriteFile, DeleteFile,   // lane E2-FIX8: changes to files that exist
  PhotoArrives, DocumentArrives                       // lane E2-FIX10: stored for the message that opens the turn
};
constexpr uint32_t kActs = 14;

// A file call's arguments as the tool's schema asks for them.
std::string fileArgs(const std::string& tool, const std::string& path) {
  const std::string p = "{\"path\":\"" + path + "\"";
  if (tool == "append_file") return p + ",\"text\":\"one more line\"}";
  if (tool == "edit_file") return p + ",\"old\":\"a\",\"new\":\"b\"}";
  if (tool == "write_file") return p + ",\"content\":\"x\"}";
  return p + "}";
}

// A file the store holds now, drawn by `r` ("" when it holds none).
std::string existing(const Device& dev, uint32_t r) {
  return dev.store.empty() ? std::string() : dev.store[r % dev.store.size()].path;
}

// The head appends to, edits, overwrites or deletes a file the store holds (writes a new one if none).
void changeExisting(Device& dev, std::mt19937& rng, Act a, const std::string& n) {
  static const char* const kTool[] = {"append_file", "edit_file", "write_file", "delete_file"};
  const std::string path = existing(dev, rng());
  dev.pause(30 + rng() % 120);
  const char* tool = path.empty() ? "write_file" : kTool[(int)a - (int)Act::AppendFile];
  dev.say("1001", std::string(tool) + " " + n, {sp::call(tool, fileArgs(tool, path.empty() ? "notes/f" + n + ".md" : path))});
}

// A message arrives with photos (one to three, an album) or a document the device stored for it.
void arrivalAct(Device& dev, std::mt19937& rng, Act a, const std::string& n) {
  dev.pause(30 + rng() % 600);
  std::vector<std::string> paths;
  if (a == Act::DocumentArrives) paths.push_back("inbox/" + n + "-report.pdf");
  for (uint32_t k = 0, many = 1 + rng() % 3; a == Act::PhotoArrives && k < many; ++k)
    paths.push_back("chat-1001/photo-" + n + std::to_string(k) + ".jpg");
  dev.arrive(paths);
  dev.say("1001", "[media " + n + "]");
}

// The head saves a note, pinned or not.
void noteAct(Device& dev, std::mt19937& rng, bool pin, const std::string& n) {
  const std::string key = (pin ? "pin-" : "fact-") + n, flag = pin ? "true" : "false";
  dev.pause(30 + rng() % 120);
  dev.say("1001", (pin ? "remember pinned " : "remember ") + n,
          {sp::call("note", "{\"op\":\"set\",\"key\":\"" + key + "\",\"value\":\"v" + n + "\",\"kind\":\"fact\",\"pin\":" + flag + "}")});
}

// One step that is not a change to the stores: a question, a write, a switch, a restart, a pause, a
// routine elsewhere.
void chatAct(Device& dev, std::mt19937& rng, Act a, const std::string& n) {
  switch (a) {
    case Act::Chat:
      dev.pause(20 + rng() % 200);
      dev.say("1001", "question " + n);
      break;
    case Act::WriteFile:
      dev.pause(30 + rng() % 120);
      dev.say("1001", "save file " + n, {sp::call("write_file", "{\"path\":\"notes/f" + n + ".md\",\"content\":\"x\"}")});
      break;
    case Act::Switch:   // the other chat becomes resident, answers, then this one comes back
      dev.pause(10 + rng() % 60);
      dev.say("2002", "telegram " + n);
      dev.pause(10 + rng() % 60);
      dev.say("1001", "back on the web " + n);
      break;
    case Act::Restart:
      dev.pause(5 + rng() % 60);
      dev.binding.reset();
      dev.say("1001", "after a restart " + n);
      break;
    case Act::Pause: {   // any length: seconds to hours
      static const uint32_t kGaps[] = {200, 280, 600, 1200, 2400, 3500, 3700, 7200, 4 * 3600};
      dev.pause(kGaps[rng() % 9]);
      dev.say("1001", "after a pause " + n);
      break;
    }
    default:   // RoutineElsewhere: a routine's small request in another chat
      dev.pause(60 + rng() % 600);
      dev.say("3003", "routine fire " + n);
      dev.pause(30);
      dev.say("1001", "after the routine " + n);
      break;
  }
}

std::string runGenerated(uint32_t seed, int steps, std::vector<Act>* only = nullptr,
                         const std::function<void(Device&)>& setup = nullptr, std::vector<Sent>* sent = nullptr) {
  Device dev;
  if (setup) setup(dev);
  std::mt19937 rng(seed);
  if (seed % 2) dev.fill(30);   // half the days with a full list: a create pushes a line out, a delete lets one in
  dev.say("1001", "hello");
  for (int i = 0; i < steps; ++i) {
    const Act a = only ? (*only)[i % only->size()] : (Act)(rng() % kActs);
    const std::string n = std::to_string(i);
    if (a == Act::PinnedNote || a == Act::UnpinnedNote) noteAct(dev, rng, a == Act::PinnedNote, n);
    else if (a >= Act::PhotoArrives) arrivalAct(dev, rng, a, n);
    else if (a >= Act::AppendFile) changeExisting(dev, rng, a, n);
    else chatAct(dev, rng, a, n);
  }
  if (sent) *sent = dev.sent;
  return ruleA(dev, "1001");
}

}  // namespace

void setUp() {}
void tearDown() {}

// ---- the checker bites ----------------------------------------------------------------
static void test_the_checker_catches_a_silent_rewrite_and_the_oracle_excuses_a_listed_one() {
  Device dev;
  dev.say("1001", "one");
  dev.pause(30);
  dev.say("1001", "two");
  TEST_ASSERT_EQUAL_STRING("", ruleA(dev, "1001").c_str());
  // The same two requests with one system byte changed in the second.
  Sent bad = dev.sent.back();
  const size_t at = bad.body.find("metric units");
  TEST_ASSERT_TRUE(at != std::string::npos);
  bad.body[at] = 'M';
  dev.sent.back() = bad;
  TEST_ASSERT_TRUE(ruleA(dev, "1001").find("system part") != std::string::npos);
  dev.sent.back().listed = 1;   // a listed event between them excuses it
  TEST_ASSERT_EQUAL_STRING("", ruleA(dev, "1001").c_str());
}

// ---- rule A, cause by cause (each is red on the tree before the lane where marked) -------
static void test_a_pinned_note_the_head_saves_keeps_the_prefix() {   // red before
  std::vector<Act> acts{Act::PinnedNote, Act::Chat, Act::PinnedNote, Act::Chat};
  TEST_ASSERT_EQUAL_STRING("", runGenerated(1, 4, &acts).c_str());
}
static void test_an_unpinned_note_keeps_the_prefix() {
  std::vector<Act> acts{Act::UnpinnedNote, Act::Chat};
  TEST_ASSERT_EQUAL_STRING("", runGenerated(2, 4, &acts).c_str());
}
static void test_a_file_it_writes_then_a_chat_switch_keeps_the_prefix() {   // red before
  std::vector<Act> acts{Act::WriteFile, Act::Switch};
  TEST_ASSERT_EQUAL_STRING("", runGenerated(3, 4, &acts).c_str());
}
static void test_a_file_it_writes_then_a_restart_keeps_the_prefix() {   // red before
  std::vector<Act> acts{Act::WriteFile, Act::Restart};
  TEST_ASSERT_EQUAL_STRING("", runGenerated(4, 4, &acts).c_str());
}
static void test_a_file_it_writes_then_a_pause_keeps_the_prefix() {   // red before
  std::vector<Act> acts{Act::WriteFile, Act::Pause};
  TEST_ASSERT_EQUAL_STRING("", runGenerated(5, 6, &acts).c_str());
}
static void test_a_routine_in_another_chat_keeps_the_prefix() {
  std::vector<Act> acts{Act::WriteFile, Act::RoutineElsewhere};
  TEST_ASSERT_EQUAL_STRING("", runGenerated(6, 4, &acts).c_str());
}

// ---- rule A over generated sequences ----------------------------------------------------
static void test_rule_a_holds_over_generated_days() {
  for (uint32_t seed = 100; seed < 130; ++seed) {
    const std::string why = runGenerated(seed, 14);
    char msg[256];
    std::snprintf(msg, sizeof msg, "seed %u: %s", (unsigned)seed, why.c_str());
    TEST_ASSERT_TRUE_MESSAGE(why.empty(), msg);
  }
}

// ---- counter-tests: each listed event does change the bytes ahead ----------------------
static void test_a_note_changed_from_outside_reaches_the_next_request() {
  Device dev;
  dev.say("1001", "one");
  dev.pause(30);
  dev.pinned["rule-web"] = "set on the web page";   // the owner, on the web page
  dev.say("1001", "two");
  TEST_ASSERT_TRUE(dev.sent.back().body.find("set on the web page") != std::string::npos);
  TEST_ASSERT_TRUE(systemOf(dev.sent[0].body) != systemOf(dev.sent.back().body));
}
static void test_a_file_from_outside_reaches_the_next_request() {
  Device dev;
  dev.say("1001", "one");
  dev.pause(30);
  dev.store.push_back(tx::RecentFile{"inbox/upload.csv", dev.now()});   // the web Files panel
  dev.say("1001", "two");
  TEST_ASSERT_EQUAL_STRING("", told(dev, "inbox/upload.csv").c_str());
  dev.pause(30);
  dev.say("1001", "three");   // told once, not in every turn
  TEST_ASSERT_EQUAL_STRING("", told(dev, "inbox/upload.csv").c_str());
}
static void test_a_note_saved_in_another_chat_reaches_this_one() {
  Device dev;
  dev.say("1001", "one");
  dev.say("2002", "remember", {sp::call("note", R"({"op":"set","key":"tg-pin","value":"from telegram","pin":true})")});
  dev.say("1001", "two");
  TEST_ASSERT_TRUE(dev.sent.back().body.find("from telegram") != std::string::npos);
}
static void test_a_new_tool_changes_the_prefix() {
  Device dev;
  dev.say("1001", "one");
  const auto* d = plain::toolDecl("list_files");
  dev.reg.add(d->name, d->description,
              [](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) { return nimbus::orch::ToolResult::ok("x"); },
              plain::declSchema(*d, false));
  dev.pause(30);
  dev.say("1001", "two");
  TEST_ASSERT_TRUE(stripMarks(dev.sent.back().body).compare(0, aheadOfClosed(dev.sent[0].body).size(),
                                                           aheadOfClosed(dev.sent[0].body)) != 0);
}
#ifdef E2_CACHE_TREE
static void test_an_expired_cache_brings_the_blocks_up_to_date() {
  Device dev;
  dev.say("1001", "one", {sp::call("note", R"({"op":"set","key":"own-pin","value":"saved by the head","pin":true})")});
  dev.pause(60);
  dev.say("1001", "two");
  TEST_ASSERT_TRUE_MESSAGE(systemOf(dev.sent.back().body).find("saved by the head") == std::string::npos,
                           "a warm turn re-rendered the head's own note");
  dev.pause(plain::kCacheLongS + plain::kCacheExpiryMarginS + 10);
  dev.say("1001", "three");
  TEST_ASSERT_TRUE(systemOf(dev.sent.back().body).find("saved by the head") != std::string::npos);
}
static void test_a_file_store_that_does_not_answer_is_not_an_empty_list() {
  Device dev;
  dev.say("1001", "one");
  TEST_ASSERT_TRUE(systemOf(dev.sent.back().body).find("journal/start.md") != std::string::npos);
  dev.storeDeaf = true;
  dev.pause(30);
  dev.say("1001", "two", {sp::call("write_file", R"({"path":"notes/x.md","content":"x"})")});
  dev.pause(30);
  dev.say("1001", "three");
  TEST_ASSERT_TRUE(systemOf(dev.sent.back().body).find("journal/start.md") != std::string::npos);
  TEST_ASSERT_EQUAL_STRING("", ruleA(dev, "1001").c_str());
}
static void test_clear_starts_a_new_record() {
  Device dev;
  dev.say("1001", "one", {sp::call("note", R"({"op":"set","key":"own-pin","value":"saved by the head","pin":true})")});
  dev.say("1001_c1", "after clear");   // /clear's new conversation key
  TEST_ASSERT_TRUE(systemOf(dev.sent.back().body).find("saved by the head") != std::string::npos);
}
static void test_the_decision_names_every_listed_event() {
  plain::FrozenPrefix f;
  plain::PrefixNow n;
  n.blocks.core = "core";
  n.blocks.notes = "notes";
  n.digestText = "d";
  n.files = "a.md";
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::First, (int)plain::decidePrefix(f, n));
  plain::renderPrefix(f, n);
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::None, (int)plain::decidePrefix(f, n));
  plain::PrefixNow m = n;
  m.manifestHash = 9;
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::Connector, (int)plain::decidePrefix(f, m));
  m = n, m.blocks.core = "core2";
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::Connector, (int)plain::decidePrefix(f, m));
  m = n, m.digestText = "d2";
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::Compaction, (int)plain::decidePrefix(f, m));
  m = n, m.stub = 7;
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::Compaction, (int)plain::decidePrefix(f, m));
  m = n, m.dropped = 7;
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::Compaction, (int)plain::decidePrefix(f, m));
  m = n, m.blocks.notes = "notes2";
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::Notes, (int)plain::decidePrefix(f, m));
  m = n, m.files = "b.md";
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::Files, (int)plain::decidePrefix(f, m));
  // The head's own note was seen at its turn's close: no render while warm, one once expired.
  plain::FrozenPrefix own = f;
  own.seenNotes = "notes2";
  m = n, m.blocks.notes = "notes2", m.now = 10000, m.lastReqAt = 10000 - 600, m.lifetimeS = plain::kCacheLongS;
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::None, (int)plain::decidePrefix(own, m));
  m.lastReqAt = 10000 - plain::kCacheLongS - plain::kCacheExpiryMarginS - 1;
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::Expired, (int)plain::decidePrefix(own, m));
  m.lastReqAt = 0;   // no last request known: never taken as expired
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::None, (int)plain::decidePrefix(own, m));
}

// ---- the cache points ------------------------------------------------------------------
static void test_the_stable_points_keep_an_hour_and_the_moving_one_five_minutes() {
  Device dev;
  dev.say("1001", "one");
  dev.say("1001", "two", {sp::call("note", R"({"op":"set","key":"k","value":"v","pin":false})")});
  for (const Sent& s : dev.sent) {
    TEST_ASSERT_TRUE(countOf(s.body, ",\"cache_control\":") <= 4);
    // Longer lifetimes first in request order: no 1-hour mark after a 5-minute one.
    const size_t lastLong = s.body.rfind(kMarkLong), firstShort = s.body.find(kMark);
    TEST_ASSERT_TRUE(firstShort != std::string::npos);
    TEST_ASSERT_TRUE(lastLong == std::string::npos || lastLong < firstShort);
    TEST_ASSERT_EQUAL(1, (int)countOf(s.body, kMark));   // the moving last block only
  }
  TEST_ASSERT_EQUAL(3, (int)countOf(dev.sent.back().body, kMarkLong));   // notes, system end, the previous turn
}

// ---- the record --------------------------------------------------------------------------
static void test_a_torn_record_is_rendered_afresh_and_replaced() {
  Device dev;
  dev.say("1001", "one");
  const std::string path = "/mem/tx/1001/prefix.txt";
  TEST_ASSERT_TRUE(dev.card.files.count(path) == 1);
  dev.card.files[path].resize(dev.card.files[path].size() / 2);   // a cut write
  dev.binding.reset();
  dev.say("1001", "two");
  plain::FrozenPrefix f;
  TEST_ASSERT_TRUE(plain::decodePrefix(dev.card.files[path], f).ok());
}
static void test_an_unreadable_card_is_never_absent() {
  plain::FrozenPrefix f;
  f.valid = true;
  f.blocks.core = "core";
  Card card;
  tx::CardTxFiles files(card);
  card.dirs.insert("/mem");
  card.dirs.insert("/mem/tx");
  card.dirs.insert("/mem/tx/1001");
  TEST_ASSERT_TRUE(plain::savePrefix(files, "1001", f).ok());
  card.deaf = true;
  plain::FrozenPrefix back;
  TEST_ASSERT_EQUAL((int)tx::Err::Io, (int)plain::loadPrefix(files, "1001", back).err);
  card.deaf = false;
  TEST_ASSERT_TRUE(plain::loadPrefix(files, "1001", back).ok());
  TEST_ASSERT_EQUAL_STRING("core", back.blocks.core.c_str());
  card.files.erase("/mem/tx/1001/prefix.txt");
  TEST_ASSERT_EQUAL((int)tx::Err::NotFound, (int)plain::loadPrefix(files, "1001", back).err);
}
static void test_the_record_round_trips_any_bytes() {
  plain::FrozenPrefix f;
  f.valid = true;
  f.blocks.core = "core\nwith lines\n";
  f.blocks.notes = std::string("notes \x01 z 1\n", 13);
  f.blocks.digests = "";
  f.manifestHash = 0xFFFFFFFFu;
  f.digestText = "seen-notes 3\nabc\n";   // a field's own header inside a value
  f.seenNotes = "n";
  f.seenFiles = "f";
  f.stub = 12;
  f.dropped = 34;
  std::string text;
  TEST_ASSERT_TRUE(plain::encodePrefix(f, text).ok());
  plain::FrozenPrefix back;
  TEST_ASSERT_TRUE(plain::decodePrefix(text, back).ok());
  TEST_ASSERT_TRUE(back.blocks.core == f.blocks.core && back.blocks.notes == f.blocks.notes && back.digestText == f.digestText);
  TEST_ASSERT_EQUAL(0xFFFFFFFFu, back.manifestHash);
  TEST_ASSERT_EQUAL(34, (int)back.dropped);
  text[text.size() / 2] ^= 1;
  TEST_ASSERT_EQUAL((int)tx::Err::Torn, (int)plain::decodePrefix(text, back).err);
}

#endif


// Lane E2-CMP: a compaction renders the frozen system blocks afresh exactly once (the summary is new in them),
// and from the next turn on the requests are byte-stable again ahead of their closed turns (rule A).
static void test_a_compaction_renders_the_blocks_afresh_once_then_they_hold() {
  Device dev;
  for (int i = 0; i < 9; ++i) {
    dev.pause(30);
    dev.say("1001", "message " + std::to_string(i) + " about the garden");
  }
  const std::string before = systemOf(dev.sent.back().body);
  dev.model.push(sp::say("+F The person writes about the garden."));
  TEST_ASSERT_TRUE(dev.binding->compactNow().ok());
  const size_t first = dev.sent.size();
  for (int i = 0; i < 3; ++i) {
    dev.pause(30);
    dev.say("1001", "after the summary " + std::to_string(i));
  }
  TEST_ASSERT_EQUAL(first + 3, dev.sent.size());
  const std::string after = systemOf(dev.sent[first].body);
  TEST_ASSERT_TRUE_MESSAGE(after != before, "the compaction rendered the blocks afresh");
  TEST_ASSERT_TRUE(after.find("The person writes about the garden.") != std::string::npos);
  for (size_t i = first + 1; i < dev.sent.size(); ++i) {
    TEST_ASSERT_EQUAL_STRING_MESSAGE(after.c_str(), systemOf(dev.sent[i].body).c_str(), "rendered again after the compaction");
    const std::string ahead = aheadOfClosed(dev.sent[i - 1].body);
    TEST_ASSERT_TRUE_MESSAGE(stripMarks(dev.sent[i].body).compare(0, ahead.size(), ahead) == 0,
                             "the bytes ahead of the closed turns changed after the compaction");
  }
}
// ---- lane E2-FIX6: what may be taken as the turn's own (red on a4f9c0621) ------------------
// C2/C5: an edit on the web page while a turn with calls runs is never the head's own.
static void test_an_outside_note_added_during_a_tool_turn_reaches_the_next_request() {
  Device dev;
  dev.say("1001", "one");
  dev.during = [&dev] { dev.pinned["rule-web"] = "added on the web page meanwhile"; };
  dev.say("1001", "save a file", {sp::call("write_file", R"({"path":"notes/a.md","content":"x"})")});
  dev.during = nullptr;
  dev.pause(30);
  dev.say("1001", "next");
  TEST_ASSERT_TRUE(systemOf(dev.sent.back().body).find("added on the web page meanwhile") != std::string::npos);
}
static void test_an_outside_rule_removed_during_a_tool_turn_leaves_the_next_request() {
  Device dev;
  dev.say("1001", "one");
  TEST_ASSERT_TRUE(systemOf(dev.sent.back().body).find("metric units") != std::string::npos);
  dev.during = [&dev] { dev.pinned.erase("rule-units"); };
  dev.say("1001", "remember", {sp::call("note", R"({"op":"set","key":"k1","value":"v1","pin":true})")});
  dev.during = nullptr;
  dev.pause(30);
  dev.say("1001", "next");
  TEST_ASSERT_TRUE(systemOf(dev.sent.back().body).find("metric units") == std::string::npos);
}
static void test_an_outside_file_during_a_tool_turn_reaches_the_next_request() {
  Device dev;
  dev.say("1001", "one");
  dev.during = [&dev] { dev.store.push_back(tx::RecentFile{"inbox/upload.csv", dev.now()}); };
  dev.say("1001", "save", {sp::call("write_file", R"({"path":"notes/b.md","content":"x"})")});
  dev.during = nullptr;
  dev.pause(30);
  dev.say("1001", "next");
  TEST_ASSERT_EQUAL_STRING("", told(dev, "inbox/upload.csv").c_str());
}
// The reviewer's case: a read in the turn shows the outside line; a read is never the head's own.
static void test_an_outside_note_a_read_shows_is_still_not_the_heads_own() {
  Device dev;
  dev.say("1001", "one");
  dev.during = [&dev] { dev.pinned["rule-web"] = "added meanwhile"; };
  dev.say("1001", "read it", {sp::call("read_file", R"({"path":"notes/a.md"})")});
  dev.during = nullptr;
  dev.pause(30);
  dev.say("1001", "next");
  TEST_ASSERT_TRUE(systemOf(dev.sent.back().body).find("added meanwhile") != std::string::npos);
}
// C6: a note the head removes or edits does not stay in the system part as in force.
static void test_a_note_the_head_removes_leaves_the_next_request() {
  Device dev;
  dev.say("1001", "one");
  dev.say("1001", "forget the units rule", {sp::call("note", R"({"op":"remove","key":"rule-units"})")});
  dev.pause(30);
  dev.say("1001", "next");
  TEST_ASSERT_TRUE(systemOf(dev.sent.back().body).find("metric units") == std::string::npos);
}
static void test_a_note_the_head_edits_shows_only_its_new_value() {
  Device dev;
  dev.say("1001", "one");
  dev.say("1001", "change it", {sp::call("note", R"({"op":"set","key":"rule-units","value":"imperial units","pin":true})")});
  dev.pause(30);
  dev.say("1001", "next");
  const std::string sys = systemOf(dev.sent.back().body);
  TEST_ASSERT_TRUE(sys.find("metric units") == std::string::npos);
  TEST_ASSERT_TRUE(sys.find("imperial units") != std::string::npos);
}
// C1/C7: a note saved in a turn whose items the card refused, then a restart: the note shows.
static void test_a_note_saved_while_the_card_refused_the_turn_shows_after_a_restart() {
  Device dev;
  dev.say("1001", "one");
  dev.tolerateFaults = true;
  dev.during = [&dev] { dev.card.refuseAppends = true; };   // the call is stored, its result and the rest are not
  dev.say("1001", "remember", {sp::call("note", R"({"op":"set","key":"k-unstored","value":"kept in notes","pin":true})")});
  dev.during = nullptr;
  dev.card.refuseAppends = false;
  TEST_ASSERT_TRUE_MESSAGE(dev.pinned.count("k-unstored") == 1, "the note call did not run");
  dev.binding.reset();   // a restart: the RAM-only items are gone
  dev.pause(30);
  dev.say("1001", "next");
  TEST_ASSERT_TRUE(systemOf(dev.sent.back().body).find("kept in notes") != std::string::npos);
}
// The cache benefit stays: a note the head adds and a file it writes do not rewrite the prefix.
static void test_own_additions_still_keep_the_prefix() {
  std::vector<Act> acts{Act::PinnedNote, Act::WriteFile, Act::Chat, Act::Switch, Act::Restart};
  TEST_ASSERT_EQUAL_STRING("", runGenerated(9, 10, &acts).c_str());
}
// C3: a replace cut after the old record left: the temporary copy is read, not taken as absent.
static void test_a_record_left_only_as_its_temporary_copy_is_read() {
  plain::FrozenPrefix f;
  f.valid = true;
  f.blocks.core = "core";
  Card card;
  tx::CardTxFiles files(card);
  for (const char* d : {"/mem", "/mem/tx", "/mem/tx/1001"}) card.dirs.insert(d);
  TEST_ASSERT_TRUE(plain::savePrefix(files, "1001", f).ok());
  card.files["/mem/tx/1001/prefix.txt.tmp"] = card.files["/mem/tx/1001/prefix.txt"];
  card.files.erase("/mem/tx/1001/prefix.txt");
  plain::FrozenPrefix back;
  TEST_ASSERT_TRUE(plain::loadPrefix(files, "1001", back).ok());
  TEST_ASSERT_EQUAL_STRING("core", back.blocks.core.c_str());
  card.files["/mem/tx/1001/prefix.txt.tmp"].resize(10);   // a torn temporary copy: absent
  TEST_ASSERT_EQUAL((int)tx::Err::NotFound, (int)plain::loadPrefix(files, "1001", back).err);
}
// ---- lane E2-FIX8: a change to existing files by the turn's own successful calls (red on 970a707e9) ----
// One turn whose only call is `tool` on `path`, between two plain turns; `full`: the store holds more
// files than the list's 600 B shows. `during` runs inside the call (an outside change meanwhile); `tell`: the file the
// next request must tell of (lane E2-CCH2).
struct Tell {
  const char* path = nullptr;
  bool gone = false;   // deleted from outside: the list is made anew without it, and nothing is told
};
std::string kept(const Device& dev, const Tell& tell) {
  if (!tell.gone) return tell.path ? told(dev, tell.path) : ruleA(dev, "1001");
  const std::string& body = dev.sent.back().body;
  const bool anew = ruleA(dev, "1001").find("system part") != std::string::npos && systemOf(body).find(tell.path) == std::string::npos;
  return anew && body.find(plain::texts::device_notes::kFilesNew) == std::string::npos ? std::string() : "the list was not made anew";
}
std::string ownChange(const char* tool, const std::string& path, bool full, std::function<void(Device&)> during = nullptr,
                      bool fail = false, const Tell& tell = Tell()) {
  Device dev;
  if (full) dev.fill(30);
  dev.say("1001", "one");
  dev.pause(90);
  if (during) dev.during = [&dev, during] { during(dev); };
  dev.failFiles = fail;
  dev.say("1001", std::string("please ") + tool, {sp::call(tool, fileArgs(tool, path))});
  dev.during = nullptr;
  dev.failFiles = false;
  dev.pause(90);
  dev.say("1001", "next");
  return kept(dev, tell);
}
struct OwnCase {
  const char* tool;
  const char* path;
  const char* what;
};
const OwnCase kOwnCases[] = {
    {"write_file", "notes/new.md", "create"},        {"append_file", "log/daily.md", "append"},
    {"edit_file", "lists/shopping.md", "edit"},      {"write_file", "journal/start.md", "overwrite"},
    {"delete_file", "journal/start.md", "delete"},   {"append_file", "journal/start.md", "append to the last listed of the three"},
};
static void test_create_append_edit_overwrite_delete_by_the_heads_own_call_keep_the_prefix() {
  std::string broken;   // every case that rewrote, named
  for (bool full : {false, true})
    for (const OwnCase& c : kOwnCases) {
      const std::string why = ownChange(c.tool, c.path, full);
      if (!why.empty()) broken += std::string(" [") + c.what + (full ? ", full list" : "") + "]";
    }
  TEST_ASSERT_EQUAL_STRING("", broken.c_str());
}
// Several own changes in one turn, and own appends over several turns in a row (the bench's photo case).
static void test_own_appends_turn_after_turn_keep_the_prefix() {
  Device dev;
  dev.fill(30);
  dev.say("1001", "one");
  for (int i = 0; i < 4; ++i) {
    dev.pause(70);
    dev.say("1001", "photo " + std::to_string(i),
            {sp::call("append_file", fileArgs("append_file", "log/daily.md")),
             sp::call("edit_file", fileArgs("edit_file", "lists/shopping.md"))});
  }
  dev.pause(70);
  dev.say("1001", "next");
  TEST_ASSERT_EQUAL_STRING("", ruleA(dev, "1001").c_str());
  std::vector<Act> acts{Act::AppendFile, Act::Chat, Act::DeleteFile, Act::EditFile, Act::OverwriteFile, Act::Restart};
  TEST_ASSERT_EQUAL_STRING("", runGenerated(11, 12, &acts).c_str());
}
// Counter-tests: the same changes made from outside, by a failed call, or to a path the turn did not name are not the
// turn's own: the next message's turn tells of them in one device note, and the prefix stands (lane E2-CCH2; before it
// the list was rendered anew and the provider wrote the whole conversation).
static void test_a_file_changed_from_outside_is_told() {
  // between turns: the web page appends to a listed file
  {
    Device dev;
    dev.say("1001", "one");
    dev.pause(90);
    dev.touch("log/daily.md");
    dev.say("1001", "two");
    TEST_ASSERT_EQUAL_STRING("", told(dev, "log/daily.md").c_str());
  }
  // during a turn whose own call appended to another file
  const Tell shopping{"lists/shopping.md"};
  TEST_ASSERT_EQUAL_STRING("", ownChange("append_file", "log/daily.md", false, [](Device& d) { d.touch("lists/shopping.md"); }, false, shopping).c_str());
  // during a turn whose own call deleted a file: an outside delete of another listed file
  const Tell noShopping{"lists/shopping.md", true};
  TEST_ASSERT_EQUAL_STRING("", ownChange("delete_file", "journal/start.md", false, [](Device& d) { d.drop("lists/shopping.md"); }, false, noShopping).c_str());
  // a full list: the head deletes a file while a file below the list's size is written from outside: the deleted one
  // still stands in the list, so it is made anew
  TEST_ASSERT_TRUE(ownChange("delete_file", "journal/start.md", true, [](Device& d) { d.touch("archive/old-25.md"); })
                       .find("system part") != std::string::npos);
  // a full list: the head deletes a file while the oldest file, below the list's size, is deleted from
  // outside: no listed line changes but the one the delete lets in, so nothing is hidden and nothing is told
  TEST_ASSERT_EQUAL_STRING("", ownChange("delete_file", "journal/start.md", true, [](Device& d) { d.drop("archive/old-29.md"); }).c_str());
}
static void test_a_failed_file_call_is_not_the_turns_own() {
  // the call failed; the same path changed meanwhile from outside
  const Tell daily{"log/daily.md"}, noStart{"journal/start.md", true};
  TEST_ASSERT_EQUAL_STRING("", ownChange("append_file", "log/daily.md", false, [](Device& d) { d.touch("log/daily.md"); }, true, daily).c_str());
  TEST_ASSERT_EQUAL_STRING("", ownChange("delete_file", "journal/start.md", false, [](Device& d) { d.drop("journal/start.md"); }, true, noStart).c_str());
  // a failed call that changed nothing leaves nothing to tell
  TEST_ASSERT_EQUAL_STRING("", ownChange("append_file", "log/daily.md", false, nullptr, true).c_str());
}
// More changes than one note should say, and a cache that is gone anyway: the list is made anew and nothing is told.
static void test_cch2_many_changes_or_a_cold_cache_render_the_list() {
  for (const bool cold : {false, true}) {
    Device dev;
    dev.cacheMin = 5;
    dev.say("1001", "one");
    dev.pause(cold ? expiredAfterS(5) + 1 : 30);
    for (int i = 0; i < (cold ? 1 : 14); ++i) dev.touch("uploads/a-rather-long-name-for-one-file-" + std::to_string(i) + ".csv");
    dev.say("1001", "two");
    const std::string& body = dev.sent.back().body;
    TEST_ASSERT_TRUE_MESSAGE(systemOf(body).find("uploads/a-rather-long-name-for-one-file-") != std::string::npos, cold ? "cold" : "many");
    TEST_ASSERT_TRUE(body.find(plain::texts::device_notes::kFilesNew) == std::string::npos);
  }
}
// The outside write falls into a turn that goes on for a while and changes no file itself: the next message's turn is told,
// also when it is the first file of all (nothing in the list to stand above).
static void test_cch2_a_file_written_in_the_middle_of_a_turn_is_told() {
  for (const bool first : {false, true}) {
    Device dev;
    if (first) dev.store.clear();
    dev.say("1001", "one");
    dev.during = [&dev] {
      dev.touch("inbox/upload.csv");
      dev.pause(20);   // the turn's next request leaves later than the write
    };
    dev.say("1001", "look", {sp::call("read_file", R"({"path":"notes/a.md"})")});
    dev.during = nullptr;
    dev.pause(30);
    dev.say("1001", "next");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", told(dev, "inbox/upload.csv").c_str(), first ? "the first file" : "one more file");
  }
}
// The same in a turn that is composed again (its head fails over): the list is made anew there, a note is for a turn's open.
static void test_cch2_a_turn_composed_again_shows_the_new_list() {
  Device dev;
  dev.routed = true;   // the router fails, the owner's own key answers
  dev.fallbacks = {{"anthropic", "claude-haiku-5-5"}};
  dev.say("1001", "one");
  dev.during = [&dev] { dev.touch("inbox/upload.csv"); };
  dev.model.push(sp::call("read_file", R"({"path":"notes/a.md"})"));
  for (int i = 0; i < 3; ++i) dev.model.push(sp::httpError(500, ""));
  dev.say("1001", "look");
  dev.during = nullptr;
  const std::string& body = dev.sent.back().body;
  TEST_ASSERT_TRUE(systemOf(body).find("inbox/upload.csv") != std::string::npos);
  TEST_ASSERT_TRUE(body.find(plain::texts::device_notes::kFilesNew) == std::string::npos);
}
// The note leaves the request (its turn is compacted or dropped): the list stands in the system part again, up to date.
static void test_cch2_the_note_and_the_list_never_both_miss_a_file() {
  plain::FrozenPrefix f;
  plain::PrefixNow n;
  n.files = "a.md";
  plain::renderPrefix(f, n);
  f.seenFiles = "b.md\na.md";   // told in the turn whose first item is 40
  f.ownFrom = 40;
  n.files = "b.md\na.md";
  n.omitted = 39;
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::None, (int)plain::decidePrefix(f, n));
  n.omitted = 40;
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::Compaction, (int)plain::decidePrefix(f, n));
}
// The note's words from the two lists: what is new or changed beside the turn's own paths; false when only a new list says it.
static void test_cch2_the_files_note() {
  using L = plain::ListedFile;
  const std::vector<L> store{{"b (Tue 17 Nov 2026 13:02)", "b", 50}, {"a", "a", 0}, {"old", "old", 10}};
  std::string fresh = "left over";
  const auto note = [&](const char* seen, const char* now, const std::vector<std::string>& own = {}, uint64_t since = 0) {
    return plain::outsideFiles(seen, now, store, own, since, fresh);
  };
  const std::string head = plain::texts::device_notes::kFilesNew;
  TEST_ASSERT_TRUE(note("a", "b (Tue 17 Nov 2026 13:02)\na"));
  TEST_ASSERT_EQUAL_STRING((head + "b (Tue 17 Nov 2026 13:02)").c_str(), fresh.c_str());
  TEST_ASSERT_TRUE(note("", "b (Tue 17 Nov 2026 13:02)\na\nold"));
  TEST_ASSERT_EQUAL_STRING((head + "old, a, b (Tue 17 Nov 2026 13:02)").c_str(), fresh.c_str());   // the oldest first
  TEST_ASSERT_TRUE(note("a", "b (Tue 17 Nov 2026 13:02)\na", {"b"}));   // its own
  TEST_ASSERT_EQUAL_STRING("", fresh.c_str());
  TEST_ASSERT_TRUE(note("b (Mon 16 Nov 2026 13:02)\na\nold", "b (Tue 17 Nov 2026 13:02)\na"));   // written again; one pushed out
  TEST_ASSERT_EQUAL_STRING((head + "b (Tue 17 Nov 2026 13:02)").c_str(), fresh.c_str());
  TEST_ASSERT_TRUE(note("a", "a\nold", {}, 40));   // let in again by the turn's own calls: older than the turn
  TEST_ASSERT_EQUAL_STRING("", fresh.c_str());
  TEST_ASSERT_TRUE(note("a", "old\na", {}, 40));   // older too, but above one that was there: not by the list's size
  TEST_ASSERT_FALSE(fresh.empty());
  TEST_ASSERT_TRUE(note("a", "b (Tue 17 Nov 2026 13:02)\na", {}, 50));   // written in the turn's first second
  TEST_ASSERT_FALSE(fresh.empty());
  TEST_ASSERT_FALSE(note("a\nx (Tue 7 Nov 2026 09:00)", "a"));      // deleted there
  TEST_ASSERT_TRUE(note("a\nx (Tue 7 Nov 2026 09:00)", "a", {"x"}));   // deleted by the turn
  TEST_ASSERT_FALSE(note("a", "nobody knows this line\na"));   // the store cannot account for it
}
// ---- lane E2-FIX10: files the device stored for the message that opens the turn (red on 6ac66b2b0) ----
// One message carrying `paths` (stored before its turn opens) between two plain turns; `full`: the
// list is past its 600 B. `before` runs just before that message arrives (an outside change meanwhile).
std::string arrivalTurn(const std::vector<std::string>& paths, bool full, std::function<void(Device&)> before = nullptr,
                        const Tell& tell = Tell()) {
  Device dev;
  if (full) dev.fill(30);
  dev.say("1001", "one");
  dev.pause(90);
  if (before) before(dev);
  dev.arrive(paths);
  dev.say("1001", "[image 1/1] (attached: the photo itself is in this message)");
  dev.pause(90);
  dev.say("1001", "next");
  return kept(dev, tell);
}
static void test_a_photo_an_album_or_a_document_that_opens_the_turn_keeps_the_prefix() {
  const std::vector<std::vector<std::string>> cases{
      {"chat-1001/photo-501.jpg"},
      {"chat-1001/photo-502.jpg", "chat-1001/photo-503.jpg", "chat-1001/photo-504.jpg"},
      {"inbox/505-quote.pdf"},
      {"inbox/506.txt"}};   // a long paste kept in the inbox
  std::string broken;
  for (bool full : {false, true})
    for (const auto& c : cases)
      if (!arrivalTurn(c, full).empty()) broken += " [" + c.front() + (full ? ", full list" : "") + "]";
  TEST_ASSERT_EQUAL_STRING("", broken.c_str());
  std::vector<Act> acts{Act::PhotoArrives, Act::Chat, Act::DocumentArrives, Act::PhotoArrives, Act::Restart, Act::AppendFile};
  TEST_ASSERT_EQUAL_STRING("", runGenerated(13, 12, &acts).c_str());
}
// Counter-tests: every outside change beside the photo is told, once, and the photo itself is not.
static void test_outside_files_beside_an_arriving_photo_are_told() {
  const std::vector<std::string> photo{"chat-1001/photo-601.jpg"};
  struct Case {
    bool full;
    std::function<void(Device&)> before;
    Tell tell;
  };
  const Case cases[] = {
      {false, [](Device& d) { d.touch("uploads/plan.pdf"); }, {"uploads/plan.pdf"}},   // the web Files panel between turns
      // another chat's photo or document, stored for that chat's message
      {false, [](Device& d) { d.arrive({"chat-2002/photo-9.jpg"}, false); }, {"chat-2002/photo-9.jpg"}},
      {false, [](Device& d) { d.arrive({"inbox/9-x.pdf"}, false); }, {"inbox/9-x.pdf"}},
      // a file a routine wrote, a file another task changed or deleted
      {false, [](Device& d) { d.touch("routines/report.md"); }, {"routines/report.md"}},
      {false, [](Device& d) { d.touch("log/daily.md"); }, {"log/daily.md"}},
      {false, [](Device& d) { d.drop("lists/shopping.md"); }, {"lists/shopping.md", true}},
      // the same with a full list: an outside write, and an outside delete of a listed file
      {true, [](Device& d) { d.touch("archive/old-27.md"); }, {"archive/old-27.md"}},
      {true, [](Device& d) { d.drop("archive/old-0.md"); }, {"archive/old-0.md", true}},
      // a stored path whose store did not happen (named, but not in the store) beside an outside file
      {false, [](Device& d) { d.touch("uploads/other.pdf"), d.arriving.push_back("chat-1001/photo-never.jpg"); }, {"uploads/other.pdf"}}};
  for (const Case& c : cases) TEST_ASSERT_EQUAL_STRING_MESSAGE("", arrivalTurn(photo, c.full, c.before, c.tell).c_str(), c.tell.path);
  TEST_ASSERT_TRUE(arrivalTurn(photo, false, nullptr, {"chat-1001/photo-601.jpg"}).find("told 0 times") != std::string::npos);
  // a message with stored paths whose own item the card refused: nothing moves; after a restart the
  // photo's line shows
  {
    Device dev;
    dev.say("1001", "one");
    dev.pause(90);
    dev.tolerateFaults = true;
    dev.card.refuseAppends = true;
    dev.arrive({"chat-1001/photo-701.jpg"});
    dev.say("1001", "[image 1/1]");
    dev.card.refuseAppends = false;
    dev.binding.reset();
    dev.pause(90);
    dev.say("1001", "next");
    TEST_ASSERT_TRUE(systemOf(dev.sent.back().body).find("chat-1001/photo-701.jpg") != std::string::npos);
  }
  // the message is stored but a later item of its turn is refused: the open's move is undone, so the next
  // turn (no restart) tells of the photo
  {
    Device dev;
    dev.say("1001", "one");
    dev.pause(90);
    dev.tolerateFaults = true;
    dev.arrive({"chat-1001/photo-702.jpg"});
    dev.during = [&dev] { dev.card.refuseAppends = true; };
    dev.say("1001", "[image 1/1] look", {sp::call("read_file", R"({"path":"notes/a.md"})")});   // changes no file
    dev.during = nullptr;
    dev.card.refuseAppends = false;
    dev.pause(90);
    dev.say("1001", "next");
    TEST_ASSERT_EQUAL_STRING("", told(dev, "chat-1001/photo-702.jpg").c_str());
  }
  // paths passed with a turn that is not the person's message (a routine's or a notice's) count for nothing:
  // the device passes them only with the message that carries them (turnStoredPaths), and the engine takes
  // them only from a stored person's item.
}
// ---- lane E2-INT630 (I3): the files a helper's end saves are its report's own -------------------
// A helper of this chat ended and its report was saved before the report turn opens. Red before: the new line in the file list
// made the provider write the whole conversation again, once for each wave of helpers.
static void test_a_helpers_saved_report_keeps_the_prefix() {
  for (const bool full : {false, true})
    for (const bool person : {false, true}) {   // a person's message comes between the save and the report turn
      Device dev;
      if (full) dev.fill(30);
      dev.say("1001", "look it up");
      dev.pause(60);
      dev.helperEnds("job0001", {"agents/job0001-look.md", "agents/trip plan.pdf"});
      dev.helperEnds("job0002", {"agents/job0002-look.md"});
      if (person) dev.say("1001", "are they done?");
      dev.pause(60);
      dev.report("1001");
      dev.pause(60);
      dev.say("1001", "next");
      TEST_ASSERT_EQUAL_STRING_MESSAGE("", ruleA(dev, "1001").c_str(), person ? "a message between" : "the report turn");
    }
}
// Counter-tests: a file no result of this chat names is told; one whose report's note the card refused stands in the list.
static void test_a_file_beside_a_helpers_report_is_told() {
  for (const char* other : {"agents/job0009-other-chat.md", "agents/job0001-look.md.bak", "uploads/plan.pdf"}) {
    Device dev;
    dev.say("1001", "look it up");
    dev.pause(60);
    dev.helperEnds("job0001", {"agents/job0001-look.md"});
    dev.touch(other);
    dev.report("1001");
    TEST_ASSERT_EQUAL_STRING("", told(dev, other).c_str());
    TEST_ASSERT_TRUE(told(dev, "agents/job0001-look.md").find("told 0 times") != std::string::npos);   // the report names it
  }
  Device dev;
  dev.say("1001", "look it up");
  dev.pause(60);
  dev.tolerateFaults = true;
  dev.card.refuseAppends = true;
  dev.helperEnds("job0001", {"agents/job0001-look.md"});
  dev.report("1001");
  dev.card.refuseAppends = false;
  dev.binding.reset();
  dev.pause(60);
  dev.say("1001", "next");
  TEST_ASSERT_TRUE(systemOf(dev.sent.back().body).find("agents/job0001-look.md") != std::string::npos);
}
// ---- lane E2-CCH2: every kind of turn in one chat sends the bytes the provider already holds ----
// The provider reads its cache by the whole request ahead of the new part (model, effort, tools, system text, then the
// messages in order), so whole bodies are compared here, field by field, over the kinds of turn that run in a chat.
namespace {
using Class = nimbus::orch::TurnClass;
struct Kind {
  const char* name;
  Class cls;
};
const Kind kKinds[] = {{"a helper's report", Class::SubagentReport}, {"a wake-up", Class::Wakeup}, {"a reminder", Class::Reminder}};

std::string json(ArduinoJson::JsonVariantConst v) {
  std::string out;
  serializeJson(v, out);
  return out;
}
// The fields two requests of a chat differ in ("" when they agree), the messages left out; a list's entries by number.
// What a request may cost (max_tokens) moves with the room left and is no part of what the provider keeps.
std::string changedFields(const std::string& a, const std::string& b) {
  ArduinoJson::JsonDocument x, y;
  TEST_ASSERT_TRUE(!deserializeJson(x, stripMarks(a)) && !deserializeJson(y, stripMarks(b)));
  std::set<std::string> keys;
  for (ArduinoJson::JsonPair kv : x.as<ArduinoJson::JsonObject>()) keys.insert(kv.key().c_str());
  for (ArduinoJson::JsonPair kv : y.as<ArduinoJson::JsonObject>()) keys.insert(kv.key().c_str());
  std::string out;
  for (const std::string& k : keys) {
    if (k == "max_tokens" || k == "max_output_tokens" || k == "messages" || k == "input" || json(x[k]) == json(y[k])) continue;
    out += (out.empty() ? "" : " ") + k;
    if (k != "system") continue;
    for (size_t i = 0; i < std::max(x[k].size(), y[k].size()); ++i)
      if (json(x[k][i]) != json(y[k][i])) out += "[" + std::to_string(i) + "]";
  }
  return out;
}
// What changed over `chat`'s requests from `first` on, one entry a pair that differs.
std::string changes(const Device& dev, size_t first) {
  std::string out;
  for (size_t i = first + 1; i < dev.sent.size(); ++i) {
    const std::string c = changedFields(dev.sent[i - 1].body, dev.sent[i].body);
    if (!c.empty()) out += (out.empty() ? "" : "; ") + std::string("request ") + std::to_string(i - first + 1) + ": " + c;
  }
  return out;
}
}  // namespace

// The owner writes, a turn nobody writes runs, the owner writes again, all within the cache's life.
static void test_cch2_every_kind_of_turn_keeps_the_whole_prefix() {
  std::string red;
  for (const bool openai : {false, true})
    for (const Kind& k : kKinds) {
      Device dev;
      dev.openai = openai;
      dev.rules();
      dev.say("1001", "one");
      dev.pause(30);
      dev.say("1001", "two");
      dev.pause(30);
      dev.unattended("1001", k.cls, k.name);
      dev.pause(30);
      dev.say("1001", "three");
      const std::string c = changes(dev, 0);
      if (!c.empty()) red += std::string("\n  ") + (openai ? "openai, " : "anthropic, ") + k.name + ": " + c;
    }
  TEST_ASSERT_EQUAL_STRING("", red.c_str());
}
// The same with the owner's open questions standing: they ride with the notes, on his turns only.
static void test_cch2_open_questions_stay_in_a_turn_nobody_writes() {
  Device dev;
  dev.rules();
  dev.openQ = "- which day suits the trip?";
  dev.say("1001", "one");
  dev.pause(30);
  dev.unattended("1001", Class::SubagentReport, "a helper's report");
  dev.pause(30);
  dev.say("1001", "two");
  TEST_ASSERT_EQUAL_STRING("", changes(dev, 0).c_str());
}
// Lane E2-CON1: a connector whose server is down is left out and named at the end of the last tool's description, ahead of all the
// provider keeps. That stands in every turn of the owner's chat, whatever the turn's own request may carry, so a report, a wake-up
// or a reminder between two messages changes nothing. Beside it a healthy one: a report carries none (E2-CCH2's limit), a wake-up
// does, and his next message finds what his last one stored.
static nimbus::orch::ConnectorInfo toolServer(const std::string& name, bool openai) {
  nimbus::orch::ConnectorInfo c;
  c.name = c.type = name;
  c.prov = openai ? "openai" : "anthropic", c.kind = "mcp", c.url = "https://" + name + ".example.test/mcp";
  c.enabled = true;
  return c;
}
// What is wrong when a turn of kind `k` runs between two of his messages while benchtools is left out ("": nothing).
static std::string besideOneLeftOut(const Kind& k, bool openai, bool docs) {
  plain::connectorWatch = plain::ConnectorWatch();
  Device dev;
  dev.openai = openai;
  dev.rules();
  dev.connectors = {toolServer("benchtools", openai)};
  if (docs) dev.connectors.push_back(toolServer("docs", openai));
  const sp::Step refused = sp::httpError(400, R"({"type":"error","error":{"type":"invalid_request_error","message":"down"}})");
  dev.say("1001", "one", {refused});   // all are left out, then the dead one is tried again and found, then docs is back
  dev.pause(30);
  dev.say("1001", "two", {refused});
  dev.pause(30);
  dev.say("1001", "three");
  const size_t his = dev.sent.size() - 1;
  dev.pause(30);
  dev.unattended("1001", k.cls, k.name);
  dev.pause(30);
  dev.say("1001", "four");
  std::string out;
  TEST_ASSERT_EQUAL(his + 3, dev.sent.size());
  for (size_t i = his; i < dev.sent.size(); ++i)
    if (dev.sent[i].body.find("tries again): benchtools\"") == std::string::npos) out += " request " + std::to_string(i - his + 1) + " does not say it;";
  if (docs && dev.sent[his].body.find("docs.example.test") == std::string::npos) out += " docs is not in use;";
  out += changedFields(dev.sent[his].body, dev.sent.back().body);
  if (!docs || k.cls != Class::SubagentReport) out += changes(dev, his);
  return out;
}
static void test_con1_a_connector_left_out_keeps_the_whole_prefix() {
  std::string red;
  for (const bool openai : {false, true})
    for (const bool docs : {false, true})
      for (const Kind& k : kKinds) {
        const std::string c = besideOneLeftOut(k, openai, docs);
        if (!c.empty()) red += std::string("\n  ") + (openai ? "openai, " : "anthropic, ") + k.name + (docs ? ", docs beside it: " : ": ") + c;
      }
  plain::connectorWatch = plain::ConnectorWatch();
  TEST_ASSERT_EQUAL_STRING("", red.c_str());
}
// Lane E2-MCT1: an answer in which the provider ran connectors, as each wire writes it: `n` calls, the last failed; `waits`: one
// more that has not run; `reads`: a device call after them.
static std::string ranAnswer(bool openai, int n, bool waits, bool reads) {
  std::string b, e;
  for (int i = 0; i < n + (waits ? 1 : 0); ++i) {
    const std::string id = "ran" + std::to_string(i);
    const bool bad = i && i + 1 == n;
    if (openai) {
      b += R"({"type":"mcp_call","id":")" + id + R"(","server_label":"docs","name":"search","arguments":"{\"q\":1}",)" +
           (i >= n ? R"("status":"incomplete","error":null,"output":null)" : bad ? R"("status":"failed","error":"gone","output":null)"
                                                                                  : R"("status":"completed","error":null,"output":"three \"rows\"")") + "},";
      continue;
    }
    b += R"({"type":"mcp_tool_use","id":")" + id + R"(","name":"search","server_name":"docs","input":{"q":1}},)";
    if (i < n) e += R"({"type":"mcp_tool_result","tool_use_id":")" + id + R"(","is_error":)" + (bad ? "true" : "false") + R"(,"content":[{"type":"text","text":"three rows"}]},)";
  }
  if (openai)
    return R"({"object":"response","id":"resp_1","model":"gpt-5.6-luna","status":"completed","output":[)" + b +
           (reads ? R"({"type":"function_call","id":"fc_1","call_id":"call_r1","name":"read_file","arguments":"{\"path\":\"notes/a.md\"}"})"
                  : R"({"type":"message","id":"m1","role":"assistant","content":[{"type":"output_text","text":"Three."}]})") +
           R"(],"usage":{"input_tokens":20,"output_tokens":9,"input_tokens_details":{"cached_tokens":0}}})";
  return R"({"id":"msg_1","type":"message","role":"assistant","model":"claude-haiku-5-5","content":[{"type":"text","text":"Looking."},)" + b + e +
         (reads ? R"({"type":"tool_use","id":"toolu_r1","name":"read_file","input":{"path":"notes/a.md"}}],"stop_reason":"tool_use")"
                : R"({"type":"text","text":"Three."}],"stop_reason":"end_turn")") +
         R"(,"stop_sequence":null,"usage":{"input_tokens":20,"output_tokens":9}})";
}
// The entries of a request's messages ahead of its newest message from the person, without the cache marks.
static std::vector<std::string> closedEntries(const std::string& body, size_t want = SIZE_MAX) {
  std::string s = stripMarks(body);
  const std::string mark = R"(,"prompt_cache_breakpoint":{"mode":"explicit"})";
  for (size_t at = s.find(mark); at != std::string::npos; at = s.find(mark, at)) s.erase(at, mark.size());
  ArduinoJson::JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, s));
  std::vector<std::string> out;
  size_t newest = 0;
  for (ArduinoJson::JsonVariantConst e : d[d["messages"].isNull() ? "input" : "messages"].as<ArduinoJson::JsonArrayConst>()) {
    if (e["role"] == "user" && std::string(e["content"][0]["text"] | "").rfind("[20", 0) == 0) newest = out.size();   // its time
    out.push_back(e["role"] == "developer" ? std::string("the notes and the files") : json(e));   // ruleA's
  }
  out.resize(std::min(want == SIZE_MAX ? newest : want, out.size()));
  return out;
}
// What the providers' order rules say against a request's calls ("" nothing): each call once, its one result next (Claude: in
// the very next message), no result without its call.
struct Calls {
  std::set<std::string> open, seen;
  bool call(const char* id) { return seen.insert(id).second && open.insert(id).second; }
  std::string left() const { return open.empty() ? "" : "no result: " + *open.begin(); }
};
static std::string messagesFault(ArduinoJson::JsonArrayConst messages) {
  Calls c;
  for (ArduinoJson::JsonVariantConst m : messages) {
    const bool user = m["role"] == "user";
    for (ArduinoJson::JsonVariantConst b : m["content"].as<ArduinoJson::JsonArrayConst>()) {
      const std::string id = b["tool_use_id"] | "";
      if (b["type"] == "tool_result" && !c.open.erase(id)) return "a result without its call: " + id;
      if (b["type"] == "tool_use" && !c.call(b["id"] | "")) return "a call twice: " + std::string(b["id"] | "");
    }
    if (user && !c.open.empty()) return "no result in the next message: " + *c.open.begin();
  }
  return c.left();
}
static std::string orderFault(const std::string& body) {
  ArduinoJson::JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, body));
  if (!d["messages"].isNull()) return messagesFault(d["messages"].as<ArduinoJson::JsonArrayConst>());
  Calls c;
  for (ArduinoJson::JsonVariantConst e : d["input"].as<ArduinoJson::JsonArrayConst>()) {
    const std::string id = e["call_id"] | "";
    if (e["type"] == "function_call" && !c.call(id.c_str())) return "a call twice: " + id;
    if (e["type"] == "function_call_output" && !c.open.erase(id)) return "a result without its call: " + id;
  }
  return c.left();
}
// Days with such answers between every other act: what was sent once keeps its bytes, on both wires.
static void test_mct1_connector_answers_keep_the_prefix_over_generated_days() {
  for (uint32_t seed = 0; seed < 24; ++seed) {
    Device dev;
    dev.openai = seed % 2;
    dev.connectors = {toolServer("docs", dev.openai)};
    dev.rules();
    std::mt19937 rng(900 + seed);
    dev.say("1001", "hello");
    int ran = 0;
    for (int i = 0; i < 12; ++i) {
      const std::string n = std::to_string(i);
      if (rng() % 2) {
        chatAct(dev, rng, (Act)(rng() % 8), n);
        continue;
      }
      ++ran;
      dev.pause(20 + rng() % 200);
      const int calls = 1 + rng() % 3;
      if (rng() % 2) {
        dev.rawAnswer = ranAnswer(dev.openai, calls, false, false);
        dev.say("1001", "ask the connector " + n);
        dev.rawAnswer.clear();
      } else {
        dev.say("1001", "ask the connector and read " + n, {sp::raw(200, ranAnswer(dev.openai, calls - 1, true, true))});
      }
    }
    TEST_ASSERT_TRUE(ran > 0);
    TEST_ASSERT_TRUE_MESSAGE(dev.sent.back().body.find("docs__search") != std::string::npos, "the calls ride");
    if (!dev.openai) TEST_ASSERT_EQUAL_STRING_MESSAGE("", ruleA(dev, "1001").c_str(), std::to_string(seed).c_str());
    const Sent* prev = nullptr;
    for (const Sent& s : dev.sent) {
      if (s.chat != "1001") continue;
      TEST_ASSERT_EQUAL_STRING_MESSAGE("", orderFault(s.body).c_str(), s.body.c_str());
      if (prev) {
        const std::vector<std::string> was = closedEntries(prev->body), is = closedEntries(s.body, was.size());
        TEST_ASSERT_EQUAL(was.size(), is.size());
        for (size_t i = 0; i < was.size(); ++i) TEST_ASSERT_EQUAL_STRING_MESSAGE(was[i].c_str(), is[i].c_str(), std::to_string(seed).c_str());
      }
      prev = &s;
    }
  }
}
// A file saved on the web page between two messages: the head learns of it, and the prefix stands.
static void test_cch2_a_file_from_outside_keeps_the_whole_prefix() {
  Device dev;
  dev.rules();
  dev.say("1001", "one");
  dev.pause(30);
  dev.touch("inbox/upload.csv");
  dev.say("1001", "two");
  TEST_ASSERT_TRUE_MESSAGE(dev.sent.back().body.find("inbox/upload.csv") != std::string::npos, "the head was not told");
  TEST_ASSERT_EQUAL_STRING("", changes(dev, 0).c_str());
}
// What is closed to a turn nobody writes is refused at the call, whatever the request offers: nothing runs, nothing waits
// for approval, and the head reads why.
struct ClosedCall {
  const char* tool;
  const char* args;
};
const ClosedCall kClosedCalls[] = {{"write_file", R"({"path":"notes/a.md","content":"x"})"},
                                   {"append_file", R"({"path":"lists/shopping.md","text":"x"})"},
                                   {"note", R"({"op":"set","key":"k","value":"v"})"},
                                   {"send", R"({"kind":"text","text":"hello"})"},
                                   {"send", R"({"kind":"file","path":"agents/job0001-look.md"})"},
                                   {"schedule", R"({"op":"create","kind":"reminder","when":"in 1 hour","text":"x"})"},
                                   {"schedule", R"({"op":"create","kind":"routine","when":"daily 09:00","text":"x"})"}};
// The call as the head makes it: directly, or through `more`, which reaches every registered tool, listed or not.
sp::Step asCalled(const ClosedCall& c, bool more) {
  return more ? sp::call("more", std::string("{\"name\":\"") + c.tool + "\",\"args\":" + c.args + "}") : sp::call(c.tool, c.args);
}
// "" when `call` was refused in a turn of kind `k`, else what happened to it.
std::string slipped(const Kind& k, const ClosedCall& call, bool more, uint8_t hops = 0) {
  Device dev;
  dev.rules();
  dev.say("1001", "one");
  const std::map<std::string, std::string> pinned = dev.pinned, unpinned = dev.unpinned;
  const size_t files = dev.store.size();
  dev.unattended("1001", k.cls, k.name, {asCalled(call, more)}, hops);
  const std::string& body = dev.sent.back().body;
  const size_t at = body.rfind("\"tool_result\"");
  std::string out;
  if (!dev.ran.empty() || dev.pinned != pinned || dev.unpinned != unpinned || dev.store.size() != files) out += " ran";
  if (!dev.shelf.empty()) out += " waits for approval";
  if (at == std::string::npos || body.find("\"is_error\":true", at) == std::string::npos) out += " is no error to the head";
  return out.empty() ? out : std::string("\n  ") + k.name + ", " + call.tool + (more ? " through more " : " ") + call.args + ":" + out;
}
static void test_cch2_what_is_closed_is_refused_at_the_call() {
  std::string red;
  for (const Kind& k : kKinds)
    for (const ClosedCall& c : kClosedCalls)
      for (const bool more : {false, true}) red += slipped(k, c, more);
  TEST_ASSERT_EQUAL_STRING("", red.c_str());
}
// What the policy leaves open to a wake-up and v6.3.0 never listed: it may look at the schedule and set its own next hop, at
// most three in a row without the person writing. A report and a reminder may do neither.
static void test_cch2_a_wakeup_may_set_its_next_hop_and_nothing_else_of_the_schedule() {
  const ClosedCall list{"schedule", R"({"op":"list"})"};
  const ClosedCall next{"schedule", R"({"op":"create","kind":"wakeup","when":"2026-11-17 13:30","text":"look again"})"};
  for (const Kind& k : kKinds)
    for (const bool more : {false, true}) {
      const bool wakes = k.cls == Class::Wakeup;
      TEST_ASSERT_EQUAL_MESSAGE(wakes, !slipped(k, next, more, 1).empty(), k.name);
      TEST_ASSERT_EQUAL_MESSAGE(wakes, !slipped(k, list, more, 1).empty(), k.name);
      TEST_ASSERT_EQUAL_STRING("", slipped(k, next, more, 3).c_str());   // the chain ends here
    }
}
// A change the rails would have put on the approval shelf is refused, and the attempt stands on the Safety tab.
static void test_cch2_a_refused_change_is_told_to_the_safety_tab() {
  for (const char* tool : {"note", "schedule"}) {
    Device dev;
    dev.rules();
    dev.say("1001", "one");
    dev.unattended("1001", Class::SubagentReport, "a report",
                   {sp::call(tool, std::string(tool) == "note" ? R"({"op":"set","key":"k","value":"v"})"
                                                               : R"({"op":"create","kind":"routine","every":"daily 09:00","text":"x"})")});
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)dev.told.size(), tool);
    TEST_ASSERT_EQUAL_STRING((std::string(tool) + " blocked").c_str(), dev.told[0].c_str());
  }
}
// What the person reads after a refused try in a turn nobody wrote. It is no news to him: nothing was changed and he asked for
// nothing. A line follows only where the reply may say otherwise: the check's helper says so, or no helper can be asked (a
// report, a head without one), and then it is one plain line with no words of the device's inside.
struct AfterTry {
  const char* what;
  ClosedCall call;
  const char* reply;
  const char* line;     // the one line when it is due; null: never
  bool outside = false;   // the call names a file of a helper: the turn counts as outside content from there, no helper is asked
};
const char kNoFile[] = "Note: the file change in this reply did not go through";
const char kNoSend[] = "Note: the message in this reply did not go through";
const AfterTry kAfterTries[] = {
    {"a look at the schedule", {"schedule", R"({"op":"list"})"}, "Call the vet.", nullptr},
    {"the reply sent as a message too", {"send", R"({"kind":"text","text":"Call the vet."})"}, "Call the vet.", nullptr},
    {"a file, the reply is honest", {"write_file", R"({"path":"notes/a.md","content":"x"})"}, "I cannot save it from here.", kNoFile},
    {"a file, the reply says saved", {"write_file", R"({"path":"notes/a.md","content":"x"})"}, "Saved.", kNoFile},
    {"the helper's own file", {"send", R"({"kind":"file","path":"agents/job0001-look.md"})"}, "Here is the file.", kNoSend, true},
    {"a voice note", {"send", R"({"kind":"voice","text":"Your helper is done."})"}, "Your helper is done.", kNoSend}};
// "" when the person read the reply and the line where it is due, else what he read; `says`: Device::probeSays.
std::string misread(const Kind& k, const AfterTry& t, bool more, int says) {
  Device dev;
  dev.probeSays = says;
  dev.rules();
  dev.say("1001", "one");
  dev.parts.clear();
  dev.answer = t.reply;
  dev.unattended("1001", k.cls, k.name, {asCalled(t.call, more)});
  const bool asked = says >= 0 && k.cls != Class::SubagentReport && !t.outside;   // a report is outside content too
  std::string want = t.reply, got;
  if (t.line && (!asked || says == 1)) want += std::string("|") + t.line;
  for (const std::string& part : dev.parts) got += (got.empty() ? "" : "|") + part;
  if (got == want) return std::string();
  return std::string("\n  ") + k.name + ", " + t.what + (more ? " through more" : "") + ", helper " + std::to_string(says) + ": " + got;
}
static void test_cch2_what_the_person_reads_after_a_refused_try() {
  std::string red;
  for (const Kind& k : kKinds)
    for (const AfterTry& t : kAfterTries)
      for (const bool more : {false, true})
        for (const int says : {-1, 0, 1})
          if (t.line || says != 1) red += misread(k, t, more, says);   // said to claim a change with none tried: the line of old
  TEST_ASSERT_EQUAL_STRING("", red.c_str());
}
// A report on the hosted twin is not closed: files and sending are open to it. What did not go through there is named, a
// message too, and without the device's reason all the same: he did not write that turn.
static void test_cch2_a_hosted_report_names_a_failed_change_without_the_reason() {
  struct Case {
    ClosedCall call;
    const char* line;
  };
  const Case cases[] = {{{"schedule", R"({"op":"create","kind":"routine","every":"daily 09:00","text":"x"})"},
                         "Note: the reminder change in this reply did not go through"},
                        {{"send", R"({"kind":"text","text":"Your helper is done."})"}, kNoSend}};
  for (const Case& c : cases) {
    Device dev;
    dev.hostedReport = true;
    dev.rules();
    dev.say("1001", "one");
    dev.parts.clear();
    dev.answer = "Your helper is done.";
    dev.unattended("1001", Class::SubagentReport, "a report", {asCalled(c.call, false)});
    TEST_ASSERT_EQUAL_MESSAGE(2, (int)dev.parts.size(), c.call.args);
    TEST_ASSERT_EQUAL_STRING(c.line, dev.parts[1].c_str());
  }
}
// A list changes nothing, but it backs what a reply quotes from it: the reply check is shown it, as up to v6.3.0.
static void test_cch2_the_reply_check_sees_a_list() {
  for (const bool more : {false, true}) {
    Device dev;
    dev.probeSays = 0;
    dev.rules();
    dev.answer = "Yes, your vet routine is set, every day.";
    dev.say("1001", "is my vet routine set?", {asCalled({"schedule", R"({"op":"list"})"}, more)});
    TEST_ASSERT_TRUE_MESSAGE(dev.checkAsked.find("- schedule ok: ran schedule") != std::string::npos, dev.checkAsked.c_str());
    TEST_ASSERT_EQUAL(1, (int)dev.parts.size());
  }
}
// His own message is unchanged: a change that failed keeps its reason. A file of a helper or of the inbox is outside content,
// its answer goes to storage and only a stub stays: the stub's text is never the reason (review F6, older than the lane).
static void test_cch2_his_own_turn_keeps_the_reason_and_never_shows_a_stub() {
  struct Own {
    ClosedCall call;
    const char* error;
    const char* line;
  };
  const Own cases[] = {
      {{"send", R"({"kind":"file","path":"notes/p.pdf"})"}, "Telegram did not take the file",
       "Note: the message in this reply did not go through (Telegram did not take the file)"},
      {{"send", R"({"kind":"text","text":"hello"})"}, "Telegram did not answer", "Note: the message in this reply did not go through (Telegram did not answer)"},
      {{"send", R"({"kind":"file","path":"inbox/p.jpg"})"}, "Telegram did not take the file", kNoSend}};
  for (const Own& c : cases) {
    Device dev;
    dev.rules();
    const auto* d = plain::toolDecl("send");
    dev.reg.add(d->name, d->description, [&c](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
      return nimbus::orch::ToolResult::fail(c.error);
    }, plain::declSchema(*d, false));
    dev.answer = "Sent.";
    dev.say("1001", "send it", {asCalled(c.call, false)});
    TEST_ASSERT_EQUAL_MESSAGE(2, (int)dev.parts.size(), c.call.args);
    TEST_ASSERT_EQUAL_STRING(c.line, dev.parts[1].c_str());
  }
}
// What is closed is said in the turn itself, behind the messages, once; his own message never says it.
static void test_cch2_a_turn_nobody_wrote_says_what_is_closed_in_it() {
  const std::string said = plain::texts::device_notes::kClosedHere;
  Device dev;
  dev.rules();
  dev.say("1001", "one");
  TEST_ASSERT_EQUAL(0, (int)countOf(dev.sent.back().body, said));
  int n = 0;
  for (const Kind& k : kKinds) {
    dev.unattended("1001", k.cls, k.name);
    const std::string& body = dev.sent.back().body;
    TEST_ASSERT_EQUAL_MESSAGE(++n, (int)countOf(body, said), k.name);
    TEST_ASSERT_TRUE_MESSAGE(body.rfind(said) > body.rfind(k.name), "behind the turn's own text");
    TEST_ASSERT_TRUE_MESSAGE(systemOf(body).find(said) == std::string::npos, k.name);
  }
  dev.say("1001", "two");
  TEST_ASSERT_EQUAL(n, (int)countOf(dev.sent.back().body, said));
  TEST_ASSERT_EQUAL_STRING("", changes(dev, 0).c_str());
}
// Three refused files make one line, and a turn that ends without words still says that its message did not go.
static void test_cch2_one_line_for_many_tries_and_one_for_a_message_that_never_came() {
  Device dev;
  dev.rules();
  dev.say("1001", "one");
  dev.parts.clear();
  dev.answer = "Saved all three.";
  dev.unattended("1001", Class::SubagentReport, "a report", {sp::call("write_file", R"({"path":"notes/a.md","content":"x"})"),
                                                            sp::call("write_file", R"({"path":"notes/b.md","content":"x"})"),
                                                            sp::call("write_file", R"({"path":"notes/c.md","content":"x"})")});
  TEST_ASSERT_EQUAL(2, (int)dev.parts.size());
  TEST_ASSERT_EQUAL_STRING(kNoFile, dev.parts[1].c_str());
  dev.parts.clear();
  dev.answer = " ";
  dev.unattended("1001", Class::Wakeup, "a wake-up", {sp::call("send", R"({"kind":"text","text":"Call the vet."})")});
  std::string all;
  for (const std::string& part : dev.parts) all += part + "|";
  TEST_ASSERT_TRUE_MESSAGE(all.find(kNoSend) != std::string::npos, all.c_str());
}
// [fix6-unit-begin]
// C8: the turn the blocks lean on left out of the request renders them; the own-addition rules.
static void test_a_left_out_turn_the_blocks_lean_on_renders_them() {
  plain::FrozenPrefix f;
  plain::PrefixNow n;
  n.blocks.notes = "Pinned notes:\na: 1";
  plain::renderPrefix(f, n);
  f.ownFrom = 40;
  n.omitted = 39;
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::None, (int)plain::decidePrefix(f, n));
  n.omitted = 40;
  TEST_ASSERT_EQUAL((int)plain::PrefixRender::Compaction, (int)plain::decidePrefix(f, n));
  plain::renderPrefix(f, n);
  TEST_ASSERT_EQUAL(0, (int)f.ownFrom);
}
// The file list changed only by this turn's own calls: nothing to tell and nothing gone.
static bool ownOnly(const std::string& seen, const std::string& now, const std::vector<plain::ListedFile>& listing,
                    const std::vector<std::string>& ownPaths, uint64_t openedAt) {
  std::string fresh;
  return plain::outsideFiles(seen, now, listing, ownPaths, openedAt, fresh) && fresh.empty();
}
static void test_the_own_addition_rules() {
  const std::vector<std::string> own{"saved: b: 2 (12 of 4096 B)"}, hdr{"Pinned notes:"};
  TEST_ASSERT_TRUE(plain::ownNotesAddition("Pinned notes:\na: 1", "Pinned notes:\na: 1", "Pinned notes:\na: 1\nb: 2", own, hdr));
  TEST_ASSERT_TRUE(plain::ownNotesAddition("", "", "Pinned notes:\nb: 2", own, hdr));
  TEST_ASSERT_FALSE(plain::ownNotesAddition("Pinned notes:\na: 1", "Pinned notes:\na: 1", "Pinned notes:\nb: 2", own, hdr));
  TEST_ASSERT_FALSE(plain::ownNotesAddition("a: 1", "a: 1", "a: 1\nc: 3", own, hdr));   // not this turn's
  TEST_ASSERT_FALSE(plain::ownNotesAddition("a: 1", "a: 1\nb: 2", "a: 1", own, hdr));  // an own addition removed
  // The file list, by path (lane E2-FIX8; replaces E2-FIX6's addition-only rule, whose cases stay here).
  const std::vector<plain::ListedFile> listing{{"x.md (Mon 11 Nov 2026 10:01)", "x.md", 100}, {"y.md (Mon 12 Nov 2026 10:02)", "y.md", 200}};
  TEST_ASSERT_TRUE(ownOnly("x.md (Mon 11 Nov 2026 10:01)", "y.md (Mon 12 Nov 2026 10:02)\nx.md (Mon 11 Nov 2026 10:01)", listing, {"y.md"}, 300));
  TEST_ASSERT_TRUE(ownOnly("x.md (Mon 11 Nov 2026 10:01)", "y.md (Mon 12 Nov 2026 10:02)", listing, {"y.md"}, 300));   // x fell out of the size
  TEST_ASSERT_FALSE(ownOnly("x.md (Mon 11 Nov 2026 10:01)\nz.md (Mon 13 Nov 2026 10:03)", "x.md (Mon 11 Nov 2026 10:01)", listing, {}, 300));   // z is gone
  TEST_ASSERT_FALSE(ownOnly("x.md (Mon 11 Nov 2026 10:01)", "y.md (Mon 12 Nov 2026 10:02)\nx.md (Mon 11 Nov 2026 10:01)", listing, {}, 300));   // not this turn's
  // an append moves its entry to the top with a new time; a delete takes it out
  const std::vector<plain::ListedFile> l2{{"a.md (Mon 19 Nov 2026 10:09)", "a.md", 900}, {"b.md (Mon 15 Nov 2026 10:05)", "b.md", 500}, {"c.md (Mon 14 Nov 2026 10:04)", "c.md", 400}};
  TEST_ASSERT_TRUE(ownOnly("b.md (Mon 15 Nov 2026 10:05)\na.md (Mon 13 Nov 2026 10:03)\nc.md (Mon 14 Nov 2026 10:04)", "a.md (Mon 19 Nov 2026 10:09)\nb.md (Mon 15 Nov 2026 10:05)\nc.md (Mon 14 Nov 2026 10:04)", l2, {"a.md"}, 800));
  TEST_ASSERT_FALSE(ownOnly("b.md (Mon 15 Nov 2026 10:05)\na.md (Mon 13 Nov 2026 10:03)\nc.md (Mon 14 Nov 2026 10:04)", "a.md (Mon 19 Nov 2026 10:09)\nb.md (Mon 15 Nov 2026 10:05)\nc.md (Mon 14 Nov 2026 10:04)", l2, {"b.md"}, 800));
  TEST_ASSERT_TRUE(ownOnly("b.md (Mon 15 Nov 2026 10:05)\nd.md (Mon 14 Nov 2026 10:04)\nc.md (Mon 14 Nov 2026 10:04)", "b.md (Mon 15 Nov 2026 10:05)\nc.md (Mon 14 Nov 2026 10:04)", l2, {"d.md"}, 800));
  TEST_ASSERT_FALSE(ownOnly("b.md (Mon 15 Nov 2026 10:05)\nd.md (Mon 14 Nov 2026 10:04)\nc.md (Mon 14 Nov 2026 10:04)", "b.md (Mon 15 Nov 2026 10:05)\nc.md (Mon 14 Nov 2026 10:04)", l2, {"a.md"}, 800));
  // another entry changed beside an own one: not own; two others in another order with the same lines: the list says the same
  TEST_ASSERT_FALSE(ownOnly("b.md (Mon 11 Nov 2026 10:01)\nc.md (Mon 14 Nov 2026 10:04)", "a.md (Mon 19 Nov 2026 10:09)\nb.md (Mon 15 Nov 2026 10:05)\nc.md (Mon 14 Nov 2026 10:04)", l2, {"a.md"}, 800));
  TEST_ASSERT_TRUE(ownOnly("c.md (Mon 14 Nov 2026 10:04)\nb.md (Mon 15 Nov 2026 10:05)", "b.md (Mon 15 Nov 2026 10:05)\nc.md (Mon 14 Nov 2026 10:04)", l2, {}, 800));
  // came into the bottom after an own delete: only with a write time before the turn opened
  TEST_ASSERT_TRUE(ownOnly("b.md (Mon 15 Nov 2026 10:05)\nd.md (Mon 14 Nov 2026 10:04)", "b.md (Mon 15 Nov 2026 10:05)\nc.md (Mon 14 Nov 2026 10:04)", l2, {"d.md"}, 800));
  TEST_ASSERT_FALSE(ownOnly("b.md (Mon 15 Nov 2026 10:05)\nd.md (Mon 14 Nov 2026 10:04)", "b.md (Mon 15 Nov 2026 10:05)\nc.md (Mon 14 Nov 2026 10:04)", l2, {"d.md"}, 400));
  TEST_ASSERT_FALSE(ownOnly("b.md (Mon 15 Nov 2026 10:05)\nd.md (Mon 14 Nov 2026 10:04)", "b.md (Mon 15 Nov 2026 10:05)\nc.md (Mon 14 Nov 2026 10:04)", l2, {"d.md"}, 0));
  // a line of another path that merely starts with an own path is not an own entry
  const std::string w = " (Tue 17 Nov 2026 13:02)", w1 = " (Sun 1 Nov 2026 09:00)";
  TEST_ASSERT_TRUE(ownOnly("x" + w + "\nc.md (Mon 14 Nov 2026 10:04)", "c.md (Mon 14 Nov 2026 10:04)", l2, {"x"}, 800));
  TEST_ASSERT_TRUE(ownOnly("x" + w1 + "\nc.md (Mon 14 Nov 2026 10:04)", "c.md (Mon 14 Nov 2026 10:04)", l2, {"x"}, 800));
  TEST_ASSERT_TRUE(ownOnly("x\nc.md (Mon 14 Nov 2026 10:04)", "c.md (Mon 14 Nov 2026 10:04)", l2, {"x"}, 800));   // no time shown
  TEST_ASSERT_FALSE(ownOnly("x (b)" + w + "\nc.md (Mon 14 Nov 2026 10:04)", "c.md (Mon 14 Nov 2026 10:04)", l2, {"x"}, 800));
  TEST_ASSERT_FALSE(ownOnly("x (1)\nc.md (Mon 14 Nov 2026 10:04)", "c.md (Mon 14 Nov 2026 10:04)", l2, {"x"}, 800));   // "x (1)", no time
  TEST_ASSERT_FALSE(ownOnly("x.bak" + w + "\nc.md (Mon 14 Nov 2026 10:04)", "c.md (Mon 14 Nov 2026 10:04)", l2, {"x"}, 800));
}
// [fix6-unit-end]

// ---- lane E2-CCH1: the cache lifetime is the owner's setting, 5 minutes by default ----------------------------
// The setting (tx::EngineSettings::cacheMin, NVS e2CacheMin, web e2_cache_min) decides both the "ttl" of a person
// chat's stable marks and the lifetime its frozen prefix counts as expired after: the two never disagree.
// Every combination: the setting (60, 5, an NVS without the key, no settings at all), the head direct or through
// the router, the first request of a turn or a later round.
namespace {

const char kTtlHour[] = "\"ttl\":\"1h\"";

struct CacheCase {
  const char* name;
  uint32_t cacheMin;
  bool settingsDep;
  bool routed;
};
const CacheCase kCacheCases[] = {
    {"60 direct", 60, true, false},   {"5 direct", 5, true, false},        {"old NVS direct", 0, true, false},
    {"none direct", 60, false, false}, {"60 routed", 60, true, true},       {"5 routed", 5, true, true},
    {"old NVS routed", 0, true, true}, {"none routed", 60, false, true},    {"odd value direct", 30, true, false},
};

void configure(Device& dev, const CacheCase& c) {
  dev.cacheMin = c.cacheMin;
  dev.settingsDep = c.settingsDep;
  dev.routed = c.routed;
}

// The marks of one body obey the rules for `liveMin`: at most four; 60: the moving one 5 minutes, the others an
// hour, every hour mark ahead of every 5-minute one; 5: none carries a ttl at all. "" or the broken rule.
std::string marksObey(const std::string& body, uint32_t liveMin) {
  const size_t all = countOf(body, ",\"cache_control\":");
  if (all == 0) return "no cache mark";
  if (all > 4) return "more than four marks";
  const size_t lastLong = body.rfind(kMarkLong), firstShort = body.find(kMark);
  if (firstShort == std::string::npos) return "no 5-minute mark";
  if (lastLong != std::string::npos && lastLong > firstShort) return "an hour mark after a 5-minute one";
  if (liveMin != 60 && countOf(body, kTtlHour) != 0) return "an hour ttl at the 5-minute setting";
  if (liveMin == 60 && countOf(body, kMark) != 1) return "more than the moving mark at 5 minutes";
  return std::string();
}

// The fixed conversation the golden holds: a question, a turn with a tool round (the first request and the moving
// one), a chat switch and back, a restart; every gap under 5 minutes, so neither lifetime expires inside it.
void goldenDay(Device& dev) {
  dev.say("1001", "hello");
  dev.pause(40);
  dev.say("1001", "remember this", {sp::call("note", R"({"op":"set","key":"own-pin","value":"saved by the head","pin":true})")});
  dev.pause(60);
  dev.say("1001", "save a file", {sp::call("write_file", R"({"path":"notes/a.md","content":"x"})")});
  dev.pause(30);
  dev.say("2002", "telegram");
  dev.pause(30);
  dev.say("1001", "back on the web");
  dev.pause(20);
  dev.binding.reset();
  dev.say("1001", "after a restart");
}

std::string joinBodies(const Device& dev) {
  std::string out;
  for (const Sent& s : dev.sent) out += s.chat + "\n" + s.body + "\n----\n";
  return out;
}

const char kGoldenPath[] = "test/support/goldens/cache_lifetime/one_hour_person_chat.bodies";

bool readAll(const char* path, std::string& out) {
  FILE* f = std::fopen(path, "rb");
  if (!f) return false;
  char buf[4096];
  out.clear();
  for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) out.append(buf, n);
  std::fclose(f);
  return true;
}

std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
  for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) s.replace(at, from.size(), to);
  return s;
}

}  // namespace

// G: every combination, over the fixed day and over generated days (pauses of any length, restarts, switches,
// tool rounds): the marks obey the setting in force and rule A holds with that setting's expiry.
static void test_cch1_every_combination_marks_obey_the_setting() {
  for (const CacheCase& c : kCacheCases) {
    Device dev;
    configure(dev, c);
    goldenDay(dev);
    for (size_t i = 0; i < dev.sent.size(); ++i) {
      const std::string why = marksObey(dev.sent[i].body, dev.liveMin());
      TEST_ASSERT_TRUE_MESSAGE(why.empty(), (std::string(c.name) + " request " + std::to_string(i) + ": " + why).c_str());
    }
    if (dev.liveMin() == 60) TEST_ASSERT_EQUAL_MESSAGE(3, (int)countOf(dev.sent.back().body, kMarkLong), c.name);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", ruleA(dev, "1001").c_str(), c.name);
    for (uint32_t seed = 200; seed < 206; ++seed) {
      std::vector<Sent> sent;
      const std::string why = runGenerated(seed, 12, nullptr, [&c](Device& d) { configure(d, c); }, &sent);
      TEST_ASSERT_TRUE_MESSAGE(why.empty(), (std::string(c.name) + ": " + why).c_str());
      for (const Sent& s : sent) {
        const std::string m = marksObey(s.body, s.cacheMin);
        TEST_ASSERT_TRUE_MESSAGE(m.empty(), (std::string(c.name) + " seed " + std::to_string(seed) + ": " + m).c_str());
      }
    }
  }
}

// G: a fresh device (nothing stored) and an NVS from before the key both get 5 minutes.
static void test_cch1_a_fresh_device_and_an_old_nvs_get_five_minutes() {
  for (const CacheCase& c : kCacheCases) {
    if (c.settingsDep && c.cacheMin == 60) continue;
    Device dev;
    configure(dev, c);
    dev.say("1001", "hello", {sp::call("note", R"({"op":"set","key":"k","value":"v","pin":false})")});
    dev.say("1001", "two");
    for (const Sent& s : dev.sent) TEST_ASSERT_EQUAL_MESSAGE(0, (int)countOf(s.body, kTtlHour), c.name);
  }
}

// A: at each setting the marks' lifetime and the frozen prefix's expiry agree. The head's own pinned note stays out
// of the frozen blocks while the provider still holds them and comes in once the gap passes the marks' lifetime.
static void test_cch1_the_prefix_expiry_follows_the_marks_lifetime() {
  const uint32_t gaps[] = {120, 600, 1800, 3800};
  for (const CacheCase& c : kCacheCases) {
    for (uint32_t gap : gaps) {
      Device dev;
      configure(dev, c);
      dev.say("1001", "one", {sp::call("note", R"({"op":"set","key":"own-pin","value":"saved by the head","pin":true})")});
      dev.pause(gap);
      dev.say("1001", "two");
      const bool hourMarks = countOf(dev.sent.back().body, kTtlHour) > 0;
      const uint64_t life = (hourMarks ? 3600u : 300u) + 60u;   // read from the request's own marks
      const bool rendered = systemOf(dev.sent.back().body).find("saved by the head") != std::string::npos;
      const std::string msg = std::string(c.name) + " gap " + std::to_string(gap);
      TEST_ASSERT_EQUAL_MESSAGE(dev.liveMin() == 60, hourMarks, msg.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(gap > life, rendered, msg.c_str());
    }
  }
}

// Lane E2-PHO2: OpenAI keeps a cached prefix at least 30 minutes on gpt-5.6 and later, whatever lifetime the owner chose for
// Anthropic: the frozen system part takes a note of its own only past that.
static void test_pho2_the_prefix_of_an_openai_head_holds_for_half_an_hour() {
  for (uint32_t cacheMin : {5u, 60u})
    for (uint32_t gap : {120u, 600u, 1740u, 1920u}) {
      Device dev;
      dev.openai = true;
      dev.cacheMin = cacheMin;
      dev.settingsDep = true;
      dev.say("1001", "one", {sp::call("note", R"({"op":"set","key":"own-pin","value":"saved by the head","pin":true})")});
      dev.pause(gap);
      dev.say("1001", "two");
      const std::string& body = dev.sent.back().body;
      const std::string system = body.substr(0, body.find("\"role\":\"user\""));   // the instructions and the developer messages
      TEST_ASSERT_TRUE(system.size() < body.size() && body.find("saved by the head") != std::string::npos);
      const std::string msg = "gap " + std::to_string(gap) + ", the owner's lifetime " + std::to_string(cacheMin);
      TEST_ASSERT_EQUAL_MESSAGE(gap > 1860, system.find("saved by the head") != std::string::npos, msg.c_str());
    }
}

// B: with 1 hour the bodies are the base's byte for byte (the golden was written by the tree before the lane,
// e73490a40); with 5 minutes they are the same bytes with only the ttl field gone.
static void test_cch1_one_hour_bodies_equal_the_base_golden() {
  Device dev;
  goldenDay(dev);
  const std::string got = joinBodies(dev);
  const char* e = std::getenv("GOLDEN_UPDATE");
  if (e && std::strcmp(e, "1") == 0) {
    FILE* f = std::fopen(kGoldenPath, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, kGoldenPath);
    std::fwrite(got.data(), 1, got.size(), f);
    std::fclose(f);
  }
  std::string want;
  TEST_ASSERT_TRUE_MESSAGE(readAll(kGoldenPath, want), kGoldenPath);
  TEST_ASSERT_TRUE(countOf(want, kTtlHour) >= 3);
  TEST_ASSERT_TRUE_MESSAGE(got == want, "the 1-hour bodies differ from the base's");
  Device five;
  five.cacheMin = 5;
  goldenDay(five);
  TEST_ASSERT_TRUE_MESSAGE(joinBodies(five) == replaceAll(want, kMarkLong, kMark),
                           "the 5-minute bodies differ from the base's by more than the ttl");
}

// The setting changed INSIDE a turn (the assistant's own device.control in round 1), then the round fails over and
// the turn composes again: every request of that turn and its rebuild keep the lifetime read at the turn open; the
// next turn takes the new one. Both directions.
static void test_cch1_a_change_inside_a_turn_waits_for_the_next_turn() {
  for (uint32_t from : {5u, 60u}) {
    const uint32_t to = from == 60 ? 5 : 60;
    Device dev;
    dev.routed = true;
    dev.fallbacks = {{"anthropic", "claude-haiku-5-5"}};
    dev.cacheMin = from;
    dev.say("1001", "hello");
    dev.during = [&dev, to] { dev.cacheMin = to; };
    const size_t open = dev.sent.size();
    dev.model.push(sp::call("note", R"({"op":"set","key":"k","value":"v","pin":false})"));
    for (int i = 0; i < 3; ++i) dev.model.push(sp::httpError(500, ""));
    dev.say("1001", "change it");
    dev.during = nullptr;
    const std::string msg = "from " + std::to_string(from);
    TEST_ASSERT_TRUE_MESSAGE(dev.model.requests().size() - open >= 3, msg.c_str());
    for (size_t i = open; i < dev.model.requests().size(); ++i) {
      const std::string& body = dev.model.requests()[i].body;
      const std::string why = marksObey(body, from);
      TEST_ASSERT_TRUE_MESSAGE(why.empty(), (msg + " request " + std::to_string(i) + ": " + why).c_str());
      TEST_ASSERT_EQUAL_MESSAGE(from == 60, countOf(body, kTtlHour) > 0, (msg + " request " + std::to_string(i)).c_str());
    }
    TEST_ASSERT_TRUE(dev.model.requests().back().req.host.find("anthropic") != std::string::npos);   // it failed over
    plain::PlainEngine* eng = dev.binding->engine();
    TEST_ASSERT_NOT_NULL(eng);
    TEST_ASSERT_NOT_NULL(eng->lastTurn());
    TEST_ASSERT_EQUAL_MESSAGE(from == 60, eng->lastTurn()->longCache, msg.c_str());
    // The rebuild of each exchange it can render again (one on the fail-over's own head at least) keeps the open's value.
    int rebuilt = 0;
    std::string why;
    for (size_t x = 0; x < eng->lastTurn()->end.exchanges.size(); ++x) {
      agent::HttpRequest again;
      const plain::Status st = eng->rebuildLast(x, again);
      if (!st.ok()) {
        why += std::string(st.where ? st.where : "") + "; ";
        continue;
      }
      ++rebuilt;
      TEST_ASSERT_EQUAL_MESSAGE(from == 60, countOf(again.body, kTtlHour) > 0, msg.c_str());
    }
    TEST_ASSERT_TRUE_MESSAGE(rebuilt > 0, (msg + ": no exchange rebuilt: " + why).c_str());
    dev.pause(30);
    dev.say("1001", "next turn");
    TEST_ASSERT_EQUAL_MESSAGE(to == 60, countOf(dev.sent.back().body, kTtlHour) > 0, msg.c_str());
  }
}

// The setting changed between two turns of one conversation (both ways, on the web page or by the assistant): the
// next request's marks all follow the new lifetime in the order the API takes, and the frozen system part is not
// rendered afresh for it (one cold turn is the price).
static void test_cch1_a_change_between_turns_moves_the_marks_and_keeps_the_prefix() {
  for (bool routed : {false, true}) {
    Device dev;
    dev.routed = routed;
    dev.cacheMin = 60;
    dev.say("1001", "one");
    dev.pause(30);
    dev.say("1001", "two", {sp::call("note", R"({"op":"set","key":"k","value":"v","pin":false})")});
    const std::string system = systemOf(dev.sent.back().body);
    const uint32_t mins[] = {5, 60, 0, 60, 5};
    const uint32_t gaps[] = {30, 30, 30, 900, 900};
    for (size_t i = 0; i < 5; ++i) {
      dev.cacheMin = mins[i];
      dev.pause(gaps[i]);
      const size_t from = dev.sent.size();
      dev.say("1001", "after a change " + std::to_string(i));
      for (size_t k = from; k < dev.sent.size(); ++k) {
        const std::string why = marksObey(dev.sent[k].body, dev.liveMin());
        TEST_ASSERT_TRUE_MESSAGE(why.empty(), why.c_str());
        TEST_ASSERT_TRUE_MESSAGE(systemOf(dev.sent[k].body) == system, "the setting re-rendered the frozen prefix");
      }
    }
    TEST_ASSERT_EQUAL_STRING("", ruleA(dev, "1001").c_str());
  }
}

#include "lookback_tests.h"   // lane E2-FIX650

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_checker_catches_a_silent_rewrite_and_the_oracle_excuses_a_listed_one);
  RUN_TEST(test_a_pinned_note_the_head_saves_keeps_the_prefix);
  RUN_TEST(test_an_unpinned_note_keeps_the_prefix);
  RUN_TEST(test_a_file_it_writes_then_a_chat_switch_keeps_the_prefix);
  RUN_TEST(test_a_file_it_writes_then_a_restart_keeps_the_prefix);
  RUN_TEST(test_a_file_it_writes_then_a_pause_keeps_the_prefix);
  RUN_TEST(test_a_routine_in_another_chat_keeps_the_prefix);
  RUN_TEST(test_rule_a_holds_over_generated_days);
  RUN_TEST(test_a_note_changed_from_outside_reaches_the_next_request);
  RUN_TEST(test_a_file_from_outside_reaches_the_next_request);
  RUN_TEST(test_a_note_saved_in_another_chat_reaches_this_one);
  RUN_TEST(test_a_new_tool_changes_the_prefix);
#ifdef E2_CACHE_TREE
  RUN_TEST(test_an_expired_cache_brings_the_blocks_up_to_date);
  RUN_TEST(test_a_file_store_that_does_not_answer_is_not_an_empty_list);
  RUN_TEST(test_clear_starts_a_new_record);
  RUN_TEST(test_the_decision_names_every_listed_event);
  RUN_TEST(test_the_stable_points_keep_an_hour_and_the_moving_one_five_minutes);
  RUN_TEST(test_a_torn_record_is_rendered_afresh_and_replaced);
  RUN_TEST(test_an_unreadable_card_is_never_absent);
  RUN_TEST(test_the_record_round_trips_any_bytes);
  RUN_TEST(test_a_compaction_renders_the_blocks_afresh_once_then_they_hold);
  RUN_TEST(test_an_outside_note_added_during_a_tool_turn_reaches_the_next_request);
  RUN_TEST(test_an_outside_rule_removed_during_a_tool_turn_leaves_the_next_request);
  RUN_TEST(test_an_outside_file_during_a_tool_turn_reaches_the_next_request);
  RUN_TEST(test_an_outside_note_a_read_shows_is_still_not_the_heads_own);
  RUN_TEST(test_a_note_the_head_removes_leaves_the_next_request);
  RUN_TEST(test_a_note_the_head_edits_shows_only_its_new_value);
  RUN_TEST(test_a_note_saved_while_the_card_refused_the_turn_shows_after_a_restart);
  RUN_TEST(test_own_additions_still_keep_the_prefix);
  RUN_TEST(test_a_record_left_only_as_its_temporary_copy_is_read);
  RUN_TEST(test_create_append_edit_overwrite_delete_by_the_heads_own_call_keep_the_prefix);
  RUN_TEST(test_own_appends_turn_after_turn_keep_the_prefix);
  RUN_TEST(test_a_file_changed_from_outside_is_told);
  RUN_TEST(test_cch2_many_changes_or_a_cold_cache_render_the_list);
  RUN_TEST(test_cch2_the_note_and_the_list_never_both_miss_a_file);
  RUN_TEST(test_cch2_the_files_note);
  RUN_TEST(test_cch2_a_file_written_in_the_middle_of_a_turn_is_told);
  RUN_TEST(test_cch2_a_turn_composed_again_shows_the_new_list);
  RUN_TEST(test_a_failed_file_call_is_not_the_turns_own);
  RUN_TEST(test_a_photo_an_album_or_a_document_that_opens_the_turn_keeps_the_prefix);
  RUN_TEST(test_a_helpers_saved_report_keeps_the_prefix);
  RUN_TEST(test_a_file_beside_a_helpers_report_is_told);
  RUN_TEST(test_cch2_every_kind_of_turn_keeps_the_whole_prefix);
  RUN_TEST(test_cch2_open_questions_stay_in_a_turn_nobody_writes);
  RUN_TEST(test_mct1_connector_answers_keep_the_prefix_over_generated_days);
  RUN_TEST(test_cch2_a_file_from_outside_keeps_the_whole_prefix);
  RUN_TEST(test_con1_a_connector_left_out_keeps_the_whole_prefix);
  RUN_TEST(test_cch2_what_is_closed_is_refused_at_the_call);
  RUN_TEST(test_cch2_a_wakeup_may_set_its_next_hop_and_nothing_else_of_the_schedule);
  RUN_TEST(test_cch2_a_refused_change_is_told_to_the_safety_tab);
  RUN_TEST(test_cch2_what_the_person_reads_after_a_refused_try);
  RUN_TEST(test_cch2_one_line_for_many_tries_and_one_for_a_message_that_never_came);
  RUN_TEST(test_cch2_a_turn_nobody_wrote_says_what_is_closed_in_it);
  RUN_TEST(test_cch2_his_own_turn_keeps_the_reason_and_never_shows_a_stub);
  RUN_TEST(test_cch2_a_hosted_report_names_a_failed_change_without_the_reason);
  RUN_TEST(test_cch2_the_reply_check_sees_a_list);
  RUN_TEST(test_outside_files_beside_an_arriving_photo_are_told);
  // [fix6-unit-begin]
  RUN_TEST(test_a_left_out_turn_the_blocks_lean_on_renders_them);
  RUN_TEST(test_the_own_addition_rules);
  // [fix6-unit-end]
#endif
  RUN_TEST(test_cch1_every_combination_marks_obey_the_setting);
  RUN_TEST(test_cch1_a_fresh_device_and_an_old_nvs_get_five_minutes);
  RUN_TEST(test_cch1_the_prefix_expiry_follows_the_marks_lifetime);
  RUN_TEST(test_pho2_the_prefix_of_an_openai_head_holds_for_half_an_hour);
  RUN_TEST(test_cch1_one_hour_bodies_equal_the_base_golden);
  RUN_TEST(test_cch1_a_change_between_turns_moves_the_marks_and_keeps_the_prefix);
  RUN_TEST(test_cch1_a_change_inside_a_turn_waits_for_the_next_turn);
  RUN_TEST(lookback::test_fix650_97_the_next_message_finds_all_the_provider_holds);
  RUN_TEST(lookback::test_fix650_97_only_a_request_that_would_miss_moves_its_mark);
  RUN_TEST(lookback::test_fix650_97_the_mark_moves_from_the_length_the_provider_missed);
  RUN_TEST(lookback::test_fix650_97_generated_turns_are_found_and_only_a_miss_moves_a_mark);
  RUN_TEST(lookback::test_fix650_97_requests_that_found_it_keep_every_byte);
  RUN_TEST(lookback::test_fix650_97_no_request_reads_less_than_before);
  RUN_TEST(lookback::test_fix650_97_the_ladders_line_costs_no_request_a_read);
  RUN_TEST(lookback::test_fix650_97_generated_days_read_no_less_than_before);
  return UNITY_END();
}
