"""Host tests for the tg_poll stack gate (check_tg_poll_stack.py).

The analysis logic runs on synthetic disassembly and call graphs, so it is tested with
no toolchain. The last test runs the real gate on the built esp32s3-cyd image when the
image and the Xtensa toolchain are there (the battery builds it right before this
suite); elsewhere it is skipped, and the release workflow runs the gate on every image.

Run: python3 -m pytest tools/release_gate
"""

import json
import os
import re

import pytest

import check_tg_poll_stack as st

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))


def fn(addr, size, name, frame=0):
    f = st.Fn(addr, size, name)
    f.frame = frame
    return f


def config(**over):
    cfg = {
        "entry": "root",
        "task_wrapper": "none",
        "stack_bytes": 1000,
        "min_free_bytes": 200,
        "fixed_overhead": {"irq": 0},
        "unresolved_indirect_bytes": 0,
        "indirect": [],
        "paths": [],
    }
    cfg.update(over)
    return cfg


def model(funcs, cfg, root=1):
    m = st.Model(funcs, cfg, {})
    m.analyse(root)
    return m


# ---- disassembly --------------------------------------------------------------------

DIS = """
42001000 <a>:
42001000:	entry	a1, 0x60
42001003:	call8	42002000 <b>
42001006:	l32r	a8, 42000f00 <lit> (42003000 <c>)
42001009:	callx8	a8
4200100c:	l32i	a8, a2, 0
4200100f:	l32i	a8, a8, 12
42001012:	callx8	a8
42001015:	retw.n
42001017:	callx8	a9

42002000 <b>:
42002000:	entry	a1, 32
42002003:	retw.n

42003000 <c>:
42003000:	entry	a1, 0x1350
42003003:	retw.n
"""
A, B, C = 0x42001000, 0x42002000, 0x42003000


def parsed():
    funcs = {A: fn(A, 0x1A, "a"), B: fn(B, 4, "b"), C: fn(C, 4, "c")}
    st.parse_disassembly(DIS, funcs)
    return funcs


def test_frames_are_the_entry_allocation():
    funcs = parsed()
    assert funcs[A].frame == 0x60 and funcs[B].frame == 32 and funcs[C].frame == 4944


def test_direct_and_long_calls_are_edges():
    calls = [t for _s, t in parsed()[A].calls]
    assert B in calls and C in calls  # call8, and l32r+callx8 (-mlongcalls)


def test_a_vtable_load_is_an_indirect_site_with_its_slot():
    assert (0x42001012, 12) in parsed()[A].indirect


def test_dead_code_after_a_return_adds_no_call():
    # 0x42001017 sits after retw.n and no branch lands there: objdump decoding data.
    assert all(site != 0x42001017 for site, _slot in parsed()[A].indirect)


def test_a_jump_into_another_function_is_a_call():
    funcs = {0x42000010: fn(0x42000010, 8, "t"), B: fn(B, 4, "b")}
    st.parse_disassembly("42000010 <t>:\n42000010:\tj\t42002000 <b>\n", funcs, {0x42000010, B})
    assert funcs[0x42000010].calls == [(0x42000010, B)]


# ---- decode resync and landing pads ------------------------------------------------

# A landing pad right after an unconditional jump, behind 1 byte of alignment padding:
# objdump's linear decode reads the padding as the start of a 3-byte instruction and stays
# out of step until 0x42001010, inventing a call8 to b on the way (7631b6a2 had one such
# call to runTurn, a cycle that is not in the code).
PAD_DIS = """
42001000 <f>:
42001000:	entry	a1, 32
42001003:	j	42001010 <f+0x10>
42001006:	call8	42002000 <b>
42001009:	addi	a8, a8, 1
42001010:	retw.n

42002000 <b>:
42002000:	entry	a1, 2048
42002003:	retw.n

42003000 <c>:
42003000:	entry	a1, 64
42003003:	retw.n
"""
F, PAD = 0x42001000, 0x42001007
REAL = [
    (0x42001007, "l32r", "a8, 42000f00 <lit> (42003000 <x>)"),
    (0x4200100A, "callx8", "a8"),
    (0x4200100D, "j", "42001010 <x>"),
]


