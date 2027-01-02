// test_plain_send - engine 2's send and speak (lane E2-P-OUT1, src/agent/tools_plain_send.h) inside real
// turns: the device's one-chat binding (chat_binding.h) with a scripted Claude head on the real Anthropic
// wire and a fake card, and the tool registered with fake effects standing for engine 1's delivery code
// (files::sendStored, orchestrator::sendToChat, speakOnDevice) and its screen (orchestrator::screenReply).
// Each test pins what was sent, to which chat, through which function:
//   - a stored file and a photo go through sendFile (files.send's lookup and media lane), the photo as
//     photo-only; a photo by ref of this conversation through sendPhotoRef;
//   - a second message goes to an allowed chat through sendText; a chat off the allowlist gets nothing;
//   - Voice replies on: a voice note through sendVoice with Telegram's message id in the result, and speak
//     (behind more) through the speaker; every text passed the screen first and a suppressed one is not sent;
//   - Voice replies off: a voice send arrives as text through sendText, speak says so, and the turn still
//     ends with the model's text in the chat (never silent).
#include <unity.h>

#include <cstdlib>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../../src/agent/tools_plain_send.h"
#include "../support/scripted_provider/scripted_provider.h"
#include "nimbus/harness/plain/chat_binding.h"
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/tool_groups.h"
#include "nimbus/orch/tx/card_files.h"

namespace plain = agent::plain;
namespace ps = agent::plainsend;
namespace sp = harness_test::scripted;
namespace tx = nimbus::orch::tx;
namespace orch = nimbus::orch;
namespace tr = agent::plain::texts::tool_results;

namespace {

constexpr uint64_t kEpoch0 = 1794920520ULL;   // Tue 17 Nov 2026 13:02 UTC
constexpr char kChat[] = "1001";
constexpr char kOther[] = "2002";   // on the allowlist

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

// A card that keeps files and folders (test_plain_agents's).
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

// One boot of the device with send and speak registered over recording effects.
struct Device {
  Device() : files(card) {
    platform.nowMs = [this] { return ms; };
    platform.nowEpoch = [this] { return kEpoch0 + ms / 1000u; };
    platform.delayMs = [this](uint32_t n) { ms += n; };
    platform.freeHeap = [] { return 200000u; };
    platform.allocLarge = [](size_t n) { return std::malloc(n); };
    platform.freeLarge = [](void* p) { std::free(p); };
    model.clock = &ms;
    ps::SendDeps d;
    d.inTurn = [this] { return inTurn; };
    d.turnChat = [this] { return inTurn ? std::string(kChat) : std::string(); };
    d.target = [this](const std::string& asked, const orch::Principal&, bool) {
      const std::string c = asked.empty() ? std::string(kChat) : asked;
      return allowed.count(c) ? c : std::string();
    };
    d.voiceOn = [this] { return voiceOn; };
    d.speakerMuted = [] { return false; };
    // The screen: the owner's output rule (here: "darn" becomes "d*rn") and the outbound screen (a text
    // with "forbidden" is suppressed).
    d.screen = [this](const std::string& chat, std::string& text) {
      screened.push_back(chat + "|" + text);
      if (has(text, "forbidden")) return false;
      for (size_t k; (k = text.find("darn")) != std::string::npos;) text.replace(k, 4, "d*rn");
      return true;
    };
    d.sendFile = [this](const std::string& project, const std::string& name, const std::string& chat,
                        const orch::Principal&, bool photoOnly, const std::string& caption) {
      effects.push_back(std::string("sendFile|") + chat + "|" + project + "/" + name + "|" +
                        (photoOnly ? "photo" : "any") + "|" + caption);
      return name == "missing.txt" ? ps::FileSent::NotFound : taken;
    };
    d.sendPhotoRef = [this](const std::string& ref, const std::string& chat, const std::string&) {
      effects.push_back("sendPhotoRef|" + chat + "|" + ref);
      return taken;
    };
    d.sendText = [this](const std::string& chat, const std::string& text) {
      effects.push_back("sendText|" + chat + "|" + text);
      return textGoes;
    };
    d.sendVoice = [this](const std::string& chat, const std::string& text) {
      effects.push_back("sendVoice|" + chat + "|" + text);
      ps::VoiceSent v;
      if (noVoice) {
        v.nothingSpeaks = v.account = true;
        v.notesSent = notesBefore;
        v.why = "nothing can speak right now";
        return v;
      }
      v.delivered = true;
      v.notesSent = 1;
      v.receipt = "777";
      return v;
    };
    d.speak = [this](const std::string& text, std::string&) {
      effects.push_back("speak|" + text);
      return true;
    };
    TEST_ASSERT_TRUE(ps::registerSendTools(reg, d));
    orch::registerMore(reg);
  }

