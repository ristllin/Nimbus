"""Host tests for the notice-route scan (check_notice_route.py, lane E2-NTC1).

Run: python3 -m pytest tools/release_gate
"""

import os
import re

import check_notice_route as nr


def rules(src, path="src/agent/x.cpp"):
    return [f.rule for f in nr.scan_source(path, src)]


def lines(src, path="src/agent/x.cpp"):
    return [f.line for f in nr.scan_source(path, src)]


# The shape of the 17 Dec gap: a device notice sent straight to Telegram, recorded nowhere.
SPEND_PUMP = """
static void spendNoticePump() {
  const String owner = agent::telegram::ownerChat();
  if (owner.length() && agent::telegram::send(owner, String(text.c_str()), /*block=*/false)) delivered();
}
"""


def test_a_direct_send_fails_on_its_line():
    assert lines(SPEND_PUMP) == [4]


def test_every_way_to_reach_a_person_fails_outside_the_route():
    for call in (
        "telegram::send(c, t, false);",
        "agent::telegram::sendTurnAnswer(c, t);",
        "telegram::sendPart(c, t);",
        "telegram::sendMediaSd(c, \"photo\", p, cap);",
        "agent::deliverToWebChat(g_webChat, t, true);",
        "g_webSlot.deliver(t);",
        "g_sinks.send(c, t);",
        "deliver(chatId, body, /*system=*/true);",
        "deliver(chatId, body, true);",  # the review's case: no comment on the flag
        "orchestrator::deliver(chatId, body);",
        "orchestrator::sendToChat(c, t, false);",  # the review's case: the model tool's path used for a notice
        "return orchestrator::sendToChat(c, t, false);",
        "voicereply::deliver(c, t);",
    ):
        assert len(rules("void f() { " + call + " }")) == 1, call


def test_a_member_call_to_a_sink_fails_outside_the_route():
    # The re-check of bc9f3656e: d_.deliver( and owner.deliver( reached a person unseen by the earlier pattern.
    for call in (
        "(void)owner.deliver(in, o);",
        "const Status sent = d_.deliver(in, out);",
        "sink->deliver(in, out);",
        "sinks->send(c, t);",
        "g_sinks . send(c, t);",
    ):
        assert len(rules("void f() { " + call + " }", "lib/harness/src/new_sink.cpp")) == 1, call
    marked = "void f() {\n  // notice-route: the model's own answer, stored as its a item\n  d_.deliver(in, out);\n}\n"
    assert rules(marked, "lib/harness/src/new_sink.cpp") == []


def test_a_call_over_several_lines_fails_on_its_first():
    src = "void f() {\n  deliver(chatId,\n          body,\n          /*system=*/true);\n}\n"
    assert lines(src) == [2]


def test_a_new_wrapper_anywhere_in_lib_fails():
    src = "namespace agent { void tellPerson(const std::string& c) { telegram::send(String(c.c_str()), \"x\"); } }"
    assert len(rules(src, "lib/harness/src/new_wrapper.cpp")) == 1


def test_the_route_and_its_own_files_pass():
    assert rules("void f() { agent::notice::toOwner(msg, firstAllowedChat); }") == []
    assert rules("void f() { agent::notice::toChat(owner, msg); }") == []
    for path in nr.ROUTE_FILES:
        assert rules("void f() { telegram::send(c, t); deliver(c, t, true); }", path) == []


def test_declarations_are_not_calls():
    assert rules("bool deliver(const String& chatId, const String& text, bool system = false);") == []
    assert rules("Outcome deliver(const String& chatId, const String& text) {") == []
    assert rules("static bool sendNow(const char* c, const char* t) {", nr.TELEGRAM_FILE) == []


def test_a_marker_needs_a_reason():
    ok = "void f() {\n  // notice-route: the reply sink\n  telegram::send(c, t);\n}"
    assert rules(ok) == []
    bare = "void f() {\n  // notice-route:\n  telegram::send(c, t);\n}"
    assert rules(bare) == ["a notice-route marker with no reason"]


def test_engine_one_branches_are_skipped_and_engine_two_ones_are_not():
    src = """
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  agent::notice::toOwner(text, firstAllowedChat);
#else
  agent::telegram::send(owner, text, false);
#endif
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  telegram::send(owner, text, false);
#else
  telegram::send(owner, text, false);
#endif
"""
    assert lines(src) == [10]


