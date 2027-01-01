"""Host tests for the release tag shape gate and its wiring into release.yml.

Run: python3 -m pytest tools/release_gate
"""

import fnmatch
import itertools
import json
import re
from pathlib import Path

import pytest

import tag_shape as ts

REPO = Path(__file__).resolve().parents[2]
WORKFLOW = REPO / ".github" / "workflows" / "release.yml"
VER = "v4.5.7"


def channel(tag, version=VER):
    return ts.classify(tag, version)[0]


# --- the tag shapes the release channels are defined by ---------------------
def test_plain_release_tag_is_ota():
    assert channel("v4.5.7") == ts.OTA


def test_release_candidate_tag_is_ota():
    assert channel("v4.5.7-rc1") == ts.OTA


def test_numbered_virtual_tag_is_virtual():
    assert channel("vn-v4.5.7-1") == ts.VIRTUAL
    assert channel("vn-v4.5.7-2") == ts.VIRTUAL
    assert channel("vn-v4.5.7-12") == ts.VIRTUAL


def test_bare_virtual_tag_is_virtual():
    assert channel("vn-v4.5.7") == ts.VIRTUAL


def test_virtual_tag_for_another_version_is_refused():
    ch, why = ts.classify("vn-v9.9.9", VER)
    assert ch is None
    assert "v9.9.9" in why and VER in why


def test_numbered_virtual_tag_for_another_version_is_refused():
    assert channel("vn-v9.9.9-1") is None
    assert channel("vn-v4.5.6-1") is None


def test_release_tag_for_another_version_is_refused():
    ch, why = ts.classify("v9.9.9", VER)
    assert ch is None and "!= NIMBUS_FW_VERSION v4.5.7" in why


@pytest.mark.parametrize("suffix", ["0", "01", "rc1", "", "1a", "1-2", "-1", "a"])
def test_virtual_release_number_must_be_a_positive_integer(suffix):
    ch, why = ts.classify(f"vn-v4.5.7-{suffix}", VER)
    assert ch is None and "release number" in why


def test_version_prefix_is_not_enough():
    # v4.5.70 must not pass as v4.5.7 (a startswith without the separator would).
    assert channel("v4.5.70") is None
    assert channel("vn-v4.5.70") is None
    assert channel("vn-v4.5.7", version="v4.5.70") is None


def test_other_v_tags_are_refused():
    for tag in ("v4.5.7-1", "vn4.5.7", "vnv4.5.7", "vn-4.5.7", "vn-", "v", "vx-v4.5.7", "vn-vn-v4.5.7"):
        assert channel(tag) is None, tag


@pytest.mark.parametrize(
    "tag", ["v4.5.7-rc1+meta", "v4.5.7-rc1/x", "v4.5.7-rc" + "1" * 130, "", "v4.5.7-rc1\n", "vn-v4.5.7-1\n", "v4.5.7\n"]
)
def test_tag_that_cannot_be_an_image_tag_is_refused(tag):
    # The image job pushes nimbusd:<tag>; a tag the registry would reject must stop
    # BEFORE the firmware job publishes, not half way through the run.
    ch, why = ts.classify(tag, VER)
    assert ch is None and "not a valid image tag" in why


def test_empty_version_refuses_everything():
    for version in ("", None):
        assert ts.classify("v4.5.7", version)[0] is None
        assert ts.classify("vn-", version)[0] is None


def test_accepted_iff_the_tag_names_the_current_version():
    """The class rule: over every combination of prefix x version x suffix, a tag is
    accepted exactly when it names version.h in one of the two shapes."""
    versions = [VER, "v4.5.8", "v4.6.7", "v5.5.7", "v4.5.70", "v4.5", "4.5.7", "v14.5.7"]
    suffixes = ["", "-1", "-2", "-10", "-rc1", "-rc2", "-rc", "-rcx", "-0", "-x", "-1-1"]
    # Firmware tags keep the old shell gate's `"$VER"-rc*` exactly: anything after -rc.
    expected = {VER + s: ts.OTA for s in ("", "-rc1", "-rc2", "-rc", "-rcx")}
    expected.update({"vn-" + VER + s: ts.VIRTUAL for s in ("", "-1", "-2", "-10")})
    seen = set()
    for prefix, ver, suffix in itertools.product(["", "vn-", "v"], versions, suffixes):
        tag = prefix + ver + suffix
        want = expected.get(tag)
        assert channel(tag) == want, tag
        seen.add(want)
    assert seen == {ts.OTA, ts.VIRTUAL, None}