  void boot() {
    plain::ChatBindingConfig c;
    c.provider = "anthropic";   // E2-R8a: the head slot has no default
    c.host = "api.anthropic.com";
    c.chatKey = kChat;
    c.model = "claude-haiku-5-5";
    c.summarizerModel = "claude-haiku-5-5";
    c.timeZone = "Europe/London";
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
    TEST_ASSERT_TRUE(binding->boot().ok());
  }

  // One person's message as one turn: the tool call the head makes, then its closing text.
  void turn(const std::string& tool, const std::string& args, const std::string& closing = "Done.") {
    model.push(sp::call(tool, args));
    model.push(sp::say(closing));
    plain::ChatMessage m;
    m.text = "please";
    out = plain::TurnOutcome{};
    inTurn = true;
    const plain::Status st = binding->turn(m, out);
    inTurn = false;
    TEST_ASSERT_TRUE_MESSAGE(st.ok(), st.where);
  }

  // The tool result the head read in the turn's second request.
  bool resultSays(const std::string& words) const { return has(model.last().body, words); }

  uint32_t ms = 1000;
  Card card;
  agent::Platform platform;
  sp::ScriptedProvider model;
  tx::CardTxFiles files;
  orch::ToolRegistry reg;
  std::unique_ptr<plain::ChatBinding> binding;
  bool inTurn = false;
  ps::FileSent taken = ps::FileSent::Queued;   // how the send queue takes a file
  bool textGoes = true;
  bool voiceOn = true;
  bool noVoice = false;       // no provider has a voice left ...
  size_t notesBefore = 0;     // ... after so many notes arrived
  std::set<std::string> allowed{kChat, kOther};
  std::vector<std::string> sent, effects, screened;
  plain::TurnOutcome out;
};

}  // namespace

void setUp() {}
void tearDown() {}

// D1: a stored file goes through files.send's code to this chat, its caption screened.
static void test_a_file_is_sent_through_files_send() {
  Device dev;
  dev.boot();
  dev.turn("send", R"({"kind":"file","path":"reports/march.csv"})", "Sent the report.");
  TEST_ASSERT_EQUAL(1, (int)dev.effects.size());
  TEST_ASSERT_EQUAL_STRING("sendFile|1001|reports/march.csv|any|reports/march.csv", dev.effects[0].c_str());
  TEST_ASSERT_EQUAL_STRING("1001|reports/march.csv", dev.screened[0].c_str());
  TEST_ASSERT_TRUE_MESSAGE(dev.resultSays(std::string(tr::kSendFileDone) + kChat), dev.model.last().body.c_str());
  TEST_ASSERT_EQUAL_STRING("1001|Sent the report.", dev.sent.back().c_str());
  dev.effects.clear();
  dev.turn("send", R"({"kind":"file","path":"reports/missing.txt"})");
  TEST_ASSERT_TRUE(dev.resultSays(tr::kSendNotFound));
}

// D1: a photo from the store goes photo-only; a photo of this conversation by its ref to this chat.
static void test_a_photo_is_sent_as_a_photo() {
  Device dev;
  dev.boot();
  dev.turn("send", R"({"kind":"photo","path":"pics/cat.jpg","caption":"darn cute"})");
  TEST_ASSERT_EQUAL_STRING("sendFile|1001|pics/cat.jpg|photo|d*rn cute", dev.effects[0].c_str());
  dev.turn("send", R"({"kind":"photo","ref":"p0123456789abcdef"})");
  TEST_ASSERT_EQUAL_STRING("sendPhotoRef|1001|p0123456789abcdef", dev.effects[1].c_str());
  TEST_ASSERT_TRUE(dev.resultSays(tr::kSendFileDone + std::string(kChat)));
  TEST_ASSERT_FALSE(has(plain::toolDecl("send")->description, "files are queued"));
  dev.turn("send", R"({"kind":"photo","ref":"p0123456789abcdef","chat":"2002"})");   // another chat: never by ref
  TEST_ASSERT_EQUAL(2, (int)dev.effects.size());
  TEST_ASSERT_TRUE(dev.resultSays(tr::kSendNoChat));
}

