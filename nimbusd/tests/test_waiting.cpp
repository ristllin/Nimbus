// test_waiting - lane E2-MOV1, offline (no provider: the route is this test's own): a message that waits behind a
// running turn is answered after a Stop or a kill, once.
//   (a) a Stop while a Telegram message, a page message and a photo with words wait: the running one ends, the others
//       run at the next start, in their order and whole; the start after that runs none;
//   (b) a kill at that moment (the volume as it is then): the same;
//   (c) a chat removed meanwhile gets no answer;
//   (d) a message older than a day is not answered as new: it stands in the conversation without an answer;
//   (e) a volume that takes no file: the message still runs, in memory as before, and its sender is told;
//   (f) the kept messages are the daemon's user's alone to read;
//   (g) they are bounded in number and size, and a flood past that still runs;
//   (h) a kill in the turn: before the message is in the conversation it runs again, after it never, and one that
//       ends the process each time is not tried for ever;
//   (i) a /clear on the older release, after the message and before its answer, takes the message along;
//   (j) a question sent after "/clear yes" is answered, whether the two waited over a Stop or a kill, or the /clear had
//       run already: messages run in their order, so this release's own /clear ends none that waits.
#include <sys/stat.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine_thread.h"
#include "nimbus/harness/conversation.h"   // the /clear row
#include "rig.h"
#include "test_util.h"
#include "waiting_messages.h"
#include "web_api.h"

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
  bool store = false;   // the turn stores the person's message first, as a real one does
  std::string holdOn;   // hold only this text
  std::string clearTags = "ev:clear,e2";   // the row "/clear yes" writes: engine 2's stands in the page's chat
  std::string boot;     // what the start answered to a turn that was cut
  std::string told;     // lines to the chats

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
      const bool clear = text == "/clear yes";
      if (clear) (void)rig->captureEngine2Row(clearTags == "ev:clear" ? chat : kWebChatId, "system", agent::kClearBoundaryText, clearTags);
      else if (store) (void)rig->captureEngine2Row(chat, "user", text, "e2");
      said.push_back(line);
      cv.notify_all();
      cv.wait(lk, [this, &text] { return !hold || (!holdOn.empty() && text != holdOn); });
    };
    r.bootAnswer = [this] { return std::exchange(boot, std::string()); };
    rig->setDeliver([this](const std::string& chat, const std::string& line) { told += chat + ": " + line + "\n"; });
    eng->setEngine2(r);
    eng->keepWaitingIn(dir + "/waiting");
    eng->start();
  }
  ~Instance() {   // the thread ends before what its turns write to
    release();
    if (eng) eng->stop();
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
    in.store = true;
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
  c.eq(in.told, std::string("555: ") + kWaitedTooLongLine + "\n", "and its sender reads one line");
  ndtest::rmTree(dir);
  // Words, a photo without any, and a command, from Telegram and from the page.
  for (const std::string& chat : {std::string(kTg), std::string(kWebChatId)}) {
    const std::string more = freshDir("old-more");
    {
      Instance old(more, true);
      old.eng->postMessage(kTg, "RUNNING message.");
      (void)old.begun(1);
      old.eng->postMessage(chat, "", 0, nullptr, {photo()});
      old.eng->postMessage(chat, "/clear yes");
      std::thread stop([&old] { old.eng->stop(); });
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      old.release();
      stop.join();
    }
    (void)vclock::advance(90000);
    Instance next(more, false);
    next.eng->resumeWaiting();
    next.settle();
    const std::string line = chat + ": " + kWaitedTooLongLine + "\n";
    c.eq(next.told, line + line, chat + ": a photo and a command are told too");
    std::string rows;
    nimbus::orch::MsgQuery all;
    all.sessionId = chat;
    for (const auto& m : next.rig->episodic().query(all)) rows += m.role + ":" + m.text + "\n";
    const std::string row = std::string("system:") + kWaitedTooLongLine + "\n";
    c.eq(rows, chat == kTg ? "" : row + row, "no empty row, and no command as if it were said; the page has the line in its history");
    ndtest::rmTree(more);
  }
}

void caseNoVolume(ndtest::Ctx& c) {
  std::printf("  (e) no file can be written\n");
  const std::string dir = freshDir("novolume");
  Instance in(dir, true);
  in.eng->keepWaitingIn("/dev/null/waiting");
  in.eng->postMessage(kTg, "RUNNING message.");
  (void)in.begun(1);
  c.ok(!in.eng->postMessage(kTg, "WAITING message."), "the sender's side learns that it was not kept");
  in.release();
  c.ok(in.begun(2), "the message runs all the same");
  ndtest::rmTree(dir);
}

