// test_e2_turn_parity - lane E2-Z1 (the 29 Nov parity audit, wave 1): engine 2's device turn path
// keeps what the released engine does. The device seam (src/agent/orchestrator_plain.cpp) links only
// into an engine-2 image, so its wiring is pinned by its text here, and each portable piece it calls
// is run on the host:
//   - G11: a chat with no access (revoked, or a stranger on a public-mode device) gets engine 1's
//     answer from the device, no turn and no paid request;
//   - G40: the sub-agents' ring events, colours and spawn sound, and the head arc kept lit;
//   - G107: a head arc lit past the attended hard wall plus 2 min is cleared once;
//   - G44, G45, G46: the job engine's file route, produced-file capture, brief context and skill resolver
//     (their behaviour over the real JobEngine is test_plain_agents');
//   - G62: no turn below engine 1's heap floors; G63: device.status lastFail; G87: providerPause;
//     G90: the image result's send hint; G101: the owner's dropped-model notice (G55 is pinned in
//     test_plain_chat_binding beside the line it replaced).
#include <unity.h>

#include <cstdio>
#include <string>

#include "nimbus/harness/plain/guards.h"

namespace plain = agent::plain;

namespace {

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

std::string sourceOf(const char* path) {
  std::string text;
  FILE* fp = std::fopen(path, "rb");
  if (!fp) return text;
  char buf[4096];
  for (size_t n; (n = std::fread(buf, 1, sizeof buf, fp)) > 0;) text.append(buf, n);
  std::fclose(fp);
  return text;
}

const std::string& seam() {
  static const std::string s = sourceOf("src/agent/orchestrator_plain.cpp");
  return s;
}

// The body of the function whose definition starts with `head` (up to the next line that is "}").
std::string bodyOf(const std::string& head) {
  const std::string& s = seam();
  const size_t at = s.find(head);
  if (at == std::string::npos) return std::string();
  const size_t end = s.find("\n}\n", at);
  return s.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

void pinAll(const std::string& where, std::initializer_list<const char*> pins) {
  TEST_ASSERT_FALSE_MESSAGE(where.empty(), "the seam text was not found");
  for (const char* p : pins) TEST_ASSERT_TRUE_MESSAGE(has(where, p), p);
}

}  // namespace

void setUp() {}
void tearDown() {}

// G11: the gate is the first thing a person's message meets, a kept message and a cut turn meet it too,
// and it sends a fixed line (no turn, no request).
static void test_a_chat_with_no_access_is_told_so_and_gets_no_turn() {
  pinAll(bodyOf("bool noAccess(const String& chatId) {"),
         {"!localChat(chatId) && roleOfChat(chatId) == nimbus::orch::Role::Unknown"});
  const std::string run = bodyOf("bool runOne(const String& text, const String& fromName, const String& chatId) {");
  pinAll(run, {"if (noAccess(chatId)) {", "return sayInstead(chatId, kNoAccessLine);"});
  TEST_ASSERT_TRUE_MESSAGE(run.find("noAccess(chatId)") < run.find("answeredBeforeTurn("), "the gate comes before the paid gates");
  TEST_ASSERT_TRUE(run.find("noAccess(chatId)") < run.find("chatFor("));
  pinAll(bodyOf("plain::WaitingAnswer answerKept("), {"if (noAccess(chatId)) {", "sayInstead(chatId, kNoAccessLine);"});
  pinAll(bodyOf("void bootLostChat() {"), {"if (noAccess(chatId)) {"});
  pinAll(seam(), {"You don't have access to this assistant. Contact the owner if you think this is a mistake."});
}

// G40: engine 1's three job settings, and engineRunning true once engine 2 began.
static void test_sub_agents_reach_the_ring_and_the_speaker() {
  pinAll(bodyOf("JobEngine::Deps buildJobDeps() {"),
         {"d.event = [](const nimbus::attn::Event& e) {", "if (g_sinks.event) g_sinks.event(e);",
          "if (strcmp(cue, \"spawn\") == 0) ::sfx::fire(nimbus::sfx::Ev::AgentSpawn);",
          "d.backendHue = [](const char* b) { return backendHue(b); };"});
  pinAll(seam(), {"bool engineRunning() { return s_begun; }"});
}

// G107: the reaper's rule on the host, and the seam's clock around a turn's arc.
static void test_a_stuck_head_arc_is_cleared_once() {
  TEST_ASSERT_EQUAL_UINT32(plain::kAttendedHardWallMs + 120000u, plain::kStuckArcMs);
  TEST_ASSERT_FALSE(plain::turnArcStuck(0, 5000000));                              // no turn's arc
  TEST_ASSERT_FALSE(plain::turnArcStuck(1000, 1000 + plain::kStuckArcMs - 1));     // still inside the cap
  TEST_ASSERT_TRUE(plain::turnArcStuck(1000, 1000 + plain::kStuckArcMs));
  TEST_ASSERT_TRUE(plain::turnArcStuck(0xFFFFF000u, 0xFFFFF000u + plain::kStuckArcMs));   // across the wrap
  const std::string reap = bodyOf("bool engineReapStuckTurn(uint32_t nowMs) {");
  pinAll(reap, {"plain::turnArcStuck(since, nowMs)", "s_turnArcSinceMs.compare_exchange_strong(since, 0u)",
                "engineSetHeadArc(false);"});
  const std::string turn = bodyOf("bool turnFor(plain::ChatBinding& b, const String& chatId");
  pinAll(turn, {"s_turnArcSinceMs.store(millis() | 1u, std::memory_order_relaxed);",
                "s_turnArcSinceMs.store(0, std::memory_order_relaxed);"});
}

// G44, G45, G46: engine 1's four job settings on the device.
static void test_the_job_engine_gets_files_context_and_skills() {
  pinAll(bodyOf("void jobModelDeps(JobEngine::Deps& d) {"),
         {"d.fileSpawnProvider = [] { return std::string(nimbus::orch::pdfRouteProvider(connectors::pdfRoute())); };",
          "d.resolveSkill = [](const std::string& id) { return skills::spawnCapsule(id); };",
          // lane E2-CUM1: the model that takes a file the picked one does not
          "return std::string(store::roleDefaultModel(String(p.c_str()), nimbus::orch::DefaultRole::Sub).c_str());"});
  pinAll(bodyOf("void jobFileDeps(JobEngine::Deps& d) {"),
         {"agent::captureProviderFile(backend, fileId, fileName, project, name, tag,",
          "return note.rfind(kFileSaved, 0) == 0 ? \"[saved: \" + note.substr(sizeof(kFileSaved) - 1) : note;",
          "const std::vector<nimbus::orch::EpisodicMessage> rows = briefRows(chatId, plain::kBriefRowsRead);",
          // review of wave 1 (lane E2-Z5): the brief stops at engine 2's /clear cutoff
          "return plain::briefContext(rows, clearedThru(chatId));"});
  pinAll(bodyOf("std::vector<nimbus::orch::EpisodicMessage> briefRows("), {"return memory::episodic().query(q);"});
}

// G62: engine 1's floors, checked before a person's row, before a report turn and before a kept message;
// review of wave 1 (lane E2-Z5): an automatic turn (a report, a routine, a wake-up) at engine 1's 14,000 B.
static void test_no_turn_starts_below_the_heap_floors() {
  pinAll(bodyOf("bool heapLow(const String& chatId, uint32_t floor = ORCH_TURN_HARD_FLOOR) {"),
         {"freeNow >= floor && largest >= ORCH_TURN_MIN_LARGEST_BLOCK", "alogf("});
  const std::string run = bodyOf("bool runOne(const String& text, const String& fromName, const String& chatId) {");
  pinAll(run, {"if (heapLow(chatId)) {", "return sayInstead(chatId, kLowMemoryLine);"});
  TEST_ASSERT_TRUE_MESSAGE(run.find("heapLow(chatId)") < run.find("captureOwnerRow(text, fromName, chatId, true)"),
                           "deferred before its row, as engine 1");
  pinAll(bodyOf("plain::Status reportTurnIn("), {"waitsForHistory(chat, true) || heapLow(chat, ORCH_AUTO_TURN_MIN_HEAP))"});
  pinAll(bodyOf("bool autoHeapLow("), {"heapLow(chat, ORCH_AUTO_TURN_MIN_HEAP)"});
  pinAll(bodyOf("plain::WaitingAnswer answerKept("), {"if (heapLow(chatId)) {", "s_keptRetryAt = millis() | 1;"});
}

// G63: a failed turn is recorded (not a Busy one, which never started) and served as engine 1's object.
static void test_a_failed_turn_is_device_status_last_fail() {
  pinAll(bodyOf("bool turnFor(plain::ChatBinding& b, const String& chatId"),
         // Lane E2-M1 round 2: a memory end (its Status is ok) is noted too.
         {"if ((!st.ok() && st.err != nimbus::orch::tx::Err::Busy) || out.end.cause == \"memory\") noteLastFail(chatId, msg.m, st, out);"});
  pinAll(bodyOf("void noteLastFail("),
         {"nimbus::orch::sanitizeFailText(cause.data(), cause.size(), nimbus::orch::FailureChain::kTextMax)",
          "std::lock_guard<std::mutex> lk(s_lastFailMx);"});
  pinAll(bodyOf("String lastFailJson() {"),
         {"if (!s_lastFailMs) return String(\"null\");", "d[\"turn\"]", "d[\"src\"]", "d[\"agoS\"]", "d[\"cause\"]"});
}

// G87, G90, G101.
static void test_pause_send_hint_and_model_notice() {
  pinAll(bodyOf("nimbus::orch::HeadPause providerPause(const std::string& p, nimbus::orch::PaidSeam seam) {"),
         {"nimbus::orch::parkPause(p, seam, millis(), /*dueIsOpen=*/true);",
          "hp.overBudget = store::providerOverBudget(String(p.c_str()));"});
  pinAll(bodyOf("bool fileSendForTurn() {"),
         {"if (!turnInFlight()) return telegramDeliverable(std::string());",
          "telegramDeliverable(std::string(s_turnChat.c_str())) &&"});
  pinAll(bodyOf("void takeModelNoticeFor(const String& chatId) {"),
         {"if (!limitChatOf(std::string(chatId.c_str())).notice) return;", "store::takeModelNotice();",
          "sayInstead(chatId, line.c_str());"});   // E2-NTC1: sayInstead records it in his conversation
  pinAll(bodyOf("bool runOne(const String& text, const String& fromName, const String& chatId) {"),
         {"takeModelNoticeFor(chatId);"});
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_chat_with_no_access_is_told_so_and_gets_no_turn);
  RUN_TEST(test_sub_agents_reach_the_ring_and_the_speaker);
  RUN_TEST(test_a_stuck_head_arc_is_cleared_once);
  RUN_TEST(test_the_job_engine_gets_files_context_and_skills);
  RUN_TEST(test_no_turn_starts_below_the_heap_floors);
  RUN_TEST(test_a_failed_turn_is_device_status_last_fail);
  RUN_TEST(test_pause_send_hint_and_model_notice);
  return UNITY_END();
}
