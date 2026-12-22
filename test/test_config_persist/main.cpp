// test_config_persist - what a restart keeps (lane E2-FIX611, v6.1.0). The PRODUCT store of the pinned parameter values
// (src/sys/config_nvs.cpp, with its settings-storage gate src/sys/nvs_guard.cpp) and the PRODUCT staging of a change
// (nimbus/param_stage.h), compiled whole on the host over a settings partition of real size (test/support/device_fakes/
// nvs.h) and a memory card that is there, is not there, or sits in the other kind of slot. The classes:
//   - every parameter, at both ends of its range, on every board, with and without a card, is saved and read back;
//   - a save that does not land is told and changes nothing;
//   - the old card copy (releases before v6.1.0, SPI-card boards) is taken over once, and never wins again;
//   - every reset (the page's, the display's, the factory reset's) holds after a restart, whatever the card still holds.
#include <unity.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <regex>
#include <string>
#include <vector>

#include "freertos/task.h"
#include "nimbus/config_store.h"
#include "nimbus/orch/settings_table.h"
#include "nimbus/param_stage.h"
#include "nimbus/profile.h"
#include "nimbus/store/moved_store.h"

#include "../../src/sys/config_nvs.cpp"
#include "../../src/sys/nvs_guard.cpp"

using namespace nimbus;
namespace os = nimbus::orch::settings;

// ---- the board and its card ---------------------------------------------------------------------------------------
namespace slot {
enum class Kind { Spi, Sdmmc };
bool present = true;                             // a card is in the slot and mounted
std::map<std::string, std::string> blobs;        // /memory/blob/<name>.bin on it
int reads = 0;
solide::Board board;
}  // namespace slot

namespace solide {
const Board& board() { return slot::board; }
namespace memory {
// solide::memory as the driver has it: the typed half is the settings partition, the blob half the SPI card's object
// (on an SDMMC board nothing ever mounted that object, so it reads and writes nothing there).
static bool s_open = false;
static bool spiCard() { return slot::present && slot::board.sdKind == SdKind::Spi; }
bool begin(const char*) { return s_open = devfake::nvs().open; }
bool ok() { return s_open; }
String getString(const char* k, const String& d) {
  const auto it = devfake::nvs().kv.find(k);
  return s_open && it != devfake::nvs().kv.end() && !it->second.isInt ? String(it->second.s) : d;
}
int32_t getInt(const char* k, int32_t d) {
  const auto it = devfake::nvs().kv.find(k);
  return s_open && it != devfake::nvs().kv.end() && it->second.isInt ? it->second.i : d;
}
bool setString(const char* k, const String& v) { return s_open && (devfake::nvs().putStr(k, v.std()) || v.isEmpty()); }
bool setInt(const char* k, int32_t v) { return s_open && devfake::nvs().putInt(k, v); }
bool has(const char* k) { return s_open && devfake::nvs().kv.count(k); }
bool eraseKey(const char* k) { return s_open && devfake::nvs().kv.erase(k); }
bool putBlob(const char* n, const uint8_t* d, size_t len) {
  if (!spiCard()) return false;
  slot::blobs[n] = std::string((const char*)d, len);
  return true;
}
size_t getBlob(const char* n, uint8_t* out, size_t max) {
  ++slot::reads;
  if (!spiCard() || !slot::blobs.count(n)) return 0;
  const std::string& b = slot::blobs[n];
  const size_t len = std::min(max, b.size());
  std::memcpy(out, b.data(), len);
  return len;
}
}  // namespace memory
}  // namespace solide

namespace nimbus {
namespace errlog {
void append(const std::string&, const char*) {}
}  // namespace errlog
}  // namespace nimbus

