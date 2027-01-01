// test_e2_z8_wiring - lane E2-Z8 (CUM-1012, ruling 130): the device halves of the engine-2 parity gaps.
// The library halves are tested in their own suites (test_plain_chat_binding test_z6_*, and the rest); the
// device seam (src/agent/*.cpp, src/net/*.cpp) links Arduino and cannot run here, so each wiring is pinned in
// its source: a pin missing means the device does not pass that dep, and the gap is open again.
#include <unity.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "nimbus/harness/plain/notices.h"   // noticeRowTags (E2-ALB1)
#include "nimbus/harness/conversation.h"
#include "nimbus/orch/tx/old_engine.h"
#include "nimbus/orch/turn_images.h"   // isHeic, imagePartMime (E2-ALB1)
#include "nimbus/orch/e2_settings_rows.h"
#include "nimbus/orch/device_actions.h"
#include "nimbus/orch/settings_table.h"
#include "nimbus/profile.h"
#include <map>
#include "nimbus/orch/tool_registry.h"
#include "nimbus/harness/plain/texts.h"
#include <ArduinoJson.h>

namespace {

std::string readFile(const char* path) {
  std::string text;
  FILE* fp = std::fopen(path, "rb");
  if (!fp) return text;
  char buf[4096];
  for (size_t n; (n = std::fread(buf, 1, sizeof buf, fp)) > 0;) text.append(buf, n);
  std::fclose(fp);
  return text;
}

bool has(const std::string& src, const char* pin) { return src.find(pin) != std::string::npos; }

void pins(const char* path, std::initializer_list<const char*> list) {
  const std::string src = readFile(path);
  TEST_ASSERT_FALSE_MESSAGE(src.empty(), path);
  for (const char* p : list) TEST_ASSERT_TRUE_MESSAGE(has(src, p), p);
}

constexpr const char* kSeam = "src/agent/orchestrator_plain.cpp";

}  // namespace

// G04: the owner's open questions ride his turns, the raise-once check runs after each, openq.edit is bound.
void test_g04_open_questions_are_wired_on_the_device() {
  pins(kSeam, {"d.openQuestions = [] { return prefs::openQBlockForRole(true); };",
               "d.observeOpenQ = [](const std::string& o, const std::string& r) {"});
  pins("src/agent/tools_plain.cpp", {"plain::bindOpenQ(reg, prefs::openQContext());"});
}

// G05: the owner's directive (Assistant > Directive) reaches each engine-2 request.
void test_g05_the_directive_is_wired_on_the_device() {
  pins(kSeam, {"d.directive = [] { return std::string(store::sysPrompt().c_str()); };"});
}

// G12: engine 2's own settings are stored (tx::kNvs*), shown and taken on the web page, read each turn; the
// controls engine 2 does not read are on the inert list with their replacement.
void test_g12_the_engine2_settings_are_stored_shown_and_read() {
  pins(kSeam, {"d.e2Settings = [] { return store::e2Settings(); };"});
  // E2-CCH1: the device's read and write are lib/core's settingsFromNvs and settingWrite (run in test_cch1_* below).
  pins("src/agent/store.cpp", {"return nimbus::orch::tx::settingsFromNvs(", "nimbus::orch::tx::settingWrite(field.c_str(), v);"});
  pins("lib/core/src/orch_tx_budget.cpp", {"s.maxRounds = (uint16_t)getInt(kNvsMaxRounds);", "return clampSettings(s);",
                                           "if (!std::strcmp(field, kSettingHardTimeS)) w = {kNvsHardTimeS, (int32_t)c.hardTimeS, false};"});
  pins("src/net/webui.cpp", {"add(\"orchLoop\",", "add(\"loopDeadline\",", "add(\"compactKB\",",
                             // E2-Z16: the rows come from the helper nimbusd shares (orch/e2_settings_rows.h)
                             "nimbus::orch::e2SettingRows(d[\"e2\"].to<JsonArray>(), e, true, true);",
                             // E2-SET1: the e2 fields are settings-table rows: read by the table, stored by its one writer
                             "tableFields(r, touched, fieldErr)"});
  pins("src/agent/settings_apply.cpp", {"return store::setE2Setting(str(key), v.i);"});
  pins("lib/core/include/nimbus/orch/e2_settings_rows.h", {"ArduinoJson::JsonArray a = rows.add<ArduinoJson::JsonArray>();",
                                                           "row(tx::kSettingHardTimeS,"});
  pins("include/web/ui_js.h", {"if(d.e2)d.e2.forEach(r=>set(r[0],r[4]));", "document.querySelectorAll('[data-e2]')"});
  // E2-Z17 (G12): the rows the page draws, as the shared helper builds them: each field the name applyOrchField
  // takes, its bounds and the stored (clamped) value.
  namespace tx = nimbus::orch::tx;
  tx::EngineSettings set;
  set.recentTokens = 12000;
  set.maxRounds = 40;
  ArduinoJson::JsonDocument d;
  nimbus::orch::e2SettingRows(d["e2"].to<ArduinoJson::JsonArray>(), tx::clampSettings(set));
  ArduinoJson::JsonArrayConst rows = d["e2"].as<ArduinoJson::JsonArrayConst>();
  TEST_ASSERT_EQUAL(6, (int)rows.size());   // E2-CCH1: the cache lifetime is the fifth; E2-PHO1: the photo budget the sixth
  TEST_ASSERT_EQUAL_STRING(tx::kSettingRecentTokens, rows[0][0].as<const char*>());
  TEST_ASSERT_EQUAL(12000, rows[0][4].as<int>());
  TEST_ASSERT_EQUAL_STRING(tx::kSettingMaxRounds, rows[2][0].as<const char*>());
  TEST_ASSERT_EQUAL((int)tx::kMaxRoundsMin, rows[2][2].as<int>());
  TEST_ASSERT_EQUAL(40, rows[2][4].as<int>());
  TEST_ASSERT_EQUAL((int)tx::kHardTimeDefaultS, rows[3][4].as<int>());
}

// E2-CCH1: the cache lifetime, one key on both surfaces. The web page posts e2_cache_min to setE2Setting, the
// assistant's device.control knob calls the same setter with the same field, both land in NVS e2CacheMin, and both
// the page's row and device.status's cfg read it back through store::e2Settings (clamped: no key, anything but 60
// reads 5). The rows the page draws are the golden test/golden/e2_setting_rows.json, which the page's own renderer
// draws under node (tools/release_gate/test_e2_setting_rows_render.py).
// A fake NVS: what a write leaves, as the device's putInt / putIntDef do.
const std::map<std::string, int32_t>* g_reading = nullptr;   // the store settingsFromNvs reads (a plain function)
int32_t readFake(const char* k) {
  auto it = g_reading->find(k);
  return it == g_reading->end() ? 0 : it->second;
}
struct FakeNvs {
  std::map<std::string, int32_t> keys;
  int writes = 0;
  void put(const nimbus::orch::tx::SettingWrite& w) {
    if (!w.key) return;
    if (w.skipDefault && w.value == w.def && !keys.count(w.key)) return;   // putIntDef (store.cpp passes w.def)
    keys[w.key] = w.value;
    ++writes;
  }
  nimbus::orch::tx::EngineSettings read() const {
    g_reading = &keys;
    return nimbus::orch::tx::settingsFromNvs(readFake);
  }
};