class FakeDecoder(st.Decoder):
    """The pad's bytes (l32r, callx8, j: three 3-byte instructions) and its real decode."""

    def __init__(self):
        mem = {0x42001007: 0x81, 0x4200100A: 0xE0, 0x4200100D: 0x06}
        super().__init__(lambda a, n: bytes(mem.get(a + i, 0) for i in range(n)), "objdump")
        self.asked = []

    def decode(self, stretches):
        self.asked += stretches
        return {e: [i for i in REAL if e <= i[0] < stop] for e, stop in stretches}


def pad_funcs():
    return {F: fn(F, 0x12, "f"), B: fn(B, 4, "b"), C: fn(C, 4, "c")}


def test_instruction_length_follows_op0():
    assert [st.insn_length(b) for b in (0x36, 0x81, 0x07, 0x1D, 0x88, 0xCD, 0x0E, 0x0F)] == [3, 3, 3, 2, 2, 2, 4, 4]


def test_a_misaligned_landing_pad_is_decoded_again_and_the_invented_call_goes():
    funcs = pad_funcs()
    st.parse_disassembly(PAD_DIS, funcs)
    assert B in [t for _s, t in funcs[F].calls]  # the linear decode alone: a call to b that is not there
    funcs = pad_funcs()
    dec = FakeDecoder()
    st.parse_disassembly(PAD_DIS, funcs, None, dec, {F: {PAD}})
    assert dec.asked == [(PAD, 0x42001010)]  # from the pad to the first shared boundary
    assert [t for _s, t in funcs[F].calls] == [C]  # the pad's real long call, nothing else


def test_objdump_decodes_a_stretch_at_its_real_address():
    try:
        objdump = st.find_tool("objdump")
    except FileNotFoundError:
        pytest.skip("no Xtensa objdump here")
    # 0x42001007: l32r a8, [0x42001000] (= 0x42003000); callx8 a8; then call8 0x42002000.
    mem = {0x42001000: bytes((0x00, 0x30, 0x00, 0x42)), 0x42001007: bytes((0x81, 0xFE, 0xFF, 0xE0, 0x08, 0x00))}
    mem[0x4200100D] = bytes((0xE5, 0x0F, 0x00))  # call8, offset field 0x3f

    def read(a, n):
        for base, data in mem.items():
            if base <= a and a + n <= base + len(data):
                return data[a - base : a - base + n]
        return None

    out = st.Decoder(read, objdump).decode([(0x42001007, 0x4200100D), (0x4200100D, 0x42001010)])
    assert out[0x42001007] == [
        (0x42001007, "l32r", "a8, 42001000 <lit> (42003000 <x>)"),
        (0x4200100A, "callx8", "a8"),
    ]
    ((addr, op, args),) = out[0x4200100D]
    assert (addr, op) == (0x4200100D, "call8")
    assert int(args.split()[0], 16) == (0x4200100D & ~3) + 4 + (0x3F << 2)  # pc-relative, at the real address


class ChainDecoder(st.Decoder):
    """Entry k's real decode is a jump to entry k+1, misaligned in the linear decode; the
    last entry holds the real long call to c. Unknown bytes read as 0 (3-byte instructions)."""

    def __init__(self, entries):
        super().__init__(lambda a, n: bytes(n), "objdump")
        self.real = {e: [(e, "j", f"{nxt:08x} <x>")] for e, nxt in zip(entries, entries[1:])}
        last = entries[-1]
        self.real[last] = [
            (last, "l32r", "a8, 42000f00 <lit> (42003000 <x>)"),
            (last + 3, "callx8", "a8"),
            (last + 6, "retw.n", ""),
        ]

    def decode(self, stretches):
        return {e: self.real.get(e, []) for e, _stop in stretches}


