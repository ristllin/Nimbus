#pragma once
// Lane E2-MOV1 (review): a conversation the person cleared on the earlier engine stays cleared, and a batch that was
// cut and resumed looks once more for newer rows. Included by main.cpp.

namespace {

// Every text of the store, one string: what the assistant could be shown.
std::string allText(World& w) {
  std::string s;
  for (const tx::Item& it : w.items()) s += it.x + "\n";
  return s;
}
bool holds(World& w, const char* text) { return allText(w).find(text) != std::string::npos; }

// Four messages before a /clear and two after it, one an hour. Returns the /clear row.
uint64_t clearedChat(World& w) {
  const uint64_t t0 = kMonthStart + kDay;
  for (int i = 0; i < 4; ++i)
    w.old.add(kChat, t0 + i * kHour, i % 2 ? "assistant" : "user", "message", "the surprise party " + std::to_string(i));
  const uint64_t clr = w.old.add(kChat, t0 + 5 * kHour, "system", "message", "conversation cleared", "ev:clear");
  w.old.add(kChat, t0 + 6 * kHour, "user", "message", "a fresh start");
  w.old.add(kChat, t0 + 7 * kHour, "assistant", "message", "Hello again.");
  return clr;
}

}  // namespace

// v4.5.9 to v5.1.1 (devices and hosted) wrote the /clear row and no pointer in the summary's record.
void test_a_conversation_cleared_on_the_earlier_engine_stays_cleared() {
  World w;
  w.search = true;
  (void)clearedChat(w);
  const tx::MigrationOutcome out = w.done("cleared");
  TEST_ASSERT_EQUAL_MESSAGE(2, out.imported, "the rows after the /clear");
  TEST_ASSERT_EQUAL_MESSAGE(0, out.named, "a cleared row is not one that is not shown");
  TEST_ASSERT_TRUE(holds(w, "a fresh start") && holds(w, "Hello again."));
  TEST_ASSERT_FALSE_MESSAGE(holds(w, "surprise"), "what the person cleared came back");
  TEST_ASSERT_FALSE_MESSAGE(holds(w, "search finds"), "search finds none of it either");
}

// v5.1.2 and later: the record's pointer is the /clear row itself, with no summary. Nothing "was kept by the earlier
// engine" then, and search does not find it.
void test_a_clear_in_the_summarys_record_is_no_kept_conversation() {
  World w;
  w.search = true;
  w.old.fold("", clearedChat(w), 0, 0);
  const tx::MigrationOutcome out = w.done("cleared, with its pointer");
  TEST_ASSERT_EQUAL(2, out.imported);
  TEST_ASSERT_FALSE(holds(w, "surprise"));
  TEST_ASSERT_FALSE_MESSAGE(holds(w, "was kept by"), "the note about a kept conversation");
  TEST_ASSERT_EQUAL(0, w.answers.asks);
}

// Cleared on v4.5.9 to v5.1.1 (no pointer), then v5.1.2 or later ran for a while. While it never summarized, the record
// has still no pointer: the first case. Once it summarized (from the newest /clear row on, engine_history.cpp foldStart),
// the pointer is a row after the /clear, with a summary of what was said since.
void test_a_clear_before_v512_and_a_later_release_after_it() {
  for (const bool record : {false, true}) {
    World w;
    w.search = true;
    (void)clearedChat(w);
    if (record) w.old.fold("", 0, 0, 0);
    TEST_ASSERT_EQUAL(2, w.done("never summarized").imported);
    TEST_ASSERT_TRUE(holds(w, "a fresh start") && holds(w, "Hello again."));
    TEST_ASSERT_FALSE_MESSAGE(holds(w, "surprise"), "what the person cleared came back");
    TEST_ASSERT_FALSE(holds(w, "was kept by"));
  }
  World w;
  w.search = true;
  const uint64_t t0 = kMonthStart + 2 * kDay;
  (void)clearedChat(w);
  const uint64_t thru = w.old.add(kChat, t0, "user", "message", "the lease ends in May");
  w.old.add(kChat, t0 + kHour, "user", "message", "said after the summary");
  w.old.fold("1. A fresh start; the lease ends in May.", thru, 0, t0 + kHour);
  tx::MigrationReport r;
  TEST_ASSERT_TRUE(tx::dryRun(w.deps(), r).ok());
  TEST_ASSERT_EQUAL_MESSAGE(3, r.covered, "the summary covers what was said since the /clear, and not a cleared row");
  TEST_ASSERT_EQUAL(1, w.done("summarized since").imported);
  TEST_ASSERT_TRUE(holds(w, "said after the summary"));
  TEST_ASSERT_FALSE(holds(w, "surprise"));
  TEST_ASSERT_TRUE_MESSAGE(holds(w, "was kept by"), "true here: there is a summary of a kept conversation");
}