// The two surfaces RUN: the web page's POST (the text the page sends, cacheMinText, then setE2Setting's write) and the
// assistant's device.control (validateAction on the knob, then the executor's same write) leave the same key and
// value, and every reader (each turn, the page's row, device.status) reads it back through the one read.
void test_cch1_both_surfaces_write_the_same_key_and_read_the_same_value() {
  namespace tx = nimbus::orch::tx;
  for (const char* text : {"60", "5"}) {
    FakeNvs web, knob;
    TEST_ASSERT_TRUE(tx::cacheMinText(text));
    const uint16_t m = (uint16_t)std::atoi(text);
    web.put(tx::settingWrite(tx::kSettingCacheMin, (int32_t)m));
    ArduinoJson::JsonDocument d;
    deserializeJson(d, std::string("{\"type\":\"config\",\"cacheMin\":") + std::to_string(m) + "}");
    const nimbus::orch::ValidatedAction va = nimbus::orch::validateAction(d.as<ArduinoJson::JsonVariantConst>());
    TEST_ASSERT_TRUE(va.hasCacheMin);
    knob.put(tx::settingWrite(tx::kSettingCacheMin, (int32_t)va.cacheMin));
    TEST_ASSERT_TRUE_MESSAGE(web.keys == knob.keys, text);
    TEST_ASSERT_EQUAL(m, web.read().cacheMin);
    TEST_ASSERT_EQUAL(m, knob.read().cacheMin);
    ArduinoJson::JsonDocument rows;
    nimbus::orch::e2SettingRows(rows["e2"].to<ArduinoJson::JsonArray>(), knob.read());
    TEST_ASSERT_EQUAL((int)m, rows["e2"][4][4].as<int>());   // the page shows what the assistant set
  }
  // A fresh device: an untouched Save of 5 writes nothing, and reads 5; then 60 from one surface is seen by the other.
  FakeNvs nvs;
  nvs.put(tx::settingWrite(tx::kSettingCacheMin, 5));
  TEST_ASSERT_EQUAL(0, nvs.writes);
  TEST_ASSERT_EQUAL(5, nvs.read().cacheMin);
  nvs.put(tx::settingWrite(tx::kSettingCacheMin, 60));
  TEST_ASSERT_EQUAL(1, (int)nvs.keys.count(tx::kNvsCacheMin));
  TEST_ASSERT_EQUAL(60, nvs.read().cacheMin);
  nvs.put(tx::settingWrite(tx::kSettingCacheMin, 5));   // back to 5: stored, since the key exists
  TEST_ASSERT_EQUAL(5, nvs.keys[tx::kNvsCacheMin]);
  // A stored figure that narrows to 60 is not an hour; nor is any other.
  for (int32_t stored : {65596, 60 + 65536, -60, 61, 3600, 0}) {
    FakeNvs odd;
    odd.keys[tx::kNvsCacheMin] = stored;
    TEST_ASSERT_EQUAL_MESSAGE(5, odd.read().cacheMin, std::to_string(stored).c_str());
  }
  // The page's text: only 5 or 60.
  for (const char* bad : {"", "abc", "-60", "61", "05", "060", "5.0", "30", "60 minutes", " 60"})
    TEST_ASSERT_FALSE_MESSAGE(tx::cacheMinText(bad), bad);
}

// E2-PHO1: the photo budget, one key on both surfaces, for every value either may send (the page's number, the knob's
// int): the same NVS key and value, read back clamped (2 to 6) by every reader; a fresh device reads 6; the page's
// row is the sixth on the device and absent on the hosted page.
void test_pho1_the_photo_budget_is_one_setting_on_both_surfaces() {
  namespace tx = nimbus::orch::tx;
  for (int v = -1; v <= 12; ++v) {
    FakeNvs web, knob;
    web.put(tx::settingWrite(tx::kSettingPhotosInView, v));
    ArduinoJson::JsonDocument d;
    deserializeJson(d, "{\"type\":\"config\",\"photosInView\":" + std::to_string(v) + "}");
    const nimbus::orch::ValidatedAction va = nimbus::orch::validateAction(d.as<ArduinoJson::JsonVariantConst>());
    const bool inRange = v >= tx::kPhotosInViewMin && v <= tx::kPhotosInViewMax;
    TEST_ASSERT_EQUAL_MESSAGE(inRange, va.hasPhotosInView, std::to_string(v).c_str());   // the knob ignores the rest
    if (va.hasPhotosInView) {
      knob.put(tx::settingWrite(tx::kSettingPhotosInView, (int32_t)va.photosInView));
      TEST_ASSERT_TRUE_MESSAGE(web.keys == knob.keys, std::to_string(v).c_str());
    }
    const uint16_t want = v <= 0 ? tx::kPhotosInViewDefault : (uint16_t)std::min(std::max(v, 2), 6);
    TEST_ASSERT_EQUAL_MESSAGE(want, web.read().photosInView, std::to_string(v).c_str());
    ArduinoJson::JsonDocument rows;
    nimbus::orch::e2SettingRows(rows["e2"].to<ArduinoJson::JsonArray>(), web.read());
    TEST_ASSERT_EQUAL_STRING(tx::kSettingPhotosInView, rows["e2"][5][0].as<const char*>());
    TEST_ASSERT_EQUAL((int)want, rows["e2"][5][4].as<int>());
  }
  FakeNvs fresh;
  TEST_ASSERT_EQUAL(tx::kPhotosInViewDefault, fresh.read().photosInView);
  TEST_ASSERT_EQUAL_STRING("e2_photos_in_view", tx::kSettingPhotosInView);
  TEST_ASSERT_EQUAL_STRING("e2PhotosView", tx::kNvsPhotosInView);
  ArduinoJson::JsonDocument hosted;
  nimbus::orch::e2SettingRows(hosted["e2"].to<ArduinoJson::JsonArray>(), fresh.read(), false);
  TEST_ASSERT_EQUAL(5, (int)hosted["e2"].size());
  // E2-SET1: the assistant's change and the page's are the settings table's one writer (src/agent/settings_apply.cpp).
  pins("src/agent/settings_apply.cpp", {"return store::setE2Setting(str(key), v.i);"});
  pins("src/hw/selftest.cpp", {"o += \",\\\"photosInView\\\":\"; o += (int)e2.photosInView;"});
  // The arithmetic is plain/photo_caps.h withPhotoBudget's (photo_budget_tests runs it); the binding feeds it the setting.
  pins("lib/harness/include/nimbus/harness/plain/chat_binding.h",
       {"return withPhotoBudget(d_.viewCapacity, d_.e2Settings().photosInView);"});
}

// Lane E2-SML2: device.status said ledBrightness 128 (the earlier engine's stored knob, which nothing uses) where the
// ring ran at another value. It is the value in force of the param the assistant sets by that very name: the mode's
// preset, the owner's pin, and a change staged this pass; in every battery mode and at every value.
void test_sml2_the_status_names_the_rings_brightness_in_force() {
  namespace os = nimbus::orch::settings;
  const os::Row* row = os::find("ledBrightness");
  TEST_ASSERT_NOT_NULL(row);
  TEST_ASSERT_EQUAL_STRING("p_1", row->key);
  TEST_ASSERT_TRUE(row->id == os::Id::Param);
  TEST_ASSERT_EQUAL(1, (int)nimbus::Param::RingBrightness);
  for (int m = 0; m < nimbus::kProfileCount; ++m) {
    nimbus::Config c;
    c.setProfile((nimbus::ProfileId)m);
    int32_t v = -1;
    TEST_ASSERT_TRUE(os::paramValue(c, 1, nimbus::Staged::None, 0, /*inForce=*/true, v));
    const int32_t preset = v;
    TEST_ASSERT_EQUAL(c.effective(nimbus::Param::RingBrightness), preset);
    for (const int32_t pin : {int32_t(0), int32_t(30), int32_t(128), int32_t(255)}) {
      c.setOverride(nimbus::Param::RingBrightness, pin);
      TEST_ASSERT_TRUE(os::paramValue(c, 1, nimbus::Staged::None, 0, true, v));
      TEST_ASSERT_EQUAL(pin, v);
      TEST_ASSERT_TRUE(os::paramValue(c, 1, nimbus::Staged::Set, 77, true, v));
      TEST_ASSERT_EQUAL(77, v);
      TEST_ASSERT_TRUE(os::paramValue(c, 1, nimbus::Staged::Clear, 0, true, v));
      TEST_ASSERT_EQUAL(preset, v);
    }
  }
  // The device's status on engine 2 reads it there, once; the earlier engine's knob is on its own side only.
  const std::string src = readFile("src/hw/selftest.cpp");
  const size_t from = src.find("nimbus::orch::addText(o, \"theme\""), other = src.find("#else", from);
  TEST_ASSERT_TRUE(from != std::string::npos && other != std::string::npos);
  const std::string e2 = src.substr(from, other - from);
  TEST_ASSERT_TRUE(e2.find("  addRingInForce(o);\n") != std::string::npos);
  TEST_ASSERT_TRUE(e2.find("ledBright") == std::string::npos);
  const size_t fn = src.find("static void addRingInForce(String& o) {");
  TEST_ASSERT_TRUE(fn != std::string::npos);
  const std::string body = src.substr(fn, src.find("\n}\n", fn) - fn);
  TEST_ASSERT_TRUE(body.find("mainValue(nimbus::orch::settings::Id::Param, \"p_1\", ring, /*inForce=*/true)") != std::string::npos);
  TEST_ASSERT_TRUE(body.find("o += \",\\\"ledBrightness\\\":\"; o += (int)ring;") != std::string::npos);
}

