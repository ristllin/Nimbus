// test_daemon_voice - lane E2-HST1: a voice note through the daemon's own poll loop (main.cpp pollTelegram, which this
// program includes), so the limits and hooks are the ones an instance runs with. test_hosted_voice brings its own
// download, and did not see that the daemon fetched a note with the limit of a photo (512 KB). Offline: Telegram, the
// head and the paid service are scripted.
#define main nimbusd_main
#include "../src/main.cpp"
#undef main

#include "ability_instance.h"

namespace {

using ndtest::count;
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
    pollTelegram(*rig, *eng, poll, true);
    turns();
  }
  // The end of the poll loop is the daemon's own stop, so the turns run after it.
  void turns() {
    g_stop.store(false);
    eng->start();
    (void)eng->dispatchRead([] { return std::string("done"); }).get();
    eng->stop();
  }
  // As runDaemon: what waits on the volume, then what Telegram has, until it has nothing new.
  void runs(agent::HttpTransport& from) {
    eng->keepWaitingIn(dir + "/waiting");
    nimbusd::TelegramChannel poll("1:TEST", &from, dir + "/tg_offset");
    g_stop.store(false);
    takeUpWaiting(*eng, poll);
    pollTelegram(*rig, *eng, poll, true);
    turns();
  }
  void hears(const std::string& words) {
    http.script.push_back(ndtest::answer(nimbusd::kCumuloHost, kHear, 200, "{\"text\":\"" + words + "\"}"));
  }
  size_t asked() const { return model.requests().size(); }
  bool reads(size_t k, const std::string& words) const { return k < asked() && has(model.requests()[k].body, words); }
};

// Telegram as it is: it holds the updates and sends those from the offset it is asked with. The loop ends when it has none.
struct Server : agent::HttpTransport {
  std::vector<std::pair<int, std::string>> updates;
  std::vector<int> offsets;                 // what it was asked for
  std::function<void(int)> atDownload;      // the n-th file is asked for
  int downloads = 0;
  std::vector<std::string> sent;

  void add(int id, const std::string& what) {
    updates.push_back({id, "{\"update_id\":" + std::to_string(id) + ",\"message\":{\"message_id\":" + std::to_string(id) +
                               ",\"date\":1,\"from\":{\"id\":555,\"first_name\":\"Ann\"},\"chat\":{\"id\":555,\"type\":\"private\"}," + what + "}}"});
  }
  void note(int id, const std::string& caption = std::string()) {
    add(id, "\"voice\":{\"file_id\":\"F1\",\"mime_type\":\"audio/ogg\",\"duration\":3}" + (caption.empty() ? "" : ",\"caption\":\"" + caption + "\""));
  }
  void text(int id, const std::string& words) { add(id, "\"text\":\"" + words + "\""); }
  void film(int id, const std::string& caption) {
    add(id, "\"media_group_id\":\"g1\",\"video\":{\"file_id\":\"V1\",\"mime_type\":\"video/mp4\",\"duration\":3},\"caption\":\"" + caption + "\"");
  }
  void photo(int id) { add(id, "\"media_group_id\":\"g1\",\"photo\":[{\"file_id\":\"P" + std::to_string(id) + "\",\"width\":9,\"height\":9}]"); }

