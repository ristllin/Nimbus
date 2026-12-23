"""Host tests for the account-words scan (check_account_words.py, lane E2-SML2).

Run: python3 -m pytest tools/release_gate
"""

import os
import re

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


# The fault of 23 Dec (lane E2-EVP1, Y1): an error's words in the note of a result, which a member's chat read.
def test_an_adapter_puts_no_error_words_into_a_result():
    def found(src, path="lib/harness/src/providers/anthropic.cpp"):
        return [f.line for f in aw.scan_results(path, "void f() {\n  " + src + "\n}")]

    for bad in (
        'r.tail.append("\\n[note: ").append(logSafe(r.error, 200)).append("]");',
        'run.tail += "\\n[note: " + r.error + "]";',
        'tailNote = std::string("x") +\n      env.error;',
        'w.appendTail(std::string(doc["error"]["message"] | ""));',
        "strncpy(env.reply, r->error.c_str(), sizeof(env.reply) - 1);",
        "r.tail += antErrExcerpt(doc);",
    ):
        assert found(bad), bad
    for good in (
        'r.tail += "\\n[note: its provider had an error during this run]";',
        "strncpy(env.error, r.error.c_str(), sizeof(env.error) - 1);",
        'hlog::logf("anthropic: %s", logSafe(kind + (": " + r.error), 200).c_str());',
        "r.tail += r.error;   // account-words: the owner's own page",
    ):
        assert found(good) == [], good
    assert found("r.tail += r.error;", "lib/harness/src/jobs.cpp") == []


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


def source(path):
    with open(os.path.join(aw.REPO, path), encoding="utf-8") as f:
        return f.read()


def found(path, src):
    return [*aw.scan_makers(path, src), *aw.scan_fails(path, src), *aw.scan_marks(path, src)]


# Every mark of today, one at a time, wherever it stands: the file with that one gone fails.
def test_every_single_mark_of_today_is_needed():
    tried = 0
    for path, kinds in aw.MARKS.items():
        src = source(path)
        assert not found(path, src), path
        for kind in kinds:
            for m in re.finditer(aw.MARK_RX.get(kind, r"\b" + kind + r"\b"), src):
                gone = src[: m.start()] + "x" * (m.end() - m.start()) + src[m.end() :]
                if aw.marks_in(path, gone) == aw.marks_in(path, src):
                    continue  # in a comment, or the earlier engine's branch
                assert found(path, gone), (path, kind, m.start())
                tried += 1
    assert tried == sum(n for kinds in aw.MARKS.values() for n in kinds.values())


# The review of 22 Dec: eleven marks came off unseen. Each as somebody would write it.
def test_a_mark_changed_to_a_plain_answer_is_seen():
    for path, marked, plain in (
        (
            "src/agent/tools_plain.cpp",
            "ToolResult::failAccount(agent::plain::texts::tool_results::kWebSearchNoKey)",
            "ToolResult::fail(agent::plain::texts::tool_results::kWebSearchNoKey)",
        ),
        (
            "src/agent/tools_plain.cpp",
            "tool_results::kWebSearchNoKey, orch::kToolCodeAccount);",
            "tool_results::kWebSearchNoKey);",
        ),
        (
            "src/agent/files_subsystem.cpp",
            'failAccount("no image provider - set an OpenAI key")',
            'fail("no image provider - set an OpenAI key")',
        ),
        (
            "src/agent/files_subsystem.cpp",
            "account ? nimbus::orch::ToolResult::failAccount(why) : nimbus::orch::ToolResult::fail(why)",
            "nimbus::orch::ToolResult::fail(why)",
        ),
        ("src/agent/adapters/image_gen.cpp", 'if (key.length() == 0) { account = true; ', "if (key.length() == 0) { "),
        (
            "lib/harness/src/websearch.cpp",
            'failAccount("web search skipped: Tavily monthly call budget reached")',
            'fail("web search skipped: Tavily monthly call budget reached")',
        ),
        (
            "lib/harness/src/websearch.cpp",
            'failAccount(std::string("web search skipped: ")',
            'fail(std::string("web search skipped: ")',
        ),
        ("lib/harness/src/websearch.cpp", ": ToolResult::failAccount(why);", ": ToolResult::fail(why);"),
        (
            "src/agent/memory_subsystem.cpp",
            "ToolResult::okAccount(agent::health::reportJson(env), agent::health::reportJson(env, /*providers=*/false))",
            "ToolResult::ok(agent::health::reportJson(env))",
        ),
        (
            "lib/core/src/orch_memory_tools.cpp",
            'ToolResult::okAccount(answer(reasonWords), answer("unavailable"))',
            "ToolResult::ok(answer(reasonWords))",
        ),
        ("lib/core/src/orch_models_tool.cpp", "failAccount(q.provider", "fail(q.provider"),
        (
            "lib/harness/src/jobs.cpp",
            '"no provider with a key can run it")',
            '"no provider with a key can run it", Refusal::Anyone)',
        ),
        ("lib/harness/src/jobs.cpp", "p.task, closedWhy);", "p.task, closedWhy, Refusal::Anyone);"),
        ("lib/harness/src/jobs.cpp", "p.task, refusal);", "p.task, refusal, Refusal::Anyone);"),
        ("lib/harness/src/jobs.cpp", "kind == Refusal::Account ? accountWhy(chatId, why, other) : why", "why"),
        ("lib/harness/src/jobs.cpp", "ownersChat(rec.chatId) ? why : kUnknownError", "why"),
        ("src/agent/adapters/audio_tts.cpp", ", gv), /*account=*/true);", ", gv));"),
        (
            "lib/harness/src/jobs.cpp",
            'ledgerMoved(p, why + "; runs on " + alt)',
            'ledgerSwapped(p, why + "; runs on " + alt)',
        ),
        (
            "src/agent/tools_plain_send.h",
            "return ToolResult::failAccount(failed + v.why + parts, failed.substr(0, failed.size() - 2) + parts);",
            "return ToolResult::fail(failed + v.why + parts);",
        ),
        (
            "src/agent/adapters/image_vision.cpp",
            "notReadWords(r, orchestrator::otherChat(chat))",
            "notReadWords(r)",
        ),
        ("src/agent/telegram.cpp", "notReadWords(r, agent::orchestrator::otherChat(m.chatId))", "notReadWords(r)"),
    ):
        src = source(path)
        assert src.count(marked) == 1, (path, marked)
        assert found(path, src.replace(marked, plain)), (path, marked)


def test_a_new_mark_is_entered_and_a_new_file_with_one_too():
    path = "src/agent/tools_plain.cpp"
    more = source(path) + "\nauto f() { return ToolResult::failAccount(why); }\n"
    assert [f.rule.split(":")[1] for f in aw.scan_marks(path, more)] == [" 2 where MARKS has 1"]
    new = aw.scan_marks("src/agent/new_tool.cpp", "return ToolResult::failAccount(why);")
    assert [f.rule.split(":")[1] for f in new] == [" 1 where MARKS has 0"]
    assert not list(aw.scan_marks("src/agent/new_tool.cpp", "const uint32_t account = fnv1a(h);"))
