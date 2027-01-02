"""Host tests for the model-text catalog generator (gen_model_text_catalog.py).

Run: python3 -m pytest tools/release_gate

The lexer reads C and C++ string literals the way the compiler joins them; the
catalog keeps every model-facing literal and drops log lines; the golden on disk is
what the sources produce now.
"""

import os

import pytest

import gen_model_text_catalog as cat

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))


def lits(src):
    return [lit.text for lit in cat.extract_literals(src)]


def test_adjacent_literals_join_across_lines_comments_and_macro_continuations():
    src = '#define D \\\n  "one " \\\n  "two"\nconst char* x = "a " /* c */ "b " // tail\n  "c";\n'
    assert lits(src) == ["one two", "a b c"]


def test_raw_strings_escapes_and_utf8_bytes():
    src = 'auto a = R"x(raw "quoted" \\n)x"; auto b = "tab\\there\\n"; auto c = "\\xe2\\x80\\x94 dash"; auto d = u8"caf\\u00e9";'
    assert lits(src) == ['raw "quoted" \\n', "tab\there\n", chr(0x2014) + " dash", "café"]


def test_char_literals_comments_and_includes_are_not_strings():
    src = '#include "nimbus/x.h"\nchar q = \'"\'; // "not a string"\n/* "nor this" */ auto s = "real one";\n'
    assert lits(src) == ["real one"]


def test_log_calls_are_marked_and_nested_calls_are_seen():
    src = (
        'void f() { hlog::logf("a log %d", 1); Serial.printf("serial %s", x); alogf("dev %d", 2);\n'
        'return ToolResult::fail(std::string("not saved: ") + why); }'
    )
    out = cat.extract_literals(src)
    assert [lit.logged for lit in out] == [True, True, True, False]
    assert out[-1].calls[-2:] == ("fail", "string")


def test_a_leveled_device_log_call_is_a_log_call():
    # Lane E2-M1: agent::alogLevelf (src/sys/agent_log.h) is alogf with a level; its prose is a log line, never text a
    # model reads (src/sys/task_reaper.cpp's "tasks: %s ended, deleted by the loop").
    src = 'void f() { agent::alogLevelf(nimbus::errlog::Level::Info, "tasks: %s ended, deleted by the loop", n); }\n'
    assert [lit.logged for lit in cat.extract_literals(src)] == [True]
    assert cat.model_literals("src/sys/x.cpp", src) == []


def test_registration_arguments_and_named_descriptions():
    src = (
        'void r(Reg& reg) {\n reg.add("files.read", std::string("Read a file by name ") + x,\n'
        '  [](Args a) { return ToolResult::ok("read it all"); }, R"({"type":"object"})");\n'
        ' addOwnerOnly(reg, "files.append", "Add rows to the end", h);\n}\n'
        'constexpr char kAppendDesc[] = "described here";\n'
    )
    out = {lit.text: lit for lit in cat.extract_literals(src)}
    assert out["Read a file by name "].in_add
    assert not out["read it all"].in_add
    assert out['{"type":"object"}'].in_add
    assert out["Add rows to the end"].in_add
    assert "kAppendDesc" in out["described here"].names


def test_namespaces_are_recorded():
    src = 'namespace a { namespace core { constexpr char k[] = "hi there"; } }\nconst char* z = "out side";'
    out = cat.extract_literals(src)
    assert out[0].namespaces == ("a", "core")
    assert out[1].namespaces == ()


@pytest.mark.parametrize(
    "text, prose",
    [
        ("no open items", True),
        ("files.read", False),
        ("%s: %d", False),
        ("/mem/tx", False),
        (" B", False),
        ("a b", False),
        ("ok go", True),
        ("Never\nretry", True),
        ("Never\u00a0retry", True),
        ("%s\n", False),
    ],
)
def test_prose(text, prose):
    assert cat.is_prose(text) is prose


def test_each_literal_is_classed_by_what_it_is_part_of():
    src = (
        'void reg(R& r) { r.add("x.y", "Describe the tool here", [](A a) {\n'
        '  hlog::logf("x.y called %d", 1);\n  return ToolResult::fail(describe("the file is missing")); }); }\n'
        'const char* page = "a page for the owner";\n'
        'constexpr char kListDesc[] = "List the things";\n'
    )
    out = cat._e1_file_entries("device_notes", "f.cpp", src)
    assert [(e.cls, e.text) for e in out] == [
        ("tool_descriptions", "Describe the tool here"),
        ("tool_results", "the file is missing"),
        ("device_notes", "a page for the owner"),
        ("tool_descriptions", "List the things"),
    ]


def test_digit_separators_and_prefixed_chars_do_not_hide_literals():
    src = "int n = 1'000; f(\"you must retry now\"); int m = 0xFF'FF; char c = L'\"'; auto s = \"after it\";"
    assert lits(src) == ["you must retry now", "after it"]


def test_a_backslash_newline_inside_a_literal_is_dropped():
    assert lits('auto s = "abc\\\ndef";') == ["abcdef"]


def test_an_unterminated_literal_fails_with_the_marker():
    with pytest.raises(cat.CatalogError):
        cat.model_literals("x.cpp", 'auto s = "never closed;')