namespace {
constexpr char kKey[] = "nimbus_pins";      // the key on every device from v6.1.0 on: never renamed
constexpr char kOldBlob[] = "nimbus_cfg";   // the card copy older releases wrote

struct Lock {   // the config lock's guard: a save under it would run with interrupts off
  static int held;
  Lock() { ++held; }
  ~Lock() { --held; }
};
int Lock::held = 0;

struct Device {   // one running device: the live config, the staged changes, the battery mode
  Config live;
  ParamStage stage;
  Selector sel;
  // The page or the assistant changes a value (webui.cpp's stagePins); then the main task's pass (loopWeb, onChanged).
  bool post(uint16_t params, Staged act, int32_t v) {
    return stage.stage<Lock>(live, params, act, v, [this](Config& next) {
      TEST_ASSERT_EQUAL_MESSAGE(0, Lock::held, "a save under the config lock");
      next.setProfile(sel.user());
      return sys::savePins(next);
    });
  }
  bool set(Param p, int32_t v) { return post(ParamStage::maskOf(p), Staged::Set, v); }
  void pass() { stage.drain<Lock>(live); }
  // The battery mode as the page stores and stages it (webui.cpp stageMainSetting).
  bool haveProf = false;
  ProfileId pendProf = ProfileId::Balanced;
  bool postProfile(ProfileId p) {
    if (!sys::saveProfile(p)) return false;
    pendProf = p;
    return haveProf = true;
  }
  // The main task's own save (main.cpp's persistConfig: the display's menu, a low battery, every web change), which first
  // takes what is staged (webui.cpp takeStaged, lane E2-SML2).
  bool persist() {
    if (haveProf) sel.setUser(pendProf);
    stage.drain<Lock>(live);
    Config c = live;
    c.setProfile(sel.user());
    return sys::saveConfig(c);
  }
};

// A restart: only the partition and the card are left.
Device boot() {
  sys::s_pinsStored = true;
  sys::setNvsStarved(false);
  solide::memory::s_open = false;
  solide::memory::begin("solide");
  Device d;
  sys::loadConfig(d.live);
  d.sel.setUser(d.live.profile());
  return d;
}

uint16_t allParams() { return uint16_t((1u << kParamCount) - 1); }
bool stored(const char* k) { return devfake::nvs().kv.count(k) != 0; }
int pinned(const Config& c) {
  int n = 0;
  for (int i = 0; i < kParamCount; ++i) n += c.hasOverride(Param(i));
  return n;
}
std::string blobOf(const Config& c) {
  uint8_t b[kConfigMaxBytes];
  return std::string((const char*)b, serializeConfig(c, b, sizeof b));
}
Config pins(Param p, int32_t v) {
  Config c;
  c.setOverride(p, v);
  return c;
}

void factoryDevice(slot::Kind kind, bool present) {
  devfake::nvs() = devfake::Nvs();
  slot::board = solide::Board();
  slot::board.sdKind = kind == slot::Kind::Spi ? solide::SdKind::Spi : solide::SdKind::Sdmmc;
  slot::present = present;
  slot::blobs.clear();
  slot::reads = 0;
}

struct Board { slot::Kind kind; bool present; const char* name; };
const Board kBoards[] = {{slot::Kind::Spi, true, "SPI card"},
                         {slot::Kind::Spi, false, "SPI slot, no card"},
                         {slot::Kind::Sdmmc, true, "SDMMC card"},
                         {slot::Kind::Sdmmc, false, "SDMMC slot, no card"}};

std::string slurp(const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return std::string();
  std::string out;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
  std::fclose(f);
  return out;
}
}  // namespace

void setUp() { factoryDevice(slot::Kind::Spi, true); }
void tearDown() {}

// ---- A: saved and read back, on every board -------------------------------------------------------------------------
static void test_every_param_survives_a_restart_on_every_board() {
  for (const Board& b : kBoards) {
    for (int i = 0; i < kParamCount; ++i) {
      const Param p = Param(i);
      const ParamMeta m = paramMeta(p);
      for (const int32_t v : {m.min, m.max}) {
        for (const bool fromPage : {true, false}) {   // the page and the assistant, or the display's menu
          factoryDevice(b.kind, b.present);
          const std::string what = std::string(b.name) + ", " + paramName(p) + " = " + std::to_string(v);
          Device d = boot();
          if (fromPage) {
            TEST_ASSERT_TRUE_MESSAGE(d.set(p, v), what.c_str());   // answered "saved": from here a power cut keeps it
          } else {
            d.live.setOverride(p, v);
            TEST_ASSERT_TRUE_MESSAGE(d.persist(), what.c_str());
          }
          d = boot();
          TEST_ASSERT_TRUE_MESSAGE(d.live.hasOverride(p), what.c_str());
          TEST_ASSERT_EQUAL_INT32_MESSAGE(v, d.live.effective(p), what.c_str());
          TEST_ASSERT_EQUAL_MESSAGE(1, pinned(d.live), what.c_str());
        }
      }
    }
  }
}