def chain_body(depth):
    """f: a jump to the first of `depth` chained entries; the linear decode (3-byte steps
    from f) never starts an instruction at one of them, and inside the last one's bytes it
    invents a call8 to b."""
    entries = [F + 0x30 * k + 1 for k in range(1, depth + 1)]
    end = F + 0x30 * (depth + 1)
    insns = [(F, "entry", "a1, 32"), (F + 3, "j", f"{entries[0]:08x} <x>")]
    insns += [(a, "call8" if a == entries[-1] + 2 else "nop", f"{B:08x} <b>") for a in range(F + 6, end, 3)]
    return entries, {F: insns}, {F: fn(F, end - F, "f"), B: fn(B, 4, "b"), C: fn(C, 4, "c")}


def test_resync_follows_a_chain_of_misaligned_entries_to_its_end():
    # 4e8a280d5 (lane E2-Z29): provider_verify::runOne needed 7 rounds; the gate stopped
    # after 6 and kept objdump's out-of-step `call0 MDNSResponder::~MDNSResponder`. Cut at
    # 6 rounds, this chain loses the real call to c (the stretch holding it is never decoded).
    entries, bodies, funcs = chain_body(12)
    done = st.resync(bodies, funcs, {}, ChainDecoder(entries))
    assert done == 12
    starts = {a for a, _op, _args in bodies[F]}
    assert set(entries) <= starts
    st._function_body(funcs[F], bodies[F], set(funcs))
    assert [t for _s, t in funcs[F].calls] == [C]  # the real call is found, the invented one is gone


def test_resync_that_does_not_settle_fails_the_gate():
    entries, bodies, funcs = chain_body(4)
    with pytest.raises(RuntimeError, match="did not settle"):
        st.resync(bodies, funcs, {}, ChainDecoder(entries), rounds=3)


def test_live_targets_ignore_branches_decoded_from_dead_bytes():
    insns = [(1, "j", "00000009 <x>"), (4, "beqz", "a2, 00000007 <x>"), (9, "retw.n", "")]
    assert st.live_targets(insns, {1}) == {9}


def _uleb_bytes(v):
    out = bytearray()
    while True:
        b, v = v & 0x7F, v >> 7
        out.append(b | (0x80 if v else 0))
        if not v:
            return bytes(out)


def test_eh_frame_and_lsda_give_the_landing_pads():
    import struct

    eh, lsda, func = 0x3C000000, 0x3C001000, 0x42001000
    cie = struct.pack("<IB", 0, 1) + b"zLR\0" + b"\x01\x7c\x00" + _uleb_bytes(2) + b"\x00\x1b"
    cie += b"\0" * (-(len(cie) + 4) % 4)
    fde_at = eh + 4 + len(cie)
    fde = struct.pack("<I", fde_at + 4 - eh)
    fde += struct.pack("<i", func - (fde_at + 8)) + struct.pack("<i", 0x12) + _uleb_bytes(4) + struct.pack("<I", lsda)
    frame = struct.pack("<I", len(cie)) + cie + struct.pack("<I", len(fde)) + fde + struct.pack("<I", 0)
    table = bytes((0xFF, 0xFF, 0x01)) + _uleb_bytes(8) + bytes((0, 3, 7, 0, 3, 3, 0, 0))
    mem = {eh + i: b for i, b in enumerate(frame)} | {lsda + i: b for i, b in enumerate(table)}

    def read(a, n):
        return bytes(mem[a + i] for i in range(n))

    assert list(st.eh_frames(read, eh)) == [(func, lsda)]
    assert st.landing_pads(read, func, lsda) == {func + 7}  # the second call site has no pad
    nm = f"{eh:08x} A __eh_frame\n"
    assert st.image_landing_pads(read, nm) == {func: {func + 7}}


# ---- names ----------------------------------------------------------------------------


def test_std_function_signature_keeps_template_commas():
    name = (
        "std::_Function_handler<std::__cxx11::basic_string<char, std::char_traits<char>, "
        "std::allocator<char> > (int), foo()::{lambda(int)#1}>::_M_invoke(std::_Any_data const&, int&&)"
    )
    sig = st.handler_signature(name, "_M_invoke")
    assert sig == ("std::__cxx11::basic_string<char, std::char_traits<char>, std::allocator<char> > (int)")
    assert st.lambda_parent(name) == "foo()"