def test_render_parse_round_trip():
    entries = cat.build_e1(REPO)
    text = cat.render("e1", entries)
    back = cat.parse(text)
    assert back["entries"] == sorted(entries, key=lambda e: (cat.E1_CLASSES.index(e.cls), e.path))
    assert back["classes"]["skills"]["ceiling"] == cat.E1_CEILINGS["skills"]
    assert cat.render("e1", back["entries"]) == text


def test_class_identity_ignores_the_file_a_text_sits_in():
    a = [cat.Entry("system", "a.cpp", "one text"), cat.Entry("system", "b.cpp", "two text")]
    b = [cat.Entry("system", "c.cpp", "two text"), cat.Entry("system", "a.cpp", "one text")]
    assert cat.class_stats("e1", a)["system"] == cat.class_stats("e1", b)["system"]


def test_every_listed_e1_source_exists_and_is_listed_once():
    rows = [p for _, p in cat.e1_sources()]
    assert len(rows) == len(set(rows))
    missing = [p for p in rows if not os.path.isfile(os.path.join(REPO, p))]
    assert missing == [], "an engine-1 source moved: update E1_SOURCES (" + ", ".join(missing) + ")"


def test_every_tool_file_is_catalogued():
    assert cat.uncatalogued_tool_files(REPO) == []


def test_every_e1_class_has_text_and_a_ceiling():
    # Bytes against ceilings (raised by spec entries) are the gate's check: test_no_prompt_patch.
    stats = cat.class_stats("e1", cat.build_e1(REPO))
    for cls in cat.E1_CLASSES:
        assert stats[cls]["bytes"] > 0
        assert cat.E1_CEILINGS[cls] > 0


def test_e2_ceilings_are_the_prd_figures():
    assert cat.E2_CEILINGS == {
        # ruling 144 (E2-Z59): 3,104 B; rulings 500 and 501 (E2-ALB1, 22 Dec 2026): moved by exactly the device group's
        # words, every kind of setting named for the owner and a hosted instance's own line (PC-0702); E2-ABL1: by exactly the 76 B of PC-0775
        # E2-HAB1 (order of v6.6.0, a hosted Nimbus alone): by exactly the 490 B of PC-0890 and the 111 B of PC-0895
        # E2-DAY1 (order of v6.6.0, a hosted Nimbus alone): by exactly the 167 B of PC-0930 and the 41 B of PC-0931
        # rulings 742 and 744 (the join of v6.6.0): measured, rounded up to the next 64 B
        "core": 4288,
        # rulings 132 item 1 and 139 item 4; E2-Z63 closing round (PC-0568); E2-ALB1: by exactly the 37 B that name a
        # message sent here from another conversation (PC-0701); E2-BIG1: by exactly the 91 B of PC-0740
        # and the 40 B of PC-0742; E2-RPT2: by exactly the 36 B of PC-0752; E2-CUM1: by exactly the 55 B of PC-0826
        # E2-ASK2 (design E2-ASK1 section 9): by exactly the 327 B of PC-0880
        # ruling 742 (the join of v6.6.0): measured, rounded up to the next 64 B
        "device_notes": 3264,
        # 512 B; rulings 500 and 501 (E2-ALB1): by exactly the label before each picture (7 B) and the line of a refused
        # picture, why and what the person can do (340 B, PC-0700); E2-RPT2: by exactly the 6 B of PC-0753, and E2-SML5: by
        # exactly the 97 B of PC-0760; E2-IN1 (27 Dec 2026): by exactly PC-0806, what a chat message that is no plain text brings,
        # PC-0807, a document's own name, and the 7 B of PC-0808, who reads a PDF; the 62 B of PC-0820, a photo nobody read
        # E2-SAY1: by exactly the 18 B of PC-0804; E2-HAB1 (order of v6.6.0): by exactly the 46 B of PC-0891
        # ruling 742 (the join of v6.6.0): measured, rounded up to the next 64 B
        "stubs": 1856,
        # rulings 111 item 2, 117, 124, 131 (10,240 B), 138 (photo lines), 142 (E2-Z59), 153 and 158 (E2-C2), 195
        # (E2-P1); the ruling of 21 Dec 2026 (E2-SET1): moved by exactly device_control's settings words (PC-0690)
        # E2-BRF1: to exactly the size with a sub-agent's brief words (PC-0714)
        # E2-MCT1: by exactly the lines of a connector call the provider ran (PC-0721); E2-SML4: PC-0730 to PC-0733
        # E2-ABL1: by exactly the 855 B of PC-0776, and PC-0792; rulings 699 and 701 (E2-HST1): by exactly the 354 B of PC-0782
        # and the 107 B of PC-0784; E2-SUB1: by exactly the 1,473 B of PC-0793 and PC-0794, and the 99 B of PC-0797 and
        # PC-0798 (ruling 704); E2-CUM1: by exactly the 182 B of PC-0825
        # E2-SAY1 (rulings 693, 695, 705, 708, 712): by exactly the 1,237 B of PC-0800 to PC-0802 and PC-0810 to PC-0813
        # E2-IN1 (ruling 719): by exactly the 17 B of PC-0850; E2-FIX651 (round 3 point f): by exactly the 30 B of PC-0860
        # E2-HAB1 (order of v6.6.0, a hosted Nimbus alone): by exactly the 2,932 B of PC-0892 and the 1,281 B of PC-0896
        # E2-SIGN1: PC-0920
        # ruling 742 (the join of v6.6.0): measured, rounded up to the next 64 B
        "tool_results": 23872,
        # Ruling 33: the qualified probe prompt (1,296 B) byte for byte (RB-G1). E2-VOX651 (ruling 738): by exactly the 640 B of
        # PC-0862.
        "probe": 2176,
        "summarizer": 1024,
        # rulings 131, 153 (E2-C2); E2-HAB1 (order of v6.6.0): PC-0893 and PC-0897; E2-KNOW1: PC-0902; ruling 742 as above
        "tool_descriptions": 14720,
    }