static void test_every_param_at_once_and_the_battery_mode() {
  for (const Board& b : kBoards) {
    factoryDevice(b.kind, b.present);
    Device d = boot();
    d.sel.setUser(ProfileId::Desk);
    for (int i = 0; i < kParamCount; ++i) TEST_ASSERT_TRUE(d.set(Param(i), paramMeta(Param(i)).max));   // no pass between
    d.pass();
    TEST_ASSERT_TRUE(d.persist());
    TEST_ASSERT_TRUE(sys::saveMode(sys::Mode::Orchestrator));
    // The most it can cost, in entries of 32 bytes.
    TEST_ASSERT_EQUAL_size_t(6, devfake::Nvs::entries(devfake::nvs().kv[kKey]));
    d = boot();
    TEST_ASSERT_EQUAL(int(ProfileId::Desk), int(d.live.profile()));
    TEST_ASSERT_EQUAL(int(sys::Mode::Orchestrator), int(sys::loadMode(sys::Mode::Notifier)));   // the operating mode too
    TEST_ASSERT_EQUAL(kParamCount, pinned(d.live));
    for (int i = 0; i < kParamCount; ++i) TEST_ASSERT_EQUAL_INT32(paramMeta(Param(i)).max, d.live.effective(Param(i)));
  }
  // The six values of the owner's page (LED, pace, cursor, refresh, alert, hold): four entries.
  factoryDevice(slot::Kind::Sdmmc, false);
  Device d = boot();
  for (Param p : {Param::RingBrightness, Param::CoalesceMs, Param::DwellMs, Param::TelemetryPeriodS, Param::TgLowBattPing,
                  Param::AttnHoldMs})
    TEST_ASSERT_TRUE(d.set(p, paramMeta(p).max));
  TEST_ASSERT_EQUAL_size_t(4, devfake::Nvs::entries(devfake::nvs().kv[kKey]));
  // A device where nothing is pinned spends nothing.
  factoryDevice(slot::Kind::Spi, true);
  d = boot();
  TEST_ASSERT_TRUE(d.persist());
  TEST_ASSERT_FALSE(stored(kKey));
}

// ---- C: a save that does not land is told, and changes nothing --------------------------------------------------------
static void test_a_full_store_refuses_truthfully() {
  for (const size_t leave : {(size_t)0, (size_t)1, (size_t)nimbus::store::kNvsReserveEntries}) {
    factoryDevice(slot::Kind::Sdmmc, false);
    Device d = boot();
    TEST_ASSERT_TRUE(d.set(Param::AttnHoldMs, 60000));
    d.pass();
    devfake::nvs().fill(leave);
    const uint32_t fails = sys::persistFailures();
    sys::SaveScope save;   // the web route's, open around the write: it answers 507 storage_full
    const uint16_t several = ParamStage::maskOf(Param::RingBrightness) | ParamStage::maskOf(Param::DwellMs) |
                             ParamStage::maskOf(Param::CoalesceMs) | ParamStage::maskOf(Param::TelemetryPeriodS);
    TEST_ASSERT_FALSE(d.post(several, Staged::Set, 300));   // four more values take one more entry
    TEST_ASSERT_TRUE(save.failed());
    TEST_ASSERT_EQUAL_UINT32(fails + 1, sys::persistFailures());
    TEST_ASSERT_EQUAL_STRING(kKey, sys::lastPersistFailKey().c_str());
    d.pass();   // nothing was staged: the value in force is the stored one
    TEST_ASSERT_EQUAL(1, pinned(d.live));
    d = boot();
    TEST_ASSERT_EQUAL(1, pinned(d.live));
    TEST_ASSERT_EQUAL_INT32(60000, d.live.effective(Param::AttnHoldMs));
    // The value itself can still change, and the pins can go: neither needs a free entry.
    TEST_ASSERT_TRUE(d.set(Param::AttnHoldMs, 90000));
    d.pass();
    d = boot();
    TEST_ASSERT_EQUAL_INT32(90000, d.live.effective(Param::AttnHoldMs));
    TEST_ASSERT_TRUE(d.post(allParams(), Staged::Clear, 0));
    d.pass();
    d = boot();
    TEST_ASSERT_EQUAL(0, pinned(d.live));
  }
}

static void test_a_partition_that_does_not_open_is_told() {
  devfake::nvs().open = false;
  Device d = boot();
  sys::SaveScope save;
  TEST_ASSERT_FALSE(d.set(Param::AttnHoldMs, 60000));
  TEST_ASSERT_TRUE(save.failed());
  d.live.setOverride(Param::AttnHoldMs, 60000);
  TEST_ASSERT_FALSE(d.persist());
  TEST_ASSERT_FALSE(sys::saveMode(sys::Mode::Notifier));
  for (const sys::Mode def : {sys::Mode::Notifier, sys::Mode::Orchestrator})
    TEST_ASSERT_EQUAL(int(def), int(sys::loadMode(def)));   // the caller's default
}

