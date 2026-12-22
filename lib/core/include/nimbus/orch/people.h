#pragma once
#include <functional>
#include <string>

#include "nimbus/orch/rbac.h"

// people - who the device's owner is, over the two stores that say it (lane E2-SML2 H, engine 2).
//
// The Telegram lists (tgOwners, tgAllow) name the chat that gets the owner's messages; the role table says who may do
// what. Written apart they came apart: an owner who moved to a new Telegram account got the owner's messages there and
// was refused as a member. Every change the page makes is planned here over both, and stored in an order that leaves an
// owner's chat with the admin role wherever it stops.
//
//  - After a change that concerns it, the owner's chat has the admin role. An older device whose owner's chat had not is
//    told so on the page (ownerToFix) and never repaired in silence: the same state is what the owner makes when he sets
//    the first chat of the list to user himself.
//  - A chat gets the admin role only where the change names it: SetOwner, SetRole admin, the first person's chat allowed,
//    the first person of a whole new list (Replace) the old owner is not on. When the owner's chat goes and another admin
//    is there, the ownership moves to him; with only others there the change is refused.
//  - A group (a chat id below zero) is never the owner's chat, and never made an admin unasked: that would be every member
//    of it. With no person allowed there is no owner's chat, and the web page is the owner's.
//  - An admin's row counts only while its chat is on the allowlist, and a chat that comes back comes back as a user. A list
//    that could not be read takes no role away: the owner is never locked out by a store that is silent.
//
// Only the page changes the owner (behind the device sign-in); no chat and no tool does.
namespace nimbus::orch::people {

struct State {
  std::string owners, allow;   // tgOwners and tgAllow as stored: comma-separated chat ids
  TenantStore table;
};

// The chat that gets the owner's messages, by the lists alone (net/tg_owner.h); "" when there is none.
std::string ownerChat(const State& s);
// A Telegram chat's role: its row, an admin's only while its chat is allowed; with no row, roleWithoutRow. `read`: the
// lists were read; else no admin's row is doubted.
Role roleOf(const TenantStore& table, const std::string& owners, const std::string& allow, bool read, const std::string& id);
Role roleOf(const State& s, const std::string& id);
// The chats roleWithoutRow makes an admin while no row does: the owners named, else the first allowed chat, a group too
// (what such a device answered until now; it ends when a person is an admin).
bool ownerByPlace(const std::string& owners, const std::string& allow, const std::string& id);
// The chat the page offers to make the owner when the owner's chat is no admin, or there is none: the owner's, else an
// admin's, a user's, the first person's. "" when all is well, or nobody is there.
std::string ownerToFix(const State& s);

// May a chat (the assistant's tenant.set_role) give `id` this role? Never one that takes the owner's chat its admin role,
// and never the admin role ahead of a chat that is not allowed yet (the page's route refuses that too).
bool mayFromChat(const State& s, const std::string& id, Role role);
// That change of the table; false: refused (`err` "": by mayFromChat).
bool setFromChat(State& s, const std::string& id, Role role, std::string& err);
// The table at a start, from the stored `blob`; with no rows yet, each allowed chat with the role it has by the lists. True:
// store it. `read` false: the flash did not answer. Then the lists say who the owner is for now, and nothing is stored over
// the rows nobody could read.
bool start(TenantStore& table, bool read, const std::string& blob, const std::string& owners, const std::string& allow);

enum class Act : uint8_t { Allow, Remove, SetOwner, SetRole, Replace };
struct Change {
  Act act;
  std::string id;           // the chat; Replace: the whole new allowlist
  Role role = Role::User;   // SetRole
};
struct Plan {
  bool ok = false;
  State after;
  std::string words;   // for the person at the page: why not, or who the owner is now and what is left to do ("": nothing)
};
Plan plan(const State& now, const Change& c);
inline constexpr char kUnread[] = "The device couldn't read its list of chats. Restart it and try again.";   // no plan at all

// Each saves one of the three and answers whether it landed (a failed save may have lost the old value: it is put back).
struct Io {
  std::function<bool(const std::string&)> table, owners, allow;
};
// `now` becomes `after` in the stores, or stays: the new rows first, then the owners, the allowlist, and last what goes. False: a save failed and what had been saved is put back. `now` is what is stored in either case.
bool store(State& now, const State& after, const Io& io);

}  // namespace nimbus::orch::people