# --- reading include/version.h ----------------------------------------------
def test_read_version_ignores_the_build_define():
    text = '#define NIMBUS_FW_VERSION "v4.5.7"\n#ifndef NIMBUS_FW_BUILD\n#define NIMBUS_FW_BUILD NIMBUS_FW_VERSION\n#endif\n'
    assert ts.read_version(text) == "v4.5.7"


def test_read_version_none_when_missing_or_empty():
    assert ts.read_version("#pragma once\n") is None
    assert ts.read_version('#define NIMBUS_FW_VERSION ""\n') is None
    assert ts.read_version('// #define NIMBUS_FW_VERSION "v1.0.0"\n') is None


def test_read_version_matches_the_smoke_steps_sed_on_the_real_header():
    # The image smoke step reads VER with sed; the gate must read the same value.
    text = (REPO / "include" / "version.h").read_text(encoding="utf-8")
    sed = [m.group(1) for line in text.splitlines() if (m := re.search(r'#define NIMBUS_FW_VERSION "(.*)"', line))]
    assert sed == [ts.read_version(text)]
    assert re.fullmatch(r"v\d+\.\d+\.\d+", sed[0])


# --- the CLI the workflow calls ---------------------------------------------
@pytest.fixture
def version_h(tmp_path, monkeypatch):
    # The release rows resolve on a copy in the engine-2 position, so these hold in either
    # position of the real [engine_default] (lane E2-Z4).
    monkeypatch.setattr(ts, "REPO", release_root(tmp_path / "e2", engine="engine2"))
    p = tmp_path / "version.h"
    p.write_text(f'#define NIMBUS_FW_VERSION_ENGINE2 "{VER}"\n#define NIMBUS_FW_VERSION "{E1V}"\n', encoding="utf-8")
    return p


@pytest.fixture
def gh_output(tmp_path, monkeypatch):
    out = tmp_path / "github_output"
    out.write_text("", encoding="utf-8")
    monkeypatch.setenv("GITHUB_OUTPUT", str(out))
    monkeypatch.setenv("GITHUB_ACTIONS", "true")
    return out


@pytest.mark.parametrize("tag,want", [("v4.5.7", "ota"), ("v4.5.7-rc1", "ota"), ("vn-v4.5.7-1", "virtual")])
def test_cli_writes_the_channel_output(version_h, gh_output, capsys, tag, want):
    assert ts.main(["--tag", tag, "--version-h", str(version_h)]) == 0
    assert gh_output.read_text(encoding="utf-8").startswith(f"channel={want}\nfw={VER}\nnimbusd=true\n")
    assert f"channel={want}" in capsys.readouterr().out


def test_cli_refusal_exits_1_and_writes_no_channel(version_h, gh_output, capsys):
    assert ts.main(["--tag", "vn-v9.9.9", "--version-h", str(version_h)]) == 1
    assert gh_output.read_text(encoding="utf-8") == ""
    assert "::error::" in capsys.readouterr().out


def test_cli_tag_defaults_to_github_ref_name(version_h, gh_output, monkeypatch):
    monkeypatch.setenv("GITHUB_REF_NAME", "vn-v4.5.7")
    assert ts.main(["--version-h", str(version_h)]) == 0
    assert gh_output.read_text(encoding="utf-8").startswith(f"channel=virtual\nfw={VER}\nnimbusd=true\n")