// A value in force that is not stored (a change on the display the full store refused, an old card copy with no room) is
// no "unchanged": set again on the page or by the assistant, it is written, and the answer is the write's.
Device* g_dev = nullptr;
os::Writer writer() {   // webui.cpp's (mainSettingValue, stageMainSetting)
  os::Writer w;
  w.get = [](os::Id, const std::string& key, os::Value& out) {
    const int p = std::atoi(key.c_str() + 2);
    return sys::pinsStored() && os::paramValue(g_dev->live, p, g_dev->stage.act(Param(p)), g_dev->stage.value(Param(p)), false, out.i);
  };
  w.set = [](os::Id, const std::string& key, const os::Value& v, std::string&) {
    return g_dev->set(Param(std::atoi(key.c_str() + 2)), v.i);
  };
  return w;
}
os::Outcome byPage(const char* key, int32_t v) {
  std::string err;
  os::Value val;
  val.i = v;
  return os::write(*os::find(key), key, val, writer(), err);
}
os::Outcome byAssistant(const char* json) {
  JsonDocument d;
  deserializeJson(d, json);
  os::Caller c;
  c.owner = true;
  c.chat = "1001";
  os::Run run;
  os::run(d.as<JsonObjectConst>(), c, writer(), run);
  TEST_ASSERT_EQUAL_size_t(1, run.steps.size());
  return run.steps[0].outcome;
}
static void test_a_value_in_force_but_not_stored_is_never_answered_as_saved() {
  for (const bool fromCard : {false, true}) {
    factoryDevice(slot::Kind::Spi, fromCard);
    if (fromCard) slot::blobs[kOldBlob] = blobOf(pins(Param::RingBrightness, 40));
    devfake::nvs().fill(9);
    Device d = boot();
    g_dev = &d;
    if (!fromCard) {
      d.live.setOverride(Param::RingBrightness, 40);   // the display's menu
      TEST_ASSERT_FALSE(d.persist());
    }
    TEST_ASSERT_EQUAL_INT32(40, d.live.effective(Param::RingBrightness));
    TEST_ASSERT_FALSE(sys::pinsStored());
    TEST_ASSERT_EQUAL(int(os::Outcome::NotSaved), int(byPage("p_1", 40)));
    TEST_ASSERT_EQUAL(int(os::Outcome::NotSaved), int(byAssistant(R"({"type":"config","p_1":40})")));
    // With room it is written, and only then is the same value unchanged.
    devfake::nvs().capacity += 100;
    TEST_ASSERT_EQUAL(int(os::Outcome::Applied), int(byAssistant(R"({"type":"config","p_1":40})")));
    TEST_ASSERT_TRUE(sys::pinsStored());
    d.pass();
    TEST_ASSERT_EQUAL(int(os::Outcome::Unchanged), int(byPage("p_1", 40)));
    slot::blobs.clear();
    TEST_ASSERT_EQUAL_INT32(40, boot().live.effective(Param::RingBrightness));
  }
  TEST_ASSERT_TRUE(slurp("src/net/webui.cpp").find("if (!inForce && !sys::pinsStored()) return false;") != std::string::npos);
}

// "Reset To Defaults" where nothing is pinned and nothing is stored asks for no entry, so a full store does not refuse it.
static void test_nothing_to_reset_needs_no_room() {
  for (const bool present : {true, false}) {
    factoryDevice(slot::Kind::Sdmmc, present);
    devfake::nvs().fill(0);
    Device d = boot();
    sys::SaveScope save;
    TEST_ASSERT_TRUE(d.post(allParams(), Staged::Clear, 0));
    TEST_ASSERT_TRUE(d.post(ParamStage::maskOf(Param::DwellMs), Staged::Clear, 0));
    TEST_ASSERT_FALSE(save.failed());
    TEST_ASSERT_FALSE(stored(kKey));
  }
}

// A change on top of one that is staged and not taken yet keeps both, and a clear staged after a set wins.
static void test_a_change_carries_what_is_staged_before_it() {
  Device d = boot();
  TEST_ASSERT_TRUE(d.set(Param::RingBrightness, 40));
  TEST_ASSERT_TRUE(d.set(Param::AttnHoldMs, 60000));
  TEST_ASSERT_EQUAL(int(Staged::Set), int(d.stage.act(Param::RingBrightness)));
  TEST_ASSERT_EQUAL_INT32(40, d.stage.value(Param::RingBrightness));
  TEST_ASSERT_EQUAL(2, pinned(boot().live));
  TEST_ASSERT_TRUE(d.post(ParamStage::maskOf(Param::RingBrightness), Staged::Clear, 0));
  TEST_ASSERT_EQUAL(1, pinned(boot().live));
  d.pass();
  TEST_ASSERT_FALSE(d.live.hasOverride(Param::RingBrightness));
  TEST_ASSERT_EQUAL_INT32(60000, d.live.effective(Param::AttnHoldMs));
  d.live.setOverride(Param::AttnHoldMs, 90000);   // the display's menu, after the pass
  d.pass();                                        // each staged change is taken once
  TEST_ASSERT_EQUAL_INT32(90000, d.live.effective(Param::AttnHoldMs));
}

