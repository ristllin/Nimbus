// test_plain_device_tools - engine 2's device, people, models and docs groups (lane E2-P-TOOLS,
// src/agent/tools_plain_device.h) over the device's one-chat binding (chat_binding.h) with a scripted
// Claude head on the real Anthropic wire and a fake card. The handlers are fakes standing for engine
// 1's (the device binds main.cpp's and memory_subsystem.cpp's); the device_control applier is the
// shared one (device_apply.cpp) over fake executors. One test per family:
//   - device: device_status, device_log, ota_status, device_selftest, system_health are listed in the
//     device group behind more and reached through it;
//   - device_control: a volume change applies inside the turn; a restart and a head switch are not
//     run inside it but come back as the turn's deferred effects (run after the reply is sent); a
//     member is refused;
//   - people: the tenant tools reach an admin and are neither listed nor callable for a member;
//   - models: models_list reaches its handler with the model's arguments;
//   - docs: docs_search and docs_read reach their handlers.
#include <unity.h>

#include <cstdlib>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../../src/agent/tools_plain_device.h"
#include "../support/scripted_provider/scripted_provider.h"
#include "nimbus/harness/plain/chat_binding.h"
#include "nimbus/orch/tool_groups.h"
#include "nimbus/orch/tx/card_files.h"

namespace plain = agent::plain;
namespace pd = agent::plaindevice;
namespace sp = harness_test::scripted;
namespace tx = nimbus::orch::tx;
namespace orch = nimbus::orch;