void test_cch1_the_cache_lifetime_is_one_setting_on_both_surfaces() {
  namespace tx = nimbus::orch::tx;
  pins("src/agent/store.cpp", {"return nimbus::orch::tx::settingsFromNvs(",
                               "const nimbus::orch::tx::SettingWrite w = nimbus::orch::tx::settingWrite(field.c_str(), v);"});
  // E2-SET1: the page reads the field through the settings table (5 or 60, the same sentence on a refusal) and both
  // surfaces store it through the table's one writer.
  pins("src/net/webui.cpp", {"tableFields(r, touched, fieldErr)", "if (key == nimbus::orch::tx::kSettingCacheMin) return nimbus::orch::tx::kCacheMinRefused;",
                             "const tx::EngineSettings e = agent::store::e2Settings();"});
  pins("src/agent/settings_apply.cpp", {"return store::setE2Setting(str(key), v.i);"});
  pins("src/hw/selftest.cpp", {"o += \",\\\"cacheMin\\\":\"; o += (int)e2.cacheMin;",
                               "const nimbus::orch::tx::EngineSettings e2 = agent::store::e2Settings();"});
  pins("include/web/ui_js.h", {"d.e2.forEach(r=>w.insertAdjacentHTML('beforeend',\n    _e2Row(r)));"});
  TEST_ASSERT_EQUAL_STRING("e2_cache_min", tx::kSettingCacheMin);
  TEST_ASSERT_EQUAL_STRING("e2CacheMin", tx::kNvsCacheMin);
  // The rows, stored value 60 then the default, against the golden.
  std::string got;
  for (uint16_t v : {(uint16_t)60, (uint16_t)0}) {
    tx::EngineSettings set;
    set.cacheMin = v;
    ArduinoJson::JsonDocument d;
    nimbus::orch::e2SettingRows(d["e2"].to<ArduinoJson::JsonArray>(), tx::clampSettings(set));
    ArduinoJson::JsonArrayConst row = d["e2"][4].as<ArduinoJson::JsonArrayConst>();
    TEST_ASSERT_EQUAL_STRING(tx::kSettingCacheMin, row[0].as<const char*>());
    TEST_ASSERT_EQUAL(v == 60 ? 60 : 5, row[4].as<int>());
    TEST_ASSERT_EQUAL(2, (int)row[5].size());
    std::string line;
    serializeJson(d["e2"], line);
    got += line + "\n";
  }
  const char* path = "test/golden/e2_setting_rows.json";
  const char* e = std::getenv("GOLDEN_UPDATE");
  if (e && std::string(e) == "1") {
    FILE* f = std::fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    std::fwrite(got.data(), 1, got.size(), f);
    std::fclose(f);
  }
  TEST_ASSERT_EQUAL_STRING(readFile(path).c_str(), got.c_str());
}

// E2-DRM1: the daily check's switch, one key on both surfaces. The page posts e2_suggest 0 or 1, the assistant's knob
// suggest false or true; both write NVS e2SugOff through settingWrite, an untouched on writes nothing, and every reader
// (the daily check, the page's sixth row, device.status) reads it back through settingsFromNvs. The hosted daemon's
// rows have no such row (it runs no daily check).
void test_drm1_the_suggestion_switch_is_one_setting_on_both_surfaces() {
  namespace tx = nimbus::orch::tx;
  for (bool on : {false, true}) {
    FakeNvs web, knob;
    web.keys[tx::kNvsSuggestOff] = on ? 1 : 0;   // the opposite stored first: each write must move it
    knob.keys = web.keys;
    web.put(tx::settingWrite(tx::kSettingSuggest, on ? 1 : 0));
    ArduinoJson::JsonDocument d;
    deserializeJson(d, std::string("{\"type\":\"config\",\"suggest\":") + (on ? "true" : "false") + "}");
    const nimbus::orch::ValidatedAction va = nimbus::orch::validateAction(d.as<ArduinoJson::JsonVariantConst>());
    TEST_ASSERT_TRUE(va.hasSuggest);
    knob.put(tx::settingWrite(tx::kSettingSuggest, va.suggest ? 1 : 0));
    TEST_ASSERT_TRUE(web.keys == knob.keys);
    TEST_ASSERT_EQUAL(on, web.read().suggest);
    TEST_ASSERT_EQUAL(on, knob.read().suggest);
    ArduinoJson::JsonDocument rows;
    nimbus::orch::e2SettingRows(rows["e2"].to<ArduinoJson::JsonArray>(), knob.read(), true, true);
    ArduinoJson::JsonArrayConst last = rows["e2"][rows["e2"].size() - 1].as<ArduinoJson::JsonArrayConst>();
    TEST_ASSERT_EQUAL_STRING(tx::kSettingSuggest, last[0].as<const char*>());
    TEST_ASSERT_EQUAL(on ? 1 : 0, last[4].as<int>());
    TEST_ASSERT_EQUAL(2, (int)last[5].size());
  }
  // A fresh device: on, and an untouched Save of on writes nothing.
  FakeNvs fresh;
  TEST_ASSERT_TRUE(fresh.read().suggest);
  fresh.put(tx::settingWrite(tx::kSettingSuggest, 1));
  TEST_ASSERT_EQUAL(0, fresh.writes);
  // Only a stored 1 is off.
  for (int32_t stored : {0, 2, -1, 65537}) {
    FakeNvs odd;
    odd.keys[tx::kNvsSuggestOff] = stored;
    TEST_ASSERT_TRUE_MESSAGE(odd.read().suggest, std::to_string(stored).c_str());
  }
  // The hosted daemon's rows (no daily check): no switch.
  ArduinoJson::JsonDocument hosted;
  nimbus::orch::e2SettingRows(hosted["e2"].to<ArduinoJson::JsonArray>(), tx::EngineSettings(), false);
  for (ArduinoJson::JsonArrayConst r : hosted["e2"].as<ArduinoJson::JsonArrayConst>())
    TEST_ASSERT_TRUE(std::string(r[0].as<const char*>()) != tx::kSettingSuggest);
  // The knob takes a bool only.
  for (const char* bad : {"1", "0", "\"true\"", "null"}) {
    ArduinoJson::JsonDocument d;
    deserializeJson(d, std::string("{\"type\":\"config\",\"suggest\":") + bad + "}");
    TEST_ASSERT_FALSE_MESSAGE(nimbus::orch::validateAction(d.as<ArduinoJson::JsonVariantConst>()).hasSuggest, bad);
  }
  // E2-SET1: the page's switch is a Bool row (0 or 1, "Choose on or off." otherwise); one writer for both surfaces.
  pins("src/net/webui.cpp", {"tableFields(r, touched, fieldErr)", "if (r.kind == os::Kind::Bool) return \"Choose on or off.\";"});
  pins("src/agent/settings_apply.cpp", {"return store::setE2Setting(str(key), v.i);"});
  pins("src/hw/selftest.cpp", {"o += kOnOff[e2.suggest];",
                               "agent::cachetips::statusJson(tips, sizeof tips);"});
  pins("src/agent/store.cpp", {"return w.skipDefault ? putIntDef(w.key, w.value, w.def) : putInt(w.key, w.value);"});
}

