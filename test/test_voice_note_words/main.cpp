// test_voice_note_words - what the sender of a voice note reads when nobody could hear it (nimbus/voice_note.h, lane
// E2-IN1). The class: every way a transcription ends has its own true line, a refusal is never tried twice, and only the
// owner reads about a key or a credit.
#include <unity.h>

#include <set>
#include <string>
#include <vector>

#include "nimbus/orch/media_label.h"
#include "nimbus/voice_flow.h"
#include "nimbus/voice_note.h"

using nimbus::voice::noteNotHeard;
using nimbus::voice::noteNotReceived;
using nimbus::voice::noteTryAgain;
using nimbus::voice::SttResult;
using Kind = SttResult::Kind;

void setUp() {}
void tearDown() {}

namespace {

SttResult http(int status, bool noCredit = false) {
  SttResult r;
  r.kind = Kind::Http;
  r.http = status;
  r.noCredit = noCredit;
  r.provider = "openai";
  return r;
}
SttResult of(Kind k, const char* refusal = "") {
  SttResult r;
  r.kind = k;
  r.provider = "openai";
  r.refusal = refusal;
  return r;
}
bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

struct Case {
  const char* what;
  SttResult r;
  const char* owner;    // a part of the owner's line
  bool sameForAll;      // anybody else reads the same
  bool again;           // the same note may be sent to the service once more
};
std::vector<Case> cases() {
  return {
      {"nothing understood", of(Kind::Ok), "Couldn't make out that voice message.", true, true},
      {"no network", of(Kind::NoNetwork), "Check the internet connection", true, true},
      {"no answer in time", http(0), "didn't answer in time", true, true},
      {"key refused", http(401), "OpenAI refused the key", false, false},
      {"key or model refused", http(403), "is refusing this access key or the AI model", false, false},
      {"no credit, by its status", http(402, true), "OpenAI is out of credit", false, false},
      {"no credit, by its code", http(429, true), "is refusing this account, usually for its credit or a limit", false, false},
      {"too long for the service", http(413), "Send it in shorter parts.", true, false},
      {"busy service", http(429), "Send it again in a minute", true, false},
      {"the service's fault", http(503), "The voice service had a problem.", true, true},
      {"a request it does not take", http(400), "The voice service had a problem.", true, false},
      {"no answer that reads", of(Kind::BadReply), "Something went wrong", true, true},
      {"no audio", of(Kind::NoAudio), "Something went wrong", true, false},
      {"the device is busy", of(Kind::Busy), "The device is busy right now.", true, true},
      {"refused before it was sent", of(Kind::Refused, "OpenAI is paused. Resume it in Usage."), "OpenAI is paused. Resume it in Usage.", false, false},
      {"refused with no words", of(Kind::Refused), nimbus::voice::kNoteNotNow, true, false},
  };
}

}  // namespace

void test_every_outcome_has_its_own_true_line() {
  std::set<int> kinds;
  for (const Case& c : cases()) {
    kinds.insert((int)c.r.kind);
    const std::string owner = noteNotHeard(c.r, true), other = noteNotHeard(c.r, false);
    TEST_ASSERT_TRUE_MESSAGE(has(owner, c.owner), (std::string(c.what) + ": " + owner).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(c.sameForAll, owner == other, (std::string(c.what) + ": " + other).c_str());
    // Only nothing understood reads as nothing understood: the device's old one line for every failure.
    TEST_ASSERT_EQUAL_MESSAGE(c.r.kind == Kind::Ok, has(owner, "Couldn't make out"), owner.c_str());
    for (const std::string& line : {owner, other}) {
      TEST_ASSERT_TRUE_MESSAGE(line.size() > 30 && line.size() < 260, line.c_str());
      TEST_ASSERT_TRUE_MESSAGE(line.back() == '.' || line.back() == ')', line.c_str());
      for (const char* no : {"\xE2\x80\x94", "!", " I ", "openai", "  ", ".."}) TEST_ASSERT_FALSE_MESSAGE(has(line, no), line.c_str());
    }
  }
  TEST_ASSERT_EQUAL_UINT_MESSAGE((size_t)Kind::NoAudio + 1, kinds.size(), "a kind of SttResult has no row here");
}

// The lines for a paused service (E2-ABL1's before the download, this one after it) are one line.
void test_a_refusal_is_said_once() {
  const SttResult paused = of(Kind::Refused, "Voice is unavailable for now. Try again later. (ref V09)");
  TEST_ASSERT_EQUAL_STRING(paused.refusal.c_str(), noteNotHeard(paused, true).c_str());
  for (const SttResult& r : {paused, http(401), http(402, true)})
    TEST_ASSERT_EQUAL_STRING(nimbus::voice::kNoteNotNow, noteNotHeard(r, false).c_str());
}

void test_nobody_but_the_owner_reads_about_a_key_or_a_credit() {
  for (const Case& c : cases())
    for (const char* no : {"key", "credit", "OpenAI", "web page", "account", "Spending"})
      TEST_ASSERT_FALSE_MESSAGE(has(noteNotHeard(c.r, false), no), c.what);
}

void test_a_refusal_is_not_tried_twice() {
  for (const Case& c : cases()) TEST_ASSERT_EQUAL_MESSAGE(c.again, noteTryAgain(c.r), c.what);
  SttResult heard = of(Kind::Ok);
  heard.text = "hello";
  TEST_ASSERT_FALSE(noteTryAgain(heard));
}

void test_a_note_that_did_not_come_says_why() {
  const std::string big = noteNotReceived(nimbus::orch::kMediaTooLarge);
  TEST_ASSERT_TRUE_MESSAGE(has(big, "too long") && has(big, "1 MB") && has(big, "shorter parts"), big.c_str());
  for (const char* why : {nimbus::orch::kMediaLowMemory, "it did not come", "", (const char*)nullptr}) {
    const std::string line = noteNotReceived(why);
    TEST_ASSERT_TRUE_MESSAGE(line.size() > 30 && line != big, line.c_str());
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_outcome_has_its_own_true_line);
  RUN_TEST(test_a_refusal_is_said_once);
  RUN_TEST(test_nobody_but_the_owner_reads_about_a_key_or_a_credit);
  RUN_TEST(test_a_refusal_is_not_tried_twice);
  RUN_TEST(test_a_note_that_did_not_come_says_why);
  return UNITY_END();
}