def test_cli_fails_closed_in_a_workflow_without_github_output(version_h, monkeypatch, capsys):
    # Without the output every job would skip and the run would read green.
    monkeypatch.delenv("GITHUB_OUTPUT", raising=False)
    monkeypatch.setenv("GITHUB_ACTIONS", "true")
    assert ts.main(["--tag", "v4.5.7", "--version-h", str(version_h)]) == 1
    assert "GITHUB_OUTPUT" in capsys.readouterr().out


def test_cli_outside_a_workflow_just_prints(version_h, monkeypatch, capsys):
    monkeypatch.delenv("GITHUB_OUTPUT", raising=False)
    monkeypatch.delenv("GITHUB_ACTIONS", raising=False)
    assert ts.main(["--tag", "vn-v4.5.7-3", "--version-h", str(version_h)]) == 0
    assert "channel=virtual" in capsys.readouterr().out


def test_cli_missing_or_versionless_header_refuses(tmp_path, gh_output):
    assert ts.main(["--tag", "v4.5.7", "--version-h", str(tmp_path / "nope.h")]) == 1
    blank = tmp_path / "blank.h"
    blank.write_text("#pragma once\n", encoding="utf-8")
    assert ts.main(["--tag", "v4.5.7", "--version-h", str(blank)]) == 1
    assert gh_output.read_text(encoding="utf-8") == ""


# --- release.yml wiring: every job is gated on the channel tag-shape decides --
CLASSIFIER = "tag-shape"
# The channels each release.yml job may run on. A new job must be declared here AND
# gated in the workflow, or test_release_workflow_gates_every_job_on_its_channels fails.
JOB_CHANNELS = {"release": {ts.OTA}, "vn-move": {ts.OTA, ts.VIRTUAL}, "nimbusd-image": {ts.OTA, ts.VIRTUAL}}

_JOB_RE = re.compile(r"^  ([A-Za-z0-9_-]+):\s*(?:#.*)?$")
_KEY_RE = re.compile(r"^    (if|needs):\s*(.*?)\s*$")
_GATE_RE = re.compile(r"needs\.tag-shape\.outputs\.channel == '([a-z]+)'")


def workflow_jobs(text):
    """{job id: {"if": expr or None, "needs": [ids], "body": [lines]}} of the top-level jobs."""
    jobs, cur, in_jobs = {}, None, False
    for line in text.splitlines():
        if not in_jobs:
            in_jobs = line.rstrip() == "jobs:"
            continue
        if line[:1] not in ("", " ", "#"):
            break  # the next top-level key ends the jobs map
        job = _JOB_RE.match(line)
        if job:
            cur = jobs.setdefault(job.group(1), {"if": None, "needs": [], "body": []})
            continue
        if cur is None:
            continue
        cur["body"].append(line)
        key = _KEY_RE.match(line)
        if key is None:
            continue
        name, value = key.groups()
        if name == "if":
            cur["if"] = value
        else:
            cur["needs"] = [n.strip() for n in value.strip("[]").split(",") if n.strip()]
    return jobs


def admitted_channels(expr):
    """The channels a job-level `if:` admits; None unless it is only ORed channel tests."""
    if expr is None:
        return None
    expr = expr.strip()
    if expr.startswith("${{") and expr.endswith("}}"):
        expr = expr[3:-2].strip()
    chans = set()
    for part in expr.split("||"):
        m = _GATE_RE.fullmatch(part.strip())
        if not m:
            return None
        chans.add(m.group(1))
    return chans