namespace {

constexpr uint64_t kEpoch0 = 1794920520ULL;   // Tue 17 Nov 2026 13:02 UTC

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

// A card that keeps files and folders.
class Card : public tx::CardOps {
 public:
  std::map<std::string, std::string> files;
  std::set<std::string> dirs{"/"};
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
    files[p].assign(d, n);
    return n;
  }
  bool rename(const std::string& a, const std::string& b) override {
    if (!files.count(a) || files.count(b)) return false;
    files[b] = files[a];
    files.erase(a);
    return true;
  }
  bool remove(const std::string& p) override { return files.erase(p) > 0; }
  bool listFiles(const std::string& dir, std::vector<std::string>& names) override {
    const std::string pre = dir + "/";
    for (const auto& kv : files)
      if (kv.first.rfind(pre, 0) == 0 && kv.first.find('/', pre.size()) == std::string::npos)
        names.push_back(kv.first.substr(pre.size()));
    return true;
  }
  bool listNames(const std::string& dir, std::vector<std::string>& names) override {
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

constexpr char kChat[] = "1001";

// The fake handlers: each answers with its name and the arguments it got, and counts its calls.
struct Fakes {
  std::map<std::string, int> calls;
  std::map<std::string, std::string> args;
  pd::Handler named(const std::string& n) {
    return [this, n](ArduinoJson::JsonObjectConst a, const orch::Principal&) {
      calls[n]++;
      std::string s;
      serializeJson(a, s);
      args[n] = s;
      return orch::ToolResult::ok("fake " + n + " " + s);
    };
  }
  pd::Handlers handlers() {
    pd::Handlers h;
    h.status = named("status");
    h.log = named("log");
    h.ota = named("ota");
    h.selftest = named("selftest");
    h.health = named("health");
    h.docsList = named("docsList");
    h.docsSearch = named("docsSearch");
    h.docsRead = named("docsRead");
    h.tenantList = named("tenantList");
    h.tenantSetRole = named("tenantSetRole");
    h.tenantSetQuota = named("tenantSetQuota");
    h.modelsList = named("modelsList");
    return h;
  }
};

// The executors device_control gets: what reached them.
struct Executed {
  int configs = 0, staged = 0, switches = 0;
  int sfxVol = -1;
};

struct Device {
  bool ring = true;   // the board table's LED ring (E2-OWN1)
  bool screenUp = true;   // a ringless board's drawn ring can show
  bool brightOvr = false;
  explicit Device(orch::Role role_ = orch::Role::Admin) : files(card), role(role_) {
    platform.nowMs = [this] { return ms; };
    platform.nowEpoch = [this] { return kEpoch0 + ms / 1000u; };
    platform.delayMs = [this](uint32_t n) { ms += n; };
    platform.freeHeap = [] { return 200000u; };
    platform.allocLarge = [](size_t n) { return std::malloc(n); };
    platform.freeLarge = [](void* p) { std::free(p); };
    model.clock = &ms;
    pd::ControlDeps c;
    c.unattended = [] { return false; };
    c.chat = [] { return std::string(kChat); };
    c.apply = [this] {
      agent::DeviceApplyDeps d;
      d.execConfig = [this](const orch::ValidatedAction& va) {
        exec.configs++;
        if (va.hasSfxVol) exec.sfxVol = va.sfxVol;
        return true;
      };
      d.stageDevice = [this](const orch::ValidatedAction&) { exec.staged++; };
      d.modelIsValid = [](const std::string& p, const std::string& m) { return p == "anthropic" && m == "claude-haiku-4-5"; };
      d.providerHasKey = [](const std::string& p) { return p == "anthropic"; };
      d.setOrchHostModel = [this](const std::string&, const std::string&) {
        exec.switches++;
        return true;
      };
      return d;
    };
    c.lightPlace = [this] {
      return ring ? pd::LightPlace::LedRing : screenUp ? pd::LightPlace::DrawnRing : pd::LightPlace::NotShown;
    };
    c.brightOvr = [this] { return brightOvr; };
    pd::registerDeviceFamilies(reg, fakes.handlers(), c);
    plain::registerMore(reg);   // as the device registers it (src/agent/tools_plain.cpp)
  }

  plain::Status boot() {
    plain::ChatBindingConfig c;
    c.provider = "anthropic";   // E2-R8a: the head slot has no default
    c.host = "api.anthropic.com";
    c.chatKey = kChat;
    c.chatId = kChat;
    c.model = "claude-haiku-5-5";
    c.summarizerModel = "claude-haiku-5-5";
    c.timeZone = "Europe/London";
    c.role = role;
    plain::ChatBindingDeps d;
    d.platform = &platform;
    d.transport = &model;
    d.files = &files;
    d.registry = &reg;
    d.sendPart = [this](const std::string& chat, const std::string& part) {
      sent.push_back(chat + "|" + part);
      return true;
    };
    d.key = [] { return std::string("sk-fake-binding"); };
    binding.reset(new plain::ChatBinding(c, d));
    return binding->boot();
  }

  plain::Status say(const std::string& text) {
    plain::ChatMessage m;
    m.text = text;
    out = plain::TurnOutcome{};
    return binding->turn(m, out);
  }

  // The tool result the head read in its last request.
  const std::string& lastBody() const { return model.last().body; }

  uint32_t ms = 1000;
  Card card;
  agent::Platform platform;
  sp::ScriptedProvider model;
  tx::CardTxFiles files;
  orch::ToolRegistry reg;
  orch::Role role;
  Fakes fakes;
  Executed exec;
  std::unique_ptr<plain::ChatBinding> binding;
  std::vector<std::string> sent;
  plain::TurnOutcome out;
};


// One more call in a turn of its own; the head's next request carries the result.
std::string moreCall(Device& dev, const std::string& argsJson) {
  dev.model.push(sp::call("more", argsJson));
  dev.model.push(sp::say("Done."));
  TEST_ASSERT_TRUE(dev.say("go").ok());
  return dev.lastBody();
}

}  // namespace

void setUp() {}
void tearDown() {}

// The device group: listed behind more and reached through it, engine 1's handlers answering.
static void test_device_family_is_behind_more() {
  Device dev;
  TEST_ASSERT_TRUE(dev.boot().ok());
  const std::string listing = moreCall(dev, R"({"group":"device"})");
  for (const char* n : {"device_status(", "device_log(", "ota_status(", "device_selftest(", "system_health(", "device_control("})
    TEST_ASSERT_TRUE_MESSAGE(has(listing, n), n);
  // E2-OWN1 B1a: the action argument's type and its declared shapes are in the listing, whole, within the cap.
  TEST_ASSERT_TRUE_MESSAGE(has(listing, "action (object): type config: sfxVol 0-100"), listing.c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(listing, "lights: value full|off"), listing.c_str());
  TEST_ASSERT_FALSE_MESSAGE(has(listing, "not shown"), listing.c_str());
  TEST_MESSAGE(("device listing: " + std::to_string(listing.size()) + " B").c_str());
  TEST_ASSERT_TRUE(has(moreCall(dev, R"({"name":"device_status"})"), "fake status"));
  TEST_ASSERT_TRUE(has(moreCall(dev, R"({"name":"device_log","args":{"match":"nvs","lines":5}})"), "fake log"));
  TEST_ASSERT_EQUAL_STRING(R"({"match":"nvs","lines":5})", dev.fakes.args["log"].c_str());
  TEST_ASSERT_TRUE(has(moreCall(dev, R"({"name":"ota_status"})"), "fake ota"));
  TEST_ASSERT_TRUE(has(moreCall(dev, R"({"name":"device_selftest","args":{"audible":false}})"), "fake selftest"));
  TEST_ASSERT_TRUE(has(moreCall(dev, R"({"name":"system_health"})"), "fake health"));
  TEST_ASSERT_EQUAL(1, dev.fakes.calls["status"]);
  TEST_ASSERT_EQUAL(1, dev.fakes.calls["health"]);
  TEST_ASSERT_EQUAL(0, (int)dev.out.deferred.mask);   // a read asks for nothing after the turn
}

// device_control: a setting now; a restart and a head switch only after the reply is sent.
static void test_device_control_applies_now_and_defers_restart_and_switch() {
  Device dev;
  TEST_ASSERT_TRUE(dev.boot().ok());
  const std::string vol = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"config","sfxVol":10}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(vol, "applied: cfg"), vol.c_str());
  TEST_ASSERT_EQUAL(10, dev.exec.sfxVol);
  TEST_ASSERT_EQUAL(0, (int)dev.out.deferred.mask);

  const std::string rb = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"reboot"}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(rb, "applied: reboot") && has(rb, "runs after this reply is sent"), rb.c_str());
  TEST_ASSERT_EQUAL(0, dev.exec.staged);   // never staged inside the turn
  TEST_ASSERT_TRUE(dev.out.deferred.has(plain::Deferred::Restart));
  TEST_ASSERT_EQUAL_STRING("Done.", dev.out.text.c_str());   // the reply still goes first

  moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"orch_model","provider":"anthropic","model":"claude-haiku-4-5"}}})");
  TEST_ASSERT_TRUE(dev.out.deferred.has(plain::Deferred::HeadSwitch));
  TEST_ASSERT_EQUAL_STRING("anthropic/claude-haiku-4-5",
                           dev.out.deferred.arg[static_cast<size_t>(plain::Deferred::HeadSwitch)].c_str());
  TEST_ASSERT_EQUAL(0, dev.exec.switches);   // written after the turn by the device, not here

  const std::string bad = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"orch_model","provider":"anthropic","model":"no-such-model"}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(bad, "orch_model(invalid)"), bad.c_str());
  TEST_ASSERT_EQUAL(0, (int)dev.out.deferred.mask);
}