// Lane E2-PAGE2: the page's own message says so in the answer to its Send, and only when it waits and was not kept.
void casePageNote(ndtest::Ctx& c) {
  std::printf("  (e) the page's Send: the answer carries the line\n");
  for (const bool kept : {false, true}) {
    const std::string dir = freshDir(kept ? "pagekept" : "pagenote");
    ReplyBuffer replies;   // outlives the engine thread, which notes the end of a turn in it
    Instance in(dir, true);
    if (!kept) in.eng->keepWaitingIn("/dev/null/waiting");
    WebApi api(in.rig.get(), in.eng.get(), &replies);
    const auto note = [&](const char* form) {
      ApiResp out;
      JsonDocument d;
      api.handle("POST", "/api/chat", form, out);
      (void)deserializeJson(d, out.body);
      c.ok(out.status == 200 && d["pending"] == true && !d["turn"].isNull(), "taken");
      return std::string(d["note"] | "");
    };
    c.eq(note("text=RUNNING+message."), "", "nothing runs: it is answered at once, no line");
    (void)in.begun(1);
    c.eq(note("text=WAITING+message."), kept ? "" : kNotKeptLine, kept ? "kept: no line" : "it waits and is not kept: the line");
    in.release();
    c.ok(in.begun(2), "both run");
    in.settle();
    in.eng->stop();
    ndtest::rmTree(dir);
  }
}

std::vector<std::string> kept(const std::string& dir) { return PosixEpiFs().list(dir + "/waiting"); }

void caseWhoReads(ndtest::Ctx& c) {
  std::printf("  (f) who may read them\n");
  const std::string dir = freshDir("modes");
  Instance in(dir, true);
  postAll(in);
  struct stat st;
  c.ok(::stat((dir + "/waiting").c_str(), &st) == 0 && (st.st_mode & 0777) == 0700, "the folder is its owner's alone");
  const std::vector<std::string> all = kept(dir);
  bool own = all.size() >= 4;   // three that wait, a photo, and the running one
  for (const std::string& n : all) own = own && ::stat((dir + "/waiting/" + n).c_str(), &st) == 0 && (st.st_mode & 0777) == 0600;
  c.ok(own, "and so is every file (" + std::to_string(all.size()) + ")");
  in.release();
  in.settle();
  c.eqi((long)kept(dir).size(), 0, "an answered message leaves nothing");
  ndtest::rmTree(dir);
}

void caseBounds(ndtest::Ctx& c) {
  std::printf("  (g) bounds\n");
  const std::string dir = freshDir("bounds");
  WaitingMessages w;
  w.setDir(dir + "/waiting");
  WaitingMessage m;
  m.chat = kTg;
  m.text = "Hello.";
  size_t taken = 0;
  for (size_t i = 0; i < WaitingMessages::kMaxMessages + 20; ++i) taken += !w.add(m, 1000).empty();
  c.eqi((long)taken, (long)WaitingMessages::kMaxMessages, "so many messages and no more");
  c.eqi((long)kept(dir).size(), (long)WaitingMessages::kMaxMessages, "a refused one leaves no file");
  const std::vector<std::string> all = kept(dir);
  w.remove(all.front().substr(0, 16));
  c.ok(!w.add(m, 1000).empty(), "one that left makes room");

  const std::string big = freshDir("bounds-size");
  WaitingMessages b;
  b.setDir(big + "/waiting");
  PhotoIn p;
  p.name = "big.jpg";
  p.bytes = std::make_shared<const std::string>(std::string(WaitingMessages::kMaxBytes / 4, 'x'));
  m.photos = {p};
  taken = 0;
  for (int i = 0; i < 6; ++i) taken += !b.add(m, 1000).empty();
  c.eqi((long)taken, 3, "and so many bytes, the words counted too");
  WaitingMessages again;   // the next start counts what is there
  again.setDir(big + "/waiting");
  c.eqi((long)again.takeLeft().size(), 3, "all of them are read back");
  c.ok(again.add(m, 1000).empty(), "the bound holds over a restart");

  Instance in(dir, true);   // the first folder, full
  c.ok(!in.eng->postMessage(kTg, "One more."), "the sender's side learns that it was not kept");
  in.release();
  c.ok(in.begun(1), "it runs all the same");
  ndtest::rmTree(dir);
  ndtest::rmTree(big);
}

