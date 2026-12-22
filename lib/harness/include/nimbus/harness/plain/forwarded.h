#pragma once
#include <string>

#include "nimbus/harness/jobs.h"   // fenceOutsideContent: the one fence (RB-Q2a)
#include "nimbus/orch/command.h"   // kForwardedCommandLabel: the one label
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

// The words an update brings: the sender's own as they are, a forward's as data. A message he replied to and the part
// he quoted are not parsed at all (tg_updates.h), so his own reply is his own words only.
inline std::string wordsOf(const nimbus::tg::Update& u) {
  return u.forwarded ? forwardedAsData(u.forwardedFrom, u.text) : u.text;
}

}  // namespace plain
}  // namespace agent