// E2-BFIX4 (bench 24 Nov, defect 7): Haiku sent {"speaker_volume":1} and read "applied: unsupported", with no hint
// that the key is sfxVol. A key no action reads is not applied, and the answer names the keys the tool takes.
static void test_an_unknown_device_control_key_is_not_applied_and_the_answer_names_the_keys() {
  Device dev;
  TEST_ASSERT_TRUE(dev.boot().ok());
  const std::string r = moreCall(dev, R"({"name":"device_control","args":{"action":{"speaker_volume":1}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(r, "not applied: unsupported; action keys: type config: sfxVol"), r.c_str());
  TEST_ASSERT_FALSE_MESSAGE(has(r, "\"applied: unsupported"), r.c_str());
  const std::string c = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"config","speaker_volume":1}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(c, "not applied: speaker_volume; action keys: type config: sfxVol"), c.c_str());
  TEST_ASSERT_EQUAL(-1, dev.exec.sfxVol);   // nothing set
  const std::string ok = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"config","sfxVol":10}}})");
  TEST_ASSERT_FALSE_MESSAGE(has(ok.substr(ok.rfind("\"tool_result\"")), "action keys"), ok.c_str());   // its own result
}

// E2-CFIX2 (bench 24 Nov, defect 5): "Set the speaker volume to 1" sent {"type":"config","key":"volume",
// "value":1} and read "applied: protected-BLOCKED" (the field "key" ends in "key", a credential's shape)
// with no key list. The key and value form names one knob; "volume" is the speaker volume engine 1's
// own volume command sets (sfxVol); every refusal of a key names the keys the tool takes.
static void test_device_control_takes_volume_in_key_value_form_and_a_refusal_names_the_keys() {
  Device dev;
  TEST_ASSERT_TRUE(dev.boot().ok());
  const std::string r =
      moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"config","key":"volume","value":1}}})");
  TEST_ASSERT_EQUAL_MESSAGE(1, dev.exec.sfxVol, r.c_str());
  TEST_ASSERT_FALSE_MESSAGE(has(r, "protected-BLOCKED"), r.c_str());
  const std::string f = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"config","volume":30}}})");
  TEST_ASSERT_EQUAL_MESSAGE(30, dev.exec.sfxVol, f.c_str());
  const std::string p = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"config","tgToken":"x"}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(p, "not applied: protected-BLOCKED; action keys: type config: sfxVol"), p.c_str());
  const std::string k =
      moreCall(dev, R"({"name":"device_control","args":{"action":{"config":{"key":"antKey","value":"x"}}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(k, "not applied: protected-BLOCKED; action keys: "), k.c_str());
  TEST_ASSERT_EQUAL(30, dev.exec.sfxVol);
}

