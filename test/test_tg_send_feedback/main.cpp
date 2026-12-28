// test_tg_send_feedback - a file queued for Telegram never ends in silence. files.send
// answers "queued <project>/<name> for Telegram delivery" and the upload runs later on
// the poll task (drainMedia, through sendMediaItem); when that upload fails, the chat is
// told once that the file could not be sent and is still under Files. In a turn engine 2 uploads inside the
// call and the assistant hears how it ended instead (lane E2-SAY1). The upload is device code, so the
// guard reads src/agent/telegram.cpp itself: the failure branch sits after the
// upload, covers stored (SD) files, goes through the archived direct send, and names
// the file. Counter-cases prove the reader sees a missing or misplaced notice.
#include <unity.h>

#include <cstdio>
#include <string>

void setUp() {}
void tearDown() {}

static std::string readFile(const char* path) {
  std::string out;
  FILE* f = std::fopen(path, "rb");
  if (!f) return out;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
  std::fclose(f);
  return out;
}

// The body of the function whose definition starts with `sig` (brace matched).
static std::string bodyOf(const std::string& src, const char* sig) {
  const size_t at = src.find(sig);
  if (at == std::string::npos) return "";
  size_t open = src.find('{', at);
  int depth = 0;
  for (size_t i = open; i < src.size(); i++) {
    if (src[i] == '{') depth++;
    if (src[i] == '}' && --depth == 0) return src.substr(open, i - open + 1);
  }
  return "";
}

// Empty when the drain body tells the owner about a failed stored-file upload; else why not.
static std::string feedbackProblem(const std::string& body) {
  const size_t post = body.find("uploadMedia(");
  if (post == std::string::npos) return "no upload in the drain";
  // E2-NTC1: the notice is recorded in the chat's conversation too (sendNowRecorded, fenced: it names a file).
  const size_t fail = body.find("sendNowRecorded(m.chatId,", post);
  if (fail == std::string::npos) return "no notice after a failed stored-file upload";
  const size_t eol = body.find('\n', fail);
  const std::string line = body.substr(fail, eol - fail);
  if (line.find("base") == std::string::npos) return "the notice does not name the file";
  if (line.find("saved under Files") == std::string::npos) return "the notice does not say where the file is";
  return "";
}

static void test_failed_upload_tells_the_owner() {
  const std::string src = readFile("src/agent/telegram.cpp");
  TEST_ASSERT_TRUE_MESSAGE(src.size() > 10000, "cannot read src/agent/telegram.cpp (run from repo root)");
  const std::string item = bodyOf(src, "static nimbus::net::TgSend sendMediaItem(const Item& m, bool tell = true) {");   // both engines' drain
  TEST_ASSERT_TRUE_MESSAGE(!item.empty(), "sendMediaItem not found");
  const std::string why = feedbackProblem(item);
  TEST_ASSERT_TRUE_MESSAGE(why.empty(), why.c_str());
  // sendNow is the archived direct send (its own guard lives in test_tg_hooks).
  TEST_ASSERT_TRUE(bodyOf(src, "static bool sendNow(const char* chatId, const char* text, int64_t replyTo = 0, nimbus::net::TgSend* proved = nullptr) {")
                       .find("agent::tgarchive::onOutboundText(") != std::string::npos);
}

static void test_the_reader_sees_a_missing_or_misplaced_notice() {
  TEST_ASSERT_FALSE(feedbackProblem("{\n  const bool ok = uploadMedia(a).ok;\n}\n").empty());
  TEST_ASSERT_FALSE(feedbackProblem("{\n  if (!ok && m.sd) sendNowRecorded(m.chatId, \"x\");\n"
                                    "  const bool ok = uploadMedia(a).ok;\n}\n").empty());
  TEST_ASSERT_FALSE(feedbackProblem("{\n  const bool ok = uploadMedia(a).ok;\n"
                                    "  if (!ok && m.sd) sendNowRecorded(m.chatId, \"Couldn't send it.\");\n}\n").empty());
  // E2-NTC1: the old unrecorded send is a missing notice now (the chat's conversation never holds it).
  TEST_ASSERT_FALSE(feedbackProblem("{\n  const bool ok = uploadMedia(a).ok;\n  if (!ok && m.sd) sendNow(m.chatId, "
                                    "(String(\"Couldn't send \") + base + \". It's saved under Files.\").c_str());\n}\n")
                        .empty());
  TEST_ASSERT_TRUE(feedbackProblem("{\n  const bool ok = uploadMedia(a).ok;\n  if (!ok && m.sd)\n    sendNowRecorded(m.chatId, "
                                   "String(\"Couldn't send \") + base + \". It's saved under Files.\", true);\n}\n")
                       .empty());
}