// Over the budget: only rows after the /clear are named as not shown. And everything cleared: nothing to import.
void test_rows_before_a_clear_are_never_counted() {
  World w;
  w.search = true;
  const uint64_t t0 = kMonthStart + kDay;
  for (int i = 0; i < 50; ++i) w.old.add(kChat, t0, i % 2 ? "assistant" : "user", "message", "gone " + std::to_string(i));
  w.old.add(kChat, t0 + kHour, "system", "message", "conversation cleared", "ev:clear");
  for (int i = 0; i < 10; ++i)
    w.old.add(kChat, t0 + 2 * kHour, i % 2 ? "assistant" : "user", "message", "kept " + std::string(300, 'x') + std::to_string(i));
  w.budget = 1500;
  const tx::MigrationOutcome out = w.done("over the budget");
  TEST_ASSERT_EQUAL_MESSAGE(10, out.imported + out.named, "the rows after the /clear, shown or named");
  TEST_ASSERT_TRUE(out.named > 0);
  TEST_ASSERT_FALSE(holds(w, "gone"));

  World all;
  for (int i = 0; i < 4; ++i) all.old.add(kChat, t0, i % 2 ? "assistant" : "user", "message", "gone " + std::to_string(i));
  all.old.add(kChat, t0 + kHour, "system", "message", "conversation cleared", "ev:clear");
  TEST_ASSERT_EQUAL(0, all.done("all cleared").imported);
  TEST_ASSERT_EQUAL(0, all.items().size());
}

// The way back, a /clear there and words on both sides of it: the re-entry takes only those after it.
void test_a_reentry_takes_nothing_from_before_a_clear() {
  World w;
  const uint64_t t0 = kMonthStart + kDay;
  w.old.add(kChat, t0, "user", "message", "the first day");
  w.done("first");
  w.old.add(kChat, t0 + kHour, "user", "message", "said and cleared");
  w.old.add(kChat, t0 + 2 * kHour, "system", "message", "conversation cleared", "ev:clear");
  w.old.add(kChat, t0 + 3 * kHour, "user", "message", "said after it");
  const tx::MigrationOutcome out = w.done("again");
  TEST_ASSERT_TRUE(out.reentry);
  TEST_ASSERT_EQUAL(1, out.imported);
  TEST_ASSERT_TRUE(holds(w, "said after it"));
  TEST_ASSERT_FALSE(holds(w, "said and cleared"));
}