  bool exec(const agent::HttpRequest& q, agent::HttpResponse& out, std::string&) override {
    out.status = 200;
    out.body = "{\"ok\":true,\"result\":[]}";
    if (has(q.path, "/getUpdates")) {
      const int from = std::atoi(q.path.c_str() + q.path.find("offset=") + 7);
      offsets.push_back(from);
      std::string all;
      for (const auto& u : updates)
        if (u.first >= from) all += (all.empty() ? "" : ",") + u.second;
      if (all.empty()) g_stop.store(true);
      out.body = "{\"ok\":true,\"result\":[" + all + "]}";
    } else if (has(q.path, "/getFile")) {
      ++downloads;
      if (atDownload) atDownload(downloads);
      const std::string id = q.path.substr(q.path.find("file_id=") + 8);
      out.body = "{\"ok\":true,\"result\":{\"file_id\":\"" + id + "\",\"file_path\":\"" + id + "\"}}";
    } else if (has(q.path, "/file/")) {
      out.body = q.path.back() == '1' && has(q.path, "/F1") ? "OggS" + std::string(3000, 'v') : std::string("\xFF\xD8\xFF\xE0", 4) + q.path + std::string(3000, 'p');
    } else if (has(q.path, "/sendMessage")) {
      sent.push_back(q.body);
    }
    return true;
  }
  int last() const { return offsets.empty() ? -1 : offsets.back(); }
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

// The volume as a kill at this moment leaves it.
std::string copyOf(const std::string& dir) {
  const std::string to = dir + "-then";
  ndtest::rmTree(to);
  (void)std::system(("cp -R '" + dir + "' '" + to + "'").c_str());
  return to;
}

void caseStopHeard(ndtest::Ctx& c) {
  std::printf("  (d) a stop while a note is heard, with a note and a text behind it\n");
  Inst i("dvo-d");
  Server tg;
  tg.note(7);
  tg.note(8);
  tg.text(9, "And the post.");
  const size_t was = i.ring().size(), paid = i.sentTo(kHear);
  i.http.stopPath = kHear;
  i.runs(tg);
  c.ok(i.sentTo(kHear) == paid + 1 && i.asked() == 0, "the one behind it is not sent on, and no turn runs");
  c.ok(i.ring().size() == was && tg.sent.empty(), "nobody is told anything: " + i.ring().substr(was - 1));
  i.http.stopPath.clear();
  i.again();
  i.hears("water the figs");
  i.hears("feed the cat");
  i.runs(tg);
  c.ok(i.asked() == 3 && i.reads(0, "water the figs") && !i.reads(0, "feed the cat") && i.reads(1, "feed the cat") && i.reads(2, "And the post."),
       "the next start answers all three, in their order");
  c.ok(tg.downloads == 2 && tg.last() == 10, "and Telegram is not asked for them again");

  Inst b("dvo-d2");
  Server one;
  one.note(7);
  b.http.stopPath = kHear;
  b.runs(one);
  b.again();
  b.runs(one);
  b.again();
  b.http.stopPath.clear();
  const size_t before = b.ring().size();
  b.runs(one);
  c.ok(b.sentTo(kHear) == 2 && count(b.ring(), nimbusd::kVoiceNotReceived) == 1 && b.ring().size() > before, "cut at two starts: its sender is asked for it again, and nothing more is paid");

  Inst n("dvo-d3");
  nimbusd::PhotoIn p;
  p.bytes = nimbusd::photoBudget().hold("OggS" + std::string(3000, 'v'));
  p.note = std::make_shared<const nimbusd::VoiceNote>();
  n.http.stopPath = kHear;
  (void)n.eng->postMessage("555", "", 0, nullptr, {p});
  n.turns();
  c.ok(count(n.ring(), nimbusd::kVoiceNotReceived) == 1, "one that could not be kept: its sender is told, as nobody will hear it");
  g_stop.store(false);
}

void caseKilled(ndtest::Ctx& c) {
  std::printf("  (e) a kill while a file is downloaded\n");
  Inst i("dvo-e");
  std::string then;
  Server tg;
  tg.note(7);
  tg.text(8, "And the post.");
  tg.atDownload = [&](int) { then = copyOf(i.dir); };
  i.hears("lost with the process");
  i.runs(tg);
  size_t was = i.asked();
  tg.atDownload = nullptr;
  i.again(false, then);
  i.hears("water the figs");
  i.runs(tg);
  c.ok(i.asked() == was + 2 && i.reads(was, "water the figs") && i.reads(was + 1, "And the post."), "the note and the message behind it are answered at the next start, once");
  c.eqi(tg.last(), 9, "then Telegram may forget both");

  Inst a("dvo-e2");
  Server album;
  for (int id : {7, 8, 9}) album.photo(id);
  album.text(10, "Which one is ripe?");
  album.atDownload = [&](int n) { if (n == 2) then = copyOf(a.dir); };
  a.runs(album);
  was = a.asked();
  album.atDownload = nullptr;
  a.again(false, then);
  a.runs(album);
  c.ok(a.asked() == was + 2 && count(a.model.requests()[was].body, "\"type\":\"image\"") == 3 && a.reads(was + 1, "Which one is ripe?"),
       "an album is still one message, with all its photos");
}

void caseKills(ndtest::Ctx& c) {
  std::printf("  (f) an update that ends the process each time\n");
  Inst i("dvo-f");
  std::string then;
  Server tg;
  tg.note(7);
  tg.text(8, "And the post.");
  tg.atDownload = [&](int) { then = copyOf(i.dir); };
  for (int start = 0; start < 2; ++start) {
    i.hears("lost with the process");
    i.runs(tg);
    i.again(false, then);
  }
  const size_t was = i.asked();
  i.runs(tg);
  c.eqi(tg.downloads, 2, "it is not tried a third time");
  c.ok(tg.sent.size() == 1 && has(tg.sent[0], nimbusd::kVoiceNotReceived), "its sender is told");
  c.ok(i.asked() == was + 1 && i.reads(was, "And the post.") && tg.last() == 9, "and the message behind it is answered");
}

void caseBetween(ndtest::Ctx& c) {
  std::printf("  (g) between two steps\n");
  Inst i("dvo-g");
  Server tg;
  tg.text(7, "Good morning.");
  {
    i.eng->keepWaitingIn(i.dir + "/waiting");
    nimbusd::TelegramChannel ch("1:TEST", &tg, i.dir + "/tg_offset");
    (void)ch.begin(7, 7);
    (void)i.eng->postMessage("555", "Good morning.", 0, nullptr, {}, nimbusd::TgUpdateId{1, 7});
  }
  i.again();   // killed when the message was on the volume and the offset had not moved
  i.runs(tg);
  c.ok(i.asked() == 1 && tg.offsets[0] == 8, "it is answered once");

  Inst s("dvo-g2");
  Server two;
  two.note(7);
  two.text(8, "And the post.");
  two.atDownload = [](int) { g_stop.store(true); };
  s.hears("water the figs");
  s.runs(two);
  c.ok(s.asked() == 1 && s.reads(0, "water the figs"), "a stop during a download: that one is kept, the rest stays with Telegram");
  s.again();
  s.runs(two);
  c.ok(s.asked() == 2 && s.reads(1, "And the post.") && two.downloads == 1, "and comes at the next start");
}

// Lane E2-IN1: an album is one message, whatever its items are: Telegram may forget all of it at once, or none of it.
struct Album : Inst {
  Server tg;
  std::string then;         // the volume, at a kill
  size_t saidBefore = 0;    // what the chat had read until then
  explicit Album(const std::string& tag) : Inst(tag) {
    tg.photo(7);
    tg.film(8, "The three figs");
    tg.photo(9);
    tg.photo(10);
  }
  void killAtDownload(int n) {
    tg.atDownload = [this, n](int k) {
      if (k == n) then = copyOf(dir), saidBefore = tg.sent.size();
    };
    runs(tg);
    tg.atDownload = nullptr;
  }
  // One turn of the assistant with all of it: three pictures, the film by its name, the words.
  bool whole(size_t k) const {
    return reads(k, "The three figs") && reads(k, "[video 2/4]") && count(model.requests()[k].body, "\"type\":\"image\"") == 3;
  }
  int films() const { return (int)std::count_if(tg.sent.begin(), tg.sent.end(), [](const std::string& s) { return has(s, "can't read a video"); }); }
};

void caseAlbumKilled(ndtest::Ctx& c) {
  std::printf("  (l) an album of photos and a film: a kill while its second photo is downloaded\n");
  Album a("dvo-l");
  a.tg.text(11, "Which one is ripe?");
  a.killAtDownload(2);
  c.ok(a.saidBefore == 0, "nothing was said before the kill");
  const size_t was = a.asked();
  a.tg.sent.clear();
  a.again(false, a.then);
  a.runs(a.tg);
  c.ok(a.asked() == was + 2 && a.whole(was) && a.reads(was + 1, "Which one is ripe?"), "the next start answers it once, with every photo, then the message behind it");
  c.eqi(a.films(), 1, "its sender reads once that the film was not read");
  c.eqi(a.tg.last(), 12, "then Telegram may forget all of it");
}

void caseAlbumBetween(ndtest::Ctx& c) {
  std::printf("  (m) the same album: a kill when it was on the volume and the offset had not moved\n");
  Album a("dvo-m");
  std::string before;
  a.tg.atDownload = [&](int) { (void)nimbusd::fsutil::readFile(a.dir + "/tg_offset", before); };
  a.eng->keepWaitingIn(a.dir + "/waiting");
  nimbusd::TelegramChannel poll("1:TEST", &a.tg, a.dir + "/tg_offset");
  g_stop.store(false);
  pollTelegram(*a.rig, *a.eng, poll, true);   // no turn runs yet: the message waits on the volume
  a.tg.atDownload = nullptr;
  c.ok(a.tg.last() == 11 && before == "0 1 7 1", "it was begun at its first item: " + before);
  nimbusd::fsutil::writeFileAtomic(a.dir + "/tg_offset", before);
  a.again();
  a.tg.offsets.clear();
  a.runs(a.tg);
  c.eqi(a.tg.offsets.at(0), 11, "the next start asks behind its last item");
  c.ok(a.asked() == 1 && a.whole(0) && a.tg.downloads == 3, "it is answered once, with every photo, and nothing is fetched again: " + std::to_string(a.asked()) + " turns, " + std::to_string(a.tg.downloads) + " downloads");
}

void caseAlbumStopped(ndtest::Ctx& c) {
  std::printf("  (n) the same album: a stop while its first photo is downloaded\n");
  Album a("dvo-n");
  a.tg.text(11, "Which one is ripe?");
  a.tg.atDownload = [](int) { g_stop.store(true); };
  a.runs(a.tg);
  c.ok(a.asked() == 1 && a.whole(0), "it is taken whole, and answered");
  a.again();
  a.tg.atDownload = nullptr;
  a.runs(a.tg);
  c.ok(a.asked() == 2 && a.reads(1, "Which one is ripe?") && a.tg.downloads == 3 && a.films() == 1, "the message behind it comes at the next start, and nothing of the album again");
}

void caseAlbumKills(ndtest::Ctx& c) {
  std::printf("  (o) an album that ends the process each time\n");
  Album a("dvo-o");
  a.tg.text(11, "Which one is ripe?");
  for (int start = 0; start < 2; ++start) {
    a.tg.downloads = 0;
    a.killAtDownload(3);
    a.again(false, a.then);
  }
  const size_t was = a.asked();
  a.tg.sent.clear();
  a.tg.downloads = 0;
  a.runs(a.tg);
  c.ok(a.tg.downloads == 0 && a.tg.sent.size() == 1 && has(a.tg.sent[0], nimbusd::kTgNotReceived), "all of it is passed by, and its sender is told once");
  c.ok(a.asked() == was + 1 && a.reads(was, "Which one is ripe?") && a.tg.last() == 12, "the message behind it is answered");
}

// What else travels as one JSON string, beside a spoken reply (test_hosted_speech): a pasted text of 65,536 characters and
// more. Dropped, it came back empty and was a turn about nothing.
void caseLength(ndtest::Ctx& c) {
  std::printf("  (h) a pasted text of 100,000 characters that waited over a restart\n");
  Inst i("dvo-h");
  std::string words = "BEGIN";
  while (words.size() < 100000) words += " the figs want water;";
  i.eng->keepWaitingIn(i.dir + "/waiting");
  (void)i.eng->postMessage(nimbusd::kWebChatId, words);
  i.again();
  Server none;
  i.runs(none);
  c.ok(i.asked() == 0 && has(i.ring(), "That message is too long"), "its sender reads what one that had not waited reads");
}

void caseSlash(ndtest::Ctx& c) {
  std::printf("  (i) a note whose caption begins with a slash\n");
  Inst i("dvo-h");
  Server tg;
  tg.note(7, "/clear yes");
  i.http.stopPath = kHear;
  i.runs(tg);
  i.http.stopPath.clear();
  i.again();
  i.hears("water the figs");
  i.runs(tg);
  c.ok(i.asked() == 1 && i.reads(0, "water the figs"), "it is no command, and is heard at the next start: " + i.ring());
}

void caseNoEngine2(ndtest::Ctx& c) {
  std::printf("  (j) a start without the new engine\n");
  for (const char* caption : {"", "Which one is ripe?"}) {
    Inst i("dvo-i");
    Server tg;
    tg.note(7, caption);
    i.http.stopPath = kHear;
    i.runs(tg);
    i.http.stopPath.clear();
    i.again();
    i.eng->setEngine2(nimbusd::Engine2Route());
    i.runs(tg);
    const std::vector<std::string> kept = nimbusd::PosixEpiFs().list(i.rig->photoDir());
    c.ok(count(i.ring(), nimbusd::kVoiceNotReceived) == 1 && i.sentTo(kHear) == 1, "its sender is told, and nothing is paid");
    c.ok(kept.empty() && i.rig->files().toolsIndex().list("inbox").empty(), "the recording is not stored as a picture (" + std::to_string(kept.size()) + ")");
  }
}

void casePipe(ndtest::Ctx& c) {
  char name[] = "nimbusd", help[] = "--help";
  char* args[] = {name, help};
  std::signal(SIGPIPE, SIG_DFL);
  (void)nimbusd_main(2, args);
  c.ok(std::signal(SIGPIPE, SIG_DFL) == SIG_IGN, "(k) a page that gave up on its answer does not end the daemon");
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
  caseStopHeard(c);
  caseKilled(c);
  caseKills(c);
  caseBetween(c);
  caseSlash(c);
  caseNoEngine2(c);
  casePipe(c);
  caseLength(c);
  caseAlbumKilled(c);
  caseAlbumBetween(c);
  caseAlbumStopped(c);
  caseAlbumKills(c);
  std::printf("%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