// E2-REP1 (E2-INT1's finding): the switch after the turn reports what the store did. A refused write
// is not a switch, so the chat is never told a model answers now that does not.
static void test_a_head_switch_the_store_refuses_is_not_reported_done() {
  agent::DeviceApplyDeps d;
  std::vector<std::string> written;
  bool stores = true;
  d.setOrchHostModel = [&](const std::string& p, const std::string& m) {
    written.push_back(p + "/" + m);
    return stores;
  };
  TEST_ASSERT_TRUE(pd::switchHeadWith("openai/gpt-5.6-luna", d));
  stores = false;   // NVS full: the host or the model write refused
  TEST_ASSERT_FALSE(pd::switchHeadWith("openai/gpt-5.6-luna", d));
  TEST_ASSERT_EQUAL(2, (int)written.size());
  TEST_ASSERT_FALSE(pd::switchHeadWith("no-slash", d));   // no write for another shape
  TEST_ASSERT_EQUAL(2, (int)written.size());
  TEST_ASSERT_FALSE(pd::switchHeadWith("openai/gpt-5.6-luna", agent::DeviceApplyDeps{}));
}

static void test_device_control_refuses_a_member() {
  Device dev(orch::Role::User);
  TEST_ASSERT_TRUE(dev.boot().ok());
  const std::string r = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"reboot"}}})");
  TEST_ASSERT_FALSE(has(r, "applied: reboot"));
  TEST_ASSERT_EQUAL(0, (int)dev.out.deferred.mask);
  TEST_ASSERT_EQUAL(0, dev.exec.staged);
}