// ---- B: the old card copy --------------------------------------------------------------------------------------------
static void test_the_old_card_copy_is_taken_over_once() {
  Config old = pins(Param::AttnHoldMs, 60000);
  old.setOverride(Param::RingBrightness, 40);
  slot::blobs[kOldBlob] = blobOf(old);
  Device d = boot();
  TEST_ASSERT_EQUAL(2, pinned(d.live));
  TEST_ASSERT_TRUE(stored(kKey));
  // From here the card has no say: another copy on it, or no card at all.
  slot::blobs[kOldBlob] = blobOf(pins(Param::RingBrightness, 200));
  slot::reads = 0;
  d = boot();
  TEST_ASSERT_EQUAL(2, pinned(d.live));
  TEST_ASSERT_EQUAL_INT32(40, d.live.effective(Param::RingBrightness));
  TEST_ASSERT_EQUAL_INT(0, slot::reads);
  slot::present = false;
  d = boot();
  TEST_ASSERT_EQUAL_INT32(60000, d.live.effective(Param::AttnHoldMs));
  // v6.0.1, should the owner go back, finds the copy as it left it: this release never writes it.
  slot::present = true;
  slot::blobs[kOldBlob] = blobOf(old);
  TEST_ASSERT_TRUE(d.set(Param::RingBrightness, 90));
  d.pass();
  TEST_ASSERT_TRUE(d.persist());
  TEST_ASSERT_TRUE(blobOf(old) == slot::blobs[kOldBlob]);
}

// The card was out at the first start of this release: its copy is still taken when it is back, unless the owner pinned
// something meanwhile. A copy that pins nothing costs nothing.
static void test_a_card_that_comes_back_later() {
  slot::blobs[kOldBlob] = blobOf(pins(Param::AttnHoldMs, 60000));
  slot::present = false;
  Device d = boot();
  TEST_ASSERT_EQUAL(0, pinned(d.live));
  d.sel.setUser(ProfileId::Desk);
  TEST_ASSERT_TRUE(d.persist());   // a battery mode change: no pin, so nothing that would hide the card's copy
  slot::present = true;
  d = boot();
  TEST_ASSERT_EQUAL_INT32(60000, d.live.effective(Param::AttnHoldMs));
  TEST_ASSERT_EQUAL(int(ProfileId::Desk), int(d.live.profile()));

  factoryDevice(slot::Kind::Spi, true);
  slot::blobs[kOldBlob] = blobOf(Config());
  d = boot();
  TEST_ASSERT_FALSE(stored(kKey));
}

static void test_no_room_for_the_old_copy() {
  slot::blobs[kOldBlob] = blobOf(pins(Param::AttnHoldMs, 60000));
  devfake::nvs().fill(0);
  sys::SaveScope save;
  Device d = boot();
  TEST_ASSERT_EQUAL_INT32(60000, d.live.effective(Param::AttnHoldMs));   // in force, and read again next time
  TEST_ASSERT_TRUE(save.failed());
  TEST_ASSERT_FALSE(stored(kKey));
  // Tried once more by the main loop after its first eviction pass (here it left the store starved: owner values may go
  // down to the floor), it lands: the card is not needed any more.
  devfake::nvs().kv.clear();
  devfake::nvs().fill(12);
  d = boot();
  TEST_ASSERT_FALSE(sys::pinsStored());
  sys::setNvsStarved(true);
  TEST_ASSERT_TRUE(d.persist());
  slot::present = false;
  TEST_ASSERT_EQUAL_INT32(60000, boot().live.effective(Param::AttnHoldMs));
  const std::string src = slurp("src/main.cpp");
  const size_t tick = src.find("  otaupd::tick();");
  const size_t again = src.find("if (!s_pinsRetried && (s_pinsRetried = true) && !sys::pinsStored()) persistConfig();");
  TEST_ASSERT_TRUE(tick != std::string::npos && again != std::string::npos && tick < again);
  slot::present = true;
  devfake::nvs().kv.clear();
  devfake::nvs().fill(0);
  d = boot();
  // The owner's reset cannot be stored either: told, never a silent "done" that the next start undoes.
  d.live.clearAllOverrides();
  TEST_ASSERT_FALSE(d.persist());
}

// The SDMMC slot never held this device's copy (the write always failed there): one on its card is another device's.
static void test_the_sdmmc_board_reads_no_old_copy() {
  factoryDevice(slot::Kind::Sdmmc, true);
  slot::blobs[kOldBlob] = blobOf(pins(Param::AttnHoldMs, 60000));
  TEST_ASSERT_EQUAL(0, pinned(boot().live));
  TEST_ASSERT_EQUAL_INT(0, slot::reads);
}