// Lane E2-SAY1: every way a file can end has an answer of its own, and only a queued one is a success (a new value of the
// enum without its words fails here).
static void test_e2say1_every_refusal_of_a_file_has_its_own_reason() {
  std::set<std::string> words;
  for (int i = 0; i <= int(ps::FileSent::Unsure); ++i) {
    const orch::ToolResult r = ps::detail::fileResult(ps::FileSent(i), kChat);
    TEST_ASSERT_EQUAL_MESSAGE(ps::FileSent(i) == ps::FileSent::Queued, r.success, std::to_string(i).c_str());
    TEST_ASSERT_TRUE_MESSAGE(words.insert(r.success ? r.output : r.error).second, std::to_string(i).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(ps::FileSent(i) == ps::FileSent::Unsure, r.unsure, std::to_string(i).c_str());   // E2-ASK2
  }
  // E2-ASK2: nor is a spoken message of which a part arrived, or whose note Telegram did not confirm, one that was not sent.
  for (const size_t notes : {0, 1, 3})
    for (const bool open : {false, true})
      for (const bool account : {false, true}) {
        ps::VoiceSent v;
        v.notesSent = notes, v.unsure = open, v.account = account, v.why = "the speech service is busy";
        const orch::ToolResult r = ps::detail::voiceResult(v);
        TEST_ASSERT_TRUE(!r.success && r.unsure == (notes || open));
      }
  // One that did not go up: neither busy nor not set up, and where the person gets it all the same. A text keeps its words.
  const std::string up = ps::detail::fileResult(ps::FileSent::Busy, kChat).error;
  TEST_ASSERT_TRUE_MESSAGE(up.rfind("not sent: ", 0) == 0 && !has(up, "busy") && !has(up, "not set up"), up.c_str());
  for (const char* why : {"no connection", "too slow", "asks to wait", "Files"}) TEST_ASSERT_TRUE_MESSAGE(has(up, why), up.c_str());
  Device dev;
  dev.boot();
  dev.textGoes = false;
  dev.turn("send", R"({"kind":"text","text":"hello"})");
  TEST_ASSERT_TRUE_MESSAGE(dev.resultSays(tr::kSendBusy), dev.model.last().body.c_str());
  dev.taken = ps::FileSent::Full;
  dev.turn("send", R"({"kind":"file","path":"reports/march.csv"})");
  TEST_ASSERT_TRUE_MESSAGE(dev.resultSays("the files before it still wait"), dev.model.last().body.c_str());
}

// Lane E2-SAY1: a caption over Telegram's limit: its start goes with the file, the rest as text, and together they are what
// was asked; the result says so, and how much is missing when the text did not go. By a path and by a photo's ref.
static void test_e2say1_a_long_caption_arrives_whole() {
  std::string caption;
  for (int i = 0; caption.size() < 2500; ++i) caption += "word" + std::to_string(i) + " ";
  caption += "end.";
  const std::string calls[] = {R"("kind":"file","path":"reports/march.csv")", R"("kind":"photo","ref":"p0123456789abcdef")"};
  for (const std::string& call : calls) {
    Device dev;
    dev.boot();
    dev.turn("send", "{" + call + R"(,"caption":")" + caption + "\"}");
    TEST_ASSERT_EQUAL(2, (int)dev.effects.size());
    const std::string text = "sendText|1001|";
    TEST_ASSERT_EQUAL(0, (int)dev.effects[1].find(text));
    const std::string rest = dev.effects[1].substr(text.size());
    TEST_ASSERT_TRUE(rest.size() > 1000 && caption.compare(caption.size() - rest.size(), rest.size(), rest) == 0);
    const std::string head = caption.substr(0, caption.size() - rest.size() - 1);
    TEST_ASSERT_TRUE(head.size() <= nimbus::net::kTgCaptionUnits && head.size() > 900);
    if (has(dev.effects[0], "sendFile|"))
      TEST_ASSERT_EQUAL_STRING(("sendFile|1001|reports/march.csv|any|" + head).c_str(), dev.effects[0].c_str());
    TEST_ASSERT_TRUE_MESSAGE(dev.resultSays(tr::kSendCaptionRest), dev.model.last().body.c_str());
    dev.textGoes = false;
    dev.turn("send", "{" + call + R"(,"caption":")" + caption + "\"}");
    TEST_ASSERT_TRUE_MESSAGE(dev.resultSays(tr::kSendCaptionLost + std::to_string(rest.size()) + " B"),
                             dev.model.last().body.c_str());
    dev.effects.clear();
    dev.textGoes = true;
    dev.turn("send", "{" + call + R"(,"caption":"short"})");
    TEST_ASSERT_EQUAL(1, (int)dev.effects.size());
    // The upload is over when the call answers: it was sent, and nothing waits.
    const std::string body = dev.model.last().body;
    TEST_ASSERT_TRUE_MESSAGE(dev.resultSays("sent to chat " + std::string(kChat)), body.c_str());
    TEST_ASSERT_FALSE(has(body.substr(body.rfind("sent to chat")), "caption"));
  }
}