// Lane E2-SPD1: device_control's spending figures over a fake store. The owner writing now sets a warning and a
// lowered or new cap at once; a cap's raise or removal is never set: it becomes the /budget proposal the owner must
// confirm by typing; a member, an unattended turn (a routine), a group, hold-to-talk or a mixed action changes nothing.
namespace {
struct FakeSpend {
  uint64_t v[nimbus::orch::kSpendFigureCount] = {0, 0, 0, 0};
  int sets = 0, proposals = 0;
  bool lastDay = false, voiceNote = false;
  uint64_t lastMicro = 0;
  std::vector<std::string> told;   // the device lines the owner got
  pd::SpendControl deps();
};
FakeSpend* g_fake = nullptr;
pd::SpendControl FakeSpend::deps() {
  g_fake = this;
  pd::SpendControl c;
  c.current = [](int k) { return g_fake->v[k]; };
  c.set = [](int k, uint64_t m) {
    g_fake->v[k] = m;
    ++g_fake->sets;
    return true;
  };
  // The device binds budget::changeAllowed: the product rule with the turn's voice-note flag.
  c.allowed = [](const std::string& chat) { return nimbus::orch::spendChangeAllowed(chat, g_fake->voiceNote); };
  c.propose = [](const std::string&, bool day, uint64_t micro) {
    ++g_fake->proposals;
    g_fake->lastDay = day;
    g_fake->lastMicro = micro;
    return true;
  };
  c.applied = [](const std::string&, const std::string& what) { g_fake->told.push_back(what); };
  return c;
}
std::string spendCall(FakeSpend& f, const char* action, orch::Role role = orch::Role::Admin, bool unattended = false,
                      const std::string& chat = "1001") {
  pd::ControlDeps c;
  c.spend = f.deps();
  orch::Principal who;
  who.ns = "owner";
  who.role = role;
  who.owner = role == orch::Role::Admin;
  ArduinoJson::JsonDocument a;
  deserializeJson(a, std::string(R"({"action":)") + action + "}");
  const orch::ToolResult r =
      pd::deviceControl(a.as<ArduinoJson::JsonObjectConst>(), who, unattended, chat, agent::DeviceApplyDeps{}, &c);
  return r.output + r.error;
}
}  // namespace