def test_method_names():
    assert st.method_name("ns::Cls<a, b>::read(unsigned char*, int)") == "read"
    assert st.method_name("non-virtual thunk to X::~X()") == "~"
    assert st.split_name("agent::(anonymous namespace)::CardFs::list(std::string const&)") == (
        "agent::(anonymous namespace)::CardFs",
        "list",
    )


def test_sources_of_an_older_build_are_read_from_its_checkout(tmp_path):
    rel = os.path.join("lib", "x.cpp")
    (tmp_path / "lib").mkdir()
    (tmp_path / rel).write_text("old line one\nold line two\n")
    here = os.path.join(st.REPO, rel)  # the path the ELF's line table names
    assert st.Sources(str(tmp_path)).line(here + ":2") == "old line two"
    assert st.Sources().line(here + ":2") == ""  # no such file in this checkout


def test_code_only_drops_strings_and_comments():
    assert "delete" not in st.code_only('if (!strcmp(a, "delete")) go(); // delete x')


# ---- the model ------------------------------------------------------------------------


def test_worst_case_is_the_deepest_chain_and_the_entry_depth_adds_up():
    funcs = {1: fn(1, 4, "root", 100), 2: fn(2, 4, "x", 300), 3: fn(3, 4, "y", 50), 4: fn(4, 4, "z", 400)}
    funcs[1].calls = [(10, 2), (11, 3)]
    funcs[3].calls = [(12, 4)]
    m = model(funcs, config())
    assert m.through([1]) == (550, 1)  # root -> y -> z
    assert m.entry[4] == 150 and m.below[4] == 400
    assert [a for a, _s in m.chain_down(1)] == [1, 3, 4]


def test_an_undeclared_cycle_fails_and_a_declared_one_is_paid_per_level():
    funcs = {1: fn(1, 4, "root", 10), 2: fn(2, 4, "walk", 100)}
    funcs[1].calls = [(10, 2)]
    funcs[2].calls = [(11, 2)]
    assert any("undeclared cycle" in e for e in model(funcs, config()).errors)
    m = model(funcs, config(recursion=[{"function": "^walk$", "depth": 4, "why": "test"}]))
    assert not m.errors and m.through([1])[0] == 10 + 400


def test_an_unresolved_indirect_call_is_charged():
    funcs = {1: fn(1, 4, "root", 10)}
    funcs[1].indirect = [(10, None)]
    assert model(funcs, config(unresolved_indirect_bytes=256)).through([1])[0] == 266


def test_a_rule_resolves_an_indirect_call_and_a_terminal_stops_the_walk():
    funcs = {1: fn(1, 4, "root", 10), 2: fn(2, 4, "hook", 20), 3: fn(3, 4, "abort", 30), 4: fn(4, 4, "deep", 999)}
    funcs[1].indirect = [(10, None)]
    funcs[2].calls = [(11, 3)]
    funcs[3].calls = [(12, 4)]
    cfg = config(
        indirect=[{"in": "^root$", "targets": ["^hook$"], "why": "t"}], terminal=[{"function": "^abort$", "why": "t"}]
    )
    assert model(funcs, cfg).through([1])[0] == 60


def test_a_shared_function_is_counted_without_the_call_its_caller_rules_out():
    # The transport's exec and execJson share one core; only execJson's parses (lane E2-PHO2).
    funcs = {
        1: fn(1, 4, "root", 10),
        2: fn(2, 4, "exec", 20),
        3: fn(3, 4, "execJson", 5),
        4: fn(4, 4, "core", 100),
        5: fn(5, 4, "parse", 500),
        6: fn(6, 4, "read", 50),
    }
    funcs[1].calls = [(10, 2)]
    funcs[2].calls = [(11, 4)]
    funcs[3].calls = [(12, 4)]
    funcs[4].calls = [(13, 5), (14, 6)]
    row = {"caller": "^exec$", "callee": "^core$", "without": "^parse$", "why": "t"}
    assert model(funcs, config()).through([1])[0] == 630
    m = model(funcs, config(calls_without=[row]))
    assert m.through([1])[0] == 180 and not st.stale_rows(m)
    funcs[1].calls.append((15, 3))  # the other caller still pays for it
    assert model(funcs, config(calls_without=[row])).through([1])[0] == 10 + 5 + 600