// E2-DRM1: every turnFor turn hands the daily check its facts (a touch for any turn its own head answered on the
// Anthropic wire; counted only for a person's message that stayed on its head), and pollJobs runs the check's tick.
void test_drm1_every_turn_reaches_the_daily_checks_record() {
  pins(kSeam, {"t.anthropicWire = b.config().dialect == plain::Dialect::AnthropicMessages;",
               "t.answered = out.rounds > 0;", "t.person = msg.trigger == plain::Trigger::Owner;",
               "t.switched = out.switches || out.failOver;", "t.firstPrefix = out.first.prefix;",
               "t.model = nimbus::orch::cachetips::modelTag(b.config().provider.c_str(), b.config().model.c_str());",
               "cachetips::noteTurn(t);",
               "cachetips::tick(s_inTurn.load(std::memory_order_relaxed));"});
  // The routine and wake-up fires in a chat (chatFireTurn) and the sub-agent reports (deliverReports) go through the
  // same turnFor, so they are touches.
  pins(kSeam, {"nimbus::orch::FireOutcome chatFireTurn(plain::ChatBinding& b, const String& chat,"});
  pins("lib/harness/src/plain_engine.cpp",
       {"noteFirst(ex);   // E2-DRM1: before the count moves",
        "if (!cleanFirstRequest(ex, t_.end.headRequests, t_.switches, d_.stablePrefix)) return;"});
}

// Lane E2-INT630 (I3): a person's message knows the files that were saved for the results still waiting here, on both hosts.
void test_int630_the_waiting_results_files_reach_every_chat() {
  pins(kSeam, {"d.jobs = g_jobs;"});
  pins("nimbusd/src/engine2_host.h", {"d.jobs = o_.jobs;"});
}

// G35: the truth check's probe (Anthropic heads with a key) and its state file reach every engine-2 chat.
void test_g35_the_truth_check_has_its_probe_and_state() {
  pins(kSeam, {"d.truthProbe = truthdev::plainProbe(provider);", "d.truthState = truthdev::plainState();",
               "d.truthSave = truthdev::savePlainState;"});
  pins("src/agent/truth_device.cpp", {"if (!truth::probeWire(headProvider.c_str())) return truth::ProbeFn();",
                                      "if (probeMaySend()) return send(r);"});
}

// G61: with no card fitted at boot the conversation, its /clear number and search use the flash tier,
// and the person is told (the tier's own rules: test_tx_card_files test_the_flash_tier_*).
void test_g61_no_card_runs_the_conversation_on_the_flash_tier() {
  pins(kSeam, {"return txdev::flashThisBoot() ? txdev::flashTxFiles() : txdev::cardTxFiles();",
               "d.files = &txFiles();", "d.noCard = noTier;", "plain::readGeneration(txFiles(), chatId.c_str(), g)",
               "tellFlashTier(chatId);   // G61"});
  pins("src/agent/tx_store_device.cpp", {"kFlashTxCap = 384 * 1024", "f->setSegmentRoll(kFlashTxRoll);"});
  pins("src/agent/history_tools_device.cpp", {"d.files = txdev::flashThisBoot() ? &txdev::flashTxFiles() : &txdev::cardTxFiles();"});
}

// G58, G59: the owner's history profile reaches the binding, and a changed zone, day start, round limit,
// ceiling or profile rebuilds the resident binding before the next turn (the mapping: test_tx_budget).
void test_g58_g59_the_profile_and_live_settings_reach_the_binding() {
  pins(kSeam, {"cfg.profile = ownerProfile();", "settingsSame(c);",
               "c.timeZone == store::deviceTz().c_str() && c.dayStartMin == store::dayStartMin()",
               "c.storedRounds == store::orchLoopRounds() && c.monthlyCeilingMicro == spend::ceilingInForceMicro()"});
}

// G74: /clear writes engine 1's boundary row (ev:clear, tagged e2) once the new conversation number is stored.
void test_g74_clear_writes_the_boundary_row() {
  const std::string src = readFile(kSeam);
  const size_t gen = src.find("if (!advanceGeneration(chatId)) {");
  const size_t row = src.find("String(kClearRowTags));");
  TEST_ASSERT_TRUE(has(src, (std::string("kClearRowText = \"") + agent::kClearBoundaryText + "\";").c_str()));
  TEST_ASSERT_TRUE(has(src, (std::string("kClearRowTags = \"") + agent::kClearBoundaryTag + ",e2\";").c_str()));
  TEST_ASSERT_TRUE(gen != std::string::npos);
  TEST_ASSERT_TRUE_MESSAGE(row != std::string::npos, "no boundary row");
  TEST_ASSERT_TRUE(row > gen);
  // The row as engine 2's history import and search read it: its own (never imported), and a boundary.
  nimbus::orch::EpisodicMessage m;
  m.id = "m00000010";
  m.role = "system";
  m.text = agent::kClearBoundaryText;
  m.tags = std::string(agent::kClearBoundaryTag) + ",e2";
  const nimbus::orch::tx::DayRow r = nimbus::orch::tx::dayRowOf(m);
  TEST_ASSERT_TRUE(r.ours);
  TEST_ASSERT_FALSE(r.clearBoundary);   // E2-Z15 item 3: engine 2's row does not hide the earlier engine's rows
  m.tags = agent::kClearBoundaryTag;     // the earlier engine's own /clear row still does
  TEST_ASSERT_TRUE(nimbus::orch::tx::dayRowOf(m).clearBoundary);
  TEST_ASSERT_TRUE(r.role == nimbus::orch::tx::RowRole::Other);
}

// Lane E2-ALB1 part 2: every conversation row of the device passes one door, which writes whose it is, so no import takes
// an engine-2 row for a turn of the earlier engine (the rule and every kind of row: test_e2_migration test_alb1_*).
void test_alb1_every_row_of_the_device_says_whose_it_is() {
  const std::string mem = readFile("src/agent/memory_subsystem.cpp");
  const size_t door = mem.find("static String captureMessageAt(");
  const size_t end = mem.find("\n}\n", door);
  TEST_ASSERT_TRUE(door != std::string::npos && end != std::string::npos);
  const std::string body = mem.substr(door, end - door);
  const size_t tag = body.find("m.tags = nimbus::orch::tx::engine2RowTags(m.role, m.tags);");
  const size_t add = body.find("g_epiActive->addMessage(m);");
  TEST_ASSERT_TRUE_MESSAGE(tag != std::string::npos && add != std::string::npos && tag < add, "a row is stored without its tag");
  // The other writers of the store copy rows it holds already (a restore, the card's catch-up): never a new one.
  size_t writers = 0;
  for (const char* f : {"src/agent/memory_subsystem.cpp", "src/agent/orchestrator_plain.cpp", "src/agent/orchestrator_common.cpp",
                        "src/agent/telegram.cpp", "src/agent/commands_plain.cpp", "src/main.cpp"}) {
    const std::string s = readFile(f);
    for (size_t at = s.find("addMessage("); at != std::string::npos; at = s.find("addMessage(", at + 1)) ++writers;
  }
  TEST_ASSERT_EQUAL_MESSAGE(3, (int)writers, "a new writer of the day stream: give its rows engine2RowTags");
  // What a turn sent to another chat is held for that chat's import; the device's own lines go the notice route.
  pins("src/agent/orchestrator_common.cpp", {"return withTurnTag(plain::sentRowTags(samePerson(to.c_str(), turnChat.c_str())));",
                                                 "return plain::samePerson(a, b, firstAllowedChat().c_str());"});
  // E2-SML3: what the schedule call's turn read marks the entry, and the entry's mark goes into the turn it fires
  // (test_schedule_binding's marked entries run both ends).
  pins("src/agent/schedule_device.cpp", {"ctx.outside = agent::plain::dispatchShowsOutside();",
                                            "bool samePerson(const std::string& a, const std::string& b) override { return orchestrator::samePerson(a, b); }"});
  pins(kSeam, {"msg.outside = f.outside;"});
  // E2-HST1: the guard asks the same question (test_plain_rails runs its answers).
  pins("src/agent/orchestrator_plain.cpp", {"d.samePerson = &orchestrator::samePerson;"});
  TEST_ASSERT_EQUAL_STRING("e2h", nimbus::orch::tx::kHeldTag);
  pins("src/agent/commands_plain.cpp", {"notice::recordRow(\"web\", String(r.mirror.c_str()), \"ev:budget\");"});
  pins("src/main.cpp", {(std::string("const char* tags = \"") + agent::plain::noticeRowTags("ev:orchboot", 0, false) + "\";").c_str()});
}

