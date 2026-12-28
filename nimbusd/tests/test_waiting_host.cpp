// test_waiting_host - lane E2-MOV1, offline (scripted providers, no model call, no network): what a Stop or a kill does to a
// message whose turn runs on engine 2 (test_waiting has the queue alone). The kill is a copy of the volume while a request
// is out.
//   (a) a guest's turn that a kill cut: the next start answers it, in that chat alone and once; past the monthly limit
//       nothing is asked, and it is answered with the guest's next message;
//   (b) a photo with a question to a model that sees no photos, killed while the photo is described: the question is
//       answered at the next start, and the history has one photo and one message; so too when the page had put the photo
//       into Files: its copy there goes once the message stands in the history, not before;
//   (c) a guest's message that waits when the daemon is told to stop is not begun any more: the next start answers it;
//   (d) the owner's cut question, refused again at the start: his chat reads why, and the history has it, once.
#include <cstdlib>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "daemon_http.h"
#include "engine2_route.h"
#include "engine_thread.h"
#include "test_util.h"

namespace sp = harness_test::scripted;
using namespace nimbusd;

namespace {

const char kTg[] = "555", kGuest[] = "777";

size_t countOf(const std::string& s, const std::string& what) {
  size_t n = 0;
  for (size_t at = 0; (at = s.find(what, at)) != std::string::npos; at += what.size()) ++n;
  return n;
}

struct Instance {
  std::string dir;
  Config cfg;
  sp::ScriptedProvider eyes;    // describes a photo for a model that sees none
  sp::ScriptedProvider model;
  std::unique_ptr<NimbusdRig> rig;
  std::unique_ptr<Engine2Host> host;
  std::unique_ptr<EngineThread> eng;
  std::string told, refused;
  bool paused = false;