void caseVoiceNote(ndtest::Ctx& c) {
  std::printf("  (g) a voice note (lane E2-HST1)\n");
  const std::string dir = freshDir("voice");
  WaitingMessages w;
  w.setDir(dir + "/waiting");
  WaitingMessage m;
  m.chat = kTg;
  PhotoIn p;
  p.bytes = std::make_shared<const std::string>("OggS");
  p.note = std::make_shared<const VoiceNote>(VoiceNote{"Look", true, "Bob"});
  PhotoIn plain;
  plain.name = "a.jpg";
  m.photos = {p, plain};
  c.ok(!w.add(m, 1000).empty(), "kept");
  WaitingMessages again;
  again.setDir(dir + "/waiting");
  const std::vector<WaitingMessage> left = again.takeLeft();
  c.ok(left.size() == 1 && left[0].photos.size() == 2 && left[0].photos[0].note && *left[0].photos[0].bytes == "OggS", "and read back as a voice note");
  const VoiceNote n = left.empty() || !left[0].photos[0].note ? VoiceNote() : *left[0].photos[0].note;
  c.ok(n.caption == "Look" && n.forwarded && n.from == "Bob", "with its own words and whose it is");
  c.ok(left.size() == 1 && !left[0].photos[1].note, "a photo stays a photo");
  ndtest::rmTree(dir);
}

// The volume as a kill leaves it while "The gate code is 9921." has its turn; `stored`: the conversation has it already.
std::string killedInTheTurn(const std::string& tag, bool stored, const std::string& from = std::string(), const std::string& chat = kTg) {
  const std::string dir = from.empty() ? freshDir(tag) : from, then = freshDir(tag + "-then");
  Instance in(dir, true);
  in.store = stored;
  if (from.empty()) in.eng->postMessage(chat, "The gate code is 9921.");
  else in.eng->resumeWaiting();
  (void)in.begun(1);
  (void)std::system(("cp -R '" + dir + "' '" + then + "'").c_str());
  in.release();
  in.eng->stop();
  in.eng.reset();
  in.rig.reset();
  ndtest::rmTree(dir);
  return then;
}
std::string nextStart(const std::string& dir, std::string* rows = nullptr) {
  Instance in(dir, false);
  in.eng->resumeWaiting();
  in.settle();
  if (rows) {
    nimbus::orch::MsgQuery q;
    q.sessionId = kTg;
    for (const auto& m : in.rig->episodic().query(q)) *rows += m.role + ": " + m.text + "\n";
  }
  return in.all();
}

void caseKillInTheTurn(ndtest::Ctx& c) {
  std::printf("  (h) a kill in the turn\n");
  const std::string before = killedInTheTurn("before", false);
  c.eq(nextStart(before), "555: The gate code is 9921.\n", "nothing had stored it: the next start answers it");
  c.eq(nextStart(before), "", "once");
  ndtest::rmTree(before);
  const std::string after = killedInTheTurn("after", true);
  c.eq(nextStart(after), "", "the conversation has it: it is not answered a second time");
  c.eqi((long)kept(after).size(), 0, "and nothing is left of it");
  ndtest::rmTree(after);
  for (const std::string& chat : {std::string(kTg), std::string(kWebChatId)}) {
    const std::string dir = killedInTheTurn("loop2", false, killedInTheTurn("loop", false, std::string(), chat));
    for (int start = 0; start < 2; ++start) {
      Instance in(dir, false);
      in.eng->resumeWaiting();
      in.settle();
      c.eq(in.all(), "", chat + ": a message whose turn ended the process twice is not tried a third time");
      c.eq(in.told, start ? "" : chat + ": " + kStoppedTwiceLine + "\n", "its sender reads one line, once");
      std::string rows;
      nimbus::orch::MsgQuery q;
      q.sessionId = chat;
      for (const auto& m : in.rig->episodic().query(q)) rows += m.role + ": " + m.text + "\n";   // the newest first
      c.eq(rows, (chat == kTg ? "" : std::string("system: ") + kStoppedTwiceLine + "\n") + "user: The gate code is 9921.\n",
           "it stands in the conversation without an answer, on the page with that line");
    }
    ndtest::rmTree(dir);
  }
}