static void test_e2spd1_spending_figures_from_the_chat() {
  FakeSpend f;
  f.v[nimbus::orch::kFigDailyCap] = 10 * 1000000ULL;
  f.v[nimbus::orch::kFigSpendCeil] = 20 * 1000000ULL;
  f.v[nimbus::orch::kFigMonthWarn] = 30 * 1000000ULL;
  // Warnings and a lowered or new cap: at once, with the change record's words told to the owner; 0 reads as the
  // declaration's 0 (the built-in warning), never "$0.00".
  std::string s = spendCall(f, R"({"type":"config","dailyWarn":500,"monthWarn":0})");
  TEST_ASSERT_EQUAL_STRING("applied: dailyWarn $5.00\napplied: monthWarn 0", s.c_str());
  TEST_ASSERT_EQUAL(2, (int)f.told.size());
  TEST_ASSERT_EQUAL_STRING("Daily spend warning set to $5.00 by the assistant", f.told[0].c_str());
  TEST_ASSERT_EQUAL_STRING("Monthly spend warning back to the built-in rule (80% of the monthly ceiling), by the assistant",
                           f.told[1].c_str());
  s = spendCall(f, R"({"config":{"dailyCap":800}})");
  TEST_ASSERT_EQUAL_STRING("applied: dailyCap $8.00", s.c_str());
  s = spendCall(f, R"({"type":"config","key":"spendCeil","value":1500})");   // the keyed form
  TEST_ASSERT_EQUAL_STRING("applied: spendCeil $15.00", s.c_str());
  TEST_ASSERT_EQUAL(4, f.sets);
  TEST_ASSERT_EQUAL(0, f.proposals);
  // The same value again: applied, but no change to record or tell.
  const size_t told = f.told.size();
  TEST_ASSERT_EQUAL_STRING("applied: dailyWarn $5.00", spendCall(f, R"({"type":"config","dailyWarn":500})").c_str());
  TEST_ASSERT_EQUAL(told, f.told.size());
  f.sets = 4;
  // A raise and a removal: the device sends the owner its proposal; nothing is set.
  s = spendCall(f, R"({"type":"config","dailyCap":900})");
  TEST_ASSERT_EQUAL_STRING("not applied: dailyCap (sent to the owner)", s.c_str());
  TEST_ASSERT_TRUE(f.lastDay && f.lastMicro == 9 * 1000000ULL);
  s = spendCall(f, R"({"type":"config","spendCeil":0})");
  TEST_ASSERT_FALSE(f.lastDay);
  TEST_ASSERT_EQUAL_UINT64(0, f.lastMicro);
  TEST_ASSERT_EQUAL(2, f.proposals);
  TEST_ASSERT_EQUAL(4, f.sets);
  TEST_ASSERT_EQUAL_UINT64(8 * 1000000ULL, f.v[nimbus::orch::kFigDailyCap]);
  // A cap with none set yet is a new stop: at once; under 1 USD refused.
  f.v[nimbus::orch::kFigDailyCap] = 0;
  TEST_ASSERT_EQUAL_STRING("applied: dailyCap $25.00", spendCall(f, R"({"type":"config","dailyCap":2500})").c_str());
  TEST_ASSERT_EQUAL_STRING("not applied: dailyCap", spendCall(f, R"({"type":"config","dailyCap":50})").c_str());
  TEST_ASSERT_EQUAL_UINT64(25 * 1000000ULL, f.v[nimbus::orch::kFigDailyCap]);
  // Not cents: refused.
  TEST_ASSERT_EQUAL_STRING("not applied: dailyWarn", spendCall(f, R"({"type":"config","dailyWarn":-5})").c_str());
  TEST_ASSERT_EQUAL_STRING("not applied: dailyWarn", spendCall(f, R"({"type":"config","dailyWarn":"500"})").c_str());
  // Who may: never a member, an unattended turn (a routine), a group, hold-to-talk, a voice note or no chat; never
  // mixed with another knob. (A sub-agent runs at its provider with no device tool: plain/agents.h.)
  const int sets = f.sets;
  TEST_ASSERT_FALSE(has(spendCall(f, R"({"type":"config","dailyWarn":100})", orch::Role::User), "applied: d"));
  TEST_ASSERT_TRUE(has(spendCall(f, R"({"type":"config","dailyWarn":100})", orch::Role::Admin, true), "not applied: "));
  for (const char* chat : {"-100200", "voice", ""})
    TEST_ASSERT_EQUAL_STRING_MESSAGE("not applied: dailyWarn",
                                     spendCall(f, R"({"type":"config","dailyWarn":100})", orch::Role::Admin, false, chat).c_str(),
                                     chat);
  f.voiceNote = true;
  TEST_ASSERT_EQUAL_STRING("not applied: dailyCap", spendCall(f, R"({"type":"config","dailyCap":100})").c_str());
  f.voiceNote = false;
  TEST_ASSERT_EQUAL_STRING("applied: dailyWarn $1.00",
                           spendCall(f, R"({"type":"config","dailyWarn":100})", orch::Role::Admin, false, "web").c_str());
  s = spendCall(f, R"({"type":"config","dailyWarn":100,"sfxVol":5})");
  TEST_ASSERT_TRUE_MESSAGE(s.rfind("not applied: ; action keys: type config", 0) == 0, s.c_str());
  TEST_ASSERT_EQUAL(sets + 1, f.sets);
  TEST_ASSERT_EQUAL(2, f.proposals);
}

// people: the admin manages roles by conversation; a member sees no people tool and cannot call one.
static void test_people_family_is_admin_only() {
  Device owner;
  TEST_ASSERT_TRUE(owner.boot().ok());
  TEST_ASSERT_TRUE(has(moreCall(owner, R"({"group":"people"})"), "tenant_set_role("));
  const std::string set = moreCall(owner, R"({"name":"tenant_set_role","args":{"chat":"2002","role":"guest"}})");
  TEST_ASSERT_TRUE_MESSAGE(has(set, "fake tenantSetRole"), set.c_str());
  TEST_ASSERT_TRUE(has(moreCall(owner, R"({"name":"tenant_list"})"), "fake tenantList"));

  Device member(orch::Role::User);
  TEST_ASSERT_TRUE(member.boot().ok());
  TEST_ASSERT_FALSE(has(moreCall(member, R"({"group":"people"})"), "tenant_"));
  moreCall(member, R"({"name":"tenant_set_role","args":{"chat":"2002","role":"admin"}})");
  TEST_ASSERT_EQUAL(0, member.fakes.calls["tenantSetRole"]);
}