// Lane E2-SAY1: a file whose arrival is not known: the rest of a long caption is not sent, and the result says how much of
// it that is. A file that did not go has no word on its caption, which did not go either.
static void test_e2say1_the_caption_of_an_unconfirmed_file_is_accounted_for() {
  const std::string head(1000, 'a'), rest = std::string(300, 'b') + " end";
  const std::string lost = tr::kSendCaptionLost + std::to_string(rest.size()) + " B";
  const struct { ps::FileSent sent; std::string caption, line; } cases[] = {
      {ps::FileSent::Unsure, head + " " + rest, tr::kSendUnsure + lost},
      {ps::FileSent::Unsure, "short", tr::kSendUnsure},
      {ps::FileSent::Refused, head + " " + rest, tr::kSendRefused}};
  const std::string calls[] = {R"("kind":"file","path":"reports/march.csv")", R"("kind":"photo","ref":"p0123456789abcdef")"};
  for (const std::string& call : calls)
    for (const auto& c : cases) {
      Device dev;
      dev.boot();
      dev.taken = c.sent;
      dev.turn("send", "{" + call + R"(,"caption":")" + c.caption + "\"}");
      TEST_ASSERT_EQUAL(1, (int)dev.effects.size());   // the upload alone
      TEST_ASSERT_TRUE_MESSAGE(dev.resultSays("\"" + c.line + "\""), dev.model.last().body.c_str());   // the whole result
    }
}

// D1: a second message to an allowed chat through reply.telegram's code; never to a chat off the list.
static void test_a_second_message_goes_to_an_allowed_chat() {
  Device dev;
  dev.boot();
  dev.turn("send", R"({"kind":"text","text":"Dinner at 8, darn it","chat":"2002"})", "Told them.");
  TEST_ASSERT_EQUAL(1, (int)dev.effects.size());
  TEST_ASSERT_EQUAL_STRING("sendText|2002|Dinner at 8, d*rn it", dev.effects[0].c_str());
  TEST_ASSERT_TRUE(dev.resultSays(std::string(tr::kSendQueued) + kOther));
  dev.turn("send", R"({"kind":"text","text":"hello","chat":"3003"})");
  TEST_ASSERT_EQUAL(1, (int)dev.effects.size());
  TEST_ASSERT_TRUE(dev.resultSays(tr::kSendNoChat));
  dev.turn("send", R"({"kind":"text","text":"a forbidden line"})");   // the outbound screen suppressed it
  TEST_ASSERT_EQUAL(1, (int)dev.effects.size());
  TEST_ASSERT_TRUE(dev.resultSays(tr::kSendBlocked));
}

// D1 and D2: Voice replies on: a voice note with Telegram's id, and speech on the speaker (behind more),
// both screened like text.
static void test_voice_on_sends_a_voice_note_and_speaks() {
  Device dev;
  dev.boot();
  dev.turn("send", R"({"kind":"voice","text":"Good darn morning"})", "");
  TEST_ASSERT_EQUAL_STRING("sendVoice|1001|Good d*rn morning", dev.effects[0].c_str());
  TEST_ASSERT_TRUE(dev.resultSays(std::string(tr::kSendVoiceDone) + "777"));
  dev.turn("more", R"({"name":"speak","args":{"text":"darn hot today"}})", "");
  TEST_ASSERT_EQUAL_STRING("speak|d*rn hot today", dev.effects[1].c_str());
  TEST_ASSERT_TRUE(dev.resultSays(tr::kSpeakDone));
  dev.turn("send", R"({"kind":"voice","text":"forbidden words"})", "");
  TEST_ASSERT_EQUAL(2, (int)dev.effects.size());
  TEST_ASSERT_TRUE(dev.resultSays(tr::kSendBlocked));
}

