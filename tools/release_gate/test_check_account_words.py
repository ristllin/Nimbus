"""Host tests for the account-words scan (check_account_words.py, lane E2-SML2).

Run: python3 -m pytest tools/release_gate
"""

import os

import check_account_words as aw


def makers(src, path="src/agent/new_tool.cpp"):
    return [(f.line, f.rule) for f in aw.scan_makers(path, src)]


def fails(src, path="src/agent/new_tool.cpp"):
    return [f.line for f in aw.scan_fails(path, src)]


def test_the_tree_is_clean_and_the_table_names_lines_that_exist():
    assert aw.scan() == []
    assert aw.stale() == []


# The shape of the faults of 21 Dec: a gate's words put into a tool's answer with no mark.
def test_every_maker_of_the_words_fails_without_a_mark():
    for made in (
        'return ToolResult::fail("no picture: " + gate::words("openai", gv));',
        "err = orch::parkWords(p.c_str(), v);",
        "out.text = closedWords(p, v);",
        "why = nimbus::orch::kSpendFrozenError;",
        "label += embedFailWords(t.kind, t.detail);",
        "return ToolResult::fail(embedFailReasonFor(k, d));",
        "l.detail = notReadWords(r);",
        "note(env_ref().error);",
        "say(orch::refusalNotice(p, k, c, s, w));",
    ):
        assert len(makers("void f() {\n  " + made + "\n}")) == 1, made


def test_a_marked_or_logged_use_passes_also_over_lines():
    for good in (
        'return ToolResult::failAccount("no picture: " + gate::words("openai", gv));',
        'return ToolResult::failAccount(std::string("skipped: ") +\n                               nimbus::orch::kSpendFrozenError);',
        "noteSpawnRefused(chat, name, task, accountWhy(chat, orch::parkWords(p, v)));",
        'alogf("refused - %s", orch::parkWords(p, v).c_str());',
        'hlog::logf("deferred - %s",\n               orch::kSpendFrozenError);',
        "why = orch::kSpendFrozenError;   // account-words: the owner's page only",
    ):
        assert makers("void f() {\n  " + good + "\n}") == [], good


def test_a_mark_in_the_statement_before_does_not_cover_the_next():
    src = 'void f() {\n  a = ToolResult::failAccount(x);\n  b = gate::words("openai", gv);\n}'
    assert [n for n, _ in makers(src)] == [3]


def test_a_marker_needs_its_reason():
    assert makers("void f() {\n  why = kSpendFrozenError;   // account-words:\n}")[0][1].endswith("no reason")


def test_a_declaration_is_no_use():
    for decl in (
        "std::string parkWords(const char* provider, const ParkVerdict& v);",
        "String words() {}",
        "std::string embedFailWords(EmbedFail kind, const std::string& detail) {",
    ):
        assert makers(decl) == [], decl


# A tool of a new file that hands a service's answer on is seen, whatever its variable is called.
def test_a_built_tool_error_in_a_new_file_fails():
    for bad in (
        "return ToolResult::fail(err);",
        'return ToolResult::fail("search failed: " + r.err);',
        "return nimbus::orch::ToolResult::fail(answer.body);",
        "return ToolResult::fail(std::to_string(status));",
    ):
        assert fails("void f() {\n  " + bad + "\n}") == [2], bad
    for good in (
        'return ToolResult::fail("no memory card");',
        "return ToolResult::fail(tr::kSendArgs);",
        'return ToolResult::fail(std::string("") + tr::kNot + tr::kWhy);',
        "return ToolResult::failAccount(err);",
        "return ToolResult::fail(err);   // account-words: the card's own error",
    ):
        assert fails("void f() {\n  " + good + "\n}") == [], good


def test_one_more_in_a_file_that_was_looked_at_fails_and_one_less_asks_for_the_table():
    path, (count, _) = "src/agent/pdf_tool.cpp", aw.LOCAL_FAILS["src/agent/pdf_tool.cpp"]
    one = "  return ToolResult::fail(err);\n"
    assert fails("void f() {\n" + one * count + "}", path) == []
    assert fails("void f() {\n" + one * (count + 1) + "}", path) == [count + 2]
    assert fails("void f() {\n" + one * (count - 1) + "}", path) == [1]


def test_engine_1_branches_are_skipped():
    src = "#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2\nint a;\n#else\nreturn ToolResult::fail(kSpendFrozenError + err);\n#endif\n"
    assert makers(src) == [] and fails(src) == []


# The real sources with one mark taken off: each of the four places the words enter a chat.
def test_the_marks_of_today_are_each_needed():
    for path, marked, bare in (
        (
            "lib/harness/src/websearch.cpp",
            'failAccount(std::string("web search skipped: ")',
            'fail(std::string("web search skipped: ")',
        ),
        (
            "lib/harness/src/websearch.cpp",
            'failAccount("web search failed: " + r.err)',
            'fail("web search failed: " + r.err)',
        ),
        ("lib/core/src/orch_models_tool.cpp", "failAccount(q.provider", "fail(q.provider"),
        ("src/agent/tools_plain_send.h", "failAccount(failed + v.why", "fail(failed + v.why"),
        ("lib/harness/src/jobs.cpp", "accountWhy(rec.chatId, env_ref().error[0]", "std::string(env_ref().error[0]"),
        ("src/agent/adapters/image_vision.cpp", "notReadWords(r, orchestrator::otherChat(chat))", "notReadWords(r)"),
        ("src/agent/telegram.cpp", "notReadWords(r, agent::orchestrator::otherChat(m.chatId))", "notReadWords(r)"),
    ):
        with open(os.path.join(aw.REPO, path), encoding="utf-8") as f:
            src = f.read()
        assert src.count(marked) == 1, (path, marked)
        broken = src.replace(marked, bare)
        assert makers(broken, path) or fails(broken, path), (path, marked)
