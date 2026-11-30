// test_e2_z8_wiring - lane E2-Z8 (CUM-1012, ruling 130): the device halves of the engine-2 parity gaps.
// The library halves are tested in their own suites (test_plain_chat_binding test_z6_*, and the rest); the
// device seam (src/agent/*.cpp, src/net/*.cpp) links Arduino and cannot run here, so each wiring is pinned in
// its source: a pin missing means the device does not pass that dep, and the gap is open again.
#include <unity.h>

#include <cstdio>
#include <string>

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
  pins("src/agent/store.cpp", {"solide::memory::getInt(tx::kNvsMaxRounds, 0)", "return tx::clampSettings(s);",
                               "if (field == tx::kSettingHardTimeS) return putInt(tx::kNvsHardTimeS"});
  pins("src/net/webui.cpp", {"add(\"orchLoop\",", "add(\"loopDeadline\",", "add(\"compactKB\",",
                             "JsonArray rows = d[\"e2\"].to<JsonArray>();", "agent::store::setE2Setting(n, (int32_t)v.toInt())"});
  pins("include/web/ui_js.h", {"if(d.e2)d.e2.forEach(r=>set(r[0],r[4]));", "document.querySelectorAll('[data-e2]')"});
}

// G35: the truth check's probe (Anthropic heads with a key) and its state file reach every engine-2 chat.
void test_g35_the_truth_check_has_its_probe_and_state() {
  pins(kSeam, {"d.truthProbe = truthdev::plainProbe(provider);", "d.truthState = truthdev::plainState();",
               "d.truthSave = truthdev::savePlainState;"});
  pins("src/agent/truth_device.cpp", {"if (!truth::probeWire(headProvider.c_str())) return truth::ProbeFn();",
                                      "if (store::hasAnthropicKey()) return send(r);"});
}

// G61: with no card fitted at boot the conversation, its /clear number and search use the flash tier,
// and the person is told (the tier's own rules: test_tx_card_files test_the_flash_tier_*).
void test_g61_no_card_runs_the_conversation_on_the_flash_tier() {
  pins(kSeam, {"return txdev::noCardAtBoot() ? txdev::flashTxFiles() : txdev::cardTxFiles();",
               "d.files = &txFiles();", "d.noCard = noTier;", "plain::readGeneration(txFiles(), chatId.c_str(), g)",
               "tellFlashTier(chatId);   // G61"});
  pins("src/agent/tx_store_device.cpp", {"kFlashTxCap = 384 * 1024", "f->setSegmentRoll(kFlashTxRoll);"});
  pins("src/agent/history_tools_device.cpp", {"d.files = noCard ? &txdev::flashTxFiles() : &txdev::cardTxFiles();"});
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_g04_open_questions_are_wired_on_the_device);
  RUN_TEST(test_g05_the_directive_is_wired_on_the_device);
  RUN_TEST(test_g12_the_engine2_settings_are_stored_shown_and_read);
  RUN_TEST(test_g35_the_truth_check_has_its_probe_and_state);
  RUN_TEST(test_g61_no_card_runs_the_conversation_on_the_flash_tier);
  return UNITY_END();
}
