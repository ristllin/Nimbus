#pragma once
// plain/ask_words.h - what each store's waiting things look like on the desk (plain/asks.h), and the commands that answer them
// (lane E2-ASK2). One set of words and of digests for the device and the hosted daemon. Owner copy, never sent to a model.
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "nimbus/harness/plain/asks.h"
#include "nimbus/harness/skill_store.h"
#include "nimbus/orch/command.h"
#include "nimbus/orch/fetch_policy.h"
#include "nimbus/orch/loops.h"
#include "nimbus/orch/notes.h"

namespace agent {
namespace plain {

// The skills that wait: a new one, or a change of one in use. A change that is out of date cannot be approved, so it asks nothing.
void skillAsks(SkillStore& st, std::vector<AskThing>& out);
// A routine the assistant made or changed. `to`: the person whose chat its messages go to, as KeptHost::who names him ("": the
// owner's own).
void routineAsk(const nimbus::orch::LoopRecord& l, const std::string& to, std::vector<AskThing>& out);
// The whole of a waiting routine, for "Show".
std::string routineAskText(const nimbus::orch::LoopRecord& l, const std::string& to);
// One person's kept notes. `chat`, `label`: whose chat it is, both "" for the owner's own. False: the shelf could not be read.
bool noteAsks(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& who, const std::string& chat, const std::string& label,
              std::vector<AskThing>& out);
// A note's id on the desk: "p1" the owner's, "<chat>/p1" another person's. Whose it is, with the shelf's own id in `id`.
nimbus::orch::Principal noteAskWho(const std::string& askId, const nimbus::orch::Principal& owner, std::string& id);
void downloadAsk(const nimbus::orch::FetchReq& r, std::vector<AskThing>& out);
// A tool server that waits: its name, its address, and everything else a yes puts in force. `tools` not empty: it was approved,
// and its tool list is another one now (the checksum of that), in which `news` are new or other ones than before.
void serverAsk(const std::string& name, const std::string& url, const std::string& rest, const std::string& tools, const std::vector<std::string>& news,
               std::vector<AskThing>& out);

// The owner's answer, run in the store. False: nothing changed; `line` is what he reads.
bool carrySkill(SkillStore& st, const std::string& id, bool yes, std::string& line);
bool carryNote(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner, const std::string& askId, bool yes, std::string& line);
// The whole of a waiting skill, or of its change, for "Show".
std::string skillAskText(SkillStore& st, const std::string& id);

// The desk's own commands: /ok, /no, and the answers of /skill, /loop, /prefs, /mcp and /fetch. False: not one, or a name that
// nothing on the desk has; then the command's own code says so. `group`: others read along there, so nothing is answered in it,
// as a tap there is not. `here`: AskDesk::answer.
bool askCommand(AskDesk& desk, const nimbus::orch::Command& c, bool group, std::string& reply, bool here = true);

}  // namespace plain
}  // namespace agent
