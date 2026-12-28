"""The settings table and the web page agree (lane E2-SET1, v6.1.0 T1, item B).

Read from the sources, both ways:
  - every field a settings handler of the owner's page takes (POST /api/orch's applyOrchField, POST /api/config,
    the ring and attention params p_<n> and clr_<n>, the engine-2 settings e2_*, PUT /api/mem/config, POST
    /api/fallbacks) has a row in lib/core/src/orch_settings_table.cpp: a row the assistant may change (kRows) or a
    web-page-only one (kNever); a credential field ("...Key", its clr_ form) is refused by the table's credential
    backstop (isProtectedConfigKey, pinned by test/test_settings_table). So a new setting cannot ship unclassed.
  - every row the assistant may change is a field of the page, and the page's own script posts it: what the assistant
    can change, the owner can change on the page.
Each check is counter-tested on a copy of the sources with one line removed or added.
"""

from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TABLE = ROOT / "lib" / "core" / "src" / "orch_settings_table.cpp"
WEBUI = ROOT / "src" / "net" / "webui.cpp"
WEB_MEMORY = ROOT / "src" / "net" / "web_memory.cpp"
BUDGET_H = ROOT / "lib" / "core" / "include" / "nimbus" / "orch" / "tx" / "budget.h"
DAY_H = ROOT / "lib" / "core" / "include" / "nimbus" / "orch" / "day_start.h"
PROFILE_H = ROOT / "lib" / "core" / "include" / "nimbus" / "profile.h"
E2_ROWS_H = ROOT / "lib" / "core" / "include" / "nimbus" / "orch" / "e2_settings_rows.h"
# A field the page posts in a newer form only: the older one stays a row (the same writer, the same check).
OLDER_FORM = {"mrate": "mrate2"}
UI_DIR = ROOT / "include" / "web"
# Lane E2-ABL1: the switches and choices of the Abilities page. The page takes their names from GET /api/abilities
# (onField, byField) and posts them to /api/orch, which takes every row of the table (tableFields).
ABILITY_ROWS = {"searchOn", "searchBy", "imageOn", "imageBy", "voiceInOn"}


def _block(src: str, start: str, end: str) -> str:
    i = src.index(start)
    return src[i : src.index(end, i + len(start))]


def _constants(text: str) -> dict[str, str]:
    """`name` -> its string value for every `constexpr char name[] = "..."` of a header."""
    return dict(re.findall(r'constexpr char (\w+)\[\] = "([^"]*)"', text))


def _resolve(token: str, consts: dict[str, str]) -> str:
    token = token.strip()
    if token.startswith('"'):
        return token.strip('"')
    name = token.split("::")[-1]
    assert name in consts, f"the table names {token}, which no header defines"
    return consts[name]


def table_rows(table: str, consts: dict[str, str]) -> list[dict]:
    """kRows: key, class, prefix flag; the alias from kAliases (the assistant's older name)."""
    body = _block(table, "const Row kRows[] = {", "\n};")
    aliases = {
        _resolve(k, consts): v
        for k, v in re.findall(r'\{([^,{}]+), "(\w+)"\}', _block(table, "const Named kAliases[] = {", "\n};"))
    }
    rows = []
    for m in re.finditer(r"\{\s*([^,{}]+?),\s*([^{}]*?)\}", body, re.S):
        rest = m.group(2)
        if "Id::" not in rest:
            continue
        key = _resolve(m.group(1), consts)
        rows.append(
            {
                "key": key,
                "alias": aliases.get(key),
                "cls": re.search(r"C::(\w+)", rest).group(1),
                "prefix": "kPrefix" in rest,
            }
        )
    return rows


def never_keys(table: str) -> set[str]:
    body = _block(table, "const NeverRow kNever[] = {", "\n};")
    return set(re.findall(r'\{"([^"]+)", Why::\w+\}', body))


def param_names(profile: str) -> list[str]:
    """The Param enum's names in order (their number is the page's p_<n>)."""
    body = _block(profile, "enum class Param : uint8_t {", "COUNT")
    return re.findall(r"^\s*([A-Z]\w*)\s*(?:=\s*0)?,", body, re.M)