// Lane E2-SAY1: a file asked for in a turn is uploaded inside the call, behind what waits, and its result is Telegram's: a
// file the same turn then deletes, replaces or restarts after is in the chat already. What waits is the rare rest: another
// task's file, or one asked for while the card is held. A failure has one teller: the assistant in the call, else the line.
static void test_a_file_goes_out_inside_the_call() {
  const std::string src = readFile("src/agent/telegram.cpp");
  const std::string queue = bodyOf(src, "static nimbus::net::MediaTake queueMedia(");
  size_t at = 0;
  for (const char* step : {"fillMediaItem(*item.p,", "if (onTurnTask() && !s_draining && !agent::memory::cardLockHeldHere()) {",
                           "drainMedia();", "return nimbus::net::mediaTaken(sendMediaItem(*item.p, /*tell=*/false));",
                           "return xQueueSend(g_mediaQ, item.p, 0) == pdTRUE ? MediaTake::Queued : MediaTake::Full;"}) {
    at = queue.find(step, at);
    TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, step);
  }
  const std::string item = bodyOf(src, "static nimbus::net::TgSend sendMediaItem(const Item& m, bool tell = true) {");
  TEST_ASSERT_TRUE(item.find("if (!ok && m.sd && tell)") != std::string::npos);
  TEST_ASSERT_TRUE(item.find("classifyTgSend({status >= 0, status >= 0, status})") != std::string::npos);
  // The drain is the only other sender, and its files have nobody else to tell of them.
  size_t calls = 0;
  for (size_t p = src.find("sendMediaItem("); p != std::string::npos; p = src.find("sendMediaItem(", p + 1)) ++calls;
  TEST_ASSERT_EQUAL_size_t(4, calls);   // its definition, the call and each engine's drain
  // Lane E2-SAY1: every end of an upload is named on its way to the assistant, so a new one cannot pass as another (-Wswitch).
  const std::string ways[] = {bodyOf(readFile("src/agent/files_subsystem.cpp"), "StoredSend storedSend(nimbus::net::MediaTake take) {"),
                              bodyOf(readFile("src/agent/tools_plain_send.cpp"), "ps::FileSent fileSent(files::StoredSend r) {"),
                              bodyOf(readFile("src/agent/tools_plain_send.h"), "inline ToolResult fileResult(FileSent r, const std::string& chat) {"),
                              bodyOf(readFile("nimbusd/src/hosted_send.h"), "inline ps::FileSent upload(")};
  for (const std::string& way : ways)
    TEST_ASSERT_TRUE_MESSAGE(way.find("switch (") != std::string::npos && way.find("default:") == std::string::npos, way.c_str());
  // The upload's class comes from the wire: -1 the request never left whole, 0 no status line, else the status.
  const std::string post = bodyOf(readFile("src/agent/adapters/http_multipart.cpp"), "bool post(const char* host,");
  at = 0;
  for (const char* step : {"status = -1;", "if (haveFile && fileSent < fileSize) {", "status = 0;", "status = atoi(sp + 1);"}) {
    at = post.find(step, at);
    TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, step);
  }
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_failed_upload_tells_the_owner);
  RUN_TEST(test_the_reader_sees_a_missing_or_misplaced_notice);
  RUN_TEST(test_a_file_goes_out_inside_the_call);
  return UNITY_END();
}
