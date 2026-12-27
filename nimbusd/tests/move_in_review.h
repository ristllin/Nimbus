#pragma once
// Lane E2-MOV1, the cures of the review, included by test_move_in.cpp (its Data, Instance and helpers):
//   (i) a /clear of one chat on the old release holds for that chat, in the conversation and in search, and for no other;
//   (j) the page's summary covers the page's rows: older Telegram turns of the owner come in beside it;
//   (k) a start that was refused and then answered a message moves at the next start;
//   (l) a file that is not read to its end is never written back;
//   (m) a row after a line a kill cut short starts on a line of its own;
//   (n) the page's Clear Conversation starts a new conversation on engine 2, as the device's does;
//   (o) a Telegram turn a kill cut: the answer the next start makes goes to that chat and into the history;
//   (p) a /clear here ends each of the owner's chats for the older release too: its words, its summary, its task;
//   (q) an update gives nobody a smaller assistant: OpenAI's model of the older releases is stored where nobody chose one.

namespace {

// Rows as v4.5.13 and v5.2.1 write them, numbered from 1 on.
struct Rows {
  std::string bytes;
  int n = 0;
  int add(const std::string& sid, const std::string& role, const std::string& text, const std::string& tags) {
    char head[96];
    ++n;
    std::snprintf(head, sizeof head, "{\"id\":\"m%08x\",\"sid\":\"%s\",\"ts\":%d,", n, sid.c_str(), 499335 + n);
    bytes += head + ("\"role\":\"" + role + "\",\"kind\":\"message\",\"text\":\"" + text + "\",\"tags\":\"" + tags + "\"}\n");
    return n;
  }
  void turn(const std::string& sid, const std::string& text) {
    add(sid, "user", text, "from:Owner");
    add(sid, "assistant", "Understood.", "out:reply");
  }
  int clear(const std::string& sid) { return add(sid, "system", "conversation cleared", "ev:clear"); }
};

// v5.1.2 and later keep the /clear row's number in the chat's summary record; `thru` 0: no record.
void record(const Data& d, const std::string& sid, int thru, const std::string& summary) {
  char num[16];
  std::snprintf(num, sizeof num, ";m%08x", thru);
  nimbusd::fsutil::writeFileAtomic(d.dir + "/mem/chatsum.txt", sid + "\x1f" "0\x1f" "0\x1f" + (summary.empty() ? "0" : "1797616800") +
                                                                   num + "\x1f" "0\x1f" "0\x1f" "0\x1f" + summary + "\x1e");
}

// What search tells the model about `word`, with what it says when it finds nothing.
std::string found(Instance& in, const std::string& word) {
  in.model.push(sp::call("search", "{\"query\":\"" + word + "\"}"));
  in.model.push(sp::say("Fine."));
  in.route.say(nimbusd::kWebChatId, "look it up", {});
  const std::string& body = in.model.last().body;
  const size_t at = body.rfind("tool_result");
  return at == std::string::npos ? std::string() : body.substr(at);
}

struct Cleared {
  const char* who;       // the chat that was cleared
  bool withRecord;
  const char* gone;      // its sentence, and the other chat's
  const char* stays;
};
void caseClearedOne(ndtest::Ctx& c, const Cleared& k) {
  std::printf("  (i) /clear in %s%s\n", k.who, k.withRecord ? ", with its record" : "");
  Data d("cleared");
  Rows r;
  r.turn("owner", "PAGEOLD the lease ends in May.");
  r.turn(kTg, "TGOLD my doctor said sarcoid.");
  const int at = r.clear(k.who);
  r.turn("owner", "The page goes on.");
  r.turn(kTg, "The phone goes on.");
  d.put(kD1, r.bytes);
  if (k.withRecord) record(d, k.who, at, "");
  Instance in(d.dir);
  c.eq(in.refused, "", "engine 2 starts");
  const std::string first = in.request("what do you know?");
  c.ok(!has(first, k.gone), std::string("the first request does not hold what was cleared: ") + k.gone);
  c.ok(has(first, k.stays) && has(first, "The page goes on.") && has(first, "The phone goes on."),
       std::string("it holds the rest: ") + k.stays);
  c.ok(!has(first, "earlier engine; search finds it"), "it does not say that a cleared conversation was kept");
  c.ok(!has(found(in, k.gone), "the earlier engine), ") && !has(found(in, k.gone), std::string(k.gone) + " "), "search does not find it either");
}

void caseClearedSearch(ndtest::Ctx& c) {
  std::printf("  (i) search beside a /clear of the other chat, past the import's budget\n");
  for (const char* who : {"owner", kTg}) {
    const std::string other = std::string(who) == kTg ? "owner" : kTg;
    Data d("clearsearch");
    Rows r;
    r.turn(other, "The zebra crossing is by the school.");
    r.turn(who, "The walrus is a secret.");
    for (int i = 0; i < 160; ++i) r.turn(other, "Entry " + std::to_string(i) + " " + std::string(3000, 'x'));
    (void)r.clear(who);
    d.put(kD1, r.bytes);
    Instance in(d.dir);
    const std::string first = in.request("what do you know?");
    c.ok(!has(first, "zebra") && has(first, "search finds them"), "the oldest turn is past the budget, and named");
    c.ok(has(found(in, "zebra"), "The zebra crossing is by the school."), "search finds the chat that was not cleared (" + other + ")");
    c.ok(!has(found(in, "walrus"), "The walrus is a secret."), "and not the cleared one");
  }
}

void caseSummaryOfThePage(ndtest::Ctx& c) {
  std::printf("  (j) the page's summary, and older Telegram turns\n");
  Data d("summary");
  Rows r;
  r.turn(kTg, "The dentist moved to Tuesday at nine.");
  r.turn("owner", "PAGEOLD the lease ends in May.");
  r.turn(kTg, "And the plumber comes on Friday.");
  r.turn("owner", "The boiler is old.");
  const int thru = r.n;
  r.turn("owner", "The page goes on.");
  d.put(kD1, r.bytes);
  record(d, "owner", thru, "1. The lease ends in May. 2. The boiler is old.");
  Instance in(d.dir);
  c.eqi(in.imported(), 6, "the page's rows after its summary, and all four of Telegram");
  const std::string first = in.request("what do you know?");
  inOrder(c, first, {"The dentist moved to Tuesday at nine.", "And the plumber comes on Friday.", "The page goes on.", "what do you know?"},
          "the first request holds the Telegram turns that no summary covers");
  c.ok(!has(first, "PAGEOLD") && has(first, "The lease ends in May."), "the page's older rows are there as their summary, once");
}

// The next start of a refused move, after engine 1 answered `words` with rows that name each other.
void moveAfterRefusal(ndtest::Ctx& c, const Data& d, const std::string& obstacle) {
  {
    nimbusd::Config cfg;
    nimbusd::NimbusdRig::Options opt;
    opt.dataDir = d.dir;
    opt.embeddings = false;
    opt.embedDims = 64;
    nimbusd::NimbusdRig rig(cfg, opt);
    c.ok(!nimbusd::moveInRefusal().empty(), "the first start is refused: " + nimbusd::moveInRefusal());
    const std::string row = rig.captureEngine2Row(nimbusd::kWebChatId, "user", "Are you still there?", "from:Owner");
    (void)rig.captureEngine2Row(nimbusd::kWebChatId, "assistant", "Yes.", "out:reply,turn:" + row);
  }
  if (obstacle.empty()) (void)::chmod(d.path(kD1).c_str(), 0644);
  else ndtest::rmTree(obstacle);
  Instance in(d.dir);
  c.eq(in.refused, "", "the next start moves");
  c.eqi(in.imported(), 10, "all 8 old rows, and the 2 the refused start wrote");
  inOrder(c, in.request("and now?"), {"My sister lives in Porto.", "The spare key is under the pot.", "Are you still there?", "and now?"},
          "in their order");
}

void caseRefusedThenAnswered(ndtest::Ctx& c) {
  std::printf("  (k) a refused start answers a message\n");
  Data first("refused1");   // nothing could be written
  oldest(first);
  nimbusd::fsutil::writeFileAtomic(first.dir + "/before-v6.part/episodic/" + kD1 + ".jsonl.tmp/x", "in the way");
  moveAfterRefusal(c, first, first.dir + "/before-v6.part");
  Data half("refused2");   // the newer day was written, the older was not
  oldest(half);
  nimbusd::fsutil::writeFileAtomic(half.path(kD1) + ".tmp/x", "in the way");
  moveAfterRefusal(c, half, half.path(kD1) + ".tmp");
  if (::geteuid() == 0) return c.ok(true, "skipped as root: a file cannot be made unreadable");
  Data unread("refused3");   // the older day could not be read
  oldest(unread);
  (void)::chmod(unread.path(kD1).c_str(), 0);
  moveAfterRefusal(c, unread, "");
}

void caseShortRead(ndtest::Ctx& c) {
  std::printf("  (l) a read that stops in the middle\n");
  for (int bad = 1; bad <= 8; ++bad) {   // two days: read (each once more when it fails), copied and read back, rewritten
    Data d("short");
    oldest(d);
    int reads = 0;
    const auto torn = [&](const std::string& path, std::string& out) {
      const bool ok = nimbusd::fsutil::readFile(path, out);
      if (++reads == bad || reads == bad + 1) out.resize(out.size() / 2);   // what a stream gives after an error: a part, and "true"
      return ok;
    };
    const std::string why = nimbusd::MoveIn(d.dir, nullptr, torn).run();
    const bool whole = has(d.get(kD1), "The blue folder holds the lease.") && has(d.get(kD2), "The spare key is under the pot.");
    const std::string copy = d.aside(kD1) + d.aside(kD2);
    c.ok(!why.empty() && whole && (copy.empty() || copy == std::string(kDay1) + kDay2),
         "read " + std::to_string(bad) + ": refused, both days whole, no short copy: " + why);
    c.ok(nimbusd::MoveIn(d.dir).run().empty() && has(d.get(kD2), "\"m00000008\""), "...and the next start goes on");
  }
}

void caseTornLine(ndtest::Ctx& c) {
  std::printf("  (m) a row after a line that was cut short\n");
  Data d("tornline");
  const std::string path = d.path(kD3), torn = R"({"id":"m000000f1","sid":"owner","ts":4995)", row = "{\"id\":\"m00000005\"}\n";
  nimbusd::fsutil::writeFileAtomic(path, torn);
  nimbusd::PosixEpiFs fs;
  const long at = fs.append(path, row);
  c.eq(slurp(path), torn + "\n" + row, "it is on a line of its own");
  c.eqi(at, (long)torn.size() + 1, "and its offset is where it starts");
  c.eq(fs.readRange(path, at, (long)row.size()), row, "so that it is read back whole");
  c.eqi(fs.append(path, row), (long)(torn.size() + 1 + row.size()), "the next one follows it directly");
}

void casePageClear(ndtest::Ctx& c) {
  std::printf("  (n) the page's Clear Conversation\n");
  Data d("pageclear");
  Instance in(d.dir);
  in.route.say(kTg, "The surprise party is on the 9th.", {});
  c.ok(has(in.request("When is it?"), "surprise party"), "the page and the owner's Telegram are one conversation");
  in.rig->clearConversation(nimbusd::kWebChatId);   // POST /api/orch clearConv=1
  c.ok(!has(in.request("What do you know?"), "surprise party"), "after the button the next request holds none of it");
  size_t marks = 0, at = 0;
  in.rig->flush();
  const std::string day = d.days();
  while ((at = day.find("ev:clear", at)) != std::string::npos) ++marks, ++at;
  c.eqi((long)marks, 2, "one mark for each of the owner's chats, the page and Telegram");
}

struct Cut {};
void caseCutTurn(ndtest::Ctx& c, const char* chat) {
  std::printf("  (o) a turn of %s that a kill cut\n", chat);
  Data d("cutturn");
  {
    Instance in(d.dir);
    in.model.respondWith([](const sp::Recorded&, size_t) -> sp::Step { throw Cut(); });
    bool cut = false;
    try {
      in.route.say(chat, "What is the gate code?", {});
    } catch (const Cut&) {
      cut = true;
    }
    c.ok(cut, "the process ends while the model answers");
    (void)in.host.release();   // no destructor runs at a kill
    (void)in.rig.release();
  }
  Instance next(d.dir, "It is 9921.");
  c.eqi((long)next.model.requests().size(), 1, "the next start makes the answer");
  c.eq(next.route.bootAnswer ? next.route.bootAnswer() : "", "It is 9921.", "and hands it on for the chat that asked");
  c.eq(next.route.bootAnswer ? next.route.bootAnswer() : "", "", "once");
  next.rig->flush();
  c.ok(has(d.days(), "It is 9921."), "it stands in the history");
}

void caseClearForOld(ndtest::Ctx& c) {
  std::printf("  (p) a /clear, and then the way back\n");
  Data d("clear");
  d.put(kD3, kDay3Mixed);
  (void)nimbusd::fsutil::writeFileAtomic(d.dir + "/mem/chatsum.txt", "owner\x1f" "0\x1f" "0\x1f" "1798300000;m00000006\x1f" "0\x1f" "0\x1f" "0\x1f" "The owner eats at noon.\x1e");
  Instance in(d.dir);
  in.rig->scratchpad().setActiveTask("pack the kitchen");
  c.eq(in.rig->foldState(nimbusd::kWebChatId).summary, "The owner eats at noon.", "the older release's summary is there");
  c.eq(in.host->clearCommand("yes"), nimbusd::kClearDoneLine, "the conversation is cleared");
  for (const std::string& chat : {std::string(nimbusd::kWebChatId), std::string(kTg)}) {
    nimbus::orch::MsgQuery q;
    q.sessionId = chat;
    q.limit = 50;
    q.coldScan = true;
    c.eqi((long)agent::liveConversation(in.rig->episodic().query(q), "", 0).size(), 0, ("the older release sees no turn of " + chat).c_str());
    c.eq(in.rig->foldState(chat).summary, "", ("and no summary of " + chat).c_str());
  }
  c.eq(in.rig->scratchpad().activeTask(), "", "and no task");
}

// models.txt after the first start; `setUp`: what the volume and the environment hold before it.
std::string picksAfterStart(const char* tag, const std::function<void(const Data&)>& setUp) {
  Data d(tag);
  setUp(d);
  { Instance in(d.dir); }
  const std::string first = slurp(d.dir + "/mem/models.txt");
  {
    Instance in(d.dir);
    if (!first.empty()) (void)in.rig->applyOrchModel("openai", "");   // back to the default, on the page
  }
  { Instance in(d.dir); }
  const std::string later = slurp(d.dir + "/mem/models.txt");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY"}) unsetenv(k);
  return first + (later == first && !first.empty() ? "again\n" : "");
}

void caseSameSize(ndtest::Ctx& c) {
  std::printf("  (q) the assistant's model where nobody chose one\n");
  const auto openAi = [] { setenv("OPENAI_API_KEY", "sk-fake-e2mov1", 1); };
  c.eq(picksAfterStart("openai", [&](const Data& d) { d.put(kD3, kDay3Mixed); openAi(); }), "openai=gpt-5.6\n",
       "OpenAI, no choice: the older releases' model is stored as a choice, once");
  c.eq(picksAfterStart("openai-b6", [&](const Data& d) { oldest(d); openAi(); }), "openai=gpt-5.6\n", "b6f9802's data too");
  c.eq(picksAfterStart("openai-chosen", [&](const Data& d) {
         d.put(kD3, kDay3Mixed);
         (void)nimbusd::fsutil::writeFileAtomic(d.dir + "/mem/models.txt", "openai=gpt-5.6-luna\n");
         openAi();
       }), "openai=gpt-5.6-luna\n", "a choice stays");
  c.eq(picksAfterStart("other", [&](const Data& d) {
         d.put(kD3, kDay3Mixed);
         openAi();
         setenv("ANTHROPIC_API_KEY", "sk-fake-e2mov1", 1);
         (void)nimbusd::fsutil::writeFileAtomic(d.dir + "/mem/settings.json", R"({"orchHost":"anthropic"})");
       }), "", "another provider answers: nothing is written");
  c.eq(picksAfterStart("new", [&](const Data&) { openAi(); }), "", "nor for a new instance");
}

void reviewCases(ndtest::Ctx& c) {
  casePageClear(c);
  caseCutTurn(c, kTg);
  caseCutTurn(c, nimbusd::kWebChatId);
  for (const bool withRecord : {false, true}) {
    caseClearedOne(c, {"owner", withRecord, "PAGEOLD", "TGOLD"});
    caseClearedOne(c, {kTg, withRecord, "TGOLD", "PAGEOLD"});
  }
  caseClearedSearch(c);
  caseSummaryOfThePage(c);
  caseRefusedThenAnswered(c);
  caseShortRead(c);
  caseTornLine(c);
  caseClearForOld(c);
  caseSameSize(c);
}

}  // namespace