def page_params(webui: str, names: list[str]) -> list[int]:
    """The params the page curates (webui.cpp kParams), by number."""
    body = _block(webui, "static constexpr ParamMeta kParams[] = {", "};")
    return [names.index(n) for n in re.findall(r"Param::(\w+)", body)]


def web_fields(webui: str, web_memory: str, consts: dict[str, str], params: list[int]) -> set[str]:
    """Every field name the page's settings handlers take."""
    orch = _block(webui, "static bool applyOrchField(", "\n// ---- routes")
    fields = set(re.findall(r'\bn == "(\w+)"', orch))
    for prefix in re.findall(r'String\("(\w+_)"\)\s*\+\s*p\b', orch):
        fields.add(prefix)  # a model pick per provider: orchM_<slug>, subM_<slug>
    # The engine-2 settings: engine 2's page takes every settings-table row through tableFields (an e2_* field among
    # them); before the table, applyOrchField's own e2_ branch took them.
    if 'n.startsWith("e2_")' in orch or "tableFields(r, touched, fieldErr)" in webui:
        fields |= {v for k, v in consts.items() if k.startswith("kSetting") and v.startswith("e2_")}
    if "tableFields(r, touched, fieldErr)" in webui:
        fields |= ABILITY_ROWS
    config = _block(webui, 's_server.on("/api/config", HTTP_POST', "s_server.on(")
    fields |= set(re.findall(r'hasParam\("(\w+)", true\)', config))
    if "day::kSettingKey" in config:
        fields.add(consts["kSettingKey"])
    # The Routines tab's own handler takes the end of quiet hours (lane E2-SAY1).
    wake = _block(webui, 's_server.on("/api/wakeups", HTTP_POST', "s_server.on(")
    fields |= set(re.findall(r'action == "(quiet_end)"', wake))
    param = _block(webui, "static bool applyParam(", "\n}\n")
    fields |= {f"p_{i}" for i in params} | {f"clr_{i}" for i in params}
    fields |= set(re.findall(r'name == "(\w+)"', param))
    put = _block(web_memory, "void handleConfigPut(", "\n}\n")
    fields |= set(re.findall(r'hasParam\("(\w+)", true\)', put))
    if 's_server.on("/api/fallbacks", HTTP_POST' in webui:
        fields.add("fallbacks")
    return fields


def credential(field: str) -> bool:
    return field.lower().endswith("key")


def unclassed(fields: set[str], rows: list[dict], never: set[str]) -> list[str]:
    named = {r["key"] for r in rows} | {r["alias"] for r in rows if r["alias"]}
    prefixes = [r["key"] for r in rows if r["prefix"]]
    out = []
    for f in sorted(fields):
        if f in named or f in never or credential(f):
            continue
        if any(f.startswith(p) and f != p for p in prefixes) or f in prefixes:
            continue
        out.append(f)
    return out


def posted(key: str, page: str, e2_rows: set[str]) -> bool:
    """Whether the page's script posts `key`: by name (an element id, a body key, a quoted prefix), or as one of
    the rows the page draws from the device's state (a ring param 'p_'+key, an engine-2 setting row)."""
    if re.fullmatch(r"p_\d+", key):
        return "['p_'+p.key]" in page
    if key in e2_rows:
        return "data-e2=1" in page
    if key in ABILITY_ROWS:
        return ability_cards(page)
    key = OLDER_FORM.get(key, key)
    name = re.escape(key)
    return bool(re.search(r"\b(?:id|data-k)=" + name + r"\b|['\"]" + name + r"|\b" + name + r"\s*:", page))


def ability_cards(page: str) -> bool:
    return "/api/abilities" in page and ".onField" in page and ".byField" in page


def missing_on_page(fields: set[str], rows: list[dict], page: str, e2_rows: set[str] = frozenset()) -> list[str]:
    """Rows the assistant may change that the page's handlers do not take, or its script never posts."""
    out = []
    for r in rows:
        key = r["key"]
        if key in ABILITY_ROWS and "/api/abilities" not in page:
            continue  # until the page's own lane lands the Abilities page; from then on it must post them
        taken = key in fields or (r["prefix"] and any(f.startswith(key) for f in fields))
        if not taken or not posted(key, page, e2_rows):
            out.append(key)
    return out