static void test_an_unknown_version_is_refused_in_both_places() {
  const std::string good = blobOf(pins(Param::AttnHoldMs, 60000));
  std::string next = good;
  next[2] = char(kConfigStoreVersion + 1);
  slot::blobs[kOldBlob] = next;
  TEST_ASSERT_EQUAL(0, pinned(boot().live));
  TEST_ASSERT_FALSE(stored(kKey));
  // In the new place: refused whole, and the card's copy is no stand-in for it.
  slot::blobs[kOldBlob] = good;
  devfake::nvs().putStr(kKey, "4e430301010b60ea0000");
  TEST_ASSERT_EQUAL(0, pinned(boot().live));
  // So is a text that is no config: every cut of a good one, a digit that is none, a param and a mode out of range.
  char text[kConfigTextMax];
  const size_t n = configText(pins(Param::AttnHoldMs, 60000), text);
  TEST_ASSERT_TRUE(n > 0);
  for (size_t cut = 0; cut < n; ++cut) {
    devfake::nvs().putStr(kKey, std::string(text, cut));
    Config out = pins(Param::DwellMs, 77);
    TEST_ASSERT_FALSE(sys::loadConfig(out));
    TEST_ASSERT_EQUAL_INT32(77, out.effective(Param::DwellMs));   // the caller's own, untouched
  }
  for (const char* bad : {"4e43020101zz60ea0000", "4e43020101ff60ea0000", "4e430209010b60ea0000", "nimbus"}) {
    devfake::nvs().putStr(kKey, bad);
    TEST_ASSERT_EQUAL_MESSAGE(0, pinned(boot().live), bad);
  }
  devfake::nvs().putStr(kKey, std::string(500, '0'));
  TEST_ASSERT_EQUAL(0, pinned(boot().live));
  // The frozen form: what a device of v6.1.0 holds for "hold 60000 ms", Balanced.
  devfake::nvs().putStr(kKey, "4e430201010b60ea0000");
  TEST_ASSERT_EQUAL_INT32(60000, boot().live.effective(Param::AttnHoldMs));
}

// ---- the resets: nothing an owner cleared comes back ------------------------------------------------------------------
static void test_no_reset_brings_an_old_value_back() {
  for (const bool cardAtUpgrade : {true, false}) {
    for (int how = 0; how < 3; ++how) {
      factoryDevice(slot::Kind::Spi, cardAtUpgrade);
      slot::blobs[kOldBlob] = blobOf(pins(Param::AttnHoldMs, 60000));
      Device d = boot();
      if (how == 0) {          // the page's or the assistant's "revert overrides"
        TEST_ASSERT_TRUE(d.post(allParams(), Staged::Clear, 0));
        d.pass();
      } else if (how == 1) {   // the display's reset of a device that pinned a value on this release
        TEST_ASSERT_TRUE(d.set(Param::RingBrightness, 90));
        d.pass();
        d.live.clearAllOverrides();
        TEST_ASSERT_TRUE(d.persist());
      } else {                 // the factory reset that keeps the card: the partition erased, then what main.cpp writes back
        devfake::nvs().kv.clear();
        nvs_set_str(1, sys::kPinsKey, sys::kNoPins);
      }
      slot::present = true;
      d = boot();
      TEST_ASSERT_EQUAL_MESSAGE(0, pinned(d.live), ("reset " + std::to_string(how)).c_str());
      TEST_ASSERT_EQUAL(int(how == 2 ? ProfileId::Balanced : d.sel.user()), int(d.live.profile()));
      TEST_ASSERT_TRUE(d.set(Param::DwellMs, 300));   // and the device can pin again
      TEST_ASSERT_EQUAL(1, pinned(boot().live));
    }
  }
  char none[kConfigTextMax];
  TEST_ASSERT_TRUE(configText(Config(), none) > 0);
  TEST_ASSERT_EQUAL_STRING(none, sys::kNoPins);
  // The factory reset writes it, on the partition it just erased.
  const std::string src = slurp("src/main.cpp");
  const size_t at = src.find("static void factoryResetPreserveIdentity() {");
  TEST_ASSERT_TRUE(at != std::string::npos);
  const std::string body = src.substr(at, src.find("\n}\n", at) - at);
  const size_t init = body.find("nvs_flash_init();");
  const size_t mark = body.find("nvs_set_str(h, sys::kPinsKey, sys::kNoPins);");
  const size_t commit = body.find("nvs_commit(h);");
  TEST_ASSERT_TRUE(init != std::string::npos && mark != std::string::npos && commit != std::string::npos);
  TEST_ASSERT_TRUE(init < mark && mark < commit);
}

