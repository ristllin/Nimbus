"""The daily check suggests; it never applies (lane E2-DRM1, v6.1.0 item D1, DoD D).

Source pins over the check's own files: the pure analysis (lib/core cache_tips) includes nothing that can write a
setting, and the device glue (src/agent/cache_tips_device.cpp) calls no setter: no store::set*, no setE2Setting, no NVS
put, no device.control executor. Its only writes are its own two files. Counter-tested: each pattern fails a
synthetic line.

Run: python3 -m pytest tools/release_gate
"""

import os
import re

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
LIB = ["lib/core/include/nimbus/orch/cache_tips.h", "lib/core/src/orch_cache_tips.cpp"]
DEVICE = "src/agent/cache_tips_device.cpp"

# A call that changes a setting, anywhere in the check.
SETTERS = re.compile(
    r"store::set\w*\(|\bsetE2Setting\(|\bputInt(Def)?\(|\bputBool(Def)?\(|\bputStr\w*\(|solide::memory::put\w*\("
    r"|\bexec(CacheMin|Suggest|Config)\w*\(|\bfillDeviceApplyDeps\(|\bsettingWrite\("
)
# The headers the pure analysis may include: its own, the price lookup, the turn facts, the money and clock helpers.
LIB_INCLUDES = {
    "nimbus/orch/cache_tips.h",
    "nimbus/orch/price_lookup.h",
    "nimbus/orch/tx/item.h",
    "nimbus/orch/budget_governor.h",
    "nimbus/orch/usage_ledger.h",
    "nimbus/orch/spend_ceiling.h",
    "nimbus/orch/day_start.h",
    "ArduinoJson.h",
}


def read(rel):
    with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
        return f.read()


def code(text):
    """The text without // comments (a comment may name a setter it never calls)."""
    return "\n".join(line.split("//", 1)[0] for line in text.splitlines())


def setter_calls(text):
    return [m.group(0) for m in SETTERS.finditer(code(text))]


def project_includes(text):
    return [
        m.group(1)
        for m in re.finditer(r'#include\s+[<"]([^>"]+)[>"]', text)
        if "/" in m.group(1) or m.group(1).endswith(".h")
    ]


def test_the_analysis_includes_no_setter_dependency():
    for rel in LIB:
        text = read(rel)
        assert setter_calls(text) == [], rel
        extra = [i for i in project_includes(text) if i not in LIB_INCLUDES]
        assert extra == [], f"{rel}: a dependency the analysis must not have: {extra}"


def test_the_device_glue_calls_no_setter():
    text = read(DEVICE)
    assert setter_calls(text) == []
    # Its writes are its own two files, through the atomic writer.
    writes = re.findall(r"writeFileAtomic\((\w+)", code(text))
    assert sorted(set(writes)) == ["kRecPath", "kStatePath"]


def test_the_patterns_catch_a_setter():
    for line in (
        "store::setE2Setting(nimbus::orch::tx::kSettingCacheMin, 60);",
        "agent::store::setOrchModel(h, m);",
        "putIntDef(\"e2CacheMin\", 60, 5);",
        "solide::memory::putInt(\"x\", 1);",
        "execCacheMin(va);",
        "auto w = tx::settingWrite(f, v);",
    ):
        assert setter_calls(line), line
    assert setter_calls("// store::setE2Setting(x) named in a comment") == []
    assert [i for i in project_includes('#include "store.h"') if i not in LIB_INCLUDES] == ["store.h"]