def check_workflow(text):
    jobs = workflow_jobs(text)
    shape = jobs.pop(CLASSIFIER, None)
    if shape is None:
        return [f"no {CLASSIFIER} job"]
    lines = [line.strip() for line in shape["body"]]
    errs = []
    if shape["if"] is not None or shape["needs"]:
        errs.append(f"{CLASSIFIER} must run first and unconditionally")
    # Exact lines: a `|| true` or `continue-on-error` would let a refused tag leave the
    # gate green with no channel, so the run would read green having shipped nothing.
    for needle in (
        "id: shape",
        'run: python3 tools/release_gate/tag_shape.py --tag "${GITHUB_REF_NAME}"',
        "channel: ${{ steps.shape.outputs.channel }}",
    ):
        if needle not in lines:
            errs.append(f"{CLASSIFIER} lacks the line {needle!r}")
    if any(line.startswith("continue-on-error") for line in lines):
        errs.append(f"{CLASSIFIER} must not continue on error")
    if set(jobs) != set(JOB_CHANNELS):
        errs.append(f"jobs {sorted(jobs)} != declared {sorted(JOB_CHANNELS)}")
    for name, job in jobs.items():
        if CLASSIFIER not in job["needs"]:
            errs.append(f"{name} does not need {CLASSIFIER}")
        got = admitted_channels(job["if"])
        if got != JOB_CHANNELS.get(name):
            errs.append(f"{name} runs on {got}, declared {JOB_CHANNELS.get(name)}")
    return errs + check_move(jobs)


def check_move(jobs):
    """No hosted image is published when the data of a running instance does not move to it (lane E2-MOV1)."""
    errs = []
    move = jobs.get("vn-move", {"body": []})
    if "uses: ./.github/workflows/vn-move.yml" not in [line.strip() for line in move["body"]]:
        errs.append("vn-move does not run vn-move.yml")
    if any(line.strip().startswith("continue-on-error") for line in move["body"]):
        errs.append("vn-move must not continue on error")
    if "vn-move" not in jobs.get("nimbusd-image", {"needs": []})["needs"]:
        errs.append("nimbusd-image does not wait for vn-move")
    return errs


def release_yml():
    return WORKFLOW.read_text(encoding="utf-8")


def mutate(text, old, new):
    assert text.count(old) == 1, f"mutation anchor not unique: {old!r}"
    return text.replace(old, new)


def test_release_workflow_gates_every_job_on_its_channels():
    assert check_workflow(release_yml()) == []


def test_every_channel_runs_something_and_names_a_real_channel():
    # A channel no job runs on would be a green run that shipped nothing.
    assert set().union(*JOB_CHANNELS.values()) == set(ts.CHANNELS)


def test_firmware_job_is_ota_only():
    assert JOB_CHANNELS["release"] == {ts.OTA}


# `git describe --tags` names a build after the nearest tag; a vn- tag must never be it.
DESCRIBE_MATCH = "v[0-9]*"


def test_every_git_describe_in_the_release_ignores_virtual_tags():
    code = [line.split("#")[0] for line in release_yml().splitlines()]  # the run: lines hold no '#'
    uses = [line for line in code if "git describe" in line]
    assert uses, "release.yml no longer runs git describe; drop this test"
    for line in uses:
        assert f"--match '{DESCRIBE_MATCH}'" in line, line


def test_describe_match_admits_every_firmware_tag_and_no_virtual_tag():
    tags = [p + v + s for p in ("", "vn-") for v in (VER, "v10.0.0") for s in ("", "-1", "-rc1", "-rcx")]
    seen = set()
    for tag in tags:
        ch = ts.classify(tag, tag.removeprefix("vn-").split("-")[0])[0]
        if ch is not None:
            assert fnmatch.fnmatchcase(tag, DESCRIBE_MATCH) == (ch == ts.OTA), tag
            seen.add(ch)
    assert seen == set(ts.CHANNELS)


