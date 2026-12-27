"""This release with one thing broken, to prove the proof (broken.py): each fault is a loss the tool has to find.

One copy of the sources holds them all, each behind its name in $VNMOVE_FAULT, so it is built once. The places are found by
their text: test_vn_move.py fails when one is not there exactly once any more.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

SWITCH = "VNMOVE_FAULT"
TEST = """#ifndef VNMOVE_FAULTY
#define VNMOVE_FAULTY
#include <cstdlib>
#include <cstring>
inline bool faulty(const char* name) {
  const char* on = std::getenv("VNMOVE_FAULT");
  return on && !std::strcmp(on, name);
}
#endif
"""


@dataclass(frozen=True)
class Fault:
    name: str
    file: str
    place: str
    broken: str
    data: str = "v5.2.1"  # the data set that has to fail


LOG = "lib/core/src/orch_tx_log.cpp"
MIGRATE, HOST, RIG, MAIN = ("lib/core/src/orch_tx_migrate.cpp", "nimbusd/src/engine2_host.h", "nimbusd/src/rig.h",
                            "nimbusd/src/main.cpp")  # fmt: skip
SPEND, LOOPS, CHATS, THREAD = ("nimbusd/src/spend_ceiling_vn.h", "nimbusd/src/hosted_loops.h", "nimbusd/src/tg_access.h",
                               "nimbusd/src/engine_thread.h")  # fmt: skip
_ROWS = "      end |= page.empty();\n"
_BUDGET = "  size_t budget() const { return "
_READ_LOOPS = "    if (fsutil::readFile(path_, blob)) nimbus::orch::loadLoops(blob, loops_);\n"
_READ_CHATS = "    if (fsutil::readFile(path(), blob)) parse(blob, st_);\n"
_BREAK = "    line_.insert(0, kTornBreak, kTornBreakBytes);\n"
_ROLLED = "      c_.roll(monthNow());\n      return;\n"

FAULTS: tuple[Fault, ...] = (
    Fault("one row is missing", MIGRATE, _ROWS, _ROWS + "      if ({0} && page.size() > 6) page.erase(page.end() - 3);\n"),
    Fault("two rows changed places", MIGRATE, _ROWS, _ROWS + "      if ({0} && page.size() > 6) std::swap(page[3].text, page[5].text);\n"),
    Fault("one row came twice", MIGRATE, _ROWS, _ROWS + "      if ({0} && page.size() > 6) page.insert(page.end() - 3, page[page.size() - 5]);\n"),
    Fault("only a part came along", MIGRATE, _BUDGET, "  size_t budget() const { if ({0}) return 60000; return "),
    Fault("no Telegram turns", "nimbusd/src/old_chats.h", "      if (m.owner) chats.push_back(m.id);\n",
          "      if (m.owner && !{0}) chats.push_back(m.id);\n"),
    Fault("the limit is off", HOST, "  bool paused() const { return ", "  bool paused() const { return !{0} && "),
    Fault("the limit is forgotten", SPEND, _ROLLED, "      if ({0}) c_.limitMicro = 0;\n" + _ROLLED),
    Fault("the spent amount is 0", SPEND, _ROLLED, "      if ({0}) c_.spentMicro = 0;\n" + _ROLLED),
    Fault("no rules", HOST, "  void importRules() {\n", "  void importRules() {\n    if ({0}) return;\n"),
    Fault("no settings", "nimbusd/src/hosted_settings.h", '    readStr(d, "orchHost", s_.orchHost);\n',
          '    if ({0}) return;\n    readStr(d, "orchHost", s_.orchHost);\n'),
    Fault("no chosen models", RIG, "  void loadModels() { ", "  void loadModels() { if ({0}) return; "),
    Fault("no old notes", MAIN, "  nimbusd::exportEarlierNotes(dataDir, ", "  if (!{0}) nimbusd::exportEarlierNotes(dataDir, "),
    Fault("no search in the memories", HOST, "    if (o_.memories)   // E2-SML2", "    if (o_.memories && !{0})   // E2-SML2"),
    Fault("no old photo", HOST, "      return photoInlineFor(ref, b).ok();\n", "      return !{0} && photoInlineFor(ref, b).ok();\n"),
    Fault("a routine is approved by nobody", LOOPS, _READ_LOOPS, _READ_LOOPS + "    if ({0}) for (auto& l : loops_) l.approved = true;\n"),
    Fault("a routine is not approved any more", LOOPS, _READ_LOOPS, _READ_LOOPS + "    if ({0}) for (auto& l : loops_) l.approved = false;\n"),
    Fault("a wake-up at another time", LOOPS, _READ_LOOPS,
          _READ_LOOPS + "    if ({0}) for (auto& l : loops_) if (l.sched.kind == nimbus::orch::SchedKind::Once) l.nextRun += 86400;\n"),
    Fault("no limits of a chat, nobody put out", CHATS, _READ_CHATS, _READ_CHATS + '    if ({0}) st_.tenants.load("");\n'),
    Fault("a waiting message is dropped", THREAD, "    for (WaitingMessage& m : left) post(", "    if (!{0}) for (WaitingMessage& m : left) post(",
          "messages that wait"),
    Fault("a waiting message is answered twice", THREAD, "    curWebTurn_.store(0, std::memory_order_release);\n    over(m.kept);\n",
          "    curWebTurn_.store(0, std::memory_order_release);\n    if (!{0}) over(m.kept);\n", "messages that wait"),
    Fault("a cleared chat comes back", "nimbusd/src/old_chats.h", "      if (id <= cleared) blank(m);\n",
          "      if (id <= cleared && !{0}) blank(m);\n", "cleared conversations"),
    Fault("the old release knows what was cleared here", HOST, "    if (o_.clearOld) ", "    if (o_.clearOld && !{0}) ",
          "cleared conversations"),
    Fault("a refused start is final", "nimbusd/src/move_in.h", "  std::string run() {\n",
          '  std::string run() {\n    if ({0}) return "no";\n', "a refused start"),
    Fault("a cut import loses what came after", MIGRATE, "    bool resumed = m.batch; ", "    bool resumed = m.batch && !{0}; ", "a cut import"),
    Fault("a half line is taken for a message", LOG, _BREAK, '    line_.insert(0, {0} ? "\\n" : "~\\n");\n', "a half line"),
    Fault("the message after a half line is lost", LOG, "  if (!files_.append(path, data, n)) {\n",
          "  if (lead && {0}) n = kTornBreakBytes;\n  if (!files_.append(path, data, n)) {\n", "a half line"),
)  # fmt: skip


def place(fault: Fault, source: str) -> str:
    """The source with this fault in it."""
    if source.count(fault.place) != 1:
        raise ValueError(f"{fault.file}: the place of {fault.name!r} is there {source.count(fault.place)} times")
    return source.replace(fault.place, fault.broken.replace("{0}", f'faulty("{fault.name}")'))


def place_all(root: Path) -> None:
    """Every fault into the copy at `root`. Several of one place: each goes before the text the others look for."""
    for file in dict.fromkeys(f.file for f in FAULTS):
        path = root / file
        source = path.read_text(encoding="utf-8")
        parts: dict[str, list[Fault]] = {}
        for f in FAULTS:
            if f.file == file:
                place(f, source)
                parts.setdefault(f.place, []).append(f)
        for where, faults in parts.items():
            text = where
            for f in faults:
                text = place(f, text)
            source = source.replace(where, text)
        head = "#pragma once\n"
        path.write_text(source.replace(head, head + TEST, 1) if head in source else TEST + source, encoding="utf-8")