// The review's U1: a HEIC sent as a file and refused by its size reads as a picture, so the line says to send it as a
// photo. Before, it said "a smaller one", and the smaller HEIC was refused again for its format.
void test_alb1_a_heic_over_the_limit_is_told_as_a_picture() {
  const std::string tg = readFile("src/agent/telegram.cpp");
  const size_t at = tg.find("static bool failedSegment(");
  TEST_ASSERT_TRUE(at != std::string::npos);
  const std::string body = tg.substr(at, tg.find("\n}\n", at) - at);
  TEST_ASSERT_TRUE(has(body, "const std::string mime = g_slots[slot].mime;"));
  TEST_ASSERT_TRUE(has(body, "nimbus::orch::imagePartMime(mime)[0] || nimbus::orch::isHeic(mime)"));
  TEST_ASSERT_TRUE(has(body, "notShown(label, nimbus::orch::PhotoRefusal::TooLarge, picture)"));
  TEST_ASSERT_TRUE(nimbus::orch::isHeic("image/heic") && !nimbus::orch::imagePartMime("image/heic")[0]);
}

// The review's U4: the microphone's row has his words (it is what comes in when a restart takes the waiting turn), and its
// message is those words, cut where orch_tx_old_engine.cpp holdsSpoken expects it (kSpokenCompare 3,900 B and the prefix).
void test_alb1_the_microphones_row_keeps_its_words() {
  const std::string src = readFile("src/main.cpp");
  const size_t at = src.find("bool sendTurn(const std::string& transcript) override {");
  TEST_ASSERT_TRUE(at != std::string::npos);
  const std::string body = src.substr(at, src.find("\n  }\n", at) - at);
  TEST_ASSERT_TRUE(has(body, "nimbus::orch::MsgKind::Audio,\n                                    t, \"/voice.pcm\", \"pcm\");"));
  TEST_ASSERT_TRUE(has(body, "String msg = reId_.length() ? (String(\"[re: \") + reId_ + \"] \" + t) : t;"));
  TEST_ASSERT_TRUE(has(body, "if (msg.length() > 4000) msg = msg.substring(0, 4000);"));
}

// G100: /compact says it started before the summary runs (the summary's line comes after it).
void test_g100_compact_acknowledges_first() {
  // E2-Z17 (G100): /compact stages the summary (the command says it started and returns), the next pump pass runs
  // it; nothing calls compactNow from the command path.
  const std::string cmd = readFile("src/agent/commands_plain.cpp");
  TEST_ASSERT_TRUE(cmd.find("\"Compacting this conversation now.\"") == std::string::npos);
  const std::string src = readFile(kSeam);
  const size_t c = src.find("bool compactChat(const String& chatId) {   // /compact");
  const size_t d = src.find("void drainStagedCompact() {");
  TEST_ASSERT_TRUE(c != std::string::npos && d != std::string::npos);
  const std::string body = src.substr(c, d - c);
  TEST_ASSERT_TRUE(has(body, "s_compactStaged.stage(chatId.c_str());"));   // E2-Z24: a queue, one per chat
  TEST_ASSERT_TRUE(has(body, "(void)sayInstead(chatId, kCompactStartedLine);"));
  TEST_ASSERT_FALSE(has(body, "compactNow"));
  pins(kSeam, {"drainStagedCompact();   // E2-Z17 G100", "(void)compactChatWith(chat, true);"});
}

// G86: engine 1's head-switch guard reaches engine 2's device_control (the guard itself: test_harness_apply),
// and an accepted switch carries the fitness note.
void test_g86_the_head_switch_guard_and_the_fit_note() {
  pins("src/agent/tools_plain_device.cpp", {"d.headHost = [] { return std::string(store::resolvedOrchHost().c_str()); };",
                                            "nimbus::orch::parkPause(p, nimbus::orch::PaidSeam::Chat, (uint32_t)millis(), false);",
                                            "d.ownerMessage = [] { return orchestrator::turnOwnerMessage(); };"});
  pins("src/agent/tools_plain_device.h", {"providers::modelFitNote(head.substr(0, slash), head.substr(slash + 1));"});
  pins(kSeam, {"noteTurnOwner(text, chatId);   // G86", "nimbus::orch::ownerChannel(std::string(chatId.c_str())"});
}

// E2-FIX651: ota_status hands the head the words for a version that runs already (the words: test_plain_device_tools).
void test_fix651_ota_status_reads_what_is_true() {
  pins("src/main.cpp", {"d[\"lastResult\"] = plaindevice::otaLastWords(last.c_str(), NIMBUS_FW_VERSION, st);"});
}

// G60, G52, G30: the member's quota principal, the voice setting and the router ladder's deps reach the binding.
void test_g60_g52_g30_quota_voice_and_router_deps() {
  pins(kSeam, {"d.principalFor = chatPrincipal;", "d.voiceReplies = [] { return store::ttsEnabled(); };",
               "d.routerDefault = CUMULO_MODEL;", "d.routerLastGood = &s_cumuloLastGood;",
               "store::setOrchModel(\"cumulo\", String(used.c_str()))"});
}

// G64: the engine-2 test seams report what really happened (a staged compaction, its result), and the console
// reads engine 2's screen and ring state (E2STATE?); the HIL legs of engine 1's seams skip with a reason.
void test_g64_the_test_seams_tell_the_truth_on_engine2() {
  pins("src/net/webui.cpp", {"if (!agent::orchestrator::stageManualFold(chat.c_str())) {"});
  pins("src/main.cpp", {"if (!agent::orchestrator::stageManualFold(chat.c_str())) return agent::orchestrator::e2cmd::compactNotStagedLine();"});
  pins(kSeam, {"noteCompaction(*b, chatId, st);", "return String(\"fold: engine 2 last compaction \") + s_compactLast.c_str();"});
  pins("src/test_console.cpp", {"if (line == \"E2STATE?\") {", "agent::txdev::tierLine().c_str()"});
  pins("src/agent/tx_store_device.cpp", {"\"tier=flash%s used=%u cap=%u left=%u evicted=%u files=%u closed=%u\""});   // E2-Z17 B4, E2-Z22
  pins("tests/hil/conftest.py", {"def _skip_engine1_only(config", "\"engine1_only\""});
  TEST_ASSERT_TRUE(readFile(kSeam).find("compacts on its own\")") == std::string::npos);
}

// G95: search's project narrows a files search on the device (the tool rules: test_file_tools test_tail_*). A search asked
// for on /mcp runs on the web server's task, which the 8 s watchdog guards: it stops well before (lane E2-SAY1).
void test_g95_search_takes_a_project() {
  pins("lib/harness/src/plain_history.cpp", {"d_.fileSearchIn(*turn.who, query, project, found)"});
  pins("src/agent/history_tools_device.cpp", {"constexpr uint32_t kLanScanMs = 4000;"});
  pins("src/agent/files_subsystem.cpp", {"return millis() - t0 < wallMs;"});
  pins("src/agent/history_tools_device.cpp", {"d.fileSearchIn = fileSearchIn;", "files::searchText(query, project, who, found, kLanScanMs)"});
  // A hit and a read ask the one rule for what others wrote (rails.h outsideFolder: inbox/, chat/, agents/).
  pins("lib/harness/src/plain_history.cpp", {"h.outside || outsideFolder(h.path)"});
  pins("src/agent/file_tools_device.cpp", {"if (agent::plain::readsOutsidePath(tool, json)) return true;", "if (readsOutside(name, args, who)) tools::markOutsideCall();"});
}