def test_a_call_ruled_out_deeper_down_is_left_out_along_the_way():
    # The summarizer's request has no photo callback; the head's, through the same functions, has one.
    funcs = {
        i: fn(i, 4, n, b)
        for i, n, b in ((1, "root", 1), (2, "fold", 2), (3, "head", 3), (4, "send", 10), (5, "plan", 20))
    }
    funcs[6] = fn(6, 4, "photo", 1000)
    funcs[1].calls = [(10, 2), (11, 3)]
    funcs[2].calls = [(12, 4)]
    funcs[3].calls = [(13, 4)]
    funcs[4].calls = [(14, 5)]
    funcs[5].indirect = [(15, None)]
    row = {"caller": "^fold$", "callee": "^send$", "along": "^plan$", "without": "^photo$", "why": "t"}
    cfg = config(calls_without=[row], indirect=[{"in": "^plan", "targets": ["^photo$"], "why": "t"}])
    m = model(funcs, cfg)
    assert m.below[2] == 32 and m.below[3] == 1033 and not st.stale_rows(m)


def test_the_small_requests_of_a_turn_have_what_their_row_says():
    """tg_poll_stack.d/E2-BIG1.json leaves a photo's upload and a summary out under askOnce: it may set neither
    callback. The account check keeps a frame of its own, or its 800 B lie under every request of a turn."""
    harness = os.path.join(REPO, "lib", "harness", "src")
    with open(os.path.join(harness, "plain_compact.cpp"), encoding="utf-8") as f:
        body = f.read().split("Status askOnce(", 1)[1].split("\n}\n", 1)[0]
    assert "return runExchange(" in body
    assert ".photo" not in body and ".climb" not in body
    with open(os.path.join(harness, "plain_engine.cpp"), encoding="utf-8") as f:
        assert "__attribute__((noinline)) Check accountCheck() {" in f.read()


def test_a_dynamic_frame_needs_a_bound():
    funcs = {1: fn(1, 4, "root", 10), 2: fn(2, 4, "vla", 20)}
    funcs[1].calls = [(10, 2)]
    funcs[2].dynamic = True
    assert any("dynamic stack frame" in e for e in model(funcs, config()).errors)
    m = model(funcs, config(dynamic_frames=[{"function": "^vla$", "extra_bytes": 500, "why": "t"}]))
    assert m.through([1])[0] == 530


def test_a_wrong_inline_chain_without_gdb_fails_closed(monkeypatch):
    f = fn(1, 4, "caller()", 10)
    f.indirect = [(10, None)]
    inlines = {10: [("unrelated<int>::run()", "??:0")]}  # what BFD gives when .debug_aranges misleads it
    monkeypatch.setattr(st, "find_gdb", lambda: None)
    assert st.repair_inlines("x.elf", {1: f}, inlines) == -1  # analyse_elf turns this into an error
    assert inlines[10] == [("unrelated<int>::run()", "??:0")]


def test_the_verdict_holds_the_floor():
    funcs = {1: fn(1, 4, "root", 801)}
    m = model(funcs, config())
    m.elf, m.tools = "x", {"addr2line": "true"}
    v = st.verdict(m)
    assert not v["ok"] and v["rows"][0]["free"] == 199
    funcs[1].frame = 800
    m = model(funcs, config())
    m.elf, m.tools = "x", {"addr2line": "true"}
    assert st.verdict(m)["ok"]


def test_a_stale_config_row_is_reported():
    funcs = {1: fn(1, 4, "root", 10)}
    m = model(funcs, config(indirect=[{"in": "^nothing$", "targets": [], "why": "t"}]))
    m.elf, m.tools = "x", {"addr2line": "true"}
    v = st.verdict(m)
    assert any("stale indirect rule" in e for e in v["stale"]) and v["ok"]


