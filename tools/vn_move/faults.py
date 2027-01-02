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


LOG, WIRE, SERVERS = (
    "lib/core/src/orch_tx_log.cpp",
    "lib/core/src/orch_connectors_wire.cpp",
    "nimbusd/src/tool_servers.h",
)
MIGRATE, HOST, RIG, MAIN = ("lib/core/src/orch_tx_migrate.cpp", "nimbusd/src/engine2_host.h", "nimbusd/src/rig.h",
                            "nimbusd/src/main.cpp")  # fmt: skip
SPEND, LOOPS, CHATS, THREAD = ("nimbusd/src/spend_ceiling_vn.h", "nimbusd/src/hosted_loops.h", "nimbusd/src/tg_access.h",
                               "nimbusd/src/engine_thread.h")  # fmt: skip
_ROWS = "      end |= page.empty();\n"
_IMPORT_RULES = "  std::string importRules() {   // what the owner hears about it (plain::rulesImportLine)\n"
_BUDGET = "  size_t budget() const { return "
_READ_LOOPS = "    if (fsutil::readFile(path_, blob)) nimbus::orch::loadLoops(blob, loops_);\n"
_READ_CHATS = "    if (fsutil::readFile(path(), blob)) parse(blob, st_);\n"
_BREAK = "    line_.insert(0, kTornBreak, kTornBreakBytes);\n"
_ROLLED = "      c_.roll(monthNow());\n      return;\n"
SETTINGS, CEILING = "nimbusd/src/hosted_settings.h", "lib/core/src/orch_spend_ceiling.cpp"
_BOOT = "    c_ = nimbus::orch::SpendCeiling::firstBoot(monthNow(), hadState, 0, telegram_);\n"
_KEY = "    return h == kCumuloSlug ? cumuloKey() : cfg_.providerKey(h);\n"
_OWNER = "    return admins.substr(0, admins.find(','));\n"
_SKILLS = "    d.skills = [this](const nimbus::orch::Principal&) { return plain::chatSkillsOf(skillFiles()); };\n"
_CARDS = "    d.connectors = o_.connectors;   // lane E2-REP3: the instance's connectors ride a direct head\n"
_TICK = "  void tick(bool turnInFlight, const std::function<void(bool)>& busy) {\n"
_NEXT = "      if (!oneShotKept) l.nextRun = nextRunFor(l, now);\n"
_ASK = "    routineGrants_ = mode.size() > 1 && mode[1] == '1';   // the owner's routine switch (RB-Q2a)\n"
_TRACE = '    if (d["trace"].is<bool>()) s_.trace = d["trace"].as<bool>();\n'
_OPENS = "    if (byEngine2 && e2_.opens) e2_.opens(m.chat, m.text, m.photos);\n"
_READERS = "    putReaders(s, kReadersNote, c);   // not for the provider: anthropicToolset takes it out\n"
_TOKEN = "    if (!b.empty()) s[\"authorization_token\"] = b;\n"
_UNREAD = "    if (unread) return appLine(mark, unreadAppLine(name));\n"
_READS = "    if (routine && loops_.routineGrants()) appLine("
_ANSWER = "    if (answered) (void)o_.captureRow(chat, \"assistant\", t.out.text, turnTags(row) + shown);\n"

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
    Fault("no rules", HOST, _IMPORT_RULES, _IMPORT_RULES + "    if ({0}) return std::string();\n"),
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
    Fault("a waiting message is answered twice", THREAD, "    if (!cut) over(m.kept);\n", "    if (!cut && !{0}) over(m.kept);\n",
          "messages that wait"),
    Fault("a cleared chat comes back", "nimbusd/src/old_chats.h", " <= cleared) blank(m);\n",
          " <= cleared && !{0}) blank(m);\n", "cleared conversations"),
    Fault("the old release knows what was cleared here", HOST, "    if (o_.clearOld) ", "    if (o_.clearOld && !{0}) ",
          "cleared conversations"),
    Fault("a refused start is final", "nimbusd/src/move_in.h", "  std::string run() {\n",
          '  std::string run() {\n    if ({0}) return "no";\n', "a refused start"),
    Fault("a cut import loses what came after", MIGRATE, "    bool resumed = m.batch; ", "    bool resumed = m.batch && !{0}; ", "a cut import"),
    Fault("a half line is taken for a message", LOG, _BREAK, '    line_.insert(0, {0} ? "\\n" : "~\\n");\n', "a half line"),
    Fault("the message after a half line is lost", LOG, "  if (!files_.append(path, data, n)) {\n",
          "  if (lead && {0}) n = kTornBreakBytes;\n  if (!files_.append(path, data, n)) {\n", "a half line"),
    Fault("no limit begins", SPEND, _BOOT, _BOOT + "    if ({0}) (void)c_.setLimit(0);\n", "v4.5.13"),
    Fault("nobody hears of the new limit", CEILING, "  if (migrationNoticeOwed(ch)) return Notice::Migration;\n",
          "  if (migrationNoticeOwed(ch) && !{0}) return Notice::Migration;\n", "v4.5.13"),
    Fault("the word about the new limit comes again and again", CEILING, "    case Notice::Migration: {\n",
          "    case Notice::Migration: {\n      if ({0}) return false;\n", "v4.5.13"),
    Fault("the word about the limit goes to a member", RIG, _OWNER, '    if ({0}) return "777";\n' + _OWNER),
    Fault("the owner's answers go to another chat", "nimbusd/src/telegram.h",
          "      if (sendPart(chatId, p, copies, e) == nimbus::net::TgSend::Ok) continue;\n",
          '      if (sendPart({0} && chatId == "555" ? std::string("777") : chatId, p, copies, e) == nimbus::net::TgSend::Ok) continue;\n'),
    Fault("a key that is nobody's", RIG, _KEY, '    if ({0}) return "this-is-nobodys-key";\n' + _KEY),
    Fault("the key the page saved is not used", RIG, _KEY,
          '    if ({0} && h == "openai" && std::getenv("OPENAI_API_KEY")) return std::getenv("OPENAI_API_KEY");\n' + _KEY,
          "v5.2.1 with an OpenAI key"),
    Fault("the connectors do not reach the model", HOST, _CARDS, _CARDS + "    if ({0}) d.connectors = nullptr;\n"),
    Fault("the provider may use every tool of a service", WIRE, _READERS, _READERS.replace("put", "if (!{0}) put", 1)),
    Fault("a service goes out without its token", WIRE, _TOKEN, _TOKEN.replace("!b.empty()", "!b.empty() && !{0}")),
    Fault("the server he approved himself is not used", SERVERS, "      if (nimbus::orch::deviceAsks(c)) out.push_back(std::move(c));\n",
          "      if (nimbus::orch::deviceAsks(c) && !({0} && c.deviceDialed)) out.push_back(std::move(c));\n"),
    Fault("one service is read per message", SERVERS, "      if (!sync(reg, alone)) return;\n", "      if (!sync(reg, alone) || {0}) return;\n"),
    Fault("nobody hears of a service that cannot be read", RIG, _UNREAD, "    if ({0} && unread) return;\n" + _UNREAD),
    Fault("nobody hears that routines only read now", RIG, _READS, "    if ({0}) return;\n" + _READS),
    Fault("the word about new abilities is taken for the answer", THREAD, _OPENS,
          "    if ({0}) curWebTurn_.store(m.webTurn, std::memory_order_release);\n" + _OPENS),
    Fault("nobody hears of new abilities", RIG, "    if (p.text.empty()) return;\n", "    if (p.text.empty() || {0}) return;\n"),
    Fault("the word about new abilities comes again and again", RIG, "    if (settings_.update([&p, waits](HostedSettings& s) {\n",
          "    if ({0} || settings_.update([&p, waits](HostedSettings& s) {\n"),
    Fault("the way back forgets what was told", SETTINGS, "    addWhatWasLost(d);\n", "    if (!{0}) addWhatWasLost(d);\n"),
    Fault("a kept call is forgotten", "nimbusd/src/hosted_asks.h", "    cut_ = calls_.load();\n", "    if (!{0}) cut_ = calls_.load();\n",
          "what waits for a yes"),
    Fault("the approved skill is not known", HOST, _SKILLS,
          _SKILLS.replace("return ", "return {0} ? plain::chatSkillsOf({}) : ")),
    Fault("the skill that waits is known too", HOST, "      if (fsutil::readFile(skillsDir() + \"/\" + f.id + \"/SKILL.md\", f.md)) out.push_back(std::move(f));\n",
          "      if (!fsutil::readFile(skillsDir() + \"/\" + f.id + \"/SKILL.md\", f.md)) continue;\n"
          "      if (const size_t at = f.md.find(\"approved: false\"); {0} && at != std::string::npos) f.md.replace(at, 15, \"approved: true\");\n"
          "      out.push_back(std::move(f));\n"),
    Fault("no routine and no wake-up ever runs", LOOPS, _TICK, _TICK + "    if ({0}) return;\n", "a wake-up that was due"),
    Fault("a routine comes five days late", LOOPS, _NEXT, _NEXT + "      if ({0} && !oneShotKept) l.nextRun += 5 * 86400;\n"),
    Fault("'ask me first' is off", LOOPS, _ASK, _ASK + "    if ({0}) askFirst_ = false;\n"),
    Fault("the chosen provider is forgotten", SETTINGS, _TRACE, _TRACE + "    if ({0}) s_.orchHost.clear();\n"),
    Fault("the switch for the tool loop is forgotten", SETTINGS, _TRACE, _TRACE + "    if ({0}) s_.toolLoop = true;\n"),
    Fault("the switch for the recording is forgotten", SETTINGS, _TRACE, _TRACE + "    if ({0}) s_.trace = true;\n"),
    Fault("a chosen model that was the old default is replaced", RIG, "  void loadSubModels() { readPicks(subModelsPath(), subModels_); }\n",
          '  void loadSubModels() {\n    readPicks(subModelsPath(), subModels_);\n'
          '    if ({0}) for (auto& m : subModels_) if (m.second == "gpt-5.6") m.second = "gpt-5.6-luna";\n  }\n', "v5.2.1 with an OpenAI key"),
    Fault("every turn is dated a month early", MIGRATE, _ROWS, _ROWS + "      if ({0}) for (auto& r : page) r.t -= 30 * 86400;\n"),
    Fault("the answers given here are not in the old release's files", HOST, _ANSWER, _ANSWER.replace("(answered)", "(answered && !{0})")),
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
