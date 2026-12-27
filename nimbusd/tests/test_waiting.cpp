// test_waiting - lane E2-MOV1, offline (no provider: the route is this test's own): a message that waits behind a
// running turn is answered after a Stop or a kill, once.
//   (a) a Stop while a Telegram message, a page message and a photo with words wait: the running one ends, the others
//       run at the next start, in their order and whole; the start after that runs none;
//   (b) a kill at that moment (the volume as it is then): the same;
//   (c) a chat removed meanwhile gets no answer;
//   (d) a message older than a day is not answered as new: it stands in the conversation without an answer;
//   (e) a volume that takes no file: the message still runs, in memory as before.
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine_thread.h"
#include "rig.h"
#include "test_util.h"

using namespace nimbusd;

namespace {

const char kTg[] = "555";

// One start of an instance whose turns this test runs: each is noted, and the first one is held while `hold`.
struct Instance {
  Config cfg;
  std::unique_ptr<NimbusdRig> rig;
  std::unique_ptr<EngineThread> eng;
  std::mutex mu;
  std::condition_variable cv;
  std::vector<std::string> said;
  bool hold = false;

  Instance(const std::string& dir, bool holdFirst) : hold(holdFirst) {
    setenv("NIMBUSD_TG_CHAT_ID", kTg, 1);
    NimbusdRig::Options o;
    o.dataDir = dir;
    o.embeddings = false;
    o.embedDims = 64;
    rig.reset(new NimbusdRig(cfg, o));
    eng.reset(new EngineThread(rig.get()));
    Engine2Route r;
    r.takes = [](const std::string&, const std::string&, bool) { return true; };
    r.say = [this](const std::string& chat, const std::string& text, const std::vector<PhotoIn>& photos) {
      std::unique_lock<std::mutex> lk(mu);
      std::string line = chat + ": " + text;
      for (const PhotoIn& p : photos) line += " [" + p.name + " " + std::to_string(p.bytes ? p.bytes->size() : 0) + "]";
      said.push_back(line);
      cv.notify_all();
      cv.wait(lk, [this] { return !hold; });
    };
    eng->setEngine2(r);
    eng->keepWaitingIn(dir + "/waiting");
    eng->start();
  }
  bool begun(size_t n) {
    std::unique_lock<std::mutex> lk(mu);
    return cv.wait_for(lk, std::chrono::seconds(10), [&] { return said.size() >= n; });
  }
  void release() {
    std::lock_guard<std::mutex> lk(mu);
    hold = false;
    cv.notify_all();
  }
  std::string all() {
    std::lock_guard<std::mutex> lk(mu);
    std::string s;
    for (const std::string& l : said) s += l + "\n";
    return s;
  }
  // Every task posted so far has run.
  void settle() { (void)eng->dispatchRead([] { return std::string("x"); }).get(); }
};

std::string freshDir(const std::string& tag) {
  const std::string dir = ndtest::scratchDir("waiting-" + tag);
  ndtest::rmTree(dir);
  return dir;
}

PhotoIn photo() {
  PhotoIn p;
  p.project = "inbox";
  p.name = "gauge.png";
  p.bytes = std::make_shared<const std::string>(std::string("\x89PNG\0\n", 6) + std::string(50000, '\x7f'));
  return p;
}
const char kLeft[] = "555: WAITING message.\nowner: From the page.\n555: The gauge. [gauge.png 50006]\n";

void postAll(Instance& in) {
  in.eng->postMessage(kTg, "RUNNING message.");
  (void)in.begun(1);
  in.eng->postMessage(kTg, "WAITING message.");
  in.eng->postMessage(kWebChatId, "From the page.", 7);
  in.eng->postMessage(kTg, "The gauge.", 0, nullptr, {photo()});
}

void runsOnce(ndtest::Ctx& c, const std::string& dir) {
  {
    Instance next(dir, false);
    next.eng->resumeWaiting();
    next.settle();
    c.eq(next.all(), kLeft, "the next start answers what waited, in order and whole");
    next.eng->stop();
  }
  Instance after(dir, false);
  after.eng->resumeWaiting();
  after.settle();
  c.eq(after.all(), "", "the start after that answers none again");
}

void caseStop(ndtest::Ctx& c) {
  std::printf("  (a) a Stop\n");
  const std::string dir = freshDir("stop");
  {
    Instance in(dir, true);
    postAll(in);
    std::thread stop([&in] { in.eng->stop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    in.release();
    stop.join();
    c.eq(in.all(), "555: RUNNING message.\n", "the running one ends, and the Stop does not wait for the others");
  }
  runsOnce(c, dir);
  ndtest::rmTree(dir);
}

void caseKill(ndtest::Ctx& c) {
  std::printf("  (b) a kill\n");
  const std::string dir = freshDir("kill"), then = freshDir("kill-then");
  {
    Instance in(dir, true);
    postAll(in);
    c.ok(std::system(("cp -R '" + dir + "' '" + then + "'").c_str()) == 0, "the volume at that moment");
    in.release();
  }
  runsOnce(c, then);
  ndtest::rmTree(dir);
  ndtest::rmTree(then);
}

// What a Stop leaves of one message that waits.
std::string leave(const std::string& tag) {
  const std::string dir = freshDir(tag);
  Instance in(dir, true);
  in.eng->postMessage(kTg, "RUNNING message.");
  (void)in.begun(1);
  in.eng->postMessage(kTg, "WAITING message.");
  std::thread stop([&in] { in.eng->stop(); });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  in.release();
  stop.join();
  return dir;
}

void caseRemoved(ndtest::Ctx& c) {
  std::printf("  (c) a chat that was removed\n");
  const std::string dir = leave("removed");
  Instance in(dir, false);
  std::string err;
  in.rig->telegramAccess().remove(kTg, err);
  in.eng->resumeWaiting();
  in.settle();
  c.eq(in.all(), "", "no answer");
  ndtest::rmTree(dir);
}

void caseOld(ndtest::Ctx& c) {
  std::printf("  (d) older than a day\n");
  const std::string dir = leave("old");
  (void)vclock::advance(90000);
  Instance in(dir, false);
  in.eng->resumeWaiting();
  in.settle();
  c.eq(in.all(), "", "it is not answered as if it were new");
  nimbus::orch::MsgQuery q;
  q.sessionId = kTg;
  bool there = false;
  for (const auto& m : in.rig->episodic().query(q)) there = there || (m.role == "user" && m.text == "WAITING message.");
  c.ok(there, "it stands in the conversation");
  ndtest::rmTree(dir);
}

void caseNoVolume(ndtest::Ctx& c) {
  std::printf("  (e) no file can be written\n");
  const std::string dir = freshDir("novolume");
  Instance in(dir, true);
  in.eng->keepWaitingIn("/dev/null/waiting");
  in.eng->postMessage(kTg, "RUNNING message.");
  (void)in.begun(1);
  in.eng->postMessage(kTg, "WAITING message.");
  in.release();
  c.ok(in.begun(2), "the message runs all the same");
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_waiting\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseStop(c);
  caseKill(c);
  caseRemoved(c);
  caseOld(c);
  caseNoVolume(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
