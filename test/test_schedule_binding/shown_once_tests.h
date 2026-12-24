// shown_once_tests.h - lane E2-SML2: a message the device sends on its own is shown once in the chat it goes to, on
// every channel. The web page draws the chat's history rows and nothing else, so there "shown" is one message row; on
// Telegram, the voice screen and the serial console it is one send, and the history holds one row of it too.
// Included by main.cpp after Device and longHeld.
namespace {
struct History {   // the device's day stream, newest first, written by the rules of orchestrator_plain.cpp
  std::vector<orch::EpisodicMessage> rows;
  void add(const std::string& chat, const std::string& text, const std::string& tags) {
    orch::EpisodicMessage m;
    m.id = tx::rowIdString(700 + rows.size());
    m.sessionId = chat;
    m.role = "assistant";
    m.kind = orch::MsgKind::Message;
    m.text = text;
    m.tags = tags;
    rows.insert(rows.begin(), m);
  }
  int holding(const std::string& words) const {
    int n = 0;
    for (const orch::EpisodicMessage& m : rows) n += has(m.text, words);
    return n;
  }
};
History* s_history = nullptr;

// The binding's two recorders as the device's recordNotice and recordFireRow write them.
void recordRows(plain::ChatBindingDeps& d) {
  d.recordLine = [](const std::string& chat, const std::string& line, bool outside, const char* tag) {
    s_history->add(chat, line, plain::noticeRowTags(tag, kEpoch0, outside));
  };
  d.recordFire = [](const std::string& chat, const std::string& words, const std::string& id) {
    if (!plain::fireRowThere(s_history->rows, id)) s_history->add(chat, words, plain::fireRowTags(id));
  };
}
struct Shown {
  explicit Shown(const std::string& chat, bool rows = true) {
    s_history = &history;
    dev.chat = chat;
    if (rows) dev.moreDeps = recordRows;
    dev.boot();
  }
  ~Shown() { s_history = nullptr; }
  std::string make(const std::string& json) {
    const orch::ToolResult r = call(dev.host, json);
    TEST_ASSERT_TRUE_MESSAGE(r.success, r.error.c_str());
    return idIn(r);
  }
  int sends(const std::string& words) const {
    int n = 0;
    for (const std::string& s : dev.sent) n += s.rfind(dev.chat + "|", 0) == 0 && has(s, words);
    return n;
  }
  // A turn in the chat (a wake-up, a report) and its answer's row, as the device's turnRows writes it.
  void turn(plain::Trigger trigger, const std::string& text) {
    plain::ChatMessage msg;
    msg.trigger = trigger;
    msg.text = text;
    plain::TurnOutcome out;
    (void)dev.binding->turn(msg, out);
    if (out.delivered && !out.text.empty()) history.add(dev.chat, out.text, "e2");
  }
  plain::QuietHours awake() const {
    plain::QuietHours q;
    q.respected = false;
    return q;
  }
  bool drain() {
    return plain::drainHeld(dev.held, dev.binding->ownerSink(), dev.platform.nowEpoch(), 0, awake(), plain::kDayStartDefaultMin);
  }
  History history;
  Device dev;
};

const char* const kChats[] = {"web", "1001", "voice", "serial"};
const char* const kWords = "The boiler needs a look";
const char* const kRoutineJson = R"({"op":"create","kind":"routine","every":"daily 12:00","text":"check the boiler"})";

plain::HeldNote noteOf(const Shown& s, const char* text, const char* stop, plain::HeldState state) {
  plain::HeldNote n = longHeld("lp000001-1794916800", text);
  n.chatId = s.dev.chat;
  n.stop = stop;
  n.state = state;
  return n;
}

// Every kind of message nobody asked for, each leaving `kWords` (or its stop line) in the chat.
struct KindOf {
  const char* name;
  std::string (*send)(Shown&);   // the words to look for
};
const std::string kStopWords = plain::stopLine(plain::guardTripSlug(plain::GuardTrip::Rounds));
const KindOf kKinds[] = {
    {"a routine's note",
     [](Shown& s) {
       const std::string id = s.make(kRoutineJson);
       s.dev.model.push(sp::say(kWords));
       TEST_ASSERT_TRUE(s.dev.fire(id).ok);
       return std::string(kWords);
     }},
    {"a note held through quiet hours",
     [](Shown& s) {
       TEST_ASSERT_TRUE(s.dev.held.put(noteOf(s, kWords, "", plain::HeldState::Ready)).ok());
       TEST_ASSERT_TRUE(s.drain());
       return std::string(kWords);
     }},
    {"a reminder sent as text",
     [](Shown& s) {
       TEST_ASSERT_TRUE(s.dev.fire(s.make(R"({"op":"create","kind":"reminder","when":"2026-11-17 12:03","text":"The boiler needs a look"})")).ok);
       TEST_ASSERT_EQUAL(0, (int)s.dev.model.requests().size());
       return std::string(kWords);
     }},
    {"a wake-up's reply",
     [](Shown& s) {
       s.dev.model.push(sp::say(kWords));
       s.turn(plain::Trigger::Routine, "look at the boiler");
       return std::string(kWords);
     }},
    {"a helper's report",
     [](Shown& s) {
       s.dev.model.push(sp::say(kWords));
       s.turn(plain::Trigger::AgentResult, "[agent report] boiler id=ab12\nfound a leak");
       return std::string(kWords);
     }},
    {"a turn's own line",
     [](Shown& s) {
       s.dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::httpError(400, R"({"error":{"type":"x","message":"y"}})"); });
       s.turn(plain::Trigger::Routine, "look at the boiler");
       return std::string("Couldn't");
     }},
    {"a stop line with its note",
     [](Shown& s) {
       TEST_ASSERT_TRUE(s.dev.held.put(noteOf(s, kWords, plain::guardTripSlug(plain::GuardTrip::Rounds), plain::HeldState::Ready)).ok());
       TEST_ASSERT_TRUE(s.drain());
       TEST_ASSERT_EQUAL(1, s.history.holding(kWords));
       return kStopWords;
     }},
    {"a stop line alone",
     [](Shown& s) {
       TEST_ASSERT_TRUE(s.dev.held.put(noteOf(s, "", plain::guardTripSlug(plain::GuardTrip::Rounds), plain::HeldState::Ready)).ok());
       TEST_ASSERT_TRUE(s.drain());
       return kStopWords;
     }},
};

}  // namespace