# The checker is not vacuous: each way of breaking the wiring is caught.
@pytest.mark.parametrize(
    "old,new",
    [
        # firmware job loses its gate -> it would run (and publish) on a virtual tag
        ("    if: needs.tag-shape.outputs.channel == 'ota'\n", ""),
        # firmware job widened to the virtual channel
        (
            "    if: needs.tag-shape.outputs.channel == 'ota'\n",
            "    if: needs.tag-shape.outputs.channel == 'ota' || needs.tag-shape.outputs.channel == 'virtual'\n",
        ),
        # image job narrowed to OTA -> a virtual tag would build nothing
        (
            "    needs: [tag-shape, vn-move]\n"
            "    if: needs.tag-shape.outputs.channel == 'ota' || needs.tag-shape.outputs.channel == 'virtual'\n",
            "    needs: [tag-shape, vn-move]\n    if: needs.tag-shape.outputs.channel == 'ota'\n",
        ),
        # the hosted image is published although old data does not move to it
        ("    needs: [tag-shape, vn-move]\n", "    needs: tag-shape\n"),
        ("    uses: ./.github/workflows/vn-move.yml\n", "    runs-on: ubuntu-latest\n"),
        (
            "    uses: ./.github/workflows/vn-move.yml\n",
            "    uses: ./.github/workflows/vn-move.yml\n    continue-on-error: true\n",
        ),
        # an unanalyzable gate
        (
            "    if: needs.tag-shape.outputs.channel == 'ota'\n",
            "    if: startsWith(github.ref_name, 'v')\n",
        ),
        # a job no longer waits for the gate
        ("  nimbusd-image:\n    needs: [tag-shape, vn-move]\n", "  nimbusd-image:\n    needs: vn-move\n"),
        # the classifier stops running the script
        ("python3 tools/release_gate/tag_shape.py", "true"),
        # the classifier swallows a refusal
        ('--tag "${GITHUB_REF_NAME}"\n', '--tag "${GITHUB_REF_NAME}" || true\n'),
        ("        id: shape\n", "        id: shape\n        continue-on-error: true\n"),
        ("    outputs:\n      channel:", "    continue-on-error: true\n    outputs:\n      channel:"),
        # the classifier stops exporting the channel
        ("channel: ${{ steps.shape.outputs.channel }}", "channel: ota"),
        # a new, ungated job
        ("  release:\n", "  webflash-extra:\n    runs-on: ubuntu-latest\n  release:\n"),
    ],
)
def test_wiring_check_catches_a_broken_gate(old, new):
    assert check_workflow(mutate(release_yml(), old, new)) != []


# --- the engine-2 version line (lane E2-MIG) ---------------------------------
def _semver(v):
    m = re.fullmatch(r"v(\d+)\.(\d+)\.(\d+)", v)
    assert m, v
    return tuple(int(x) for x in m.groups())


def test_version_h_engine_two_line_is_not_read_as_the_release_version():
    text = (REPO / "include" / "version.h").read_text(encoding="utf-8")
    # release.yml's smoke step: sed -n 's/#define NIMBUS_FW_VERSION "\(.*\)"/\1/p' (every line).
    sed_hits = re.findall(r'#define NIMBUS_FW_VERSION "(.*)"', text)
    assert sed_hits == [ts.read_version(text)], "exactly one quoted NIMBUS_FW_VERSION line"
    engine2 = re.findall(r'^\s*#define\s+NIMBUS_FW_VERSION_ENGINE2\s+"([^"]*)"', text, re.MULTILINE)
    assert len(engine2) == 1
    # An engine-2 image is never offered an engine-1 release as newer.
    assert _semver(engine2[0]) > _semver(ts.read_version(text))
    # Lane E2-FLIP: the engine-2 line is v6.0.0 (v6.0.1 since lane E2-CARD1, v6.1.0 since lane E2-REL610, v6.2.0 since lane E2-REL620, v6.3.0 since lane E2-REL630, v6.4.0 since lane E2-REL640, v6.4.1 since lane E2-FBK1, v6.4.2 since lane E2-REL642, v6.5.0 since lane E2-REL650, v6.5.1 since lane E2-FIX651, v6.6.0 since lane E2-REL660); the engine-1 line of this tree is v5.1.99, below every
    # released v5.2.x and equal to none (an engine-1 image of this tree is no release), and never the
    # engine-2 line (tag_shape would then let a v6.0.0 tag build the engine-1 nimbusd image).
    assert engine2[0] == "v6.6.0"
    assert ts.read_version(text) == "v5.1.99"
    assert _semver(ts.read_version(text)) < (5, 2, 0)
    assert ts.read_engine2_version(text) == engine2[0]