// The import is cut, the person goes back to the earlier engine and writes there, and the next start finishes the saved
// batch: the rows written since come in with the same start, after it, once.
void test_a_resumed_batch_takes_the_rows_written_since() {
  World w;
  const uint64_t t0 = kMonthStart + kDay;
  for (int i = 0; i < 6; ++i)
    w.old.add(kChat, t0 + i * kHour, i % 2 ? "assistant" : "user", "message", "early " + std::to_string(i));
  w.files.refuseAppend = (long)w.files.appends + 2;
  tx::MigrationOutcome cut;
  TEST_ASSERT_FALSE(w.run(cut).ok());
  w.files.refuseAppend = -1;
  w.old.add(kChat, t0 + 8 * kHour, "user", "message", "The gate code is 9921.");
  w.old.add(kChat, t0 + 8 * kHour, "assistant", "message", "Noted.");
  w.done("resumed");
  std::vector<std::string> said;
  for (const tx::Item& it : w.items())
    if (it.kind == tx::ItemKind::User || it.kind == tx::ItemKind::Assistant) said.push_back(it.x);
  const std::vector<std::string> want = {"early 0", "early 1", "early 2", "early 3", "early 4", "early 5",
                                         "The gate code is 9921.", "Noted."};
  TEST_ASSERT_TRUE_MESSAGE(said == want, ("got " + std::to_string(said.size()) + " turns, the last: " +
                                          (said.empty() ? "" : said.back())).c_str());
  const auto files = w.files.files;
  w.done("once more");
  TEST_ASSERT_TRUE_MESSAGE(files == w.files.files, "a start with nothing new writes nothing");
}

// The hosted owner's chats are read as one and the summary is the web chat's: only the rows it holds are left to it.
void test_a_summary_of_one_chat_leaves_the_rows_of_the_others() {
  World w;
  w.byRow = w.search = true;
  const uint64_t t0 = kMonthStart + kDay;
  w.old.add(kChat, t0, "user", "message", "said in the other chat first");
  w.old.add(kChat, t0 + kHour, "user", "message", "the lease ends in May", tx::kSummedTag);
  w.old.add(kChat, t0 + 2 * kHour, "assistant", "message", "Noted.", tx::kSummedTag);
  w.old.add(kChat, t0 + 3 * kHour, "user", "message", "said in the other chat again");
  const uint64_t thru = w.old.add(kChat, t0 + 4 * kHour, "user", "message", "the boiler is old", tx::kSummedTag);
  w.old.add(kChat, t0 + 5 * kHour, "user", "message", "said after the summary");
  w.old.fold("1. The lease ends in May; the boiler is old.", thru, 0, t0 + 5 * kHour);
  tx::MigrationReport r;
  TEST_ASSERT_TRUE(tx::dryRun(w.deps(), r).ok());
  TEST_ASSERT_EQUAL(3, r.covered);
  TEST_ASSERT_EQUAL(3, r.toImport);
  const tx::MigrationOutcome out = w.done("two chats");
  TEST_ASSERT_EQUAL(3, out.imported);
  TEST_ASSERT_TRUE(holds(w, "said in the other chat first") && holds(w, "said in the other chat again") &&
                   holds(w, "said after the summary"));
  TEST_ASSERT_FALSE_MESSAGE(holds(w, "Noted."), "a row the summary holds came in beside it");
  TEST_ASSERT_TRUE_MESSAGE(holds(w, "The conversation through Sun 18 Oct 2026 04:00 was kept"), allText(w).c_str());
}