// Leftover a: the Rules page edits the owner's notes (the rule: test_plain_chat_commands), and the Memory page
// marks the earlier engine's panels engine 2 does not use. G54: device.status names the board's hardware.
void test_leftover_a_and_g54_on_the_device_pages_and_status() {
  pins("src/agent/tools_plain_skills.cpp", {"o[\"edit\"] = r.value;", "s_web.queue(false, id, edit ? text : std::string())"});
  pins("src/net/web_prefs.cpp", {"s_rows.act(action, id, text, message)"});
  pins("include/web/ui_js.h", {"data-pact=\"edit\"", "uiPrompt('Edit note'"});
  pins("src/net/webui.cpp", {"add(\"scratchview\",", "add(\"cfg_rc\","});
  // E2-FIX610: written through nimbus/orch/status_json.h (its keys and values: test_orch_storage_state).
  pins("src/main.cpp", {"f.name = b.name;", "f.ringLeds = b.hasRing ? (int)b.led.count : 0;", "f.mic = !active(nimbus::fault::MIC);",
                        "nimbus::orch::addBoardFacts(s, f);"});
}

// E2-Z15 item 2: a rebuild of the resident chat (settings, model, provider, role, the import) never drops items
// held in RAM: reload() writes them first and answers false while any is left (test_plain_chat_binding test_e2z15_*).
void test_z15_a_rebuild_asks_reload_first() {
  pins(kSeam, {"if (!s_chat->reload()) {", "if (noTier()) return noTierResident(chatId, same, keep, owner, hisChat);", "!s_chat->unloaded() && s_chat->reload()) {"});
}

// E2-Z15 item 12 (ruling 133): a card held from boot is no card for that boot (the conversation, the routines and a
// member's notes on flash), routines then run without grants, and the first boot with the card carries it over.
void test_z15_a_card_held_from_boot_runs_on_flash_and_is_carried_back() {
  pins("src/agent/tx_store_device.cpp", {"bool cardHeldFromBoot() { return !memory::haveSd() && nimbus::card::heldUntilRestart(); }",
                                         "bool flashThisBoot() { return noCardAtBoot() || cardHeldFromBoot(); }",
                                         "sch::routineTier(cardUsable(), flashThisBoot(),"});
  pins(kSeam, {"bool routineGrantsNow() { return loops::routineGrants() && !txdev::cardHeldFromBoot(); }",
               "carryFlashOnce();       // E2-Z15 item 12", "plain::carryConversations(txdev::flashTxFiles(), txdev::cardTxFiles(), folders, migratedev::importDue);",
               "if (!r.kept) memory::clearCardHold();", "d.importHeld = importHeld;",
               "if (!told && live == liveSeen && txdev::cardHeldFromBoot()) return void(told = true);"});
  pins("src/agent/memory_subsystem.cpp", {"if (nimbus::card::heldUntilRestart()) return nimbus::SdNotice::HeldAtBootE2;",
                                          "if (!g_haveSd && g_sdMissing && !LittleFS.exists(kCardHoldPath) &&"});
  // E2-Z57 (PC-0557): unplug the power first, then the card itself (the copy pass of 15 Dec 2026: take it out and
  // push it back in, or replace it).
  {
    const std::string h = readFile("lib/core/include/nimbus/sd_recovery.h");
    TEST_ASSERT_TRUE(has(h, "menu isn't enough), then plug it back in."));   // Power off keeps the card powered
    TEST_ASSERT_TRUE(has(h, "\"replace it. (ref S08)\";"));
  }
  pins("src/agent/notes_device.cpp", {"static bool onFlash(const std::string& person) { return isOwner(person) || txdev::flashThisBoot(); }",
                                      "agent::plain::mergeNotes(onCard, fresh)"});
  pins("src/agent/history_tools_device.cpp", {"d.files = txdev::flashThisBoot() ? &txdev::flashTxFiles() : &txdev::cardTxFiles();"});
}

// E2-Z15 item 4: Erase Storage deletes the flash conversation tier too, card or no card.
void test_z15_erase_storage_takes_the_flash_conversation() {
  pins("src/agent/memory_subsystem.cpp", {"constexpr char kFlashTxRoot[] = \"/mem/tx\";",
                                          "ok = (!LittleFS.exists(kFlashTxRoot) || rmTree(LittleFS, kFlashTxRoot)) && ok;"});
}

// E2-Z15 item 6: every tg_poll read-modify-write of the notes holds the card lock, as the web task's held LAN note
// does under its WebLock, so the two never interleave.
void test_z15_the_notes_writers_hold_the_card_lock() {
  pins("src/agent/tools_plain_skills.cpp", {"    memory::Lock lk;\n    refused = s_web.pump(notesdev::notebook(), owner());",
                                            "memory::Lock g;   // E2-Z15 item 6: /prefs answers"});
  pins(kSeam, {"memory::Lock lk;   // E2-Z15 item 6: one writer at a time"});
  pins("src/agent/notes_device.cpp", {"memory::Lock lk;   // E2-Z15 item 6: the notes' read-modify-write"});
  pins("src/agent/migrate_device.cpp", {"memory::Lock lk;   // E2-Z15 item 6: the pinned notes'"});
}

// E2-Z15 item 9: the truth probe is gated as a paid request (key, spend ceiling, provider limit, hold).
void test_z15_the_truth_probe_is_gated() {
  pins("src/agent/truth_device.cpp", {"nimbus::orch::paidCallAllowed(nimbus::orch::SpendSeam::Wire)",
                                      "!store::providerOverBudget(\"anthropic\")", "!nimbus::orch::pauseHolds(nimbus::orch::parkPause(\"anthropic\""});
}

// E2-Z15 item 11: only the engine-1 steps carry the marker: spend-ceiling leg 2 (its DREAM step), and the storm leg
// runs on engine 2 without its DREAM drill.
void test_z15_the_hil_marker_is_on_the_engine1_step_only() {
  const std::string l65 = readFile("tests/hil/test_l65_spend_ceiling.py");
  TEST_ASSERT_TRUE(has(l65, "pytestmark = [pytest.mark.hil, pytest.mark.net]\n"));
  // E2-Z70: lane E2-Z67b gave the marker its reason and leg 2 an engine-2 form; the engine-1 step still carries it.
  TEST_ASSERT_TRUE(has(l65, "@pytest.mark.engine1_only(\n"));
  TEST_ASSERT_TRUE(has(l65, "(E2-Z15 item 11); \"\n"));
  TEST_ASSERT_TRUE(has(l65, ")\ndef test_2_every_seam_refuses_with_zero_requests(board):"));
  TEST_ASSERT_TRUE(has(l65, "@pytest.mark.engine2_only\n"));
  TEST_ASSERT_TRUE(has(l65, "\ndef test_2_e2_every_entry_refuses_and_nothing_is_sent("));
  const std::string storm = readFile("tests/hil/storm/test_storm_e_low_heap.py");
  TEST_ASSERT_FALSE(has(storm, "pytest.mark.engine1_only"));
  TEST_ASSERT_TRUE(has(storm, "dream = \"\" if engine2 else _dream(storm)"));
}

// E2-Z17 G102: the device binds the held-note staleness check inside its money gates and the park.
void test_z17_g102_the_held_note_recheck_is_bound_and_gated() {
  pins(kSeam, {"d.heldRecheck = heldRecheck;", "nimbus::orch::paidCallAllowed(nimbus::orch::SpendSeam::Wire)",
               "plain::headHeld(provider, keyOf(provider), store::providerOverBudget(host), (uint32_t)millis(), held)",
               "st = plain::staleAsk(devicePlatform(), s_transport, plain::rungOf(slot), note, ex);"});
}

