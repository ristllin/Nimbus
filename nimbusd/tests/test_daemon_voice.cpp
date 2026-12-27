// test_daemon_voice - lane E2-HST1: a voice note through the daemon's own poll loop (main.cpp pollTelegram, which this
// program includes), so the limits and hooks are the ones an instance runs with. test_hosted_voice brings its own
// download, and did not see that the daemon fetched a note with the limit of a photo (512 KB). Offline: Telegram, the
// head and the paid service are scripted.
#define main nimbusd_main
#include "../src/main.cpp"
#undef main

#include "ability_instance.h"

namespace {

using ndtest::has;

constexpr size_t kPhotoMax = nimbus::orch::kImagePartBytes;
const char kHear[] = "/v1/audio/transcriptions";
const char kListen[] =
    "{\"v\":1,\"abilities\":[{\"id\":\"voice_in\",\"open\":true,\"via\":[{\"upstream\":\"openai\",\"path\":"
    "\"/v1/audio/transcriptions\",\"model\":\"gpt-4o-mini-transcribe\",\"unit\":\"minute\",\"micro_usd\":3000,\"credits\":1,"
    "\"credits_max\":1}]}]}";

// Telegram with one voice note of `size` bytes for chat 555; the poll loop ends at its second look. `named`: whether it
// says how large the note is.
struct Telegram : agent::HttpTransport {
  size_t size = 0;
  bool named = true;
  int looks = 0, asked = 0;
  std::vector<std::string> sent;
  std::string note() const { return "OggS" + std::string(size - 4, 'v'); }

  bool exec(const agent::HttpRequest& q, agent::HttpResponse& out, std::string& err) override {
    const std::string bytes = named ? ",\"file_size\":" + std::to_string(size) : "";
    out.status = 200;
    out.body = "{\"ok\":true,\"result\":[]}";
    if (has(q.path, "/getUpdates")) {
      if (looks++) g_stop.store(true);
      else out.body = "{\"ok\":true,\"result\":[{\"update_id\":7,\"message\":{\"message_id\":1,\"date\":1,\"from\":{\"id\":555,\"first_name\":\"Ann\"},"
                      "\"chat\":{\"id\":555,\"type\":\"private\"},\"voice\":{\"file_id\":\"F1\",\"mime_type\":\"audio/ogg\",\"duration\":300" + bytes + "}}}]}";
    } else if (has(q.path, "/getFile")) {
      ++asked;
      out.body = "{\"ok\":true,\"result\":{\"file_id\":\"F1\",\"file_path\":\"voice/f1.oga\"" + bytes + "}}";
    } else if (has(q.path, "/file/")) {
      out.body = note().substr(0, q.maxResponseBytes ? q.maxResponseBytes : std::string::npos);
    } else if (has(q.path, "/sendMessage")) {
      sent.push_back(q.body);
    }
    return err.empty();
  }
};

struct Inst : ndtest::AbilityInst {
  Telegram tg;
  explicit Inst(const std::string& tag) : AbilityInst(tag) {
    std::string err;
    (void)rig->telegramAccess().approve("555", "Ann", err);
    (void)rig->telegramAccess().setRole("555", nimbus::orch::Role::Admin, err);
    list(200, kListen);
    told();
    model.respondWith([](const harness_test::scripted::Recorded&, size_t) { return harness_test::scripted::say("Yes."); });
  }
  void sends(size_t size, bool named = true) {
    tg.size = size;
    tg.named = named;
    http.script.push_back(ndtest::answer(nimbusd::kCumuloHost, kHear, 200, "{\"text\":\"water the figs\"}"));
    nimbusd::TelegramChannel poll("1:TEST", &tg, dir + "/tg_offset");
    g_stop.store(false);
    eng->start();
    pollTelegram(*rig, *eng, poll, true);
    (void)eng->dispatchRead([] { return std::string("done"); }).get();
    eng->stop();
    g_stop.store(false);
  }
};

void caseTaken(ndtest::Ctx& c) {
  std::printf("  (a) every size up to the limit, by the daemon's own download\n");
  const size_t sizes[] = {3000, kPhotoMax + 1, 1024 * 1024 + 1, nimbusd::kVoiceNoteMax};
  int n = 0;
  for (size_t size : sizes) {
    Inst i("dvo-a" + std::to_string(++n));
    i.sends(size);
    const std::string what = std::to_string(size) + " bytes: ";
    c.ok(i.sentTo(kHear) == 1 && has(i.lastTo(kHear).body, i.tg.note()), what + "the whole note is sent on");
    const uint32_t ms = i.lastTo(kHear).timeoutMs;
    c.ok(size > 1024 * 1024 ? ms > 60000 && ms <= 90000 : ms > 30000 && ms <= 60000, what + "a long one has more time: " + std::to_string(ms) + " ms");
    c.ok(i.tg.sent.empty() && has(i.ring(), "Yes."), what + "and answered" + (i.tg.sent.empty() ? "" : ", not: " + i.tg.sent[0]));
  }
}

void caseTooLong(ndtest::Ctx& c) {
  std::printf("  (b) past it\n");
  Inst i("dvo-b");
  i.sends(nimbusd::kVoiceNoteMax + 1);
  c.ok(i.tg.asked == 0 && i.sentTo(kHear) == 0, "by the size Telegram names: nothing is downloaded or sent on");
  c.ok(i.tg.sent.size() == 1 && has(i.tg.sent[0], nimbusd::kVoiceTooLong) && has(i.tg.sent[0], "4 MB") && has(i.tg.sent[0], "shorter parts") && !has(i.tg.sent[0], "again"),
       "the sender reads the limit and what helps: " + (i.tg.sent.empty() ? std::string("nothing") : i.tg.sent[0]));
  Inst u("dvo-b2");
  u.sends(nimbusd::kVoiceNoteMax + 1, /*named=*/false);
  c.ok(u.sentTo(kHear) == 0 && u.tg.sent.size() == 1 && has(u.tg.sent[0], nimbusd::kVoiceTooLong), "a size Telegram does not name: the same line, once it is known");
}

void caseWaited(ndtest::Ctx& c) {
  std::printf("  (c) a note that waited while the instance was down\n");
  Inst i("dvo-c");
  i.again();
  i.tg.size = 3000;
  i.http.script.push_back(ndtest::answer(nimbusd::kCumuloHost, kHear, 200, "{\"text\":\"water the figs\"}"));
  nimbusd::TelegramChannel poll("1:TEST", &i.tg, i.dir + "/tg_offset");
  g_stop.store(false);
  pollTelegram(*i.rig, *i.eng, poll, true);   // the poll thread is first: the engine has made no idle step
  g_stop.store(false);
  i.eng->start();
  (void)i.eng->dispatchRead([] { return std::string("done"); }).get();
  i.eng->stop();
  c.ok(i.tg.sent.empty(), "its sender is not told that nobody listens" + (i.tg.sent.empty() ? std::string() : ": " + i.tg.sent[0]));
  c.ok(i.sentTo(kHear) == 1 && has(i.ring(), "Yes."), "it is heard and answered: " + i.ring());
}

}  // namespace

int main() {
  ndtest::Ctx c;
  c.suite = "a voice note through the daemon's poll loop";
  std::printf("=== %s ===\n", c.suite);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseTaken(c);
  caseTooLong(c);
  caseWaited(c);
  std::printf("%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