def test_the_config_about_text_matches_the_stale_verdict():
    # verdict() treats a row this image does not use as a warning, not a failure
    # (four release images share the config; coverage/STACK-2026-11.md section 2),
    # and render() prints the stale rows in the report. The config's own about text
    # must not claim the gate fails on a stale row.
    cfg = st.load_config()
    about = cfg["about"]
    assert "fails the gate as stale" not in about
    assert "warning" in about
    funcs = {1: fn(1, 4, "root", 10)}
    m = model(funcs, config(indirect=[{"in": "^nothing$", "targets": [], "why": "t"}]))
    m.elf, m.tools = "x", {"addr2line": "true"}
    v = st.verdict(m)
    assert any("stale indirect rule" in e for e in v["stale"]) and v["ok"]
    assert "stale indirect rule" in st.render(v, "x")


# ---- config fragments (one per lane) ---------------------------------------------------


def _write(path, obj):
    with open(path, "w", encoding="utf-8") as f:
        json.dump(obj, f)


def test_fragments_add_rows_in_name_order(tmp_path):
    base = tmp_path / "stack.json"
    _write(base, {"about": "a", "indirect": [{"in": "a"}], "bases": {"x": "y"}, "stack_bytes": 1})
    frags = tmp_path / "stack.d"
    frags.mkdir()
    _write(frags / "b_lane.json", {"_why": "note", "indirect": [{"in": "c"}]})
    _write(frags / "a_lane.json", {"about": "lane a", "indirect": [{"in": "b"}], "bases": {"z": "w"}})
    (frags / "README").write_text("not a fragment")
    cfg = st.load_config(str(base))
    assert [r["in"] for r in cfg["indirect"]] == ["a", "b", "c"]
    assert cfg["bases"] == {"x": "y", "z": "w"}
    assert cfg["about"] == "a" and cfg["stack_bytes"] == 1


@pytest.mark.parametrize(
    "frag, why",
    [
        ({"stack_bytes": 2}, "can only gain rows"),
        ({"bases": {"x": "other"}}, "bases.x is already set"),
        ({"indirectt": []}, "is not a config section"),
        ({"indirect": {"in": "x"}}, "can only gain rows"),
    ],
)
def test_a_fragment_never_replaces_what_is_there(tmp_path, frag, why):
    base = tmp_path / "stack.json"
    _write(base, {"indirect": [], "bases": {"x": "y"}, "stack_bytes": 1})
    (tmp_path / "stack.d").mkdir()
    _write(tmp_path / "stack.d" / "lane.json", frag)
    with pytest.raises(ValueError, match=why):
        st.load_config(str(base))


def test_no_fragment_directory_is_the_config_alone(tmp_path):
    base = tmp_path / "stack.json"
    _write(base, {"indirect": [1]})
    assert st.load_config(str(base)) == {"indirect": [1]}


# ---- the shipped config ---------------------------------------------------------------


def test_every_config_row_says_why_and_compiles():
    cfg = st.load_config()
    assert cfg["stack_bytes"] == 24576 and cfg["min_free_bytes"] == 4096
    for section in (
        "indirect",
        "not_on_tg_poll",
        "recursion",
        "impossible_cycles",
        "impossible_calls",
        "calls_without",
        "dynamic_frames",
        "terminal",
        "hierarchies",
    ):
        for row in cfg.get(section, []):
            assert row.get("why"), f"{section} row without why: {row}"
            for key in ("in", "at", "function", "caller", "callee", "without", "along"):
                if key in row:
                    re.compile(row[key])
    assert len(cfg["paths"]) >= 12


def test_the_stack_size_in_the_config_is_the_tasks():
    src = open(os.path.join(REPO, "src", "agent", "telegram.cpp"), encoding="utf-8").read()
    m = re.search(r"POLL_STACK_BYTES\s*=\s*(\d+)", src)
    assert m and int(m.group(1)) == st.load_config()["stack_bytes"]


