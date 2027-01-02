#!/usr/bin/env python3
"""Offline tests of the move tool's own parts. The proof itself is vn_move.py, and the proof of that is broken.py: both
need the daemons.

Run: python3 tools/vn_move/test_vn_move.py
"""

import base64
import json
import re
import subprocess
import sys
import tempfile
import threading
import unittest
from datetime import datetime, timedelta, timezone
import urllib.error
import urllib.request
from pathlib import Path
from types import SimpleNamespace

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import answers  # noqa: E402
import cases  # noqa: E402
import daemons  # noqa: E402
import faults  # noqa: E402
import holds  # noqa: E402
import provider  # noqa: E402
import talk  # noqa: E402
import vn_move  # noqa: E402
import wires  # noqa: E402


def at(version: str, path: str) -> str:
    r = subprocess.run(
        ["git", "-C", str(daemons.REPO), "show", f"{version}:{path}"], stdout=subprocess.PIPE, check=True
    )
    return r.stdout.decode("utf-8")


class OldReleases(unittest.TestCase):
    """Every release of daemons.OLD, read from the history: its copy can be built and is changed in one place."""

    def test_one_place_writes_an_address(self):
        for v in daemons.OLD:
            old = at(v, "nimbusd/src/daemon_http.h")
            new = daemons.point_at_stand_in(old)
            with self.subTest(v):
                self.assertIn('std::getenv("VNMOVE_PROVIDER")', new)
                changed = [n for o, n in zip(old.splitlines(), new.splitlines()[-len(old.splitlines()) :]) if o != n]
                self.assertEqual(len(changed), 2)  # the two lines of that one expression

    def test_a_source_without_that_place_is_refused(self):
        with self.assertRaises(ValueError):
            daemons.point_at_stand_in("int main() {}")

    def test_the_images_are_built_without_their_tests_from_the_copied_folders(self):
        for v in daemons.OLD:
            text = at(v, "nimbusd/Dockerfile")
            cut = daemons.without_tests(text)
            with self.subTest(v):
                self.assertRegex(text, r"(?m)^RUN make .* test$")
                self.assertEqual(re.findall(r"^RUN make .*", cut, re.M), ['RUN make clean && make -j"$(nproc)" daemon'])
                for source in re.findall(r"^COPY (?!--)(\S+) ", text, re.M):
                    self.assertTrue(source.startswith(daemons.CONTEXT), source)
                self.assertRegex(daemons.pinned(text, "SOLIDE_DRIVERS_REF"), r"^v\d")

    def test_this_release_is_built_from_the_copied_folders_too(self):
        text = (daemons.REPO / "nimbusd" / "Dockerfile").read_text(encoding="utf-8")
        self.assertIn('RUN make clean && make -j"$(nproc)" daemon\n', daemons.without_tests(text))
        for source in re.findall(r"^COPY (?!--)(\S+) ", text, re.M):
            self.assertTrue(source.startswith(daemons.CONTEXT), source)

    def test_a_dockerfile_with_another_build_step_is_refused(self):
        with self.assertRaises(ValueError):
            daemons.without_tests("FROM x\nRUN make all\n")

    def test_every_address_of_an_old_page_is_compared_or_named_with_a_reason(self):
        known = {r.split("?")[0] for r in answers.ROUTES} | set(answers.NOT_ASKED)
        for v in daemons.OLD:
            out = subprocess.run(["git", "-C", str(daemons.REPO), "grep", "-hoE", '"/api/[a-z0-9/]+"', v, "--",
                                  "nimbusd/src/*.h", "nimbusd/src/*.cpp"], stdout=subprocess.PIPE, check=True)  # fmt: skip
            asked = {line.strip('"') for line in out.stdout.decode().splitlines()}
            with self.subTest(v):
                self.assertGreater(len(asked), 20)
                self.assertEqual(asked - known, set())


class Faults(unittest.TestCase):
    """faults.py breaks this release in one place each: the place has to be there, once."""

    def test_every_place_is_there(self):
        for f in faults.FAULTS:
            with self.subTest(f.name):
                source = (daemons.REPO / f.file).read_text(encoding="utf-8")
                self.assertIn(f'faulty("{f.name}")', faults.place(f, source))

    def test_a_place_that_is_gone_or_there_twice_is_refused(self):
        f = faults.FAULTS[0]
        for source in ("", f.place * 2):
            with self.assertRaises(ValueError):
                faults.place(f, source)

    def test_the_copy_holds_them_all_and_every_data_set_of_them_exists(self):
        with tempfile.TemporaryDirectory() as t:
            root = Path(t)
            for file in {f.file for f in faults.FAULTS}:
                (root / file).parent.mkdir(parents=True, exist_ok=True)
                (root / file).write_bytes((daemons.REPO / file).read_bytes())
            faults.place_all(root)
            whole = "".join((root / file).read_text(encoding="utf-8") for file in {f.file for f in faults.FAULTS})
        names = [f.name for f in faults.FAULTS]
        self.assertEqual(len(set(names)), len(names))
        for name in names:
            self.assertEqual(whole.count(f'faulty("{name}")'), 1, name)
        self.assertEqual({f.data for f in faults.FAULTS} - {*talk.lives(300), *cases.CASES}, set())