void test_sml2_every_message_nobody_asked_for_is_shown_once_in_every_chat() {
  TEST_ASSERT_FALSE(kStopWords.empty());
  for (const KindOf& k : kKinds)
    for (const char* chat : kChats) {
      const std::string what = std::string(k.name) + " in " + chat;
      Shown s(chat);
      const std::string words = k.send(s);
      TEST_ASSERT_EQUAL_MESSAGE(1, s.sends(words), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(1, s.history.holding(words), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(1, (int)s.history.rows.size(), what.c_str());
      TEST_ASSERT_EQUAL_STRING_MESSAGE(chat, s.history.rows[0].sessionId.c_str(), what.c_str());
    }
}

// A restart (or a refused append) between the send and the append: the outbox appends what is owed; the row is there
// once whatever side of it the cut fell on, nothing is sent again and the transcript holds the note once.
void test_sml2_a_restart_between_the_send_and_the_append_shows_the_note_once() {
  for (const char* chat : kChats)
    for (const bool rowBefore : {false, true}) {
      const std::string what = std::string(chat) + (rowBefore ? ", the row was written" : ", before the row");
      Shown s(chat);
      const plain::HeldNote n = noteOf(s, kWords, "", plain::HeldState::Sent);
      TEST_ASSERT_TRUE(s.dev.held.put(n).ok());
      if (rowBefore) s.history.add(chat, kWords, plain::fireRowTags(n.id));
      TEST_ASSERT_TRUE_MESSAGE(s.drain(), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(0, (int)s.dev.sent.size(), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(1, s.history.holding(kWords), what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(has(s.dev.transcript(), kWords), what.c_str());
      TEST_ASSERT_FALSE_MESSAGE(s.drain(), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(1, s.history.holding(kWords), what.c_str());
    }
  Shown s("web");
  plain::OwnerSink sink = s.dev.binding->ownerSink();
  sink.append = [](const std::string&, uint64_t) { return plain::Status::fail(tx::Err::Io, "test.append"); };
  TEST_ASSERT_TRUE(s.dev.held.put(noteOf(s, kWords, "", plain::HeldState::Ready)).ok());
  for (int i = 0; i < 4; ++i)
    TEST_ASSERT_FALSE(plain::drainHeld(s.dev.held, sink, s.dev.platform.nowEpoch(), 0, s.awake(), plain::kDayStartDefaultMin));
  TEST_ASSERT_EQUAL(1, (int)s.dev.sent.size());
  TEST_ASSERT_EQUAL(1, s.history.holding(kWords));
  // The same words from the same routine a day later are another message: its own row.
  plain::HeldNote next = noteOf(s, kWords, "", plain::HeldState::Ready);
  next.id = "lp000001-1795003200";
  next.at += 86400, next.expires += 86400;
  TEST_ASSERT_TRUE(s.dev.held.remove("lp000001-1794916800").ok());
  TEST_ASSERT_TRUE(s.dev.held.put(next).ok());
  TEST_ASSERT_TRUE(s.drain());
  TEST_ASSERT_EQUAL(2, s.history.holding(kWords));
}

// The row holds what left: the owner's output rules applied, nothing of a text the outbound screen withheld. The
// assistant's transcript is what it was without rows, byte for byte, and no request takes a word from the row.
void test_sml2_the_row_is_the_text_as_it_left_and_reaches_no_model() {
  std::string transcripts[2];
  for (const bool rows : {false, true}) {
    Shown s("web", rows);
    TEST_ASSERT_TRUE(s.dev.held.put(noteOf(s, kWords, plain::guardTripSlug(plain::GuardTrip::Rounds), plain::HeldState::Ready)).ok());
    TEST_ASSERT_TRUE(s.drain());
    TEST_ASSERT_EQUAL(rows ? 1 : 0, (int)s.history.rows.size());
    transcripts[rows] = s.dev.transcript();
  }
  TEST_ASSERT_TRUE(has(transcripts[0], kWords));
  TEST_ASSERT_EQUAL_STRING(transcripts[0].c_str(), transcripts[1].c_str());

  Shown s("1001", false);
  bool pass = true;
  s.dev.moreDeps = [&pass](plain::ChatBindingDeps& d) {
    recordRows(d);
    d.replyFilter = [](const std::string&, const std::string& t) { return t + " (by his rules)"; };
    d.replyScreen = [&pass](const std::string&, const std::string&) { return pass; };
  };
  s.dev.boot();
  TEST_ASSERT_TRUE(s.dev.held.put(noteOf(s, kWords, "", plain::HeldState::Ready)).ok());
  TEST_ASSERT_TRUE(s.drain());
  TEST_ASSERT_EQUAL_STRING((std::string(kWords) + " (by his rules)").c_str(), s.history.rows[0].text.c_str());
  pass = false;
  plain::HeldNote n = noteOf(s, "withheld words", "", plain::HeldState::Ready);
  n.id = "lp000002-1794916800";
  TEST_ASSERT_TRUE(s.dev.held.put(n).ok());
  TEST_ASSERT_TRUE(s.drain());
  TEST_ASSERT_EQUAL(0, s.history.holding("withheld words"));

  // No reader of the rows gives them to a model: not a notice's replay, not a sub-agent's brief, not the import.
  TEST_ASSERT_EQUAL(0, (int)plain::noticesToReplay(s.history.rows).size());
  TEST_ASSERT_EQUAL_STRING("", plain::briefContext(s.history.rows, 6, 1200, "").c_str());
  TEST_ASSERT_TRUE(tx::dayRowOf(s.history.rows[0]).ours);
}

// A note the outbound screen withheld from a member, whose append failed or was cut by a restart: the pass that finishes
// it does not know the verdict, so no row says that he got it. A note that went keeps the row of its own pass; the
// owner's chat is never screened, so its row is written in whichever pass comes to it.
void test_sml2_a_withheld_note_finished_later_gets_no_row() {
  for (const bool member : {true, false})
    for (const bool withheld : {true, false}) {
      const std::string what = std::string(member ? "a member" : "the owner") + (withheld ? ", withheld" : ", sent");
      Shown s(member ? "2002" : "1001", false);
      s.dev.role = member ? orch::Role::User : orch::Role::Admin;
      s.dev.moreDeps = [withheld](plain::ChatBindingDeps& d) {
        recordRows(d);
        d.replyScreen = [withheld](const std::string&, const std::string&) { return !withheld; };
      };
      s.dev.boot();
      TEST_ASSERT_TRUE(s.dev.held.put(noteOf(s, kWords, "", plain::HeldState::Ready)).ok());
      plain::OwnerSink sink = s.dev.binding->ownerSink();
      sink.append = [](const std::string&, uint64_t) { return plain::Status::fail(tx::Err::Io, "test.append"); };
      TEST_ASSERT_FALSE(plain::drainHeld(s.dev.held, sink, s.dev.platform.nowEpoch(), 0, s.awake(), plain::kDayStartDefaultMin));
      TEST_ASSERT_EQUAL_MESSAGE(withheld ? 0 : 1, s.sends(kWords), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(withheld ? 0 : 1, s.history.holding(kWords), what.c_str());
      s.dev.boot();   // a restart: the verdict is gone
      TEST_ASSERT_TRUE_MESSAGE(s.drain(), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(withheld && member ? 0 : 1, s.history.holding(kWords), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(withheld ? 0 : 1, s.sends(kWords), what.c_str());
    }
}

std::string deviceSource(const char* path) {
  std::string src;
  if (FILE* fp = std::fopen(path, "rb")) {
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, fp)) > 0) src.append(buf, n);
    std::fclose(fp);
  }
  return src;
}

// Lane E2-SML2 (review W2): a chat that is removed or revoked is owed no held note, sent or not, and none after a restart.
void test_sml2_a_removed_chats_outbox_is_emptied() {
  Shown s("2002", false);
  for (const plain::HeldState st : {plain::HeldState::Ready, plain::HeldState::Sent}) {
    plain::HeldNote n = noteOf(s, kWords, "", st);
    n.id += st == plain::HeldState::Sent ? "-sent" : "-ready";
    TEST_ASSERT_TRUE(s.dev.held.put(n).ok());
  }
  TEST_ASSERT_EQUAL(2, (int)s.dev.held.dropAll());
  TEST_ASSERT_EQUAL(0, (int)s.dev.held.dropAll());
  TEST_ASSERT_TRUE(s.dev.held.load().ok());   // as stored
  TEST_ASSERT_TRUE(s.dev.held.notes().empty());
  // The device's side: asked before the chat is booted, and by the job engine.
  const std::string src = deviceSource("src/agent/orchestrator_plain.cpp");
  const std::string drain = src.substr(src.find("void drainOutboxes() {"));
  const size_t ended = drain.find("if (owedNothing(h)) continue;"), boots = drain.find("chatFor(chat, roleOfChat(chat))");
  TEST_ASSERT_TRUE(ended != std::string::npos && ended < boots);
  TEST_ASSERT_TRUE(src.find("  if (!accessEnded(String(h.chatId.c_str()))) return false;\n  if (const size_t n = h.store->dropAll())") != std::string::npos);
  TEST_ASSERT_TRUE(src.find("d.accessEnded = [](const std::string& chat) { return accessEnded(String(chat.c_str())); };") != std::string::npos);
}

// The device's side (Arduino only): its recorder, the binding it is given to, and one row for a helper's line.
void test_sml2_the_device_writes_one_row_a_message() {
  const std::string src = deviceSource("src/agent/orchestrator_plain.cpp");
  TEST_ASSERT_TRUE(has(src, "if (plain::fireRowThere(noticeRows(chat), id)) return;"));
  TEST_ASSERT_TRUE(has(src, "String(plain::fireRowTags(id).c_str()));"));
  TEST_ASSERT_TRUE(has(src, "d.recordFire = recordFireRow;"));
  // Lane E2-UNA2 (review U11): a sub-agent's words pass the screen of a reply, the device's own lines do not need it.
  TEST_ASSERT_TRUE(has(src, "const bool outside = !g_jobs || g_jobs->deliversOutside();"));
  TEST_ASSERT_TRUE(has(src, "if (!deliver(chat, body, /*system=*/!outside, &queued)) return;"));
  // Lane E2-SML5 (integration review I7): with no Telegram set up nothing ever takes them, so they do not wait for it: their row in
  // the history is all there is, as for any other line.
  TEST_ASSERT_TRUE_MESSAGE(has(src, "if (g_jobs && g_jobs->deliversResults() && telegram::enabled() && !localChat(chat)) {"), "results wait for a Telegram there is none of");
  // Lane E2-RPT2 (review W1): results as they are pass the same screen, and have no row before Telegram has them.
  TEST_ASSERT_TRUE(has(src, "      uint8_t unsure = g_jobs->resultsUnsure();\n"
                            "      try {   // X7: with no memory for the text or its parts they wait\n"
                            "        String out;\n"
                            "        if (!screenReply(chat, body, /*system=*/!outside, out)) return;\n"
                            "        queued = out.length() && resultsOut(chat, out, unsure);   // a String that found no memory is empty\n"
                            "      } catch (const std::bad_alloc&) {\n"));
  TEST_ASSERT_TRUE(has(src, "      if (!queued) return g_jobs->notTaken(unsure);\n"));
  TEST_ASSERT_TRUE(has(src, "return nimbus::net::sendTgResultParts(\n      parts.size(), unsure, telegram::replyRoom,"));
  TEST_ASSERT_TRUE(has(src, "return telegram::sendResultPart(chat, parts[i], left, n);"));
  TEST_ASSERT_TRUE(has(src, "if (queued) recordNotice(chat, body, \"\", outside);\n"
                            "    else memory::captureMessage(chatId.c_str(), \"tool\""));
  // A sink with no binding (bareSink) has the one recorder of bareOwnerSink, with the note's mark.
  const size_t bare = src.find("plain::OwnerSink bareSink("), end = src.find("\n}\n", bare);
  TEST_ASSERT_TRUE(bare != std::string::npos && end != std::string::npos);
  const std::string body = src.substr(bare, end - bare);
  TEST_ASSERT_TRUE(has(body, "return plain::bareOwnerSink("));
  TEST_ASSERT_EQUAL(body.find("recordNotice("), body.rfind("recordNotice("));
  TEST_ASSERT_TRUE(has(body, "recordNotice(String(chatId.c_str()), String(words.c_str()), \"\", outside);"));
}
