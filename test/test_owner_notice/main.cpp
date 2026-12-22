#include <unity.h>

#include <fstream>
#include <sstream>
#include <string>

#include "nimbus/net/owner_notice.h"

// Where a device notice raised on the Telegram poll task goes
// (nimbus/net/owner_notice.h). The class rule: every notice kind reaches someone. With a
// Telegram owner chat it goes there on Telegram (and its history row); with none (a
// web-only device, the usual first setup) it is an assistant row of the web chat,
// tagged as a device event, never dropped.

using nimbus::net::kOwnerNoticeAll;
using nimbus::net::NoticeRoute;
using nimbus::net::noticeRouteOf;
using nimbus::net::OwnerNotice;

void setUp() {}
void tearDown() {}

// Every kind, with and without an owner chat: never an empty chat, Telegram only for a
// real owner chat, a device-event tag only on the web chat's row.
static void test_every_notice_has_a_route() {
  for (const OwnerNotice kind : kOwnerNoticeAll) {
    const NoticeRoute owned = noticeRouteOf("6098532481", kind);
    TEST_ASSERT_EQUAL_STRING("6098532481", owned.chat.c_str());
    TEST_ASSERT_TRUE(owned.telegram);
    TEST_ASSERT_EQUAL_STRING("", owned.tag);
    const NoticeRoute web = noticeRouteOf("", kind);
    TEST_ASSERT_EQUAL_STRING("web", web.chat.c_str());
    TEST_ASSERT_FALSE(web.telegram);
    TEST_ASSERT_EQUAL_INT(0, std::string(web.tag).rfind("ev:", 0));
  }
}

// The storage notices share the storage tag the DoD and the web siblings use
// ("ev:sd", "ev:spend", now "ev:storage"); the storm breakers' notices have their own.
static void test_tags() {
  TEST_ASSERT_EQUAL_STRING("ev:storage", noticeRouteOf("", OwnerNotice::Storage).tag);
  TEST_ASSERT_EQUAL_STRING("ev:storage", noticeRouteOf("", OwnerNotice::FileStore).tag);
  TEST_ASSERT_EQUAL_STRING("ev:guard", noticeRouteOf("", OwnerNotice::Guard).tag);
  TEST_ASSERT_EQUAL_STRING("ev:notice", noticeRouteOf("", OwnerNotice::Device).tag);
}

std::string readFile(const char* path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  TEST_ASSERT_FALSE_MESSAGE(ss.str().empty(), path);
  return ss.str();
}

// Lane E2-SML2 (review Y4): with no person on the Telegram list the web page is the owner's, and the docs say so: every
// notice for him goes through the one route, on both tasks, and no site drops it first for want of a chat.
static void test_no_notice_for_the_owner_is_lost_without_a_person() {
  const std::string src = readFile("src/agent/device_notice.cpp");
  const std::string e2 = src.substr(0, src.find("#else   // engine 1"));
  const std::string to = e2.substr(e2.find("bool toOwner("), 900);
  TEST_ASSERT_TRUE(to.find("return owner.length() ? toChat(owner, text, block, outside) : toWeb(text, outside);") != std::string::npos);
  TEST_ASSERT_TRUE(e2.find("noticeRouteOf(std::string(), nimbus::net::OwnerNotice::Device);\n  record(String(r.chat.c_str()), text, r.tag, outside);") !=
                   std::string::npos);
  TEST_ASSERT_TRUE(e2.find(": toOwner(text, nullptr, s_out.block != 0, s_out.outside != 0);") != std::string::npos);
  TEST_ASSERT_TRUE(e2.find("bool reachesOwner(Resolver) { return true; }") != std::string::npos);
  for (const char* site : {"src/agent/provider_gate.cpp", "src/agent/memory_subsystem.cpp", "src/agent/adapters/image_vision.cpp",
                           "src/agent/cache_tips_device.cpp", "src/agent/telegram.cpp"})
    TEST_ASSERT_TRUE_MESSAGE(readFile(site).find("notice::reachesOwner(") != std::string::npos, site);
  TEST_ASSERT_TRUE(readFile("src/agent/tg_archive.cpp").find("notice::toOwner(msg, telegram::ownerChat, /*block=*/false);") != std::string::npos);
  TEST_ASSERT_TRUE(readFile("src/agent/orchestrator_plain.cpp").find("notice::toOwner(String(s_noticeOut), telegram::ownerChat") != std::string::npos);
}

// Once per episode on the web route: a row of the last day that already carries the
// notice (its tag among the row's tags, the same words) means it is not written again;
// another notice under the same tag, or a near-miss tag, does not count.
static void test_same_notice_row() {
  using nimbus::net::sameNoticeRow;
  const std::string text = "Nimbus: settings storage is full, so background saves are paused and some changes may not be saved.";
  TEST_ASSERT_TRUE(sameNoticeRow("ev:storage", text, "ev:storage", text));
  TEST_ASSERT_TRUE(sameNoticeRow("from:x,ev:storage", text, "ev:storage", text));
  TEST_ASSERT_FALSE(sameNoticeRow("ev:storagex", text, "ev:storage", text));
  TEST_ASSERT_FALSE(sameNoticeRow("ev:storage", "Nimbus: the file store is full.", "ev:storage", text));
  TEST_ASSERT_FALSE(sameNoticeRow("", text, "ev:storage", text));
  TEST_ASSERT_TRUE(nimbus::net::kWebNoticeRepeatHours >= 24);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_notice_has_a_route);
  RUN_TEST(test_tags);
  RUN_TEST(test_same_notice_row);
  RUN_TEST(test_no_notice_for_the_owner_is_lost_without_a_person);
  return UNITY_END();
}
