// test_plain_cues - engine 2 plays engine 1's turn sound cues (lane E2-Z5 G41): turn start for a person's
// turn, reply sent once a reply with text went out, memory saved for a note stored now. The rules are
// plain/cues.h; the device seams (orchestrator_plain.cpp, notes_device.cpp) fire each through ::sfx::fire,
// which applies the owner's level and volume. Red before the lane: no cue on engine 2 at all.
#include <unity.h>

#include <cstdio>
#include <string>

#include "nimbus/harness/plain/cues.h"

namespace plain = agent::plain;
using nimbus::orch::notes::Origin;

void setUp() {}
void tearDown() {}

namespace {

std::string source(const char* path) {
  std::string text;
  FILE* fp = std::fopen(path, "rb");
  if (!fp) return text;
  char buf[4096];
  size_t n = 0;
  while ((n = std::fread(buf, 1, sizeof buf, fp)) > 0) text.append(buf, n);
  std::fclose(fp);
  return text;
}

bool has(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

}  // namespace

void test_turn_start_is_for_a_persons_turn_only() {
  TEST_ASSERT_TRUE(plain::turnStartCue(plain::Trigger::Owner, "1001"));
  TEST_ASSERT_TRUE(plain::turnStartCue(plain::Trigger::Console, "serial"));
  TEST_ASSERT_FALSE(plain::turnStartCue(plain::Trigger::Owner, "system"));
  for (plain::Trigger t : {plain::Trigger::Routine, plain::Trigger::AgentResult, plain::Trigger::Notice, plain::Trigger::Resume})
    TEST_ASSERT_FALSE(plain::turnStartCue(t, "1001"));
}

void test_reply_sent_needs_a_delivered_reply_with_text() {
  plain::TurnOutcome o;
  TEST_ASSERT_FALSE(plain::replySentCue(o));
  o.delivered = true;
  TEST_ASSERT_FALSE(plain::replySentCue(o));
  o.text = "Done.";
  TEST_ASSERT_TRUE(plain::replySentCue(o));
}

void test_memory_saved_is_a_note_stored_now() {
  TEST_ASSERT_TRUE(plain::memSavedCue(true, Origin::Attended, "set"));
  TEST_ASSERT_FALSE(plain::memSavedCue(false, Origin::Attended, "set"));
  TEST_ASSERT_FALSE(plain::memSavedCue(true, Origin::Tainted, "set"));      // kept for approval
  TEST_ASSERT_FALSE(plain::memSavedCue(true, Origin::Unattended, "set"));   // kept for approval
  TEST_ASSERT_FALSE(plain::memSavedCue(true, Origin::Attended, "remove"));
}

// The device seams fire each cue through ::sfx::fire (the hook engine 1's d.fire reaches).
void test_the_device_seams_fire_the_three_cues() {
  const std::string orch = source("src/agent/orchestrator_plain.cpp"), notes = source("src/agent/notes_device.cpp");
  TEST_ASSERT_FALSE(orch.empty() || notes.empty());
  TEST_ASSERT_TRUE(has(orch, "if (plain::turnStartCue(msg.trigger, chatId.c_str())) ::sfx::fire(nimbus::sfx::Ev::TurnStart);"));
  TEST_ASSERT_TRUE(has(orch, "if (plain::replySentCue(out)) ::sfx::fire(nimbus::sfx::Ev::ReplySent);"));
  TEST_ASSERT_TRUE(has(notes, "::sfx::fire(nimbus::sfx::Ev::MemSaved);"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_turn_start_is_for_a_persons_turn_only);
  RUN_TEST(test_reply_sent_needs_a_delivered_reply_with_text);
  RUN_TEST(test_memory_saved_is_a_note_stored_now);
  RUN_TEST(test_the_device_seams_fire_the_three_cues);
  return UNITY_END();
}