// D2: Voice replies off: the voice send arrives as text, speak says it did not speak, and the turn ends
// with the model's text in the chat.
static void test_voice_off_is_never_silent() {
  Device dev;
  dev.voiceOn = false;
  dev.boot();
  dev.turn("send", R"({"kind":"voice","text":"Your timer is done"})", "");
  TEST_ASSERT_EQUAL(1, (int)dev.effects.size());
  TEST_ASSERT_EQUAL_STRING("sendText|1001|Your timer is done", dev.effects[0].c_str());
  TEST_ASSERT_TRUE(dev.resultSays(std::string(tr::kSendVoiceOff) + tr::kSendQueued + kChat));
  const size_t before = dev.sent.size();
  dev.turn("more", R"({"name":"speak","args":{"text":"Your tea is ready"}})", "Your tea is ready.");
  TEST_ASSERT_EQUAL(1, (int)dev.effects.size());   // nothing spoken
  TEST_ASSERT_TRUE(dev.resultSays(tr::kSpeakOff));
  TEST_ASSERT_TRUE(dev.out.delivered);
  TEST_ASSERT_EQUAL((int)before + 1, (int)dev.sent.size());
  TEST_ASSERT_EQUAL_STRING("1001|Your tea is ready.", dev.sent.back().c_str());
}

// E2-ABL1: voice replies on, and no provider has a voice left: the words go out as text at once, and the result says so.
static void test_with_nobody_to_speak_the_words_go_as_text() {
  Device dev;
  dev.noVoice = true;
  dev.boot();
  dev.turn("send", R"({"kind":"voice","text":"Good darn morning"})", "");
  TEST_ASSERT_EQUAL(2, (int)dev.effects.size());
  TEST_ASSERT_EQUAL_STRING("sendText|1001|Good d*rn morning", dev.effects[1].c_str());
  TEST_ASSERT_TRUE(dev.resultSays("Nothing can speak right now. Replies come as text."));
  dev.notesBefore = 1;   // the voice ended between two notes: what was heard is not written once more
  dev.turn("send", R"({"kind":"voice","text":"And a long one"})", "");
  TEST_ASSERT_EQUAL(3, (int)dev.effects.size());
  TEST_ASSERT_TRUE(dev.resultSays(tr::kSendVoiceFailed));
}

// Outside a turn (the LAN /mcp path) nothing is sent.
static void test_nothing_is_sent_outside_a_turn() {
  Device dev;
  ArduinoJson::JsonDocument a;
  a["kind"] = "text";
  a["text"] = "hi";
  const orch::ToolResult r =
      dev.reg.dispatch("send", a.as<ArduinoJson::JsonObjectConst>(), orch::principalForRole(kChat, orch::Role::Admin));
  TEST_ASSERT_FALSE(r.success);
  TEST_ASSERT_EQUAL_STRING(tr::kSendNotInTurn, r.error.c_str());
  TEST_ASSERT_TRUE(dev.effects.empty());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_file_is_sent_through_files_send);
  RUN_TEST(test_a_photo_is_sent_as_a_photo);
  RUN_TEST(test_e2say1_every_refusal_of_a_file_has_its_own_reason);
  RUN_TEST(test_e2say1_a_long_caption_arrives_whole);
  RUN_TEST(test_e2say1_the_caption_of_an_unconfirmed_file_is_accounted_for);
  RUN_TEST(test_a_second_message_goes_to_an_allowed_chat);
  RUN_TEST(test_voice_on_sends_a_voice_note_and_speaks);
  RUN_TEST(test_voice_off_is_never_silent);
  RUN_TEST(test_with_nobody_to_speak_the_words_go_as_text);
  RUN_TEST(test_nothing_is_sent_outside_a_turn);
  return UNITY_END();
}