// ---- D: the class, over the sources ---------------------------------------------------------------------------------
// solide::memory's card half writes through the SPI card's object, which nothing mounts on an SDMMC board: no caller but
// the one read of the old copy. The raw object itself: only the files that are off on such a board, or drive the SPI
// card's own bus.
static void test_no_new_caller_of_the_spi_only_card_store() {
  const std::map<std::string, std::string> reviewed = {
      {"src/sys/config_nvs.cpp", "getBlob"},        // the old copy, read once on an SPI-card board
      {"src/sfx/sound_fx.cpp", "SD."},              // the card's sound packs: off there (cardIsRawSd)
      {"src/sfx/sfx_sync.cpp", "SD."},              // ... and their download
      {"src/sys/card_diag.cpp", "SD."},             // test builds: the SPI card by hand
  };
  const std::regex call(R"re(\b(putBlob|getBlob|putJson|getJson|eraseState)\s*\(|\bSD\.\w+\s*\()re");
  std::map<std::string, int> seen;
  for (const char* root : {"src", "lib", "include"}) {
    for (const auto& e : std::filesystem::recursive_directory_iterator(root)) {
      const std::string path = e.path().generic_string();
      const std::string ext = e.path().extension().string();
      if (!e.is_regular_file() || (ext != ".cpp" && ext != ".h") || path.find("docs_pack") != std::string::npos) continue;
      const std::string text = slurp(path);
      size_t start = 0;
      while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        start = end + 1;
        line = line.substr(0, line.find("//"));
        std::smatch m;
        if (!std::regex_search(line, m, call)) continue;
        const auto it = reviewed.find(path);
        const bool ok = it != reviewed.end() && m[0].str().rfind(it->second, 0) == 0;
        TEST_ASSERT_TRUE_MESSAGE(ok, (path + ": " + line).c_str());
        ++seen[path];
      }
    }
  }
  TEST_ASSERT_EQUAL_size_t(reviewed.size(), seen.size());
  TEST_ASSERT_EQUAL_INT(1, seen["src/sys/config_nvs.cpp"]);
}

// Lane E2-SML2: a change stored and staged after the pass's loopWeb, then a sleep (Power off, the low battery) in the
// same pass: persistConfig saved the older set over it and the chip slept, so after the wake it was gone. Every param
// set and cleared, the battery mode, and all of them at once; what was pinned before stays.
static void test_sml2_a_sleep_right_after_a_change_keeps_it() {
  for (const Board& b : kBoards) {
    factoryDevice(b.kind, b.present);
    for (int i = 0; i < kParamCount; ++i) {
      const Param p = Param(i), other = Param((i + 1) % kParamCount);
      Device d = boot();
      TEST_ASSERT_TRUE(d.set(other, 7));
      d.pass();
      TEST_ASSERT_TRUE(d.set(p, 41));
      TEST_ASSERT_TRUE(d.persist());   // no pass between the two
      Device woke = boot();
      TEST_ASSERT_TRUE_MESSAGE(woke.live.hasOverride(p), b.name);
      TEST_ASSERT_EQUAL_MESSAGE(41, woke.live.effective(p), b.name);
      TEST_ASSERT_EQUAL_MESSAGE(7, woke.live.effective(other), b.name);
      TEST_ASSERT_TRUE(woke.post(ParamStage::maskOf(p), Staged::Clear, 0));
      TEST_ASSERT_TRUE(woke.persist());
      Device again = boot();
      TEST_ASSERT_FALSE_MESSAGE(again.live.hasOverride(p), b.name);
      TEST_ASSERT_TRUE(again.post(allParams(), Staged::Clear, 0));
      again.pass();
    }
    Device d = boot();
    TEST_ASSERT_TRUE(d.postProfile(ProfileId::BatterySaver));
    TEST_ASSERT_TRUE(d.set(Param::DwellMs, 1234));
    TEST_ASSERT_TRUE(d.persist());
    Device woke = boot();
    TEST_ASSERT_TRUE_MESSAGE(woke.live.profile() == ProfileId::BatterySaver, b.name);
    TEST_ASSERT_EQUAL_MESSAGE(1234, woke.live.effective(Param::DwellMs), b.name);
  }
  // The device's own lines (Arduino only): the stages are taken before the set is copied, a stored mode change that
  // waits is not written over, and both sleeps save through persistConfig.
  const std::string web = slurp("src/net/webui.cpp"), app = slurp("src/main.cpp");
  const auto body = [](const std::string& src, const char* head) {
    const size_t at = src.find(head);
    TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, head);
    return src.substr(at, src.find("\n}\n", at) - at);
  };
  const std::string take = body(web, "bool takeStaged() {"), save = body(app, "static void persistConfig() {");
  TEST_ASSERT_TRUE(take.find("if (s_haveProf && s_wc.selector) s_wc.selector->setUser((ProfileId)s_pendProf);") != std::string::npos);
  TEST_ASSERT_TRUE(take.find("s_stage.drain<ConfigLockGuard>(*s_wc.config);") != std::string::npos);
  TEST_ASSERT_TRUE(take.find("return s_haveMode;") != std::string::npos);
  const size_t taken = save.find("const bool modeStored = net::takeStaged();");
  TEST_ASSERT_TRUE(taken != std::string::npos && taken < save.find("Config toSave = g_cfg;"));
  TEST_ASSERT_TRUE(taken < save.find("toSave.setProfile(g_selector.user());"));
  TEST_ASSERT_TRUE(save.find("if (!modeStored)\n    sys::saveMode(") != std::string::npos);
  for (const char* sleep : {"static void enterLowBattSleep() {", "static void enterPowerOffSleep() {"})
    TEST_ASSERT_TRUE_MESSAGE(body(app, sleep).find("persistConfig();") < 40 + std::string(sleep).size(), sleep);
}