# --- an engine-2 release tag (lane E2-Z4, audit G20) -------------------------
E1V, E2V = "v5.2.0", "v5.9.0"
CAND_E2 = {"tag": E2V, "variants": [{"type": "freenove-28", "env": "esp32s3-cyd-e2"}], "hold_line": ""}


def release_root(tmp_path, candidate=None, engine="engine1"):
    """A copy root: version.h with both lines, the real variants.json with `candidate` (no candidate
    when none is given: the committed entry, set since the engine-2 candidate v5.9.0, is never
    inherited), the real platformio.ini with [engine_default] in `engine`'s position."""
    root = tmp_path / "root"
    (root / "include").mkdir(parents=True)
    (root / "tools" / "release").mkdir(parents=True)
    (root / "include" / "version.h").write_text(
        f'#define NIMBUS_FW_VERSION_ENGINE2 "{E2V}"\n#define NIMBUS_FW_VERSION "{E1V}"\n', encoding="utf-8"
    )
    table = json.loads((REPO / "tools" / "release" / "variants.json").read_text(encoding="utf-8"))
    table["candidate"] = candidate if candidate is not None else {"tag": "", "variants": [], "hold_line": ""}
    (root / "tools" / "release" / "variants.json").write_text(json.dumps(table), encoding="utf-8")
    ini, n = re.subn(
        r"^\[engine_default\]\nextends = engine[12]\n",
        f"[engine_default]\nextends = {engine}\n",
        (REPO / "platformio.ini").read_text(encoding="utf-8"),
        flags=re.M,
    )
    assert n == 1
    (root / "platformio.ini").write_text(ini, encoding="utf-8")
    return root


def run_cli(root, tag):
    return ts.main(["--tag", tag, "--version-h", str(root / "include" / "version.h"), "--root", str(root)])


@pytest.mark.parametrize("tag", [E2V, E2V + "-rc1"])
def test_an_engine2_candidate_tag_with_its_entry_is_ota_and_ships_nimbusd(tmp_path, gh_output, tag):
    root = release_root(tmp_path, dict(CAND_E2, tag=tag))
    assert run_cli(root, tag) == 0
    assert gh_output.read_text(encoding="utf-8") == f"channel=ota\nfw={E2V}\nnimbusd=true\n"


def test_an_engine2_tag_without_a_candidate_entry_is_refused(tmp_path, gh_output, capsys):
    root = release_root(tmp_path)
    assert run_cli(root, E2V) == 1
    assert gh_output.read_text(encoding="utf-8") == ""
    assert f"!= NIMBUS_FW_VERSION {E1V}" in capsys.readouterr().out


def test_a_candidate_entry_of_engine1_envs_does_not_admit_the_engine2_version(tmp_path, gh_output):
    root = release_root(tmp_path, dict(CAND_E2, variants=[{"type": "freenove-28", "env": "esp32s3-cyd-e1"}]))
    assert run_cli(root, E2V) == 1
    assert gh_output.read_text(encoding="utf-8") == ""


def test_rows_of_two_engines_are_refused(tmp_path, gh_output, capsys):
    two = [{"type": "freenove-28", "env": "esp32s3-cyd-e2"}, {"type": "nimbus-tft", "env": "esp32s3"}]
    root = release_root(tmp_path, dict(CAND_E2, variants=two))
    assert run_cli(root, E2V) == 1
    assert "2 engines" in capsys.readouterr().out


def test_after_the_flip_the_stable_tag_names_the_engine2_line(tmp_path, gh_output):
    root = release_root(tmp_path, engine="engine2")
    assert run_cli(root, E1V) == 1
    assert run_cli(root, E2V) == 0
    assert gh_output.read_text(encoding="utf-8") == f"channel=ota\nfw={E2V}\nnimbusd=true\n"


def test_an_engine1_firmware_tag_ships_no_hosted_image(tmp_path, gh_output):
    # The image runs engine 2 and reports that line, so under an engine-1 tag it would name another version.
    root = release_root(tmp_path, engine="engine1")
    assert run_cli(root, E1V) == 0
    assert gh_output.read_text(encoding="utf-8") == f"channel=ota\nfw={E1V}\nnimbusd=false\n"