// E2-Z17 (G64): every /api/test route on engine 2 either works there or answers engine 1 only: inject, connwire,
// memfill and epiprune use code both engines share; astool reads engine 1's names through the alias layer;
// resultput and recall answer 501 with the reason.
void test_z17_g64_every_test_route_works_or_says_engine1_only() {
  const std::string web = readFile("src/net/webui.cpp");
  for (const char* route : {"/api/test/inject", "/api/test/connwire", "/api/test/memfill", "/api/test/epiprune",
                            "/api/test/astool", "/api/test/resultput", "/api/test/recall", "/api/test/compact",
                            "/api/test/ctx"})
    TEST_ASSERT_TRUE_MESSAGE(has(web, route), route);
  pins("src/net/webui.cpp", {"engine 1 only: engine 2 keeps results in the transcript (view)",
                             "engine 1 only: engine 2 injects no memory recall",
                             "resp = nimbus::orch::mcpAliasResponse(agent::memory::handleMcp(req, who), listing);"});
}

// E2-Z17 (B2, B5): Erase Storage on a card that does not answer is refused by the route with its true reason
// (the refusal rule: test_storage_tier), and a photo with no usable card takes the shared intake's refusal on
// both engines (the reason and the reply: test_media_label).
void test_z17_b2_b5_erase_refusal_and_the_no_card_photo() {
  pins("src/net/webui.cpp", {"if (agent::memory::eraseWouldRefuse()) {", "Erase Storage cannot run and nothing was erased."});
  pins("src/agent/memory_subsystem.cpp", {"bool eraseWouldRefuse() { return durableEraseMustRefuse(g_haveSd, effHaveSd(), g_cardFaultAtBoot); }"});
  pins("src/agent/telegram.cpp", {"if (!agent::memory::haveSd()) return nimbus::orch::kMediaNoCard;",
                                  "const char* why = refusalOf(m, who);\n  if (why[0]) return failedSegment(label, why, slot, seg);"});
  TEST_ASSERT_TRUE(has(readFile("include/web/ui_js.h"), "const w=j.message||j.error;if(w)uiAlert(w);else toast('Couldn\\'t erase"));
}

// E2-Z17 (G97): the device gates web_search on a search key (engine 1's web.search gate): with no key it is out of
// every listing and a call is refused with kWebSearchNoKey; with a key it is listed and runs. The gate as the device
// sets it on its registry (tools_plain.cpp), and the registry's behaviour under it.
void test_z17_g97_web_search_is_gated_on_a_key() {
  pins("src/agent/tools_plain.cpp", {"agent::plain::gateByAbility(reg, \"web_search\", [] { return ability::state(orch::Ability::Search); },\n"
                                     "                              agent::plain::texts::tool_results::kWebSearchNoKey);"});
  nimbus::orch::ToolRegistry reg;
  bool key = false;
  reg.add("web_search", "Search the web.", [](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
    return nimbus::orch::ToolResult::ok("results");
  }, R"({"type":"object","properties":{"query":{"type":"string"}}})");
  reg.setGate("web_search", [&key] { return key; }, agent::plain::texts::tool_results::kWebSearchNoKey);
  ArduinoJson::JsonDocument args;
  args["query"] = "x";
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole("1001", nimbus::orch::Role::Admin);
  TEST_ASSERT_FALSE(reg.gateOpen("web_search"));
  const nimbus::orch::ToolResult shut = reg.dispatch("web_search", args.as<ArduinoJson::JsonObjectConst>(), owner);
  TEST_ASSERT_FALSE(shut.success);
  TEST_ASSERT_EQUAL_STRING(agent::plain::texts::tool_results::kWebSearchNoKey, shut.error.c_str());
  key = true;
  TEST_ASSERT_TRUE(reg.gateOpen("web_search"));
  TEST_ASSERT_TRUE(reg.dispatch("web_search", args.as<ArduinoJson::JsonObjectConst>(), owner).success);
}

// Lane E2-ABL1: the device's search goes by the ability table (the table itself: test_ability_route, the requests:
// test_ability_wire). Tavily's calls of the month used up is said, as before, and nobody else pays for the search.
void test_abl1_the_search_goes_by_the_ability_table() {
  const std::string src = readFile("src/agent/tools_plain.cpp");
  pins("src/agent/tools_plain.cpp",
       {"return orch::abilityRoute(orch::Ability::Search, ability::viewToCall(orch::Ability::Search)).wire ==\n"
        "         orch::AbilityWire::Tavily;",
        "if (tavilySearches()) return agent::tavily::search(q, k);", "agent::providers::searchByTable(*ability::deps(), q, k);", "if (r.routeGone) ability::routeRefused(orch::Ability::Search);",
        "wd.search = searchWeb;", "wd.overBudget = tavilyUsedUp;"});
  TEST_ASSERT_FALSE_MESSAGE(has(src, "hostedWebSearchAvailable"), "the keys alone decide nothing any more");
  TEST_ASSERT_FALSE_MESSAGE(has(src, "deviceProviderDeps()"), "a search without the table");
}

// Lane E2-Z22: the memory stores' rows are built PSRAM-first. On the classic with a held card the 500-row no-card
// episodic store held 14 KB of internal heap as std::string blocks under the 128 B threshold (largest block 8,180 B);
// the boot load and each captured row now run under PsramFirstScope, whose switch memory::begin installs first
// (the orchestrator installs it only later, so a scope at boot did nothing).
static void test_z22_the_stores_rows_are_built_psram_first() {
  pins("src/agent/memory_subsystem.cpp",
       {"setPsramFirstSwitch([](bool on) { nimbus::heapwatch::psramFirst(on); });",
        "std::unique_ptr<PsramFirstScope> storesScope(new (std::nothrow) PsramFirstScope());",
        "storesScope.reset();   // E2-Z22: the rows are loaded",
        "PsramFirstScope psram;   // E2-Z22: the stored row's strings (tags, id, short text) in PSRAM, not internal heap",
        "PsramFirstScope psram;   // E2-Z22: the stored copy's strings in PSRAM"});
}

// E2-Z24 (review item 4, ruling 133 item 4): the no-card line says what a card fitted later does (what is in internal
// memory moves to it), and the carry's line follows what happened: the card's conversation goes on, or, where the
// card had none, the newest carried one does; a flash tier that sheds attachments says so.
void test_z24_the_flash_lines_are_true() {
  const std::string src = readFile(kSeam);
  TEST_ASSERT_FALSE(has(src, "is not moved to it"));
  // E2-B4 (ruling 187): the flash-tier line moved to nimbus/sd_recovery.h (sdFlashTierLineE2, behaviour in
  // test_sd_recovery); the seam reads it from there, and the line still says what a card answering later does.
  pins(kSeam, {"const char* const kFlashTierLine = nimbus::sdFlashTierLineE2();"});
  pins("lib/core/include/nimbus/sd_recovery.h", {"keeps moves to the card once the card works. (ref S10)"});
  // The owner's copy pass (E2-COPYA): one plain carried line (the counts in the log), and attachments that left the
  // tier go to the log only.
  pins(kSeam, {"\"Your memory card is working again, and everything saved meanwhile is now on it.\"",
               "const char* line = r.kept ? kFlashCarryKeptLine : kFlashCarriedLine;",
               "if (bulk != bulkSeen) alogf(", "const char* line = live != liveSeen ? kFlashTierFullLine : kFlashTierLine;"});
}

// E2-Z32 (ruling 136 item 1): the device and the daemon bind the connectors to set up (behaviour: test_plain_request,
// nimbusd test_engine2_z18 (i)).
void test_z32_connectors_to_add_are_bound() {
  pins(kSeam, {"d.connectorsToAdd = [] { return connectors::notSetUp(); };"});
  pins("nimbusd/src/engine2_options.h", {"o.connectorsToAdd = [&rig] { return rig.connectorsToAdd(); };"});
  pins("nimbusd/src/engine2_host.h", {"d.connectorsToAdd = o_.connectorsToAdd;"});
}