def test_a_send_in_a_comment_or_string_is_not_a_site():
    assert rules('void f() { log("telegram::send(x)"); }  // telegram::send(c, t)') == []


def test_the_telegram_clients_own_sends_are_sites_there_only():
    src = 'static bool sendNow(const char* c, const char* t) {\n  return true;\n}\nvoid f() { sendNow(c, "Voice messages are off."); send(c, t, false); }\n'
    assert lines(src, nr.TELEGRAM_FILE) == [4]
    assert rules(src, "src/agent/other.cpp") == []
    assert rules("void f() { sendNowRecorded(c, \"x\"); }", nr.TELEGRAM_FILE) == []  # it records: the route


def test_the_tree_sends_every_device_message_through_the_route():
    assert nr.scan() == []


def read(*parts):
    with open(os.path.join(nr.REPO, *parts), encoding="utf-8") as f:
        return f.read()


def test_say_instead_records_what_it_sends():
    """The engine-2 seam's one device line (about 25 sites) records itself, so its callers need nothing."""
    body = re.search(
        r"\nbool sayInstead\(const String& chatId, const char\* line, const char\* kept\) \{(.*?)\n\}",
        read("src", "agent", "orchestrator_plain.cpp"),
        re.S,
    )
    assert body, "sayInstead's definition"
    assert "recordNotice(" in body.group(1)


def test_the_route_records_on_engine_two():
    e2 = read("src", "agent", "device_notice.cpp").split("#else   // engine 1")[0]
    assert "orchestrator::recordNotice(" in e2
    assert re.search(r"if \(queued\) record\(", e2), "toChat records what the reply queue took"


# The review's finding 8: a site whose words come from outside the device keeps its fence (a dropped flag would store
# a file name, a model's routine name or rules text as the device's own words).
FENCED_SITES = (
    (("src", "agent", "files_subsystem.cpp"), r"notice::toOwner\(text, [^;]*/\*outside=\*/true\)"),
    (("src", "agent", "prefs_subsystem.cpp"), r"notice::toOwner\([^;]*/\*outside=\*/true\)"),
    (("src", "agent", "tools_plain_skills.cpp"), r"notice::toOwner\([^;]*/\*outside=\*/true\)"),
    (("src", "main.cpp"), r"routine alert quotes[^;]*?agent::notice::toOwner\([^;]*/\*outside=\*/true\)"),
    # Lane E2-UNA2: the job engine says whose words its line holds; no answer counts as outside. A result is outside words
    # unless the device wrote it, one of them marks the whole text, and the raw findings go out with that mark. Lane E2-RPT2:
    # both ways out of that one function (d.deliver, up to its closing line) pass the screen by the mark, and the row has it.
    (
        ("src", "agent", "orchestrator_plain.cpp"),
        r"const bool outside = !g_jobs \|\| g_jobs->deliversOutside\(\);(?:(?!\n  \};).)*"
        r"screenReply\(chat, body, /\*system=\*/!outside, out\)(?:(?!\n  \};).)*"
        r"deliver\(chat, body, /\*system=\*/!outside, &queued\)(?:(?!\n  \};).)*"
        r"recordNotice\(chat, body, \"\", outside\)",
    ),
    (("lib", "harness", "include", "nimbus", "harness", "jobs.h"), r"bool outside = true;"),
    (("lib", "harness", "src", "jobs.cpp"), r"textOutside_ \|= f\.outside;"),
    (("lib", "harness", "src", "jobs.cpp"), r"deliver\(chatId, text, textOutside_\);"),
    (("src", "agent", "telegram.cpp"), r"Couldn't send \"\) \+ base[^;]*/\*outside=\*/true\)"),
    # E2-FIX610: not fenced but left out: the gate's line is kept without the service's own words (MessageGate::kept).
    (("src", "agent", "orchestrator_plain.cpp"), r"sayInstead\(chatId, gate\.line\.c_str\(\), gate\.kept\.c_str\(\)\)"),
)


def test_every_site_with_outside_words_keeps_its_fence():
    for parts, pattern in FENCED_SITES:
        assert re.search(pattern, read(*parts), re.S), (os.path.join(*parts), pattern)


def _turn_with_notes_body(src):
    start = src.index("plain::Status turnWithNotes(")
    body = src[start : src.index("\n}\n", start) + 2]
    return re.sub(r"//[^\n]*", "", body)  # comments say "returned" too


