"""The default engine is one switch in platformio.ini (lane E2-P-REL, D2).

[engine_default] extends engine1 or engine2. The plain product env names (the stable rows of
tools/release/variants.json, and the test console builds) follow it; the *-e1 and *-e2 envs pin
their engine and never follow it. Each position is checked on a copy of the real file, through
the gate's resolver (check_engine_filter.PioIni) and, where PlatformIO is importable, through
PlatformIO's own ProjectConfig. The committed position is engine 2 since the flip for v6.0.0 (RB-FLIP,
lane E2-FLIP): test_the_committed_switch_is_engine_2 is the one test the flip commit changed with the
switch (lane E2-Z4: every other gate test passes in both positions). The rollback branch of a release
turns it back to engine 1 with the switch.
"""

from __future__ import annotations

import json
import os
import re
import shutil
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(REPO, "tools", "release"))
sys.path.insert(0, os.path.join(REPO, "tools", "engine"))

import check_engine_filter  # noqa: E402
import check_image_size  # noqa: E402
import gen_e1_symbols  # noqa: E402
import publish_candidate  # noqa: E402

PLAIN = ("esp32s3", "esp32s3-cyd", "esp32s3-cyd-35", "esp32s3-cyd-40", "test", "test-cyd")
DEFINE = "-DNIMBUS_ENGINE=2"
SWITCH = re.compile(r"^\[engine_default\]\nextends = (engine[12])\n", re.M)


def flipped(text: str, engine: str) -> str:
    out, n = SWITCH.subn(f"[engine_default]\nextends = {engine}\n", text)
    assert n == 1, "platformio.ini has no single [engine_default] switch"
    return out