namespace {

// How often the conversation holds `text`: as a message, or in the digest that covers the ones before it.
int times(World& w, const std::string& text) {
  int said = 0, summed = 0;
  for (const tx::Item& it : w.items()) {
    const bool here = it.x.find(text) != std::string::npos;
    if (it.kind == tx::ItemKind::Digest) summed = here;
    else if (it.kind == tx::ItemKind::User || it.kind == tx::ItemKind::Assistant) said += here;
  }
  return said + summed;
}

// Two chats read as one, the second one's first two rows under its summary.
void withSummary(World& w) {
  w.byRow = w.search = true;
  const uint64_t t0 = kMonthStart + kDay;
  w.old.add(kChat, t0, "user", "message", "said in the other chat");
  w.old.add(kChat, t0 + kHour, "user", "message", "The lease ends in May.", tx::kSummedTag);
  const uint64_t thru = w.old.add(kChat, t0 + 2 * kHour, "assistant", "message", "Noted.", tx::kSummedTag);
  w.old.add(kChat, t0 + 3 * kHour, "user", "message", "The boiler is old.", tx::kSummedTag);
  w.old.fold("1. The lease ends in May.", thru, 0, t0 + 3 * kHour);
}
// Back on the earlier engine: two turns more, and a further summary of the first (or, by the button, of both).
void furtherSummary(World& w, bool byButton) {
  const uint64_t t0 = kMonthStart + 2 * kDay;
  w.old.add(kChat, t0, "user", "message", "The gate code is 9921.", tx::kSummedTag);
  uint64_t thru = w.old.add(kChat, t0, "assistant", "message", "Understood.", tx::kSummedTag);
  w.old.add(kChat, t0 + kHour, "user", "message", "The bins go out on Friday.", tx::kSummedTag);
  const uint64_t last = w.old.add(kChat, t0 + kHour, "assistant", "message", "All right.", tx::kSummedTag);
  if (byButton) thru = last;
  w.old.fold(std::string("1. The lease ends in May. 2. The boiler is old. 3. The gate code is 9921.") +
                 (byButton ? " 4. The bins go out on Friday." : ""), thru, 0, t0 + 2 * kHour);
}

}  // namespace

// The first import took the summary over as it was then. One that the earlier engine makes on a way back is in no part of
// this conversation: every row written there comes in.
void test_a_summary_made_on_a_way_back_covers_no_row() {
  for (const bool byButton : {false, true}) {
    World w;
    withSummary(w);
    TEST_ASSERT_EQUAL(2, w.done("the first import").imported);
    furtherSummary(w, byButton);
    tx::MigrationReport r;
    TEST_ASSERT_TRUE(tx::dryRun(w.deps(), r).ok());
    TEST_ASSERT_EQUAL_MESSAGE(4, r.toImport, "the dry run");
    TEST_ASSERT_EQUAL_MESSAGE(4, w.done("forward again").imported, byButton ? "by the button" : "by itself");
    std::vector<std::string> said;
    for (const tx::Item& it : w.items())
      if (it.kind == tx::ItemKind::User || it.kind == tx::ItemKind::Assistant) said.push_back(it.x);
    const std::vector<std::string> want = {"said in the other chat", "The boiler is old.", "The gate code is 9921.", "Understood.",
                                           "The bins go out on Friday.", "All right."};
    TEST_ASSERT_TRUE_MESSAGE(said == want, allText(w).c_str());
    const auto files = w.files.files;
    w.done("once more");
    TEST_ASSERT_TRUE_MESSAGE(files == w.files.files, "a start with nothing new writes nothing");
  }
}

// A first import cut at any write, a way back with a further summary, and the import finished: every message is there
// once, as itself or in the summary the conversation took.
void test_a_cut_first_import_then_a_further_summary_loses_and_doubles_nothing() {
  World clean;
  withSummary(clean);
  clean.done("clean");
  for (int how = 0; how < 3; ++how)   // before the append, in the middle of it, before a rename
    for (size_t k = 0; k < (how == 2 ? clean.files.renames : clean.files.appends); ++k)
      for (const bool byButton : {false, true}) {
        World w;
        withSummary(w);
        (how == 2 ? w.files.killAtRename : w.files.killAtAppend) = (long)k;
        w.files.tornKill = how == 1;
        tx::MigrationOutcome cut;
        try {
          (void)w.run(cut);
        } catch (const txb::Killed&) {
        }
        w.files.clearFaults();
        furtherSummary(w, byButton);
        w.done("finished");
        const std::string at = "cut " + std::to_string(how) + "/" + std::to_string(k) + (byButton ? " button: " : " itself: ");
        for (const char* text : {"said in the other chat", "The lease ends in May.", "The boiler is old.", "The gate code is 9921.",
                                 "The bins go out on Friday."})
          TEST_ASSERT_EQUAL_MESSAGE(1, times(w, text), (at + text + "\n" + allText(w)).c_str());
      }
}