class Workflow(unittest.TestCase):
    """.github/workflows/vn-move.yml runs every image, every data set and both runners: a new one cannot be left out."""

    def test_the_matrix_names_them_all(self):
        text = (daemons.REPO / ".github" / "workflows" / "vn-move.yml").read_text(encoding="utf-8")
        lists = {}
        for key, body in re.findall(r"^        (\w+):\n((?:          - .*\n)+)", text, re.M):
            lists[key] = [line.strip()[2:].strip('"') for line in body.splitlines()]
        self.assertEqual(lists["version"], [*daemons.OLD, daemons.NEW, daemons.BROKEN])
        self.assertEqual(lists["data"], ["new instance", *talk.lives(300), *cases.CASES])
        self.assertIn("tools/vn_move/broken.py", text)
        self.assertEqual(lists["runner"], ["docker", "taken-out"])
        for option in ("--turns", "--kills"):  # the same amount as here, not a smaller one
            self.assertNotIn(option, text)


class StandIn(unittest.TestCase):
    def ask(self, text: str, tools: bool = True) -> list:
        p = provider.Provider()
        self.addCleanup(p.close)
        body = {"messages": [{"role": "user", "content": text}]} | ({"tools": [{"name": "search"}]} if tools else {})
        return p._model("/api.anthropic.com/v1/messages", body)["content"]

    def test_a_message_can_order_a_tool(self):
        got = self.ask(talk.order("search", query="walnut"))
        self.assertEqual(
            [(c["name"], c["input"]) for c in got if c["type"] == "tool_use"], [("search", {"query": "walnut"})]
        )

    def test_a_request_without_tools_gets_words(self):
        self.assertEqual({c["type"] for c in self.ask(talk.order("search", query="walnut"), tools=False)}, {"text"})

    def test_the_same_words_give_the_same_vector(self):
        self.assertEqual(provider.words_vector("the blue folder"), provider.words_vector("The  blue folder!"))
        self.assertEqual(len(provider.words_vector("the blue folder", 256)), 256)

    def test_no_two_photos_are_one_file_and_each_is_known_in_a_request(self):
        one, two = provider.picture("photo1"), provider.picture("photo2")
        self.assertNotEqual(one, two)
        for photo in (one, two):
            self.assertIn(provider.PICTURE, base64.b64encode(photo).decode())

    def request(self, p: provider.Provider, host: str, header: str, key: str) -> int:
        ask = urllib.request.Request(f"{p.base}/{host}/v1/models", headers={header: key})
        try:
            with urllib.request.urlopen(ask, timeout=10) as r:
                return r.status
        except urllib.error.HTTPError as e:
            e.close()
            return e.code

    def test_each_service_takes_its_own_keys_and_refuses_every_other(self):
        p = provider.Provider()
        self.addCleanup(p.close)
        claude, openai = daemons.FAKE_KEYS["ANTHROPIC_API_KEY"], daemons.FAKE_KEYS["OPENAI_API_KEY"]
        for host, header, key, status in (("api.anthropic.com", "x-api-key", claude, 200), ("api.openai.com", "Authorization", f"Bearer {openai}", 200),
                                          ("api.openai.com", "Authorization", f"Bearer {provider.PAGE_KEY}", 200), ("api.anthropic.com", "x-api-key", openai, 401),
                                          ("api.openai.com", "Authorization", "Bearer nobody", 401), ("api.mistral.ai", "Authorization", "", 401)):  # fmt: skip
            self.assertEqual(self.request(p, host, header, key), status, (host, key))
        self.assertEqual(p.keys, {"api.anthropic.com": openai, "api.openai.com": "nobody", "api.mistral.ai": ""})

    def test_the_connectors_of_a_request_are_known_on_both_wires(self):
        server = {"type": "url", "url": talk.CONNECTOR, "name": "github", "authorization_token": "t"}
        every = {"type": "mcp_toolset", "mcp_server_name": "github"}
        some = every | {
            "default_config": {"enabled": False},
            "configs": {"b": {"enabled": True}, "a": {"enabled": True}},
        }
        service = {"type": "mcp", "server_url": talk.CONNECTOR, "authorization": "t"}
        for tools, names in ((every, None), (some, ("a", "b"))):
            claude = {"mcp_servers": [server], "tools": [{"name": "search"}, tools]}
            openai = {
                "tools": [
                    {"type": "function", "name": "search"},
                    service | ({"allowed_tools": ["b", "a"]} if names else {}),
                ]
            }
            card = provider.Card(talk.CONNECTOR, "t", names)
            self.assertEqual([provider.connectors(r) for r in (claude, openai, {})], [[card], [card], []])

    def test_the_tool_server_wants_its_token_and_the_older_kind_takes_no_post(self):
        p = provider.Provider()
        self.addCleanup(p.close)

        def asks(address: str, method: str, token: str = provider.APP_TOKEN) -> tuple[int, dict]:
            body = json.dumps({"id": 1, "method": method, "params": {"name": provider.CHANGES}}).encode()
            url = f"{p.base}/{address.removeprefix('https://')}"
            ask = urllib.request.Request(url, body, {"Authorization": f"Bearer {token}"})
            try:
                with urllib.request.urlopen(ask, timeout=10) as r:
                    return r.status, json.loads(r.read() or b"{}")
            except urllib.error.HTTPError as e:
                e.close()
                return e.code, {}

        tools = asks(provider.APP, "tools/list")[1]["result"]["tools"]
        self.assertEqual(
            [(t["name"], "annotations" in t) for t in tools], [(provider.READS, True), (provider.CHANGES, False)]
        )
        self.assertEqual(asks(provider.APP, "tools/call", "nobody")[0], 401)
        self.assertEqual(asks(provider.OLD_APP, "initialize")[0], 405)
        self.assertEqual(asks(provider.APP, "notifications/initialized"), (202, {}))
        self.assertEqual(p.app_calls, [])
        self.assertIn(provider.CLOSED, json.dumps(asks(provider.APP, "tools/call")[1]))
        self.assertEqual(p.app_calls, [{"name": provider.CHANGES}])

    def test_an_answer_in_another_chat_is_an_error_and_none_is_no_answer(self):
        def sent(*chats) -> SimpleNamespace:
            return SimpleNamespace(
                sent=[{"method": "sendMessage", "body": {"chat_id": c, "text": "Understood."}} for c in chats]
            )

        self.assertFalse(talk.answered(sent("owner"), 0, 555, "Hello"))
        self.assertTrue(talk.answered(sent("owner", 555), 0, 555, "Hello"))
        for chats in ((777,), (555, 777)):
            with self.assertRaisesRegex(RuntimeError, "777"):
                talk.answered(sent(*chats), 0, 555, "Hello")