// E2-Z57 (PC-0556): the health page's line for a card held from boot names what brings it back (unplugging the power),
// not a restart alone (a restart did not, in two bench sessions), and not the Power off setting (a deep sleep that
// keeps the card powered).
// Ruling 193 item 4: the archive import tells a storage erase that did not finish from no card answering.
void test_r193_the_archive_import_splits_its_refusal() {
  pins("src/net/web_tg_archive.cpp", {"if (agent::memory::erasing()) return impRefuse(st, 503, nimbus::sdEraseUnfinishedShort());",
                                      "if (!agent::tgarchive::available()) return impRefuse(st, 503, nimbus::sdNoCardAnsweringShort());"});
  pins("src/net/web_memory.cpp", {": nimbus::sdFlashStoreLabel();"});
}

void test_e2z57_the_health_line_names_the_power_cycle() {
  // E2-B4: the microSD row by state moved to nimbus/orch/health_rows.h (sdCardRow, behaviour in test_health_rows).
  const std::string src = readFile("lib/core/include/nimbus/orch/health_rows.h");
  TEST_ASSERT_FALSE(src.empty());
  TEST_ASSERT_TRUE(has(readFile("src/agent/health.cpp"), "nimbus::orch::sdCardRow(ci)"));
  TEST_ASSERT_FALSE_MESSAGE(has(src, "memory runs on flash until a restart"), "the old line");
  TEST_ASSERT_FALSE_MESSAGE(has(src, "turn Nimbus off and on again"), "the round-one line");
  TEST_ASSERT_TRUE(has(src, "unplug the power and any battery, "));
  TEST_ASSERT_TRUE(has(src, "wait a few seconds, plug it in again: Power off alone is not enough)"));
}

// E2-Z76 (lane E2-Z67d, row P1: "roles survive a restart" failed on the board): engine 2's boot loads the stored roles
// before it reports ready, as engine 1's does. Without it a restart left the table empty: a guest or a revoked chat
// that is still on the allowlist read as a user (roleOfChat's no-row rule), and the next role change saved a table
// holding only that one row.
void test_e2z76_engine2_boot_loads_the_stored_roles() {
  const std::string src = readFile(kSeam);
  TEST_ASSERT_FALSE(src.empty());
  const size_t begin = src.find("void begin(HeavyFabric* fabric, const Sinks& sinks) {");
  TEST_ASSERT_TRUE_MESSAGE(begin != std::string::npos, "engine 2's begin");
  const size_t load = src.find("  loadTenants();", begin);
  const size_t ready = src.find("alog(\"orchestrator: engine 2 ready", begin);
  TEST_ASSERT_TRUE_MESSAGE(load != std::string::npos, "the roles are loaded");
  TEST_ASSERT_TRUE_MESSAGE(ready != std::string::npos && load < ready, "before the engine reports ready");
  pins("src/agent/orchestrator_e1.cpp", {"  loadTenants();"});   // engine 1's boot, the model
}

// E2-Z76 (the boot audit, analysis-2026-12-12/boot-audit-result.json): three more steps only engine 1's boot took.
void test_e2z76_engine2_boot_takes_engine1s_other_boot_steps() {
  const std::string src = readFile(kSeam);
  TEST_ASSERT_FALSE(src.empty());
  const size_t agents = src.find("void beginAgents() {");
  const size_t begin = src.find("void begin(HeavyFabric* fabric, const Sinks& sinks) {");
  TEST_ASSERT_TRUE(agents != std::string::npos && begin != std::string::npos && agents < begin);
  const size_t hold = src.find("g_jobs->setAttnHoldMs(g_attnHoldMs);", agents);
  TEST_ASSERT_TRUE_MESSAGE(hold != std::string::npos && hold < begin, "the attention-hold latch reaches the job engine");
  const size_t ready = src.find("alog(\"orchestrator: engine 2 ready", begin);
  for (const char* step : {"connectors::migrateCodeInterpreterCards();", "provider_verify::queueRouterPriceRefill(150000);"}) {
    const size_t at = src.find(step, begin);
    TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos && at < ready, step);
  }
  pins("src/agent/orchestrator_e1.cpp", {"g_jobs->setAttnHoldMs(g_attnHoldMs);", "connectors::migrateCodeInterpreterCards();",
                                           "provider_verify::queueRouterPriceRefill(150000);"});
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_g04_open_questions_are_wired_on_the_device);
  RUN_TEST(test_g05_the_directive_is_wired_on_the_device);
  RUN_TEST(test_g12_the_engine2_settings_are_stored_shown_and_read);
  RUN_TEST(test_int630_the_waiting_results_files_reach_every_chat);
  RUN_TEST(test_g35_the_truth_check_has_its_probe_and_state);
  RUN_TEST(test_drm1_every_turn_reaches_the_daily_checks_record);
  RUN_TEST(test_drm1_the_suggestion_switch_is_one_setting_on_both_surfaces);
  RUN_TEST(test_cch1_the_cache_lifetime_is_one_setting_on_both_surfaces);
  RUN_TEST(test_sml2_the_status_names_the_rings_brightness_in_force);
  RUN_TEST(test_cch1_both_surfaces_write_the_same_key_and_read_the_same_value);
  RUN_TEST(test_pho1_the_photo_budget_is_one_setting_on_both_surfaces);
  RUN_TEST(test_g61_no_card_runs_the_conversation_on_the_flash_tier);
  RUN_TEST(test_g58_g59_the_profile_and_live_settings_reach_the_binding);
  RUN_TEST(test_g74_clear_writes_the_boundary_row);
  RUN_TEST(test_alb1_every_row_of_the_device_says_whose_it_is);
  RUN_TEST(test_alb1_a_heic_over_the_limit_is_told_as_a_picture);
  RUN_TEST(test_alb1_the_microphones_row_keeps_its_words);
  RUN_TEST(test_g100_compact_acknowledges_first);
  RUN_TEST(test_g86_the_head_switch_guard_and_the_fit_note);
  RUN_TEST(test_fix651_ota_status_reads_what_is_true);
  RUN_TEST(test_g60_g52_g30_quota_voice_and_router_deps);
  RUN_TEST(test_g64_the_test_seams_tell_the_truth_on_engine2);
  RUN_TEST(test_g95_search_takes_a_project);
  RUN_TEST(test_leftover_a_and_g54_on_the_device_pages_and_status);
  RUN_TEST(test_z15_a_rebuild_asks_reload_first);
  RUN_TEST(test_z15_a_card_held_from_boot_runs_on_flash_and_is_carried_back);
  RUN_TEST(test_z15_erase_storage_takes_the_flash_conversation);
  RUN_TEST(test_z15_the_notes_writers_hold_the_card_lock);
  RUN_TEST(test_z15_the_truth_probe_is_gated);
  RUN_TEST(test_z15_the_hil_marker_is_on_the_engine1_step_only);
  RUN_TEST(test_z17_g102_the_held_note_recheck_is_bound_and_gated);
  RUN_TEST(test_z17_g64_every_test_route_works_or_says_engine1_only);
  RUN_TEST(test_z17_g97_web_search_is_gated_on_a_key);
  RUN_TEST(test_abl1_the_search_goes_by_the_ability_table);
  RUN_TEST(test_z17_b2_b5_erase_refusal_and_the_no_card_photo);
  RUN_TEST(test_z22_the_stores_rows_are_built_psram_first);
  RUN_TEST(test_z24_the_flash_lines_are_true);
  RUN_TEST(test_z32_connectors_to_add_are_bound);
  RUN_TEST(test_e2z57_the_health_line_names_the_power_cycle);
  RUN_TEST(test_r193_the_archive_import_splits_its_refusal);
  RUN_TEST(test_e2z76_engine2_boot_loads_the_stored_roles);
  RUN_TEST(test_e2z76_engine2_boot_takes_engine1s_other_boot_steps);
  return UNITY_END();
}
