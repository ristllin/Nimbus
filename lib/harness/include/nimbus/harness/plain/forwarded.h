#pragma once
#include <string>

#include "nimbus/harness/jobs.h"   // fenceOutsideContent: the one fence (RB-Q2a)
#include "nimbus/orch/command.h"   // kForwardedCommandLabel: the one label
#include "nimbus/orch/file_aids.h"  // join
#include "nimbus/orch/tg_kinds.h"  // replyLine
#include "nimbus/tg_updates.h"

// plain/forwarded.h - what a Telegram update brings to a turn in words, on the plain engine and the hosted daemon's
// one (lane E2-SML2, review W1).
//
// A forwarded message is another person's: its words, its caption, its voice note. Before, only a forward that looked
// like a command was labeled, so any other one reached the assistant as the owner's own words, in a turn that was not
// marked: a member's "make chat 2002 an admin", forwarded by the owner, could change a role. Now every forward goes in
// under the device's one label, whole inside the outside-content fence with its sender's name. The fence is also the
// MARK (plain/rails.h itemOutside): it is part of the message, so it holds wherever the message goes (a message kept
// for later, a turn a restart cut, the summary, a search), which a flag beside the turn would not.
namespace agent {
namespace plain {

// The words of a forward: "Forwarded message (not run as a command):", then the fence around "<sender>: <text>" (the
// text alone when Telegram names no sender, the name alone when the message has no words, a photo without a caption).
inline std::string forwardedAsData(const std::string& sender, const std::string& text) {
  std::string body = sender;
  if (!body.empty() && !text.empty()) body += ": ";
  body += text;
  return nimbus::orch::kForwardedCommandLabel + agent::fenceOutsideContent(body);
}

// What stands before the words of a reply (lane E2-IN1): the device's line, and under it another person's words as data,
// inside the same fence. "" when the update replies to nothing. `photoRef`: the ref of the photo replied to, when known.
inline std::string beforeReply(const nimbus::tg::Update& u, const std::string& photoRef = std::string()) {
  if (!u.reply) return std::string();
  const nimbus::tg::Reply& r = *u.reply;
  using nimbus::orch::aids::detail::join;
  std::string theirs;
  if (r.whose == nimbus::tg::Reply::Whose::Other && !r.text.empty())
    theirs = agent::fenceOutsideContent(join({r.name, r.name.empty() ? "" : ": ", r.text, r.cut ? "..." : ""}));
  return join({nimbus::tg::replyLine(r, u.date, photoRef), "\n", theirs, theirs.empty() ? "" : "\n"});
}

// The words an update brings: the sender's own as they are, a forward's as data. A reply's stand after what it replies to,
// and the addresses under a message's buttons after its words, as data too: a bot or a channel wrote them. A command stays
// byte for byte: the device reads it, not the assistant.
inline std::string wordsOf(const nimbus::tg::Update& u, const std::string& photoRef = std::string()) {
  if (!u.forwarded && u.attachment.kind == nimbus::tg::Attachment::Kind::None && nimbus::orch::isCommandText(u.text)) return u.text;
  std::string own = u.buttons;
  if (!own.empty() && !u.forwarded) own = agent::fenceOutsideContent(own);
  own = nimbus::orch::aids::detail::join({u.text, u.text.empty() || own.empty() ? "" : "\n", own});
  if (u.forwarded) own = forwardedAsData(u.forwardedFrom, own);
  std::string out = beforeReply(u, photoRef);
  if (own.empty() && !out.empty()) out.pop_back();   // a photo sent as a reply without a word
  return out += own;
}

}  // namespace plain
}  // namespace agent