class OneTool(unittest.TestCase):
    """talk.do: a stand-in and a page that shows a word before the tool's result is there."""

    def run_tool(self, after: float | None) -> str:
        p = SimpleNamespace(results=[], requests=[{"messages": []}])

        def say(_text: str) -> str:
            if after is not None:
                threading.Timer(after, p.results.append, ["saved"]).start()
            return "The assistant wrote a new skill. It is not in use until you approve it."

        return talk.do(p, SimpleNamespace(say=say), "skill_save", seconds=0.5, id="tidy")

    def test_a_result_that_comes_after_the_first_word_counts(self):
        self.assertEqual(self.run_tool(0.1), "saved")

    def test_a_tool_that_never_ran_is_an_error(self):
        with self.assertRaisesRegex(RuntimeError, "skill_save did not run"):
            self.run_tool(None)


class Wires(unittest.TestCase):
    """A head's request, whatever its wire, is read as one shape, and is answered on its own wire."""

    TOOL = {"name": "search", "parameters": {"properties": {"query": {}}}}
    CHAT = {"model": "m", "tools": [{"type": "function", "function": TOOL}],
            "messages": [{"role": "system", "content": "Rules"}, {"role": "user", "content": "One"},
                         {"role": "assistant", "content": "", "tool_calls": [{"function": {"name": "search"}}]},
                         {"role": "tool", "content": "found"}]}  # fmt: skip
    RESPONSES = {"model": "m", "instructions": "Rules", "tools": [dict(TOOL, type="function")],
                 "input": [{"role": "user", "content": [{"type": "input_text", "text": "One"}]},
                           {"type": "function_call", "name": "search"},
                           {"type": "function_call_output", "output": "found"},
                           {"role": "user", "content": [{"type": "input_image", "image_url": "data:"}]}]}  # fmt: skip

    def test_each_wire_is_read_the_same(self):
        for kind, body in (("chat", self.CHAT), ("responses", self.RESPONSES)):
            got = wires.read(kind, body)
            with self.subTest(kind):
                self.assertEqual((got["model"], got["system"], got["json"]), ("m", "Rules", False))
                self.assertEqual([t["name"] for t in got["tools"]], ["search"])
                self.assertEqual([m["role"] for m in got["messages"][:3]], ["user", "assistant", "user"])
                self.assertEqual(provider.new_results(got["messages"]), ["found"])

    def test_a_tool_call_is_said_on_each_wire(self):
        call = [{"type": "tool_use", "id": "toolu_123456789", "name": "search", "input": {"query": "x"}}]
        said = {kind: json.dumps(wires.answer(kind, "m", call, 100)) for kind in ("messages", "chat", "responses")}
        for kind, text in said.items():
            self.assertIn("search", text, kind)
        self.assertEqual(
            [
                wires.kind_of(p)
                for p in ("/x/v1/messages", "/r/v1/chat/completions?a=1", "/x/v1/responses", "/x/v1/models")
            ],
            ["messages", "chat", "responses", None],
        )