// The volume ran an older release in between and the person cleared a conversation there (`where`, `tags` as that
// release or this one writes the row): is what waited in `chat` still answered?
std::string afterClear(const std::string& chat, const char* where, const char* tags, int rowsAfter = 0) {
  const std::string dir = freshDir("cleared");
  {
    Instance in(dir, true);
    in.eng->postMessage(kTg, "RUNNING message.");
    (void)in.begun(1);
    in.eng->postMessage(chat, "The surprise party.");
    std::thread stop([&in] { in.eng->stop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    in.release();
    stop.join();
  }
  {
    Instance old(dir, false);
    (void)old.rig->captureEngine2Row(where, "system", agent::kClearBoundaryText, tags);
    for (int i = 0; i < rowsAfter; ++i) (void)old.rig->captureEngine2Row(where, i % 2 ? "assistant" : "user", "Later words.", "");
    old.rig->flush();
  }
  const std::string said = nextStart(dir);
  const size_t left = kept(dir).size();
  ndtest::rmTree(dir);
  return said + std::to_string(left);
}

void caseCleared(ndtest::Ctx& c) {
  std::printf("  (i) a /clear after the message, before its answer\n");
  c.eq(afterClear(kTg, kTg, "ev:clear"), "0", "a message of the cleared chat is dropped, on the volume too");
  c.eq(afterClear(kWebChatId, kWebChatId, "ev:clear"), "0", "so is the page's");
  c.eq(afterClear(kTg, kWebChatId, "ev:clear,e2"), "555: The surprise party.\n0", "this release's own /clear ran before it, in its order: it is answered");
  c.eq(afterClear(kTg, kTg, "ev:clear", 450), "0", "however much was said since");
  c.eq(afterClear(kTg, kWebChatId, "ev:clear,e2", 450), "555: The surprise party.\n0", "however much was said since");
  c.eq(afterClear(kTg, kWebChatId, "ev:clear"), "555: The surprise party.\n0", "an older release's is only for its own chat");
}

// "/clear yes" and then a question wait in `chat` behind a running turn, and the process ends: by a Stop, by a kill, or by
// a kill once the /clear has run and the question's turn has begun (`stored`: the conversation has the question).
enum class Ends { Stop, Kill, KillAfterClear };
void clearThenAsk(ndtest::Ctx& c, const std::string& chat, Ends how, const char* tags, bool stored) {
  const std::string dir = freshDir("clearask"), then = freshDir("clearask-then");
  const char kAsk[] = "What is the capital of France?";
  {
    Instance in(dir, true);
    in.clearTags = tags;
    in.store = stored;
    in.eng->postMessage(kTg, "RUNNING message.");
    (void)in.begun(1);
    in.eng->postMessage(chat, "/clear yes");
    in.eng->postMessage(chat, kAsk);
    if (how == Ends::KillAfterClear) {
      {
        std::lock_guard<std::mutex> lk(in.mu);
        in.holdOn = kAsk;
        in.cv.notify_all();
      }
      (void)in.begun(3);
    }
    if (how != Ends::Stop) (void)std::system(("cp -R '" + dir + "' '" + then + "'").c_str());
    std::thread stop([&in] { in.eng->stop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    in.release();
    stop.join();
  }
  const std::string at = how == Ends::Stop ? dir : then;
  Instance next(at, false);
  next.clearTags = tags;
  next.boot = "Paris.";
  next.eng->resumeWaiting();
  next.settle();
  const bool asked = how == Ends::KillAfterClear && stored;   // the start itself finished that turn
  std::string want = how == Ends::Kill && !stored ? "555: RUNNING message.\n" : "";   // cut before the conversation had it
  if (how != Ends::KillAfterClear) want += chat + ": /clear yes\n";
  if (!asked) want += chat + ": " + kAsk + "\n";
  c.eq(next.all(), want, std::string(tags) + (stored ? ", stored" : "") + ": the question is answered, after the /clear");
  if (asked) c.eq(next.told, chat == kTg ? "555: Paris.\n" : "", "and Telegram hears the answer the start made");
  c.eqi((long)kept(at).size(), 0, "nothing is left of them");
  ndtest::rmTree(dir);
  ndtest::rmTree(then);
}

void caseClearThenAsk(ndtest::Ctx& c) {
  std::printf("  (j) \"/clear yes\", then a question\n");
  for (const std::string& chat : {std::string(kTg), std::string(kWebChatId)})
    for (const Ends how : {Ends::Stop, Ends::Kill, Ends::KillAfterClear}) {
      clearThenAsk(c, chat, how, "ev:clear,e2", false);
      if (how != Ends::KillAfterClear) clearThenAsk(c, chat, how, "ev:clear", false);   // engine 1 serves the next start
    }
  clearThenAsk(c, kTg, Ends::KillAfterClear, "ev:clear,e2", true);
  clearThenAsk(c, kWebChatId, Ends::KillAfterClear, "ev:clear,e2", true);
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
  casePageNote(c);
  caseWhoReads(c);
  caseBounds(c);
  caseVoiceNote(c);
  caseKillInTheTurn(c);
  caseCleared(c);
  caseClearThenAsk(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