def test_the_tool_results_ceiling_stays_inside_ruling_138():
    # Ruling 111 let the class rise by 512 B over 6,144 B (schedule), ruling 117 by 512 B more (search and
    # view); ruling 124 sets it to 9,216 B for the parity tools' result lines, ruling 131 to 10,240 B, ruling 138 to
    # 10,752 B (E2-Z35's photo lines), ruling 142 to 10,880 B (E2-Z59's evicted-item line), ruling 153 to 11,520 B, ruling 158 to 12,032 B
    # (E2-C2's connector tools), ruling 195 to 12,288 B (E2-C8, E2-B4 and E2-P1's lines), the ruling of 21 Dec 2026 to
    # 12,916 B (E2-SET1: device_control's settings words, PC-0690), E2-BRF1 to 13,340 B (23 Dec 2026, the words over the
    # chat lines in a sub-agent's brief, PC-0714), E2-MCT1 to 13,675 B (23 Dec 2026, a connector call the provider ran,
    # PC-0721), E2-SML4 to 13,782 B (24 Dec 2026, PC-0730 to PC-0733), E2-RPT2 to 13,845 B
    # (24 Dec 2026, PC-0750), E2-FBK1 to 13,953 B (24 Dec 2026, PC-0774), E2-ABL1 to 14,808 B (27 Dec 2026, the order of
    # step 0b in design v6.5.0: search, pictures and hosted voice, PC-0776) and to 14,950 B (the same day, the order of
    # the review's step 4, PC-0792), ruling 699 to 15,304 B (E2-HST1, why a hosted reply could not be spoken, PC-0782),
    # ruling 701 to 15,411 B (E2-HST1, PC-0784), E2-SUB1 to 16,884 B (the same day, the owner's order that helpers get
    # files, PC-0793 and PC-0794) and to 16,983 B (the same day, the review of v6.5.0, ruling 704, PC-0797 and PC-0798),
    # E2-CUM1 to 17,165 B (28 Dec 2026, the order on the Cumulo sweep, PC-0825).
    # Rulings 693, 695, 705, 708 and 712 by 1,237 B more, to 18,402 B (E2-SAY1, PC-0800 to PC-0802, PC-0810 to PC-0813).
    # Ruling 719 by 17 B more, to 18,419 B (E2-IN1, PC-0850); round 3 of E2-FIX651, point f of the coordinator's order, by
    # 30 B more, to 18,449 B (PC-0860). E2-HAB1 to 22,662 B (1 Jan 2027, the order of v6.6.0 that a hosted Nimbus makes and
    # reads files with a Cumulo key: 2,932 B of PC-0892 and 1,281 B of PC-0896, said there alone). Lane E2-SIGN1's order, item 1
    # (a Virtual Nimbus calls tool servers itself): 887 B of PC-0920. E2-KNOW1: 350 B of PC-0901. Ruling 742 (1 Jan 2027, the join of v6.6.0): what
    # the joined text measures, 23,810 B, rounded up to the next 64 B. No more without a ruling.
    assert 6144 <= cat.E2_CEILINGS["tool_results"] <= 23872


def test_no_line_about_a_seen_photo_reads_as_not_attached_to_this_request():
    # E2-Z35 (ruling 138 item 1): a photo that went out in its turn reads as seen; the never-sent wording
    # ("not attached to this request") and every state of a view result stay apart from the seen words.
    with open(os.path.join(REPO, "test/golden/model_text_catalog.txt"), encoding="utf-8") as f:
        texts = [line.rstrip("\n").split("\t")[4] for line in f if not line.startswith("#")]
    seen = [t for t in texts if "seen in its turn" in t]
    assert seen, "the seen line is catalogued"
    for t in seen:
        assert "not attached to this request" not in t
    states = [
        t for t in texts if "attached at an earlier step" in t or "attached above" in t or "this request has room" in t
    ]
    assert len(states) == 3
    for t in states:
        assert "not attached to this request" not in t and "error" not in t


def test_the_goldens_are_fresh(capsys):
    assert cat.main(["--root", REPO]) == 0
    assert capsys.readouterr().out.strip().splitlines()[-1] == "MODEL TEXT CATALOG GREEN"
