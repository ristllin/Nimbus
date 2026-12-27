#pragma once
// Lane E2-MOV1, the cures of the second review, included by test_move_in.cpp after move_in_review.h:
//   (r) a summary the older release makes on a way back leaves out no turn of it (a cut first import:
//       test_tx_migrate, at every write);
//   (s) an instance that has moved stays on engine 2 when a day's file cannot be read, and its import waits;
//   (t) names a refused start wrote are of its own rows, and a summary made then covers none of the older ones;
//   (v) a summary made on numbered rows, before a release that numbers none, stays and covers what it did;
//   (u) a day's file that is read short when the history is read: no import at this start, and no number twice.

namespace {

int countOf(const std::string& s, const std::string& what) {
  int n = 0;
  for (size_t at = 0; (at = s.find(what, at)) != std::string::npos; at += what.size()) ++n;
  return n;
}
void once(ndtest::Ctx& c, const std::string& body, const std::vector<std::string>& texts, const std::string& what) {
  std::string wrong;
  for (const std::string& t : texts)
    if (countOf(body, t) != 1) wrong += " [" + std::to_string(countOf(body, t)) + " x " + t + "]";
  c.ok(wrong.empty(), what + wrong);
}

// The newest number in the history, so that a way back's rows go on from it as the older release numbers them.
int newestNumber(const Data& d) {
  uint64_t top = 0;
  const std::string all = d.days();
  for (size_t at = 0; (at = all.find("{\"id\":\"", at)) != std::string::npos; at += 7)
    top = std::max(top, nimbus::orch::tx::rowIdNumber(all.substr(at + 7, 9)));
  return (int)top;
}
const char kLater[] = "2099-01-01";   // after the rows this test's clock wrote

void caseSummaryOnTheWayBack(ndtest::Ctx& c, bool byButton) {
  std::printf("  (r) a way back with a summary made there%s\n", byButton ? " by the button" : " by itself");
  Data d("backsum");
  Rows r;
  r.turn("owner", "The lease ends in May.");
  const int first = r.n;
  r.turn("owner", "The boiler is old.");
  d.put(kD1, r.bytes);
  record(d, "owner", first, "1. The lease ends in May.");
  {
    Instance in(d.dir);
    c.eqi(in.imported(), 2, "the first start takes the rows after the summary");
    (void)in.request("The new lamp is brass.");
  }
  Rows back;
  back.n = newestNumber(d);
  back.turn("owner", "The gate code is 9921.");
  const int covered = back.n;
  back.turn("owner", "The bins go out on Friday.");
  d.put(kLater, back.bytes);
  record(d, "owner", byButton ? back.n : covered, "1. The lease ends in May. 2. The boiler is old. 3. The gate code is 9921.");
  Instance in(d.dir);
  c.eq(in.refused, "", "engine 2 starts again");
  c.eqi(in.imported(), 4, "both turns made in between come in");
  const std::string body = in.request("and now?");
  inOrder(c, body, {"The lease ends in May.", "The boiler is old.", "The new lamp is brass.", "The gate code is 9921.",
                    "The bins go out on Friday.", "and now?"}, "in their order");
  once(c, body, {"The lease ends in May.", "The boiler is old.", "The gate code is 9921.", "The bins go out on Friday."}, "each once");
}

// An instance that has moved, with a turn of engine 2 in it.
void moved(const Data& d) {
  mixed(d);
  Instance in(d.dir);
  (void)in.request("The new lamp is brass.");
}

void caseUnreadableLater(ndtest::Ctx& c) {
  std::printf("  (s) a day's file cannot be read after the move\n");
  Data one("eio1");
  moved(one);
  for (int bad = 1; bad <= 4; ++bad) {
    int reads = 0;
    nimbusd::MoveIn move(one.dir, nullptr, [&](const std::string& path, std::string& out) {
      return ++reads != bad && nimbusd::fsutil::readFile(path, out);
    });
    c.ok(move.run().empty() && !move.waits(), "read " + std::to_string(bad) + " fails once: nothing is refused, the import runs");
  }
  Data old("eio2");   // back to b6f9802 in between: a row without a number is there, and only the earlier engine is safe
  moved(old);
  old.put(kLater, kDay1);
  nimbusd::MoveIn never(old.dir, nullptr, [](const std::string& path, std::string& out) {
    return path.find(kD1) == std::string::npos && nimbusd::fsutil::readFile(path, out);
  });
  c.ok(!never.run().empty() && !never.waits(), "with rows that have no number it is refused");
  if (::geteuid() == 0) return c.ok(true, "skipped as root: a file cannot be made unreadable");
  Data d("eio3");
  moved(d);
  Rows back;
  back.n = newestNumber(d);
  back.turn("owner", "The gate code is 9921.");
  d.put(kLater, back.bytes);
  (void)::chmod(d.path(kD1).c_str(), 0);
  {
    Instance in(d.dir);
    c.eq(nimbusd::moveInRefusal(), "", "a file that never reads refuses nothing");
    c.eq(in.refused, "", "engine 2 starts");
    c.ok(in.imported() <= 0, "its import waits");
    const std::string body = in.request("Are you there?");
    inOrder(c, body, {"My sister lives in Porto.", "The bins go out on Friday.", "The new lamp is brass.", "Are you there?"},
            "the conversation is whole");
  }
  (void)::chmod(d.path(kD1).c_str(), 0644);
  {
    Instance in(d.dir);
    c.eq(in.refused, "", "the file reads again: engine 2 starts");
    c.eqi(in.imported(), 2, "and the turn made on the older release comes in");
    const std::string body = in.request("and now?");
    once(c, body, {"My sister lives in Porto.", "The new lamp is brass.", "Are you there?", "The gate code is 9921."}, "each once");
  }
  (void)::chmod(d.path(kD1).c_str(), 0);
  {
    Instance in(d.dir);
    in.rig->clearConversation(nimbusd::kWebChatId);
    c.ok(!has(in.request("What do you know?"), "Porto"), "a /clear at such a start clears");
  }
  (void)::chmod(d.path(kD1).c_str(), 0644);
  Instance in(d.dir);
  const std::string body = in.request("And now?");
  c.ok(!has(body, "Porto") && !has(body, "9921") && has(body, "What do you know?"), "and nothing of it is back at the next start");
}

// What two messages leave there on rows of both releases: no summary, but the row its window starts at.
const char kWindowOnly[] = "owner\x1f" "240\x1f" "3\x1f" "0\x1f" "2;m00000003\x1f" "0\x1f" "0\x1f" "\x1e";

// A start that is refused: the earlier engine answers one message, and makes a summary of what it can page when `summary`.
void refusedOnce(ndtest::Ctx& c, const Data& d, bool summary) {
  const std::string obstacle = d.dir + "/before-v6.part";
  nimbusd::fsutil::writeFileAtomic(obstacle + "/episodic/" + kD1 + ".jsonl.tmp/x", "in the way");
  nimbusd::Config cfg;
  nimbusd::NimbusdRig::Options opt;
  opt.dataDir = d.dir;
  opt.embeddings = false;
  opt.embedDims = 64;
  nimbusd::NimbusdRig rig(cfg, opt);
  c.ok(!nimbusd::moveInRefusal().empty(), "the first start is refused");
  const std::string row = rig.captureEngine2Row(nimbusd::kWebChatId, "user", "Are you still there?", "from:Owner");
  const std::string last = rig.captureEngine2Row(nimbusd::kWebChatId, "assistant", "Yes.", "out:reply,turn:" + row);
  if (summary) record(d, "owner", (int)nimbus::orch::tx::rowIdNumber(last), "1. You asked whether I am there.");
  else nimbusd::fsutil::writeFileAtomic(d.dir + "/mem/chatsum.txt", kWindowOnly);
  ndtest::rmTree(obstacle);
}

void caseNamesOfARefusedStart(ndtest::Ctx& c) {
  std::printf("  (t) a refused start answers, on rows of both releases; and one that makes a summary\n");
  for (const bool both : {true, false})
    for (const bool summary : {false, true}) {
      Data d("refused-names");
      both ? mixed(d) : oldest(d);
      const int rows = countOf(d.days(), "\"sid\":");
      refusedOnce(c, d, summary);
      Instance in(d.dir);
      c.eq(nimbusd::moveInRefusal(), "", "the next start moves");
      c.eqi(in.imported(), rows + 2, "with every row");
      const std::string body = in.request("and now?");
      inOrder(c, body, {"My sister lives in Porto.", "Are you still there?", "and now?"}, "in their order");
      c.ok(there(d.dir + "/before-v6/chatsum.txt") && !has(body, "You asked whether"), "the summary made without them is kept aside");
    }
}

// v5.2.1 numbers its rows and makes a summary, b6f9802 writes rows without a number, then this release.
void caseSummaryBeforeThem(ndtest::Ctx& c) {
  std::printf("  (v) a summary of numbered rows, then rows without a number\n");
  Data d("right-summary");
  Rows r;
  r.turn("owner", "The lease ends in May.");
  r.turn("owner", "The boiler is old.");
  d.put(kD1, r.bytes);
  d.put(kD2, kDay2);
  // Its words hold what looks like a later row's number, and the window starts at a numbered row too.
  const std::string sums = "owner\x1f" "0\x1f" "0\x1f" "1797616800;m00000002\x1f" "1;m00000003\x1f" "0\x1f" "0\x1f"
                           "1. The lease ends in May; the part is m0000ffff.\x1e";
  nimbusd::fsutil::writeFileAtomic(d.dir + "/mem/chatsum.txt", sums);
  Instance in(d.dir);
  c.eq(nimbusd::moveInRefusal(), "", "it moves");
  c.eq(slurp(d.dir + "/mem/chatsum.txt"), sums, "the summary stays");
  c.ok(!there(d.dir + "/before-v6/chatsum.txt"), "and is not set aside");
  c.eqi(in.imported(), 6, "every row after the one it covers through comes in");
  const std::string body = in.request("and now?");
  inOrder(c, body, {"The lease ends in May; the part is", "The boiler is old.", "My car is", "and now?"}, "after the summary");
  once(c, body, {"The lease ends in May", "The boiler is old.", "My car is"}, "each once");
}

void caseIndexReadShort(ndtest::Ctx& c) {
  std::printf("  (u) a day's file is read short when the history is read\n");
  Data d("short-index");
  mixed(d);
  nimbusd::MoveIn move(d.dir);
  c.eq(move.run(), "", "the move read it whole");
  const uint64_t top = (uint64_t)newestNumber(d);
  c.eqi((long)move.seq(3), (long)top, "new rows are numbered past every row, though the index ends at 3");
  if (::geteuid() == 0) return c.ok(true, "skipped as root: a file cannot be made unreadable");
  nimbusd::PosixEpiFs fs;
  (void)fs.readAll(d.path(kD1));
  c.eq(fs.readShort(), "", "a whole file is not short, nor is one that is not there");
  (void)fs.readAll(d.path("2001-01-01"));
  c.eq(fs.readShort(), "", "");
  (void)::chmod(d.path(kD1).c_str(), 0);
  (void)fs.readAll(d.path(kD1));
  c.ok(has(fs.readShort(), kD1), "one that does not read is");
  (void)::chmod(d.path(kD1).c_str(), 0644);
  nimbusd::moveInSlot() = nimbusd::MoveInResult();
  nimbusd::moveInAfterHydrate(d.dir, fs);
  c.ok(!nimbusd::moveInRefusal().empty() && !nimbusd::moveInSlot().waits, "not moved yet: this start stays on the earlier engine");
  nimbusd::fsutil::mkdirs(d.dir + "/mem/tx");
  nimbusd::moveInSlot() = nimbusd::MoveInResult();
  nimbusd::moveInAfterHydrate(d.dir, fs);
  c.ok(nimbusd::moveInRefusal().empty() && nimbusd::moveInSlot().waits, "moved: engine 2 goes on, and the import waits");
  nimbusd::moveInBeforeHydrate(d.dir);
}

void againCases(ndtest::Ctx& c) {
  caseNamesOfARefusedStart(c);
  caseSummaryBeforeThem(c);
  caseIndexReadShort(c);
  for (const bool byButton : {false, true}) caseSummaryOnTheWayBack(c, byButton);
  caseUnreadableLater(c);
}

}  // namespace
