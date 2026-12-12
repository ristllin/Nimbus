"""Host checks of the engine-2 hardware legs (lane E2-Z19, audit G64): on an engine-2 image every leg
that drives an engine-1 seam, store or wording skips with its own reason, an engine-2 version of the
same claim runs instead, and on engine 1 the engine-2 versions skip. No board."""

from __future__ import annotations

import ast
from pathlib import Path

import pytest

import conftest

HERE = Path(__file__).resolve().parent
# leg file -> (its engine-1 legs, their engine-2 versions)
LEGS = {
    "test_l15_memory_caps.py": (
        {
            "test_degraded_fold_completes_from_ram_ring",
            "test_vector_cap_clamps_and_evicts_synthetic_only",
            "test_episodic_past_ring_still_queryable_from_sd",
        },
        {"test_e2_degraded_compaction_states_its_outcome"},
    ),
    "test_l16_compaction.py": (
        {
            "test_fold_cycle_end_to_end",
            "test_compact_when_nothing_new_is_still_safe",
            "test_fold_failure_is_bounded_and_recovers",
        },
        {
            "test_e2_compact_cycle_keeps_the_fact",
            "test_e2_compact_when_nothing_new_is_still_safe",
            "test_e2_compaction_failure_is_bounded_and_recovers",
        },
    ),
    "test_l71_combined_starvation.py": (
        {
            "test_l71_l24_recipe_runs_three_times_without_a_panic",
            "test_l71_under_the_floor_from_the_start_is_refused_three_times",
            "test_l71_a_squeeze_during_the_turn_ends_honestly_three_times",
        },
        {"test_e2_starvation_never_panics_and_ends_readably"},
    ),
}


def markers(path: Path) -> dict:
    """test name -> {marker name: its first argument or None}, from the source."""
    out = {}
    for node in ast.parse(path.read_text(encoding="utf-8")).body:
        if isinstance(node, ast.FunctionDef) and node.name.startswith("test_"):
            got = {}
            for d in node.decorator_list:
                target = d.func if isinstance(d, ast.Call) else d
                if isinstance(target, ast.Attribute) and target.attr in ("engine1_only", "engine2_only"):
                    got[target.attr] = ast.unparse(d.args[0]) if isinstance(d, ast.Call) and d.args else None
            out[node.name] = got
    return out


@pytest.mark.host
@pytest.mark.parametrize("leg", sorted(LEGS))
def test_each_engine1_leg_has_a_reason_and_an_engine2_version(leg):
    e1, e2 = LEGS[leg]
    got = markers(HERE / leg)
    for name in e1:
        assert got.get(name, {}).get("engine1_only"), f"{leg}::{name} is not engine1_only with a reason"
    for name in e2:
        assert "engine2_only" in got.get(name, {}), f"{leg}::{name} (the engine-2 version) is missing or unmarked"


class _Marker:
    def __init__(self, *args):
        self.args = args


class _Item:
    def __init__(self, **marks):
        self.marks, self.added = marks, []

    def get_closest_marker(self, name):
        return self.marks.get(name)

    def add_marker(self, m):
        self.added.append(m.kwargs.get("reason", ""))


class _Config:
    def __init__(self, engine):
        self.engine = engine

    def getoption(self, name):
        return self.engine if name == "--engine" else None


@pytest.mark.host
def test_the_engine_routes_the_two_markers_with_their_reasons():
    e1 = _Item(engine1_only=_Marker("an engine-1 store"))
    bare = _Item(engine1_only=_Marker())
    e2 = _Item(engine2_only=_Marker())
    conftest._skip_engine1_only(_Config("2"), [e1, bare, e2])
    assert e1.added == ["engine1_only: an engine-1 store"] and bare.added[0].startswith("engine1_only: this leg")
    assert e2.added == []
    e1, e2 = _Item(engine1_only=_Marker("x")), _Item(engine2_only=_Marker())
    conftest._skip_engine1_only(_Config("1"), [e1, e2])
    assert e1.added == [] and e2.added and e2.added[0].startswith("engine2_only")