def _sources() -> dict[str, str]:
    return {
        "table": TABLE.read_text(encoding="utf-8"),
        "webui": WEBUI.read_text(encoding="utf-8"),
        "web_memory": WEB_MEMORY.read_text(encoding="utf-8"),
        "consts": BUDGET_H.read_text(encoding="utf-8") + DAY_H.read_text(encoding="utf-8"),
        "profile": PROFILE_H.read_text(encoding="utf-8"),
        "e2_rows": E2_ROWS_H.read_text(encoding="utf-8"),
        "page": "".join(p.read_text(encoding="utf-8") for p in sorted(UI_DIR.glob("ui_*.h"))),
    }


def _check(src: dict[str, str]) -> tuple[list[str], list[str]]:
    consts = _constants(src["consts"])
    rows = table_rows(src["table"], consts)
    never = never_keys(src["table"])
    fields = web_fields(src["webui"], src["web_memory"], consts, page_params(src["webui"], param_names(src["profile"])))
    e2_rows = {consts[n] for n in re.findall(r"(?:row|choice)\(tx::(kSetting\w+)", src["e2_rows"])}
    return unclassed(fields, rows, never), missing_on_page(fields, rows, src["page"], e2_rows)


def test_the_reader_finds_the_table_and_the_page():
    src = _sources()
    consts = _constants(src["consts"])
    rows = table_rows(src["table"], consts)
    fields = web_fields(src["webui"], src["web_memory"], consts, page_params(src["webui"], param_names(src["profile"])))
    assert len(rows) > 50, len(rows)
    assert len(never_keys(src["table"])) > 40
    assert len(param_names(src["profile"])) == 12
    assert page_params(src["webui"], param_names(src["profile"])) == [0, 1, 11, 7, 8, 9, 10]
    for f in ("sfxVol", "dailyWarn", "devTz", "p_11", "clr_0", "e2_cache_min", "max_vectors", "fallbacks", "orchM_"):
        assert f in fields, f


def test_every_page_field_has_a_class():
    unclassed_fields, _ = _check(_sources())
    assert unclassed_fields == [], f"fields of the owner's page with no row in the settings table: {unclassed_fields}"


def test_every_setting_the_assistant_may_change_is_on_the_page():
    _, missing = _check(_sources())
    assert missing == [], f"rows the assistant may change that the owner's page does not take or post: {missing}"


def test_a_new_page_field_with_no_row_fails():
    src = _sources()
    src["webui"] = src["webui"].replace(
        '  if (n == "loopRescap")', '  if (n == "brandNewKnob") { return true; }\n  if (n == "loopRescap")', 1
    )
    src["web_memory"] = src["web_memory"].replace(
        'if (r->hasParam("mmr_lambda", true))',
        'if (r->hasParam("brandNewMem", true)) {}\n    if (r->hasParam("mmr_lambda", true))',
        1,
    )
    unclassed_fields, _ = _check(src)
    assert unclassed_fields == ["brandNewKnob", "brandNewMem"]


def test_a_row_the_page_does_not_take_fails():
    src = _sources()
    src["webui"] = src["webui"].replace('if (n == "capProbeH")', 'if (n == "capProbeHGone")', 1)
    src["page"] = src["page"].replace("sfxLvlO", "sfxLvlGone")
    _, missing = _check(src)
    assert "capProbeH" in missing and "sfxLvlO" in missing, missing


def test_an_abilities_page_that_posts_no_choice_fails():
    src = _sources()
    src["page"] = src["page"].replace(".byField", ".gone") + "\nJ('/api/abilities')"
    _, missing = _check(src)
    assert set(missing) == ABILITY_ROWS, missing


def test_a_removed_web_page_only_row_fails():
    src = _sources()
    src["table"] = src["table"].replace(' {"tlsVerify", Why::Security},', "", 1)
    unclassed_fields, _ = _check(src)
    assert unclassed_fields == ["tlsVerify"]