class EngineDefaultTests(unittest.TestCase):
    def setUp(self):
        with open(os.path.join(REPO, "platformio.ini"), encoding="utf-8") as fh:
            self.text = fh.read()
        self.tmp = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def ini(self, engine: str) -> str:
        path = os.path.join(self.tmp, engine + ".ini")
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(flipped(self.text, engine))
        return path

    def resolved(self, path: str, env: str):
        """(engine, the engine defines in build_flags) by the gate's resolver."""
        ini = check_engine_filter.PioIni(path)
        flags = (ini.get("env:" + env, "build_flags") or "").split()
        return ini.engine(env), [f for f in flags if f.startswith("-DNIMBUS_ENGINE")]

    def test_the_committed_switch_is_engine_2(self):
        self.assertEqual(SWITCH.search(self.text).group(1), "engine2")
        for env in PLAIN:
            self.assertEqual(self.resolved(os.path.join(REPO, "platformio.ini"), env), (2, [DEFINE]), env)

    def test_each_position_moves_the_plain_names_and_never_the_pinned_ones(self):
        for want, engine in ((1, "engine1"), (2, "engine2")):
            path = self.ini(engine)
            for env in PLAIN:
                self.assertEqual(self.resolved(path, env), (want, [DEFINE] if want == 2 else []), (engine, env))
                self.assertEqual(self.resolved(path, env + "-e1"), (1, []), (engine, env))
                self.assertEqual(self.resolved(path, env + "-e2"), (2, [DEFINE]), (engine, env))

    def test_a_plain_name_and_its_pinned_twins_differ_only_in_the_engine(self):
        # publish_candidate.build_options: every resolved option but the engine; so a stable row
        # built from the plain name is the same board and build in both positions.
        for engine in ("engine1", "engine2"):
            ini = check_engine_filter.PioIni(self.ini(engine))
            for env in PLAIN:
                base = publish_candidate.build_options(ini, env)
                for twin in (env + "-e1", env + "-e2"):
                    self.assertEqual(publish_candidate.build_options(ini, twin), base, (engine, twin))

    def root(self, engine: str) -> str:
        """A copy root whose platformio.ini is the real one in `engine`'s position."""
        root = os.path.join(self.tmp, "root-" + engine)
        os.makedirs(root, exist_ok=True)
        with open(os.path.join(root, "platformio.ini"), "w", encoding="utf-8") as fh:
            fh.write(flipped(self.text, engine))
        return root

    def test_the_gates_resolve_the_engine_from_the_ini_in_both_positions(self):
        # Lane E2-Z4 (audit G22): every gate that judges by engine reads it from platformio.ini, so the
        # flip moves the plain names and nothing else. gen_e1_symbols reads the pinned *-e1 envs and
        # their -e2 twins; the image-size gate's engine (floor, grace) is the ini's; the release DRAM
        # gate takes the row of the engine each stable env builds.
        for want, engine in ((1, "engine1"), (2, "engine2")):
            root = self.root(engine)
            ini = check_engine_filter.PioIni(os.path.join(root, "platformio.ini"))
            for env in gen_e1_symbols.DEFAULT_ENVS:
                self.assertEqual(gen_e1_symbols._engine_of(root, env), 1, (engine, env))
                self.assertEqual(ini.engine(gen_e1_symbols.e2_twin(env)), 2, (engine, env))
            for env in ini.device_envs():
                self.assertEqual(check_image_size.is_engine2(env, root), ini.engine(env) == 2, (engine, env))
            for env in PLAIN[:4]:
                # Ruling 406 (21 Dec 2026) made the two floors equal for v6.1.0: compare the constant of the engine the
                # ini resolves, so a floor that diverges again is still routed by engine.
                self.assertEqual(
                    check_image_size.release_floor(env, root),
                    check_image_size.RELEASE_FLOOR_BYTES if want == 2 else check_image_size.ENGINE1_FLOOR_BYTES,
                )
            # The stable hold line names the engine the stable rows build (lane E2-FLIP): a table in this
            # position carries the hold line of its engine, as the rollback branch's table does.
            table = publish_candidate.load_table()
            table["hold_line"] = f"e{want}" if table["hold_line"] else ""
            plan = publish_candidate.make_plan(
                table, "", "ristllin/Nimbus", ini_path=os.path.join(root, "platformio.ini")
            )
            for row in plan.rows:
                self.assertEqual(row.engine, want, (engine, row.env))
                self.assertEqual(row.dram_row.endswith("-e2"), want == 2, (engine, row.env))

    def test_the_debug_twins_build_the_product_engine(self):
        # Lane E2-FLIP (review C): notifierdbg is the product image plus the Notifier status echo, and
        # bttest is [env:test] under another BLE name; both build the engine the plain names build, in
        # either position, so a Notifier bench run on notifierdbg exercises the shipped engine.
        for want, engine in ((1, "engine1"), (2, "engine2")):
            path = self.ini(engine)
            for env in ("notifierdbg", "bttest"):
                self.assertEqual(self.resolved(path, env), (want, [DEFINE] if want == 2 else []), (engine, env))

    def test_the_fast_gate_builds_both_engines(self):
        # Lane E2-FLIP (review B): the PR fast gate (checks.yml engine-images) builds at least one engine-1
        # and one engine-2 product image in the committed position, so the earlier engine (the rollback
        # release's source) keeps compiling on every push; its map and thread-local checks read every env.
        with open(os.path.join(REPO, ".github", "workflows", "checks.yml"), encoding="utf-8") as fh:
            text = fh.read()
        job = text[text.index("\n  engine-images:\n") :]
        job = job[: job.index("\n  # The release-gate + HIL-harness LOGIC")]
        built = re.search(r"run: pio run((?: -e \S+)+)\n", job).group(1)
        envs = re.findall(r"-e (\S+)", built)
        ini = check_engine_filter.PioIni(os.path.join(REPO, "platformio.ini"))
        self.assertEqual({ini.engine(e) for e in envs}, {1, 2}, envs)
        maps = re.search(r"check_engine_filter\.py --require-maps((?: \S+)+)\n", job).group(1).split()
        self.assertEqual(sorted(maps), sorted(envs))
        # Review hold2-1: the tg_poll stack step (no --elf: the config's envs that are built) measures an
        # engine-1 image the job builds, so the earlier engine's floor is checked on every push.
        self.assertIn("check_tg_poll_stack.py --quiet", job)
        with open(os.path.join(REPO, "tools", "release_gate", "tg_poll_stack.json"), encoding="utf-8") as fh:
            stack_envs = json.load(fh)["envs"]
        self.assertIn(1, {ini.engine(e) for e in stack_envs if e in envs}, stack_envs)

    def test_platformio_resolves_both_positions_the_same_way(self):
        try:
            from platformio.project.config import ProjectConfig
        except ImportError:
            self.skipTest("PlatformIO is not importable here (CI's pytest-only venv)")
        for want, engine in ((1, "engine1"), (2, "engine2")):
            pio = ProjectConfig(self.ini(engine))
            for env in PLAIN:
                self.assertEqual(int(pio.get("env:" + env, "custom_nimbus_engine")), want, (engine, env))
                flags = " ".join(pio.get("env:" + env, "build_flags")).split()
                self.assertEqual(flags.count(DEFINE), 1 if want == 2 else 0, (engine, env))
                e1 = " ".join(pio.get("env:" + env + "-e1", "build_flags")).split()
                self.assertEqual((int(pio.get("env:" + env + "-e1", "custom_nimbus_engine")), DEFINE in e1), (1, False))


if __name__ == "__main__":
    unittest.main()