# ---- the built image ------------------------------------------------------------------


def _elf(env):
    return os.path.join(REPO, ".pio", "build", env, "firmware.elf")


def _toolchain():
    try:
        st.find_tool("objdump")
        return os.path.exists(st.find_rom_elf(st.load_config()))
    except FileNotFoundError:
        return False


@pytest.mark.parametrize("env", ["esp32s3-cyd", "esp32s3"])
def test_the_built_image_keeps_the_floor_on_every_tg_poll_path(env):
    if not (os.path.exists(_elf(env)) and _toolchain()):
        pytest.skip(f"no {env} image or Xtensa toolchain here (the battery and release.yml run it)")
    assert st.check(_elf(env), st.load_config(), quiet=True), f"tg_poll leaves under 4096 B on some {env} path"


def test_report_shape_is_json_safe():
    json.dumps(config())


# ---- the engine-2 target (lane E2-GATE) ---------------------------------------------------


def _verdict(frame, target):
    funcs = {1: fn(1, 4, "root", 100), 2: fn(2, 4, "deep_parse", frame - 100)}
    funcs[1].calls = [(10, 2)]
    m = model(funcs, config(target_free_bytes=target))
    m.elf, m.tools = "x", {"addr2line": "true"}
    return st.verdict(m)


def test_a_path_under_the_target_warns_and_prints_the_deepest_chain():
    v = _verdict(500, 600)  # 1000 B stack: 500 free, floor 200, target 600
    assert v["ok"] and v["rows"][0]["warn"]
    lines = st.verdict_lines(v)
    assert lines[0].startswith("WARN tg_poll worst case (any path): 500 B used, 500 B free (floor 200 B, target 600 B)")
    assert any(ln.startswith("deepest chain (worst case (any path), 500 B free)") for ln in lines)
    assert any("deep_parse" in ln for ln in lines if ln.startswith("  "))
    assert "largest frames on it: deep_parse 400 B" in lines[-1]
    assert "UNDER TARGET" in st.render(v, "x")


def test_counter_at_the_target_there_is_no_warning_and_no_chain():
    v = _verdict(400, 600)  # exactly 600 free
    assert v["ok"] and not v["rows"][0]["warn"]
    assert st.verdict_lines(v) == [
        "PASS tg_poll worst case (any path): 400 B used, 600 B free (floor 200 B, target 600 B)"
    ]


def test_counter_under_the_floor_fails_and_prints_the_chain_too():
    v = _verdict(801, 600)
    assert not v["ok"] and not v["rows"][0]["warn"]
    lines = st.verdict_lines(v)
    assert lines[0].startswith("FAIL tg_poll worst case (any path)") and any("deep_parse" in ln for ln in lines)


def test_no_target_no_warning():
    v = _verdict(700, None)
    assert v["ok"] and not v["rows"][0]["warn"]
    assert st.verdict_lines(v)[0].endswith("(floor 200 B)")


def test_the_engine2_target_is_6000_and_engine1_has_none():
    cfg = st.load_config()
    assert st.for_engine(cfg, 2)["target_free_bytes"] == 6000
    assert st.for_engine(cfg, 1)["target_free_bytes"] is None


def test_an_indirect_row_may_name_its_engine():
    cfg = {"indirect": [{"in": "a"}, {"in": "b", "engine": 2}]}
    assert [r["in"] for r in st.for_engine(cfg, 1)["indirect"]] == ["a"]
    assert [r["in"] for r in st.for_engine(cfg, 2)["indirect"]] == ["a", "b"]


# ---- a named chain on another task --------------------------------------------------


def chain_of(limit, funcs):
    row = {"name": "a chain", "links": ["^press$", "^walk$", "^request$"], "max_bytes": limit}
    return st.chain_lines({f.addr: f for f in funcs}, [row])


def three(between=None):
    press, walk, request = fn(1, 9, "press", 100), fn(2, 9, "walk", 40), fn(3, 9, "request", 60)
    press.calls = [(10, 2)]
    walk.indirect = [(20, None)]  # through a std::function: only the call itself can be seen
    if between:
        press.calls = [(10, 4)]
        between.calls = [(40, 2)]
    return [press, walk, request] + ([between] if between else [])