def owed_kept_on_every_return(body):
    """Every b.turn( of turnWithNotes is followed, before its return, by the one rule (ChatBinding::owedAfter) and the
    due mark; the one shortcut that skips them runs only with nothing owed."""
    calls = [m.start() for m in re.finditer(r"\bb\.turn\(", body)]
    if not calls:
        return False
    for at in calls:
        line = body[body.rfind("\n", 0, at) + 1 : body.find("\n", at)]
        if line.lstrip().startswith("if") and "return b.turn(" in line:
            if "owed.empty()" not in line:
                return False
            continue
        rest = body[at:]
        nxt = re.search(r"\breturn\b", rest)
        upto = rest[: nxt.start()] if nxt else rest
        if "owedAfter(" not in upto or "markNoticeDue(" not in upto:
            return False
    return True


# The read-only check of bc9f3656e, C: the device keeps a chat due through ChatBinding::owedAfter, the one rule the
# host tests drive (test_ntc1_r15); this pins that turnWithNotes calls it after every return of b.turn.
def test_turn_with_notes_keeps_owed_notices_due_on_every_return():
    path = os.path.join(nr.REPO, "src", "agent", "orchestrator_plain.cpp")
    with open(path, encoding="utf-8") as f:
        assert owed_kept_on_every_return(_turn_with_notes_body(f.read()))


def test_the_pin_fails_on_the_old_busy_only_re_mark():
    old = """plain::Status turnWithNotes(plain::ChatBinding& b, const String& chatId, const plain::ChatMessage& msg,
                            std::vector<plain::NoticeRow> owed, plain::TurnOutcome& out) {
  if (!s_chatNotes.size() && owed.empty()) return b.turn(msg, out);
  const plain::Status st = b.turn(withNotes, out);
  if (!st.ok() && st.err == nimbus::orch::tx::Err::Busy) {
    s_chatNotes.putBack(noteKey, withNotes.notes);
    if (!withNotes.owed.empty()) markNoticeDue(noteKey);
  }
  return st;
"""
    assert not owed_kept_on_every_return(old)
    assert not owed_kept_on_every_return(old.replace("&& owed.empty()", ""))


def test_a_binding_or_sink_send_fails_outside_the_route():
    # The check of 0aa9061d1, S2: the binding's own d_.sendPart( sent device lines nobody recorded.
    for call in ("(void)d_.sendPart(cfg_.chatId, line);", "deps->sendPart(c, t);", "sink.sendPart(c, t);"):
        assert len(rules("void f() { " + call + " }", "lib/harness/include/nimbus/harness/plain/x.h")) == 1, call
    marked = "void f() {\n  // notice-route: recorded right here once the channel took it\n  d_.sendPart(c, t);\n}\n"
    assert rules(marked, "lib/harness/include/nimbus/harness/plain/x.h") == []


def _body(src, head):
    start = src.index(head)
    return re.sub(r"//[^\n]*", "", src[start : src.index("\n}\n", start) + 2])


# The check of 0aa9061d1, S1: a status line is recorded where it went out (the binding's deliverRecorded), never from
# the turn's outcome afterwards (the outcome holds a re-check's held line the person never got).
def test_no_status_line_is_recorded_from_a_turns_outcome():
    path = os.path.join(nr.REPO, "src", "agent", "orchestrator_plain.cpp")
    with open(path, encoding="utf-8") as f:
        src = f.read()
    for head in ("void turnRows(", "void onResumed(const std::string& chat, const plain::ResumeReport& r) {"):
        body = _body(src, head)
        assert "statusText" not in body and "statusStored" not in body and "recordNotice(" not in body, head


# The check of 154762bb1: a Channel's send, the device's one-part send and the progress line reach a person too; a new
# device send through any of them fails unless its line carries a true marker. plain_engine.cpp is no longer exempt.
def test_a_channel_or_one_part_send_fails_outside_the_route():
    for call in (
        "(void)deps.channel->send(c, t);",
        "d_.channel->send(c, t);",
        "channel_.send(c, t);",
        "ch.send(c, t);",
        "sendOnePart(c, t);",
        "telegram::turnProgressLine(c, t, &left);",
    ):
        assert len(rules("void f() { " + call + " }", "src/agent/new_site.cpp")) == 1, call
    assert len(rules("void f() { deps_.channel->send(c, t); }", "lib/harness/src/plain_engine.cpp")) == 1
    assert rules("bool sendOnePart(const std::string& chat, const std::string& part) {", "src/agent/x.cpp") == []
