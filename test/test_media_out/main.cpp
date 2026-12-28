// media_out: a caption goes whole up to Telegram's limit and its rest comes back for a text message, and an item of the
// send queue is filled whole or refused (lane E2-SAY1, step 2). Over every length around the limit, in 1, 2, 3 and 4 byte
// characters: what is sent plus what is left over is what was asked, but for the white space at the cut.
#include <unity.h>

#include <string>

#include "nimbus/net/media_out.h"

using nimbus::net::cutCaption;
using nimbus::net::kTgCaptionBytes;
using nimbus::net::kTgCaptionUnits;

void setUp() {}
void tearDown() {}

namespace {

size_t unitsOf(const std::string& s) {
  size_t n = 0;
  for (unsigned char c : s) n += (c & 0xC0) == 0x80 ? 0 : c >= 0xF0 ? 2 : 1;
  return n;
}
bool wholeCharacters(const std::string& s) {
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = (unsigned char)s[i];
    const size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
    if (!len || i + len > s.size()) return false;
    i += len;
  }
  return true;
}
std::string squeezed(const std::string& s) {
  std::string out;
  for (char c : s)
    if (c != ' ' && c != '\n') out += c;
  return out;
}

}  // namespace

static void test_nothing_of_a_caption_is_lost_at_any_length() {
  const std::string chars[] = {"a", "\xC3\xBC", "\xE2\x82\xAC", "\xF0\x9F\x90\xB1"};   // a, u umlaut, euro, a cat
  for (const std::string& ch : chars)
    for (const size_t word : {size_t(1), size_t(7), size_t(700), size_t(5000)})
      for (size_t units = 1000; units <= 1100; ++units) {
        std::string text;
        for (size_t n = 0, u = 0; u < units; ++n) {
          const bool gap = n % (word + 1) == word;
          text += gap ? std::string(n % 3 ? " " : "\n") : ch;
          u += gap ? 1 : unitsOf(ch);
        }
        struct { std::string head, rest; } c{text, "left over"};
        cutCaption(c.head, c.rest);
        const std::string at = "units " + std::to_string(units) + ", word " + std::to_string(word);
        if (unitsOf(text) <= kTgCaptionUnits) {
          TEST_ASSERT_TRUE_MESSAGE(c.head == text && c.rest.empty(), at.c_str());
          continue;
        }
        TEST_ASSERT_TRUE_MESSAGE(unitsOf(c.head) <= kTgCaptionUnits && c.head.size() <= kTgCaptionBytes, at.c_str());
        TEST_ASSERT_TRUE_MESSAGE(wholeCharacters(c.head) && wholeCharacters(c.rest), at.c_str());
        TEST_ASSERT_TRUE_MESSAGE(squeezed(c.head) + squeezed(c.rest) == squeezed(text), at.c_str());
        TEST_ASSERT_TRUE_MESSAGE(unitsOf(c.head) > kTgCaptionUnits / 3, at.c_str());   // no needless early cut
        if (word < 100) {   // between two words, never inside one
          const size_t next = c.head.size();
          TEST_ASSERT_TRUE_MESSAGE(text[next] == ' ' || text[next] == '\n', at.c_str());
        }
      }
}

static void test_an_item_is_whole_or_refused() {
  static nimbus::net::MediaItem m;
  const std::string caption(kTgCaptionBytes, 'c'), path(95, 'p'), chat(31, '1');
  TEST_ASSERT_TRUE(nimbus::net::fillMediaItem(m, chat.c_str(), "document", path.c_str(), caption.c_str(), true));
  TEST_ASSERT_TRUE(chat == m.chatId && path == m.path && caption == m.caption && m.sd);
  TEST_ASSERT_EQUAL_STRING("document", m.kind);
  TEST_ASSERT_TRUE(nimbus::net::fillMediaItem(m, "1", "photo", "/x", nullptr, false));
  TEST_ASSERT_EQUAL_STRING("", m.caption);
  TEST_ASSERT_FALSE(m.sd);
  TEST_ASSERT_FALSE(nimbus::net::fillMediaItem(m, "1", "document", "/x", (caption + "c").c_str(), true));
  TEST_ASSERT_FALSE(nimbus::net::fillMediaItem(m, "1", "document", (path + "p").c_str(), "", true));
  TEST_ASSERT_FALSE(nimbus::net::fillMediaItem(m, (chat + "1").c_str(), "document", "/x", "", true));
  TEST_ASSERT_FALSE(nimbus::net::fillMediaItem(m, "1", "sticker", "/x", "", true));
  TEST_ASSERT_FALSE(nimbus::net::fillMediaItem(m, "1", "document", "", "", true));
  TEST_ASSERT_FALSE(nimbus::net::fillMediaItem(m, "1", nullptr, "/x", "", true));
}

// Every answer of Telegram to an upload inside the call is one of the ways a send can end, and only a taken file counts as
// on its way (what the assistant then reads: test_plain_send).
static void test_an_upload_inside_the_call_has_telegrams_answer() {
  using nimbus::net::MediaTake;
  using nimbus::net::TgSend;
  const struct { int status; MediaTake take; } cases[] = {
      {-1, MediaTake::Busy}, {0, MediaTake::Unsure}, {200, MediaTake::Queued}, {400, MediaTake::Refused},
      {413, MediaTake::Refused}, {429, MediaTake::Busy}, {502, MediaTake::Unsure}};
  for (const auto& k : cases)
    TEST_ASSERT_TRUE_MESSAGE(nimbus::net::mediaTaken(nimbus::net::classifyTgSend({k.status >= 0, k.status >= 0, k.status})) == k.take,
                             std::to_string(k.status).c_str());
  for (const TgSend s : {TgSend::Ok, TgSend::Refused, TgSend::NotSent, TgSend::Unconfirmed})
    TEST_ASSERT_EQUAL(s == TgSend::Ok, nimbus::net::mediaTaken(s) == MediaTake::Queued);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_nothing_of_a_caption_is_lost_at_any_length);
  RUN_TEST(test_an_item_is_whole_or_refused);
  RUN_TEST(test_an_upload_inside_the_call_has_telegrams_answer);
  return UNITY_END();
}