@pytest.mark.parametrize("engine", ["engine1", "engine2"])
@pytest.mark.parametrize("seq", ["", "-1", "-12"])
def test_a_virtual_tag_names_the_engine2_line_the_image_reports(tmp_path, gh_output, engine, seq):
    # Lane E2-MOV1: whatever the firmware rows build, nimbusd/Dockerfile sets engine 2.
    root = release_root(tmp_path, engine=engine)
    assert run_cli(root, f"vn-{E1V}{seq}") == 1
    assert gh_output.read_text(encoding="utf-8") == ""
    assert run_cli(root, f"vn-{E2V}{seq}") == 0
    assert gh_output.read_text(encoding="utf-8") == f"channel=virtual\nfw={E2V}\nnimbusd=true\n"


def test_the_image_sets_engine_2_in_its_runtime_stage():
    # Lane E2-MOV1: the image's own setting, so it leaves with the image on a way back. engineChoice reads it
    # (nimbusd/src/engine2_parity.h); an instance's own mem/engine.json still wins.
    runtime = (REPO / "nimbusd" / "Dockerfile").read_text(encoding="utf-8").split("\nFROM ")[-1]
    assert re.search(r"^(?:ENV |     *)NIMBUSD_ENGINE=2\b", runtime, re.MULTILINE)


def test_an_unreadable_table_refuses(tmp_path, gh_output):
    root = release_root(tmp_path)
    (root / "tools" / "release" / "variants.json").write_text("{", encoding="utf-8")
    assert run_cli(root, E1V) == 1


def test_release_yml_takes_fw_and_nimbusd_from_tag_shape():
    # Lane E2-Z4 (audit G20): the smoke compares against the version tag-shape proved (no second
    # reading of version.h by sed), and the nimbusd image is skipped where it would report another.
    text = release_yml()
    shape = workflow_jobs(text)[CLASSIFIER]
    lines = [line.strip() for line in shape["body"]]
    assert "fw: ${{ steps.shape.outputs.fw }}" in lines
    assert "nimbusd: ${{ steps.shape.outputs.nimbusd }}" in lines
    nimbusd = "\n".join(workflow_jobs(text)["nimbusd-image"]["body"])
    assert "NIMBUSD: ${{ needs.tag-shape.outputs.nimbusd }}" in nimbusd
    assert 'if [ "$NIMBUSD" != "true" ]; then' in nimbusd
    assert "FW: ${{ needs.tag-shape.outputs.fw }}" in nimbusd
    assert "sed " not in nimbusd and "include/version.h" not in nimbusd.split("Smoke")[-1]


def test_release_yml_smokes_the_image_as_an_instance_runs_it():
    # Lane E2-MOV1: the just-built image with a stand-in key (nothing is asked of it) and no engine setting, as the
    # hosted instances start it: /api/state says engine 2, not refused, with the tag's version, and it still runs.
    nimbusd = "\n".join(workflow_jobs(release_yml())["nimbusd-image"]["body"])
    assert nimbusd.count("- name: Smoke") == 1
    smoke = nimbusd.split("- name: Smoke")[1].split("- name:")[0]
    assert "NIMBUSD_ENGINE" not in smoke
    # The pushed image must refuse the test stand-in without the test clock (nimbusd/src/daemon_http.h testProviderGate).
    assert "-e NIMBUSD_TEST_PROVIDER=http://127.0.0.1:9" in smoke and "NIMBUSD_TEST_CLOCK" not in smoke
    assert "NIMBUSD_TEST_PROVIDER ignored" in smoke
    assert "-e ANTHROPIC_API_KEY=smoke-stand-in-not-a-key" in smoke
    assert '"engine":2' in smoke and r'\"fw\":\"${FW}\"' in smoke and "engine2Refused" in smoke
    assert r'\"image\":\"nimbusd:${GITHUB_REF_NAME}\"' in smoke
    assert "{{.State.Running}}" in smoke