static void test_models_family_reaches_models_list() {
  Device dev;
  TEST_ASSERT_TRUE(dev.boot().ok());
  TEST_ASSERT_TRUE(has(moreCall(dev, R"({"group":"models"})"), "models_list("));
  TEST_ASSERT_TRUE(has(moreCall(dev, R"({"name":"models_list","args":{"provider":"anthropic","query":"haiku"}})"), "fake modelsList"));
  TEST_ASSERT_EQUAL_STRING(R"({"provider":"anthropic","query":"haiku"})", dev.fakes.args["modelsList"].c_str());
}

static void test_docs_family_reaches_search_and_read() {
  Device dev;
  TEST_ASSERT_TRUE(dev.boot().ok());
  TEST_ASSERT_TRUE(has(moreCall(dev, R"({"group":"docs"})"), "docs_search("));
  TEST_ASSERT_TRUE(has(moreCall(dev, R"({"name":"docs_search","args":{"query":"volume"}})"), "fake docsSearch"));
  TEST_ASSERT_TRUE(has(moreCall(dev, R"({"name":"docs_read","args":{"id":"sound"}})"), "fake docsRead"));
  TEST_ASSERT_TRUE(has(moreCall(dev, R"({"name":"docs_list"})"), "fake docsList"));
}

// The deferral code: what a tool asks for and nothing else.
static void test_deferred_code_round_trip() {
  plain::Deferred d = plain::Deferred::None;
  std::string arg;
  TEST_ASSERT_TRUE(plain::deferredFromCode(plain::deferredCode(plain::Deferred::Restart), d, arg));
  TEST_ASSERT_TRUE(d == plain::Deferred::Restart && arg.empty());
  TEST_ASSERT_TRUE(plain::deferredFromCode(plain::deferredCode(plain::Deferred::HeadSwitch, "anthropic/x"), d, arg));
  TEST_ASSERT_TRUE(d == plain::Deferred::HeadSwitch && arg == "anthropic/x");
  for (const char* c : {"", "stored", "deferred:", "deferred:0", "deferred:9", "deferred:3x"})
    TEST_ASSERT_FALSE_MESSAGE(plain::deferredFromCode(c, d, arg), c);
}

// E2-OWN1 (B1b): any tool's argument of the wrong JSON type is refused before its handler, with the argument's name,
// the type it must be and its declared description; bench 15 Dec, 11 of 11 fresh chats sent {"action":"led"} first.
static void test_a_wrong_type_argument_is_refused_with_its_type_and_description() {
  Device dev;
  TEST_ASSERT_TRUE(dev.boot().ok());
  const std::string s = moreCall(dev, R"({"name":"device_control","args":{"action":"led"}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "action must be an object: type config: sfxVol 0-100"), s.c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(s, "lights: value full|off"), s.c_str());
  TEST_ASSERT_EQUAL(0, dev.exec.staged);
  // Any tool: an integer sent as text never reaches the handler.
  const std::string l = moreCall(dev, R"({"name":"device_log","args":{"match":"nvs","lines":"5"}})");
  TEST_ASSERT_TRUE_MESSAGE(has(l, "lines must be an integer"), l.c_str());
  TEST_ASSERT_EQUAL(0, dev.fakes.calls["log"]);
  // A whole number with a fraction part and a null optional argument are read as before.
  TEST_ASSERT_TRUE(has(moreCall(dev, R"({"name":"device_log","args":{"lines":5.0,"match":null}})"), "fake log"));
  TEST_ASSERT_EQUAL(1, dev.fakes.calls["log"]);
}

// E2-OWN1 (B1c): a led or lights action is applied as written or refused with the action's choices, never coerced
// (bench 15 Dec: "blink" and "color" were applied as a solid default blue); the result names what was applied, and
// on a device with no LED ring, where it shows.
static void test_led_and_lights_are_never_coerced_and_the_result_says_what_was_applied() {
  Device dev;
  TEST_ASSERT_TRUE(dev.boot().ok());
  for (const char* bad : {R"({"type":"led","color":"blue","mode":"blink"})", R"({"led":"blink"})", R"({"led":"on"})",
                          R"({"type":"led","mode":"blink"})", R"({"type":"led","r":300})", R"({"type":"lights","value":"on"})",
                          R"({"lights":"on"})", R"({"led":{"mode":"strobe"}})"}) {
    const std::string s = moreCall(dev, std::string(R"({"name":"device_control","args":{"action":)") + bad + "}}");
    TEST_ASSERT_TRUE_MESSAGE(has(s, "not applied: l"), (std::string(bad) + " -> " + s.substr(s.size() > 900 ? s.size() - 900 : 0)).c_str());
    TEST_ASSERT_TRUE_MESSAGE(has(s, "action keys: type config"), bad);
  }
  TEST_ASSERT_EQUAL(0, dev.exec.staged);
  std::string s = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"led","mode":"flash","r":255,"g":0,"b":0}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "applied: led flash, colour 255,0,0"), s.c_str());
  TEST_ASSERT_FALSE_MESSAGE(has(s, "status screen"), s.c_str());
  s = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"led"}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "applied: led solid, colour 0,120,255"), s.c_str());
  s = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"lights"}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "applied: lights full"), s.c_str());
  TEST_ASSERT_EQUAL(3, dev.exec.staged);
  dev.ring = false;   // a board with no LED ring: the result says where it shows
  s = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"led","mode":"pulse","brightness":40}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "applied: led pulse, colour 0,120,255, brightness 40, on the status screen's drawn ring (no LED ring)"), s.c_str());
}