  // `head`: whose model answers; `atStart`: what it says when the start itself finishes a turn.
  // `refuse`: the service refuses every request.
  explicit Instance(const std::string& d, const std::string& head = "anthropic", const std::string& atStart = std::string(), bool refuse = false) : dir(d) {
    if (!atStart.empty()) model.push(sp::say(atStart));
    if (refuse) model.respondWith([](const sp::Recorded&, size_t) { return sp::httpError(400, R"({"type":"error","error":{"type":"invalid_request_error","message":"a fault"}})"); });
    setenv("NIMBUSD_TG_CHAT_ID", kTg, 1);
    setenv("MISTRAL_API_KEY", "fake-e2mov1", 1);
    NimbusdRig::Options opt;
    opt.dataDir = dir;
    opt.embeddings = false;
    opt.embedDims = 64;
    opt.engine = 2;
    rig.reset(new NimbusdRig(cfg, opt, &eyes));
    std::string err;
    (void)rig->telegramAccess().approve(kGuest, "Kim", err);
    NimbusdRig* r = rig.get();
    const auto deliver = [this](const std::string& chat, const std::string& line) {   // the page hears notices of its own
      if (chat != kWebChatId) told += chat + ": " + line + "\n";
    };
    rig->setDeliver(deliver);
    Engine2Options o;
    o.dataDir = dir;
    o.files = &rig->files();
    o.head = [head] { return head; };
    o.model = [head] { return std::string(head == "zai" ? "glm-5.3" : "claude-haiku-5-5"); };
    o.summarizerModel = o.model;
    o.key = [] { return std::string("fake-e2mov1"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.dayStartMin = [] { return uint16_t(240); };
    o.transport = &model;
    o.chatId = kWebChatId;
    o.photoDir = rig->photoDir();
    o.paused = [this] { return paused; };
    o.roleOf = [r](const std::string& chat) { return r->telegramAccess().roleOf(chat); };
    o.captureRow = [r](const std::string& chat, const char* role, const std::string& text, const std::string& tags) {
      return r->captureEngine2Row(chat, role, text, tags);
    };
    o.deliver = deliver;
    host.reset(new Engine2Host(o));
    refused = host->start();
    eng.reset(new EngineThread(r));
    eng->setEngine2(engine2Route(*rig, *host, deliver));
    eng->keepWaitingIn(dir + "/waiting");
    eng->start();
  }
  ~Instance() { eng->stop(); }
  void settle() { (void)eng->dispatchRead([] { return std::string("x"); }).get(); }
  void say(const std::string& chat, const std::string& text, std::vector<PhotoIn> photos = {}) {
    eng->postMessage(chat, text, 0, nullptr, std::move(photos));
    settle();
  }
  // The chat's rows, oldest first: "user: ...", a photo's as "photo".
  std::string rows(const std::string& chat) {
    rig->flush();
    nimbus::orch::MsgQuery q;
    q.sessionId = chat;
    q.haveKind = true;
    q.alsoKinds = {nimbus::orch::MsgKind::Image};
    q.limit = 50;
    std::string out;
    for (const auto& m : rig->episodic().query(q))
      out = (m.kind == nimbus::orch::MsgKind::Image ? std::string("photo") : m.role + ": " + m.text) + "\n" + out;
    return out;
  }
  size_t left() const { return PosixEpiFs().list(dir + "/waiting").size(); }
};

std::string freshDir(const std::string& tag) {
  const std::string dir = ndtest::scratchDir("waithost-" + tag);
  ndtest::rmTree(dir);
  return dir;
}

std::string photoBytes() { return std::string("\x89PNG\r\n\x1a\n", 8) + std::string(500, '\x7f'); }

// A turn of `chat` that a kill cuts while `during` has a request out. The volume as it is then.
std::string killed(const std::string& tag, const std::string& head, sp::ScriptedProvider Instance::*during, const std::string& chat,
                   const std::string& text, const std::vector<PhotoIn>& photos = {}) {
  const std::string dir = freshDir(tag), then = freshDir(tag + "-then");
  {
    Instance in(dir, head);
    const auto copy = [&](const sp::Recorded&, size_t) {
      in.rig->flush();
      (void)std::system(("rm -rf '" + then + "'; cp -R '" + dir + "' '" + then + "'").c_str());
      return sp::say("Too late.");
    };
    in.eyes.respondWith([](const sp::Recorded&, size_t) { return sp::say("A gauge at 3 bar."); });
    in.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("Too late."); });
    std::string err;
    for (const PhotoIn& p : photos)
      if (!p.bytes) (void)in.rig->files().put(p.project, p.name, photoBytes(), err);   // the page's upload
    (in.*during).respondWith(copy);
    in.say(chat, text, photos);
  }
  ndtest::rmTree(dir);
  return then;
}

void caseGuest(ndtest::Ctx& c) {
  std::printf("  (a) a guest's turn that a kill cut\n");
  const std::string dir = killed("guest", "anthropic", &Instance::model, kGuest, "Which locker is mine?");
  {
    Instance in(dir);
    c.eq(in.refused, "", "engine 2 starts");
    c.eqi((long)in.left(), 2, "the message and its mark are on the volume");
    in.model.push(sp::say("Locker 12."));
    in.eng->resumeWaiting();
    in.settle();
    c.eqi((long)in.model.requests().size(), 1, "the start asks once");
    c.eq(in.told, "777: Locker 12.\n", "the guest's chat hears the answer, and no other");
    c.eqi((long)in.left(), 0, "nothing waits any more");
    in.model.push(sp::say("You're welcome."));
    in.say(kGuest, "Thanks.");
    c.eq(in.told, "777: Locker 12.\n777: You're welcome.\n", "the next message gets its own answer alone");
    c.eq(in.rows(kGuest), "user: Which locker is mine?\nassistant: Locker 12.\nuser: Thanks.\nassistant: You're welcome.\n", "the history has each once");
  }
  {
    Instance in(dir);
    in.eng->resumeWaiting();
    in.settle();
    c.ok(in.model.requests().empty() && in.told.empty(), "the start after that says nothing");
  }
  ndtest::rmTree(dir);
  const std::string later = killed("guest-paused", "anthropic", &Instance::model, kGuest, "Which locker is mine?");
  Instance in(later);
  in.paused = true;
  in.eng->resumeWaiting();
  in.settle();
  c.ok(in.model.requests().empty(), "past the monthly limit the start asks nothing");
  in.paused = false;
  in.model.push(sp::say("Locker 12.")).push(sp::say("You're welcome."));
  in.say(kGuest, "Hello?");
  c.eq(in.told, "777: Locker 12.\n777: You're welcome.\n", "it is answered with the guest's next message");
  ndtest::rmTree(later);
}

// The service refuses the second try of the owner's cut question.
void caseRefusedAgain(ndtest::Ctx& c) {
  std::printf("  (d) the start's own try is refused\n");
  const std::string dir = killed("refused", "anthropic", &Instance::model, kTg, "Which valve is open?");
  for (int start = 0; start < 2; ++start) {
    Instance in(dir, "anthropic", "", /*refuse=*/!start);
    in.eng->resumeWaiting();
    in.settle();
    const std::string rows = in.rows(kWebChatId);
    if (!start) c.ok(countOf(in.told, "555: ") == 1 && in.told.size() > 6, "the chat that asked reads why, once: " + in.told);
    else c.ok(in.told.empty() && in.model.requests().empty(), "the start after that says nothing");
    c.eqi((long)countOf(rows, "system: "), 1, "the reason stands in the history once: " + rows);
  }
  ndtest::rmTree(dir);
}

PhotoIn photo(bool onPage) {
  PhotoIn p;
  if (onPage) return p.project = "chat", p.name = "att-k3x9-gauge.png", p;
  p.project = "inbox";
  p.name = "gauge.png";
  p.bytes = std::make_shared<const std::string>(photoBytes());
  return p;
}

void casePhoto(ndtest::Ctx& c, bool described, bool onPage) {
  std::printf("  (b) a photo%s for a model that sees none, killed while %s\n", onPage ? " the page put into Files" : "", described ? "it answers" : "the photo is described");
  const char kAsk[] = "What does the gauge say? The boiler is cold.";
  const std::string dir = killed("photo", "zai", described ? &Instance::model : &Instance::eyes, kTg, kAsk, {photo(onPage)});
  Instance in(dir, "zai", described ? "Three bar." : "");
  const size_t files = in.rig->files().count();
  c.eq(in.refused, "", "engine 2 starts");
  in.eyes.respondWith([](const sp::Recorded&, size_t) { return sp::say("A gauge at 3 bar."); });
  if (!described) in.model.push(sp::say("Three bar."));
  in.eng->resumeWaiting();
  in.settle();
  c.eqi((long)in.model.requests().size(), 1, "the model is asked once");
  const std::string body = in.model.requests().empty() ? std::string() : in.model.last().body;
  c.eqi((long)countOf(body, kAsk), 1, "with the words");
  c.ok(countOf(body, "A gauge at 3 bar.") == 1 && !countOf(body, "not found in Files"), "and what the photo shows: " + body.substr(body.size() > 600 ? body.size() - 600 : 0));
  c.eqi((long)files, onPage && !described, "the page's copy stays while no message stands");
  c.eqi((long)in.rig->files().count(), 0, "and goes with it");
  c.ok(countOf(in.told, "555: Three bar.\n") == 1, "Telegram hears the answer: " + in.told);
  const std::string rows = in.rows(kTg) + in.rows(kWebChatId);
  c.eqi((long)countOf(rows, "photo\n"), 1, "one photo in the history");
  c.eqi((long)countOf(rows, kAsk), 1, "and the words once");
  c.eqi((long)in.left(), 0, "nothing waits any more");
  ndtest::rmTree(dir);
}

void caseStopping(ndtest::Ctx& c) {
  std::printf("  (c) a guest's message waits when the daemon is told to stop\n");
  const std::string dir = freshDir("stopping");
  {
    Instance in(dir);
    std::mutex mu;
    std::condition_variable cv;
    bool out = false, go = false;
    in.model.respondWith([&](const sp::Recorded&, size_t) {
      std::unique_lock<std::mutex> lk(mu);
      out = true;
      cv.notify_all();
      cv.wait(lk, [&] { return go; });
      return sp::say("Done.");
    });
    in.eng->postMessage(kTg, "Count the figs.");
    {
      std::unique_lock<std::mutex> lk(mu);
      cv.wait(lk, [&] { return out; });
    }
    in.eng->postMessage(kGuest, "Which locker is mine?");
    gDaemonStop.store(true);   // SIGTERM; the engine thread runs on while the poll thread's long poll ends
    {
      std::lock_guard<std::mutex> lk(mu);
      go = true;
      cv.notify_all();
    }
    in.settle();
    c.eqi((long)in.model.requests().size(), 1, "its turn is not begun");
    c.eqi((long)in.left(), 1, "the message is on the volume, without a mark");
    gDaemonStop.store(false);
  }
  Instance in(dir);
  in.model.push(sp::say("Locker 12."));
  in.eng->resumeWaiting();
  in.settle();
  c.eq(in.told, "777: Locker 12.\n", "the next start answers it, once");
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_waiting_host\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseGuest(c);
  for (const bool onPage : {false, true})
    for (const bool described : {false, true}) casePhoto(c, described, onPage);
  caseStopping(c);
  caseRefusedAgain(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
