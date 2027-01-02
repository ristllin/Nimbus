#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/harness/plain/asks.h"
#include "nimbus/harness/plain/kept_calls.h"   // KeptRun
#include "nimbus/harness/plain/rails.h"   // AppTool
#include "nimbus/harness/plain/turn.h"
#include "nimbus/orch/command.h"

// asks_device - the device's desk of everything that waits for the owner (lane E2-ASK2; the portable part is
// nimbus/harness/plain/asks.h and kept_calls.h): one numbered card for each, in his own Telegram chat with buttons, on the web
// page when he writes there. The stores are read again before every answer. The desk's file is /data/asks.txt, the calls that
// wait stand in /data/call<n>.txt, both on the internal flash; how far its numbers may have come stands in /data/asks-n.txt too.
// Everything here runs on tg_poll, between turns, but for dirty(), and cardOut() inside one. Engine 2 only (tools/engine/engine2_only.txt).
namespace agent::asksdev {

// Something may wait, or wait no more: looked at on the next pass. Any task.
void dirty();
// How many things wait for his yes or no, for the web page's Home (/api/state asks). Any task.
unsigned waiting();
// Between turns: reads the stores when something changed, and sends at most one card. Held through quiet hours like every notice.
void pump();
// From the reply queue: a part of card `n` left it, `out`: Telegram has it, else it was given up. `last`: no part follows.
void cardOut(uint32_t n, bool out, bool last);
// A tap on a button, from the update loop.
void onTap(const nimbus::tg::Tap& t);
// /ok, /no, and the answers of /skill, /loop, /prefs, /mcp and /fetch. False: another command, or a name the desk has not.
// `chat`: where it was typed. In a group others read along, so nothing is answered there; a card goes to the owner's chat, so
// another Admin's asks for none.
bool command(const nimbus::orch::Command& c, const std::string& chat, std::string& reply);
// For the lists: the stores as they are now, then the number of one thing that waits (0: none).
void look();
uint32_t number(plain::AskKind kind, const std::string& id);
// "/mcp" alone: the services that wait, each with its number ("": none).
std::string serverLines();

// RailsDeps::pending for a call that is kept as it was written (plain/kept_calls.h). Not ok: nothing was kept.
plain::Status keep(const plain::TurnCtx& t, const plain::ToolCall& c);
// RailsDeps::app, dropped and marked.
plain::AppTool appTool(const std::string& tool);
bool droppedLately();
bool vouched(const std::string& tool);   // plain::EngineDeps::vouched

}  // namespace agent::asksdev

// orchestrator_plain.cpp, for the desk.
namespace agent::orchestrator {
// Quiet hours, and neither the owner nor the person of `chat` is there now: a card waits.
bool heldForQuiet(const std::string& chat);
// One kept call, run between turns as its chat's person through the one registry: its access rules are asked again.
plain::KeptRun runKept(const std::string& chat, const std::string& tool, const std::string& argsJson);
}  // namespace agent::orchestrator