// E2-OWN1 review (args-4..9, item 11): the brightness the device will show; the off words read; a sibling key and an
// unknown type beside the keyed form named; a null field unset; a number sent as text told its type; nothing said
// about where a light shows on a ringless device whose screen is down.
static void test_e2own1_review_lights_say_what_shows_and_name_what_is_not_read() {
  Device dev;
  TEST_ASSERT_TRUE(dev.boot().ok());
  std::string s = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"led","mode":"solid","brightness":255}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "brightness 153"), s.c_str());   // the 60% cap
  dev.brightOvr = true;
  s = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"led","mode":"solid","brightness":255}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "brightness 255"), s.c_str());
  for (const char* off : {"none", "clear", "dark", "black"}) {
    s = moreCall(dev, std::string(R"({"name":"device_control","args":{"action":{"type":"led","mode":")") + off + R"("}}})");
    TEST_ASSERT_TRUE_MESSAGE(has(s, "applied: lights off"), off);
  }
  s = moreCall(dev, R"({"name":"device_control","args":{"action":{"led":{"mode":"flash"},"duration":5}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "not applied: duration"), s.c_str());
  s = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"blink","led":{"mode":"flash"}}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "not applied: type"), s.c_str());
  s = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"led","mode":"flash","r":null}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "applied: led flash"), s.c_str());
  s = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"led","r":"200"}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "led r must be an integer: 0-255"), s.c_str());
  dev.ring = false;
  dev.screenUp = false;
  s = moreCall(dev, R"({"name":"device_control","args":{"action":{"type":"led","mode":"flash"}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "applied: led flash") && !has(s, "status screen"), s.c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_device_family_is_behind_more);
  RUN_TEST(test_device_control_applies_now_and_defers_restart_and_switch);
  RUN_TEST(test_device_control_refuses_a_member);
  RUN_TEST(test_e2spd1_spending_figures_from_the_chat);
  RUN_TEST(test_an_unknown_device_control_key_is_not_applied_and_the_answer_names_the_keys);
  RUN_TEST(test_device_control_takes_volume_in_key_value_form_and_a_refusal_names_the_keys);
  RUN_TEST(test_people_family_is_admin_only);
  RUN_TEST(test_models_family_reaches_models_list);
  RUN_TEST(test_docs_family_reaches_search_and_read);
  RUN_TEST(test_deferred_code_round_trip);
  RUN_TEST(test_a_head_switch_the_store_refuses_is_not_reported_done);
  RUN_TEST(test_a_wrong_type_argument_is_refused_with_its_type_and_description);
  RUN_TEST(test_led_and_lights_are_never_coerced_and_the_result_says_what_was_applied);
  RUN_TEST(test_e2own1_review_lights_say_what_shows_and_name_what_is_not_read);
  return UNITY_END();
}