class Comparing(unittest.TestCase):
    """The page's answers before and after (answers.py)."""

    WAS = {"/api/loops": {"loops": [{"id": "L1", "name": "tea", "approved": True, "nextRun": 1000}]},
           "/api/state": {"fw": "v5.2.1", "spend": {"spentCents": 12, "limitCents": 1234}}, "/api/tenant": None}  # fmt: skip

    def after(self, route: str, **changed) -> dict:
        now = json.loads(json.dumps(self.WAS))
        row = now[route]["loops"][0] if route == "/api/loops" else now[route]["spend"]
        for key, value in changed.items():
            row.pop(key) if value is None else row.update({key: value})
        return now

    def test_what_is_not_allowed_is_a_loss(self):
        self.assertEqual(answers.differences(self.WAS, self.WAS), [])
        for route, change in (("/api/loops", {"approved": False}), ("/api/loops", {"approved": None}),
                              ("/api/loops", {"nextRun": 1001}), ("/api/state", {"limitCents": 0}),
                              ("/api/state", {"spentCents": 0}), ("/api/state", {"spentCents": 13})):  # fmt: skip
            with self.subTest(change):
                self.assertEqual(len(answers.differences(self.WAS, self.after(route, **change))), 1)
        self.assertTrue(answers.differences(self.WAS, dict(self.WAS, **{"/api/loops": None})))

    def test_what_is_allowed_is_none_and_a_new_field_neither(self):
        now = self.after("/api/loops", nextRun=1000 + 3 * answers.DAY, new_field=1)
        now["/api/state"]["fw"] = "v6.5.0"
        self.assertEqual(answers.differences(self.WAS, now), [])
        more, less = self.after("/api/state", spentCents=13), self.after("/api/state", spentCents=11)
        self.assertEqual(answers.differences(self.WAS, more, answers.USED), [])
        self.assertEqual(len(answers.differences(self.WAS, less, answers.USED)), 1)

    def test_the_time_of_an_answer_may_be_written_with_seven_figures(self):
        # v5.2.1 writes the time as a number with a point: each second that 128 divides comes out as 1.798823e9.
        for was, now, lost in ((1798823336, 1798823000, 0), (1798824000, 1798823809, 0), (1798823336, 1798823337, 0),
                               (1798823336, 1798823335, 1), (1798823336, 1798822000, 1), (1798823336, None, 1)):  # fmt: skip
            with self.subTest(now):
                found = answers.differences(
                    {"/api/models": {"generatedAt": was}}, {"/api/models": {"generatedAt": now}}
                )
                self.assertEqual(len(found), lost)

    def test_back_on_the_old_release_fewer_messages_in_memory_are_allowed_and_fewer_memories_are_not(self):
        def health(detail: str) -> dict:
            return {"/api/health": {"components": [{"id": "Memory", "detail": detail}]}}

        was = health("2 memories, 392 messages")
        for now, allowed, lost in (("2 memories, 195 messages", answers.BACK, 0), ("3 memories, 1 messages", answers.BACK, 0),
                                   ("1 memories, 392 messages", answers.BACK, 1), ("no card", answers.BACK, 1),
                                   ("2 memories, 195 messages", answers.USED, 1), ("2 memories, 195 messages", (), 1),
                                   ("2 memories, 195 messages", answers.RESTARTED, 0), ("1 memories, 392 messages", answers.RESTARTED, 1)):  # fmt: skip
            with self.subTest(now):
                self.assertEqual(len(answers.differences(was, health(now), allowed)), lost)

    def test_a_model_nobody_chose_may_only_get_better_and_a_chosen_one_stays(self):
        def orch(slug: str, field: str, model: str, key: bool = True) -> dict:
            return {"/api/orch": {"providers": {slug: {"hasKey": key, field: model}}}}

        for slug, field, was, now, lost in (
            ("anthropic", "orchModel", "claude-sonnet-4-6", "claude-sonnet-5-5", 0),
            ("anthropic", "orchModel", "claude-haiku-5-5", "claude-sonnet-5-5", 0),
            ("anthropic", "orchModel", "claude-sonnet-4-6", "claude-haiku-5-5", 1),
            ("anthropic", "orchModel", "claude-sonnet-4-6", "claude-opus-4-5", 1),
            ("anthropic", "orchModel", talk.CLAUDE.model, "claude-sonnet-5-5", 1),
            ("mistral", "orchModel", "mistral-large-latest", "mistral-large-4-0", 0),
            ("mistral", "orchModel", "mistral-large-latest", "mistral-small-latest", 1),
            ("openai", "orchModel", "gpt-5.6", "gpt-5.6-luna", 1),
            ("anthropic", "subModel", "claude-sonnet-4-6", "claude-haiku-5-5", 0),
            ("anthropic", "subModel", talk.CLAUDE.sub, "claude-haiku-5-5", 1),
            ("cumulo", "subModel", "gpt-5.6", "gpt-5.6-luna", 0),
            ("cumulo", "subModel", "gpt-5.6", "gpt-6-luna", 1),
        ):
            with self.subTest(f"{field}: {was} to {now}"):
                pair = orch(slug, field, was), orch(slug, field, now)
                self.assertEqual(len(answers.differences(*pair, answers.of_a_life("v5.2.1", ""))), lost)
                self.assertEqual(
                    len(answers.differences(*pair, answers.of_a_life("v4.5.13", slug))), 1, "a choice stays"
                )
        beside = [{"/api/orch": {"provPrio": "mistral,openai", "providers": {
            "openai": {"hasKey": True, "orchModel": m}, "mistral": {"hasKey": True}}}}
            for m in ("gpt-5.6", "gpt-5.6-luna", "gpt-5.4-mini")]  # fmt: skip
        self.assertEqual(answers.differences(*beside[:2]), [], "the assistant does not run on this provider")
        self.assertEqual(len(answers.differences(*beside[1:])), 1, "but a choice stays there too")

    def test_the_switches_may_change_only_where_the_old_release_had_none(self):
        was, now = ({"/api/orch": {"orchTrace": on, "orchLoop": on}} for on in (False, True))
        self.assertEqual(len(answers.differences(was, now, answers.of_a_life("v5.2.1", ""))), 2)
        for old in ("v4.5.13", "b6f9802"):
            self.assertEqual(
                len(answers.differences(was, now, answers.of_a_life(old, ""))), 1, "the tool loop was there"
            )

    def test_a_routine_comes_within_one_period_of_its_own(self):
        clock = 1_000_000.0
        for kind, more, days, late in (("daily", {}, 0.9, 0), ("daily", {}, 1.03, 0), ("daily", {}, 1.1, 1), ("daily", {}, -0.5, 1),
                                       ("weekly", {}, 6.9, 0), ("weekly", {}, 7.1, 1), ("once", {}, 30, 0),
                                       ("interval", {"everySec": 7200}, 0.08, 0), ("interval", {"everySec": 7200}, 0.2, 1)):  # fmt: skip
            row = {"name": "plants", "kind": kind, "nextRun": clock + days * answers.DAY, **more}
            with self.subTest(f"{kind} in {days} days"):
                self.assertEqual(len(answers.late_routines([row], clock)), late)

    def test_the_memories_change_their_provider_only_where_none_was_possible(self):
        def stats(on: bool, slug: str) -> dict:
            return {"/api/mem/stats": {"embedAvailable": on, "embed": {"provider": slug}}}

        self.assertEqual(answers.differences(stats(False, "mistral"), stats(True, "openai")), [])
        self.assertEqual(len(answers.differences(stats(True, "mistral"), stats(True, "openai"))), 1)
        self.assertIn(talk.OPENAI.sub, answers.UNCHOSEN["openai"], "one life chooses what v5.2.1 runs by itself")

    def test_the_small_models_are_the_table_of_the_code(self):
        table = (daemons.REPO / "lib/core/include/nimbus/orch/model_defaults.h").read_text()
        rows = re.findall(r'\{"(\w+)", DefaultRole::Sub, "\w+", "[^"]*", "([^"]*)"\}', table)
        self.assertEqual(dict(rows), answers.SMALL)

    def test_every_allowed_difference_has_a_reason_and_a_route(self):
        for a in (*answers.ALLOWED, *answers.BACK, *answers.of_a_life("b6f9802", "")):
            self.assertTrue(a.why)
            self.assertIn(a.route, answers.ROUTES)