def test_a_chain_is_held_to_its_limit():
    assert chain_of(200, three()) == (["PASS a chain: 200 B (limit 200 B): 100 + 40 + 60"], True)
    lines, ok = chain_of(199, three())
    assert not ok and lines[0].startswith("FAIL a chain: 200 B (limit 199 B)")


HOLD = next(r for r in st.load_config()["chains"] if r["name"].startswith("hold to talk"))


def hold_line(elf, total):
    """The shipped row's two limits, on a chain of `total` bytes in the image `elf`."""
    row = dict(HOLD, links=["^press$", "^walk$", "^request$"])
    funcs = three()
    funcs[2].frame = total - 140
    return st.chain_lines({f.addr: f for f in funcs}, [row], st.is_test_image(elf))


def built(env):
    return os.path.join(st.REPO, ".pio", "build", env, "firmware.elf")


@pytest.mark.parametrize("env", ["esp32s3", "esp32s3-cyd", "esp32s3-cyd-e2", "notifierdbg"])
def test_hold_to_talk_in_a_product_image_is_held_to_1824(env):
    assert hold_line(built(env), 1824)[1]
    lines, ok = hold_line(built(env), 1825)
    assert not ok and "1825 B (limit 1824 B)" in lines[0]


@pytest.mark.parametrize("env", ["test", "test-cyd", "test-e2", "test-cyd-e2"])
def test_hold_to_talk_in_a_test_image_is_held_to_1872(env):
    lines, ok = hold_line(built(env), 1872)
    assert ok and "1872 B (limit 1872 B)" in lines[0]
    lines, ok = hold_line(built(env), 1873)
    assert not ok and "1873 B (limit 1872 B)" in lines[0]


@pytest.mark.parametrize(
    "elf",
    [
        built("test-nobody"),  # no env of that name
        built("testuart"),  # a known env, no "test-"
        os.path.join(st.REPO, "images", "test-cyd-e2", "firmware.elf"),  # not where it was built
        "firmware.elf",
        "/firmware.elf",
    ],
)
def test_hold_to_talk_in_an_unknown_image_is_held_to_1824(elf):
    lines, ok = hold_line(elf, 1825)
    assert not ok and "(limit 1824 B)" in lines[0]


def test_a_row_without_a_limit_for_test_images_has_one_for_all():
    funcs = {f.addr: f for f in three()}
    row = {"name": "a chain", "links": ["^press$", "^walk$", "^request$"], "max_bytes": 199}
    assert not st.chain_lines(funcs, [row], True)[1]


def test_the_media_download_is_found_also_inside_its_caller():
    row = next(r for r in st.load_config()["paths"] if r["name"] == "engine 2: media download")
    caller = (
        "void nimbus::net::TgReceiver::answerBucket<agent::telegram::(anonymous namespace)::TgIo>"
        "(agent::telegram::(anonymous namespace)::TgIo&, unsigned int, nimbus::net::TgCycle&)"
    )
    for name in ("agent::telegram::(anonymous namespace)::processMedia(unsigned int)", caller):
        assert any(re.search(p, name) for p in row["through"]), name
    assert not any(
        re.search(p, "agent::telegram::(anonymous namespace)::toldMedia(unsigned int)") for p in row["through"]
    )


def test_a_function_put_into_a_chain_does_not_stay_unseen():
    lines, ok = chain_of(5000, three(between=fn(4, 9, "new", 700)))
    assert not ok and "^walk$ is not called by ^press$" in lines[0]


def test_a_chain_whose_function_is_gone_fails():
    lines, ok = chain_of(5000, three()[:2])
    assert not ok and "no ^request$" in lines[0]


def test_the_shipped_chains_are_of_engine_2():
    cfg = st.load_config()
    assert [r["name"] for r in st.for_engine(cfg, 2)["chains"]] and not st.for_engine(cfg, 1)["chains"]