// The page and the assistant change a param one way only: saved, then staged; the main task drains it.
static void test_the_web_surface_changes_a_param_only_through_the_stage() {
  const std::string src = slurp("src/net/webui.cpp");
  TEST_ASSERT_TRUE(src.find("sys::savePins(next)") != std::string::npos);
  TEST_ASSERT_TRUE(src.find("s_stage.drain<ConfigLockGuard>(*s_wc.config);") != std::string::npos);
  for (const char* raw : {"setOverride(", "clearOverride(", "clearAllOverrides("})
    TEST_ASSERT_TRUE_MESSAGE(src.find(raw) == std::string::npos, raw);
  // Each verdict of a stage reaches the answer: returned, or left to the route's SaveScope on purpose.
  const std::regex dropped(R"re(\n\s*stagePins\()re");
  TEST_ASSERT_FALSE(std::regex_search(src, dropped));
}

// ---- the stores that moved out of settings storage (C2) -----------------------------
// For EVERY key in nimbus::store::kMovedStores, the device source names its flash file,
// reads the legacy key only through the moved-store load (file, else NVS), and never
// writes it again: the only NVS call that remains is the retire erase. The four
// migration legs (file only, NVS only, both, neither) run per key in test_nvs_full and,
// for the journal's own file store, in test_orch_journal.
static void test_every_moved_key_is_read_through_the_moved_store_rule() {
  struct Owner { const char* key; const char* file; const char* nvsName; };
  const Owner owners[] = {
      {"usgLedger", "src/agent/store.cpp", "AKEY_USAGE_LEDGER"},
      {"scratchB", "src/agent/memory_subsystem.cpp", "kScratchBKey"},
      {"scratch", "src/agent/memory_subsystem.cpp", "kScratchKey"},
      {"j", "src/agent/orch_persist.cpp", "kJournalNs"},
      {"antEnv", "src/agent/store.cpp", "AKEY_ANT_ENVID"},
      {"antAgents", "src/agent/store.cpp", "AKEY_ANT_AGENTMAP"},
  };
  TEST_ASSERT_EQUAL_size_t(sizeof(owners) / sizeof(owners[0]), nimbus::store::kMovedStoreCount);
  for (size_t i = 0; i < nimbus::store::kMovedStoreCount; ++i) {
    const nimbus::store::MovedKey& k = nimbus::store::kMovedStores[i];
    const Owner& o = owners[i];
    TEST_ASSERT_EQUAL_STRING(o.key, k.key);
    const std::string src = slurp(o.file);
    TEST_ASSERT_FALSE_MESSAGE(src.empty(), o.file);
    // The flash file is named in its owner's source.
    TEST_ASSERT_TRUE_MESSAGE(src.find(std::string("\"") + k.path + "\"") != std::string::npos, k.path);
    // No NVS writer names the legacy key (only reads and the retire erase remain).
    for (const char* w : {"putStr(", "putOrClear(", "putStrShrinkSafe(", "putString(", "putBytes(",
                          "setString("}) {
      const std::string call = std::string(w) + o.nvsName;
      TEST_ASSERT_TRUE_MESSAGE(src.find(call) == std::string::npos, call.c_str());
    }
    // It is loaded through the rule (loadMoved, or the journal file store's load()).
    const bool rule = src.find("nimbus::store::loadMoved(") != std::string::npos ||
                      src.find("JournalSource src = load();") != std::string::npos;
    TEST_ASSERT_TRUE_MESSAGE(rule, o.file);
  }
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_every_param_survives_a_restart_on_every_board);
  RUN_TEST(test_every_param_at_once_and_the_battery_mode);
  RUN_TEST(test_a_full_store_refuses_truthfully);
  RUN_TEST(test_a_partition_that_does_not_open_is_told);
  RUN_TEST(test_a_value_in_force_but_not_stored_is_never_answered_as_saved);
  RUN_TEST(test_nothing_to_reset_needs_no_room);
  RUN_TEST(test_a_change_carries_what_is_staged_before_it);
  RUN_TEST(test_the_old_card_copy_is_taken_over_once);
  RUN_TEST(test_a_card_that_comes_back_later);
  RUN_TEST(test_no_room_for_the_old_copy);
  RUN_TEST(test_the_sdmmc_board_reads_no_old_copy);
  RUN_TEST(test_an_unknown_version_is_refused_in_both_places);
  RUN_TEST(test_no_reset_brings_an_old_value_back);
  RUN_TEST(test_no_new_caller_of_the_spi_only_card_store);
  RUN_TEST(test_the_web_surface_changes_a_param_only_through_the_stage);
  RUN_TEST(test_sml2_a_sleep_right_after_a_change_keeps_it);
  RUN_TEST(test_every_moved_key_is_read_through_the_moved_store_rule);
  return UNITY_END();
}