class Reading(unittest.TestCase):
    def test_the_history_is_the_files_order_and_only_the_owners_words(self):
        with tempfile.TemporaryDirectory() as t:
            day = Path(t) / "mem" / "episodic"
            day.mkdir(parents=True)
            row = {"id": "", "ts": 1, "kind": "message"}
            rows = [
                dict(row, sid="owner", role="user", text="second day"),
                dict(row, sid="777", role="user", text="Sam"),
            ]
            (day / "2026-12-02.jsonl").write_text("".join(json.dumps(r) + "\n" for r in rows))
            rows = [
                dict(row, sid="555", role="user", text="first day"),
                dict(row, sid="owner", role="tool", kind="tool", text="x"),
            ]
            (day / "2026-12-01.jsonl").write_text("".join(json.dumps(r) + "\n" for r in rows))
            (day / "sessions.jsonl").write_text("{}\n")
            got = holds.turns(holds.history(Path(t), ("owner", "555")))
        self.assertEqual(got, [("user", "first day"), ("user", "second day")])

    def test_this_releases_own_summary_covers_what_it_says_and_no_more(self):
        note = "[device] The 400 earlier messages before Mon 21 Dec 2026 19:00 are not shown: search finds them."
        lines = [{"k": "h", "q": 1, "x": note}, {"k": "u", "q": 2, "x": "one"}, {"k": "a", "q": 3, "x": "two"},
                 {"k": "e", "q": 4}, {"k": "u", "q": 5, "x": "three"}]  # fmt: skip
        with tempfile.TemporaryDirectory() as t:
            store = Path(t) / "mem" / "tx" / holds.WEB
            store.mkdir(parents=True)
            (store / "seg-000001.jsonl").write_text("".join(json.dumps(i) + "\n" for i in lines))
            request = {"system": "Covers r1 to r2 (Mon)", "messages": ["Covers r1 to r4 (Tue)"]}
            covered = holds.stored(Path(t), thru=holds.summed_thru(request))
            self.assertEqual(covered, [("user", "one"), ("assistant", "two")])
            self.assertEqual(holds.stored(Path(t), thru=holds.summed_thru({"messages": []})), [])
            self.assertEqual(len(holds.stored(Path(t))), 3)
        self.assertEqual(holds.not_shown(note), 400)
        self.assertEqual(holds.not_shown("The 1 earlier message before Mon is not shown: search finds it."), 1)
        self.assertEqual(holds.not_shown("nothing older"), 0)

    def test_only_a_line_that_a_kill_cut_short_is_left_out(self):
        whole = [json.dumps({"k": "u", "q": q, "x": f"caf\u00e9 {q}"}, ensure_ascii=False).encode() for q in (1, 2, 3)]
        inside = whole[1][: whole[1].index("\u00e9".encode()) + 1]  # a letter of two bytes, cut between them

        def read(*files: bytes) -> tuple[list[int], int]:
            with tempfile.TemporaryDirectory() as t:
                store = Path(t) / "mem" / "tx" / holds.WEB
                store.mkdir(parents=True)
                for n, content in enumerate(files, 1):
                    (store / f"seg-{n:06d}.jsonl").write_bytes(content)
                lines, cut = holds.segments(Path(t))
            return [i["q"] for i in lines], cut

        a, b, c = (line + b"\n" for line in whole)
        self.assertEqual(read(a + b + c), ([1, 2, 3], 0))
        for half in (b"{", inside, whole[1][:-1], whole[1]):  # the last: only its line end is missing
            with self.subTest(half):
                self.assertEqual(read(a + half + b"~\n" + b + c), ([1, 2, 3], 1))
                self.assertEqual(read(a + half), ([1], 1))
                self.assertEqual(read(a + half, b + c), ([1, 2, 3], 1))
        for other in (inside + b"\n", b"\n", inside + b, b"~" + b[1:]):  # the store has not marked these
            with self.subTest(other), self.assertRaises(holds.Failed):
                read(a + other + c)

    def test_only_the_pages_rows_up_to_its_summary_mark_count_as_summarized(self):
        """v5.2.1's record: a number beside the time is the last row of the summary, one beside the turns is not."""
        with tempfile.TemporaryDirectory() as tmp:
            data = Path(tmp)
            (data / "mem" / "episodic").mkdir(parents=True)
            rows = [
                {"id": f"m{n:08x}", "sid": "owner", "kind": "message", "role": "user", "text": f"{n}"}
                for n in range(1, 7)
            ]
            (data / "mem" / "episodic" / "2026-12-25.jsonl").write_text("".join(json.dumps(r) + "\n" for r in rows))
            fold = data / "mem" / "chatsum.txt"
            other = "555\x1f9\x1f1\x1f7;m00000005\x1f0\x1f0\x1f0\x1fsomebody else's\x1e"
            for owner, covered in (
                ("owner\x1f9\x1f1\x1f0\x1f4;m00000003\x1f0\x1f0\x1f\x1e", 0),
                ("owner\x1f9\x1f1\x1f7;m00000004\x1f4;m00000003\x1f0\x1f0\x1fthe lease\x1e", 4),
                ("", 0),
            ):
                fold.write_text(other + owner)
                left, inside = holds.open_rows(data, ("owner",))
                self.assertEqual((inside, len(left)), (covered, 6 - covered), repr(owner))
            fold.unlink()
            self.assertEqual(holds.open_rows(data, ("owner",))[1], 0)

    def test_a_clear_ends_its_own_chat_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            day = Path(tmp) / "mem" / "episodic"
            day.mkdir(parents=True)
            row = {"kind": "message", "role": "user"}
            rows = [dict(row, id="m00000001", sid="owner", text="page"), dict(row, id="m00000002", sid="555", text="phone"),
                    dict(row, id="m00000003", sid="555", text="", tags="ev:clear"),
                    dict(row, id="m00000004", sid="555", text="after")]  # fmt: skip
            (day / "2026-12-25.jsonl").write_text("".join(json.dumps(r) + "\n" for r in rows))
            left, _ = holds.open_rows(Path(tmp), ("owner", "555"))
        self.assertEqual([r["text"] for r in left if r["text"]], ["page", "after"])

    def test_what_has_to_come_along_begins_with_a_persons_message(self):
        ask, answer = ({"role": r, "text": "x" * 100, "number": 1} for r in ("user", "assistant"))
        rows = [ask, answer] * 5
        size = holds.line_bytes(ask) + holds.line_bytes(answer)
        self.assertEqual(holds.expected_import(rows, 5 * size), 10)
        self.assertEqual(holds.expected_import(rows, 5 * size, zone=60), 8, "a person's line names the time zone")
        self.assertEqual(holds.expected_import(rows, 5 * (size + len(',"tz":-300')), zone=-300), 10)
        self.assertEqual(holds.expected_import(rows, 5 * size - 1), 8)  # the next one alone would be an answer
        self.assertEqual(holds.expected_import(rows, 3 * size + holds.line_bytes(answer)), 6)

    def test_a_row_without_a_number_counts_with_the_one_it_will_get(self):
        """As move_in.h gives them (its own test: nimbusd/tests/test_move_in.cpp)."""
        for ids, got in ((["", "", ""], [1, 2, 3]), (["m00000004", "m00000009"], [4, 9]), (["", "", "m00000002"], [1, 2, 3]),
                         (["m00000004", "", "m00000002", "m0000000a", ""], [4, 5, 6, 10, 11])):  # fmt: skip
            self.assertEqual(holds.numbers(ids), got, ids)
        rows = [{"role": "user", "text": "x" * 100, "number": n} for n in holds.numbers([""] * 200)]
        self.assertEqual(holds.line_bytes(rows[199]) - holds.line_bytes(rows[8]), 2)
        self.assertEqual(holds.expected_import(rows, 101 * holds.line_bytes(rows[199])), 101)

    def test_a_turn_with_another_time_than_its_row_is_found(self):
        paris = holds.ZoneInfo("Europe/Paris")
        rows = [{"role": "user", "ts": 499534, "text": "one"}, {"role": "assistant", "ts": 499534, "text": "two"},
                {"role": "user", "ts": 499535, "text": "three"}]  # fmt: skip

        def request(*marks: str) -> dict:
            said = [
                ("user", f"{marks[0]}one"),
                ("assistant", "two"),
                ("user", f"{marks[1]}three"),
                ("user", "And now?"),
            ]
            return {"messages": [{"role": r, "content": [{"type": "text", "text": t}]} for r, t in said]}

        right = "[2026-12-26 Sat 23:00] ", "[2026-12-27 Sun 00:00] "
        self.assertEqual(holds.wrong_times(request(*right), rows, paris), [])
        for wrong in ((right[0], right[0]), ("", right[1]), ("[2026-11-26 Thu 23:00] ", right[1])):
            self.assertEqual(len(holds.wrong_times(request(*wrong), rows, paris)), 1, wrong)
        self.assertEqual(
            holds.wrong_times(request(right[0], "[2026-12-27 Sun 00:00 (day 2026-12-26 until 05:30)] "), rows, paris),
            [],
        )
        self.assertEqual(holds.told(request(*right))[:2], [("user", "one"), ("assistant", "two")])

    def test_a_request_reads_the_same_at_every_hour(self):
        """Between midnight and the start of a person's day the time mark names the day that still runs."""
        for mark in ("[2026-12-27 Sun 14:20] ", "[2026-12-28 Mon 00:04 (day 2026-12-27 until 04:00)] ",
                     "[2026-12-28 Mon 00:04 (day 2026-12-27 until 05:30)] "):  # fmt: skip
            request = {
                "messages": [{"role": "user", "content": [{"type": "text", "text": f"{mark}The tent [1] is here."}]}]
            }
            self.assertEqual(holds.told(request), [("user", "The tent [1] is here.")], mark)

    def test_a_row_is_dated_by_todays_distance_from_utc(self):
        """On both sides of a clock change: 2027-03-19 in London was winter time, and a start on 28 March reads summer time."""
        row = {
            "role": "user",
            "ts": int(datetime(2027, 3, 19, 3, tzinfo=timezone.utc).timestamp()) // 3600,
            "text": "one",
        }
        self.assertEqual(holds.hour(row, timezone(timedelta(minutes=60))), "2027-03-19 Fri 04:00")
        self.assertEqual(holds.hour(row, timezone(timedelta(0))), "2027-03-19 Fri 03:00")

    def test_the_quiet_hours_are_those_of_the_zone_chosen_on_the_page(self):
        """On 2 Jan 2027 the tool went by the platform's zone and the instance by the page's, which is an hour ahead: from 8 to
        9 and from 21 to 22 in London the word about the limit came at another moment than awaited."""
        for hour, platform, page in (
            (7, True, True),
            (8, True, False),
            (12, False, False),
            (20, False, False),
            (21, False, True),
        ):
            now = datetime(2027, 1, 2, hour, 30, tzinfo=timezone.utc)
            with self.subTest(hour=hour):
                self.assertEqual(vn_move.quiet_hours(holds.ZoneInfo(holds.PLATFORM_ZONE), now), platform)
                self.assertEqual(vn_move.quiet_hours(holds.ZoneInfo(talk.TOWN), now), page)

    def test_an_instance_without_a_zone_of_its_own_is_in_the_platforms(self):
        """b6f9802's page had no such setting. In UTC its rows would be measured too short as soon as London has summer time."""
        with tempfile.TemporaryDirectory() as folder:
            self.assertEqual(holds.zone(Path(folder)).key, holds.PLATFORM_ZONE)
            (Path(folder) / "mem").mkdir()
            (Path(folder) / "mem" / "settings.json").write_text(json.dumps({"devTz": talk.TOWN}), encoding="utf-8")
            self.assertEqual(holds.zone(Path(folder)).key, talk.TOWN)

    def test_a_life_on_v521_ends_in_this_month(self):
        """The spent amount starts at 0 in a new month: on its first days the made-up life has to end later."""
        for today, want in ((1, (0, 0, 0)), (2, (1, 1, 1)), (4, (2, 3, 1)), (20, (2, 6, 1))):
            lives = talk.lives(30, today)
            ends = tuple(
                lives[n].stages[-1].days_ago for n in ("v5.2.1", "v5.2.1 with an OpenAI key", "b6f9802+v4.5.13+v5.2.1")
            )
            self.assertEqual(ends, want, today)
            self.assertEqual(lives["v4.5.13"].stages[-1].days_ago, 2)

    def test_an_answer_counts_only_in_its_own_chat_right_after_the_message(self):
        ask, answer = (
            {"sid": "owner", "role": "user", "text": "Lamp?"},
            {"sid": "owner", "role": "assistant", "text": "Understood."},
        )
        for rows, there in (([ask, answer], True), ([ask, dict(ask, sid="555"), answer], True), ([ask], False), ([answer], False),
                            ([ask, dict(answer, sid="555")], False), ([ask, dict(answer, text="[no reply]")], False)):  # fmt: skip
            self.assertEqual(holds.answered(rows, "Lamp?"), there, rows)

    def test_two_lists_with_one_turn_moved_are_not_the_same(self):
        a = [("user", "one"), ("assistant", "two"), ("user", "three")]
        b = [a[0], a[2], a[1]]
        self.assertNotEqual(holds.list_mark(a), holds.list_mark(b))
        self.assertIn("at 1", holds.first_difference(a, b))

    def test_a_photo_is_the_same_turn_however_an_engine_says_to_see_it_again(self):
        label = "[image 1/1 ref=8219f7a61177f370] "
        forms = (
            "(kept; image.look shows it)",
            '(seen in its turn; view id="p8219" shows it)',
            "(attached: the photo itself is here)",
        )
        self.assertEqual({holds.words(label + f) for f in forms}, {label + "(a photo)"})


if __name__ == "__main__":
    unittest.main()
