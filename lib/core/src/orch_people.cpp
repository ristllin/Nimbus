#include "nimbus/orch/people.h"

#include <algorithm>
#include <vector>

#include "nimbus/net/tg_owner.h"          // ownerChatOf: the owner rule every notice uses
#include "nimbus/orch/loop_delivery.h"    // telegramOwnerOf: the same rule for one chat

namespace nimbus::orch::people {
namespace {

using Ids = std::vector<std::string>;

bool in(const Ids& v, const std::string& id) { return std::find(v.begin(), v.end(), id) != v.end(); }
bool person(const std::string& id) { return !id.empty() && id[0] != '-'; }   // a group's id is below zero
void take(Ids& v, const std::string& id) { v.erase(std::remove(v.begin(), v.end(), id), v.end()); }

Ids idsOf(const std::string& csv) {
  Ids out;
  for (size_t p = 0; p <= csv.size();) {
    size_t e = csv.find(',', p);
    if (e == std::string::npos) e = csv.size();
    const std::string id = nimbus::net::detail::trimmed(csv.substr(p, e - p));
    if (!id.empty() && !in(out, id)) out.push_back(id);
    p = e + 1;
  }
  return out;
}

std::string csvOf(const Ids& v) {
  std::string out;
  for (const std::string& id : v) out += (out.empty() ? "" : ",") + id;
  return out;
}

const char kNeedsAdmin[] = "The device needs an admin. Make another chat an admin first.";
const char kNotListed[] = "That chat is not on the list. Add it first.";
const char kFull[] = "The list of people is full. Remove someone first.";

// An allowed chat with no row gets one: the role it has (roleWithoutRow), written down. So every rule reads the table
// alone, and no change of another chat's row can hand this one a role, or take the owner's.
TenantStore writtenDown(const State& s) {
  TenantStore t = s.table;
  for (const std::string& id : idsOf(s.allow))
    if (!t.known(id)) (void)t.put(id, roleOf(s, id));
  return t;
}

// One change being planned.
struct Edit {
  const State& was;
  const std::string own;   // the owner's chat before
  TenantStore table;
  Ids allow, owners;
  std::string words;

  explicit Edit(const State& s)
      : was(s), own(ownerChat(s)), table(writtenDown(s)), allow(idsOf(s.allow)), owners(idsOf(s.owners)) {}
  bool admin(const std::string& id) const { return person(id) && in(allow, id) && table.roleOf(id) == Role::Admin; }
  bool anyPerson() const { return std::any_of(allow.begin(), allow.end(), person); }
  std::string firstUser() const {   // whom a whole new list names; never one that was revoked or made a guest
    for (const std::string& id : allow)
      if (person(id) && table.roleOf(id) == Role::User) return id;
    return std::string();
  }
  std::string anAdmin() const {   // the next owner: an admin, the owners' order before the list's
    for (const Ids* v : {&owners, &allow})
      for (const std::string& id : *v)
        if (admin(id)) return id;
    return std::string();
  }
  // `id` first; behind it the chats that were owners and are admins still (routines may deliver to them), and the owner
  // that leaves the list, who holds the place until the new allowlist is stored (store()).
  void setOwner(const std::string& id) {
    Ids v{id};
    if (owners.empty() && !own.empty()) owners.push_back(own);
    for (const std::string& o : owners)
      if (o != id && (admin(o) || (o == own && !in(allow, o)))) v.push_back(o);
    const bool byOrder = was.owners.empty() && allow.front() == id && v.size() == 1;
    owners = byOrder ? Ids() : v;
  }
  void ownerMoved(const std::string& id) {
    setOwner(id);
    words = "The owner's chat is now " + id + ".";
  }
  // A chat allowed anew never brings an old admin row back.
  void arrives(const std::string& id) {
    const Role r = table.roleOf(id);
    if (r == Role::Unknown || r == Role::Admin) (void)table.put(id, Role::User);
    take(owners, id);
  }
};

bool allowOne(Edit& e, const std::string& id) {
  if (in(e.allow, id)) {   // approved again: a revoked chat is lifted to user
    if (e.table.known(id) && e.table.roleOf(id) == Role::Unknown) (void)e.table.put(id, Role::User);
    return true;
  }
  const bool first = person(id) && !e.anyPerson();
  e.allow.push_back(id);
  e.arrives(id);
  if (!first) return true;
  if (!e.table.put(id, Role::Admin)) return e.words = kFull, false;
  e.setOwner(id);
  return true;
}

bool removeOne(Edit& e, const std::string& id) {
  const bool concerns = e.own == id || e.admin(id);
  take(e.allow, id);
  const std::string next = e.anAdmin();
  if (concerns && next.empty() && e.anyPerson()) return e.words = kNeedsAdmin, false;
  if (e.own == id && !next.empty()) e.ownerMoved(next);
  // With nobody left to own the device the owners' list stays as it is: it names no allowed chat, and emptied before the
  // allowlist is stored it would name the first of that one.
  if (!next.empty()) take(e.owners, id);
  e.table.drop(id);
  return true;
}

bool nameOwner(Edit& e, const std::string& id) {
  if (!in(e.allow, id)) return e.words = kNotListed, false;
  if (!person(id)) return e.words = "A group can't be the owner. Choose a person's chat.", false;
  if (!e.table.put(id, Role::Admin)) return e.words = kFull, false;
  e.setOwner(id);
  if (e.own != id && e.admin(e.own))
    e.words = "The earlier owner's chat, " + e.own + ", is still an admin. Set it to user, or remove it if you no longer use it.";
  return true;
}

bool nameRole(Edit& e, const std::string& id, Role role) {
  if (!in(e.allow, id) && role != Role::Unknown) return e.words = kNotListed, false;   // a role is never planted ahead
  const bool wasAdmin = e.admin(id);
  if (!e.table.put(id, role)) return e.words = kFull, false;
  if (role == Role::Admin) {   // an owner's chat that may not own gives way to the admin just named
    if (person(id) && e.own != id && !e.admin(e.own)) e.ownerMoved(id);
    return true;
  }
  const std::string next = e.anAdmin();
  if (wasAdmin && next.empty()) return e.words = kNeedsAdmin, false;
  if (e.own == id && !next.empty()) e.ownerMoved(next);
  if (e.own != id || !next.empty()) take(e.owners, id);
  return true;
}

// A whole list at once. An owner still on it stays the owner whatever the order; else an admin on it; else its first
// person's chat is the owner the list names.
bool replaceList(Edit& e, const std::string& csv) {
  const Ids before = e.allow;
  const bool hadPerson = e.anyPerson();
  e.allow = idsOf(csv);
  for (const std::string& id : e.allow)
    if (!in(before, id)) e.arrives(id);
  if (e.allow.empty()) return true;   // the owners' list then names nobody
  const bool stays = in(e.allow, e.own) && hadPerson;   // else the list names the owner: its first person's chat
  if (stays && person(e.own)) return e.setOwner(e.own), true;
  std::string next = e.anAdmin();
  if (next.empty() && !stays) next = e.firstUser();
  if (next.empty()) return stays || !e.anyPerson() || (e.words = kNeedsAdmin, false);
  if (!e.table.put(next, Role::Admin)) return e.words = kFull, false;
  e.setOwner(next);
  return true;
}

bool edit(Edit& e, const Change& c) {
  switch (c.act) {
    case Act::Allow: return allowOne(e, c.id);
    case Act::Remove: return removeOne(e, c.id);
    case Act::SetOwner: return nameOwner(e, c.id);
    case Act::SetRole: return nameRole(e, c.id, c.role);
    case Act::Replace: return replaceList(e, c.id);
  }
  return false;
}

// Rows on the way: the new table, where an admin of the old list who loses the role, or leaves, is one still, so the owner
// of every step is an admin; anyone else who leaves is turned away already (Unknown), and his row goes last. When the
// list is emptied the admins' rows go first: until it is, the owner's chat is one by roleWithoutRow, and after it no row is
// left that an empty list would let count.
TenantStore between(const State& now, const State& after) {
  TenantStore t = now.table;
  const Ids before = idsOf(now.allow), next = idsOf(after.allow);
  const std::vector<Tenant> rows = now.table.all();
  const auto stays = [&](const Tenant& row) { return row.role == Role::Admin && in(before, row.chatId) && !next.empty(); };
  for (const Tenant& row : rows) {
    if (after.table.known(row.chatId) || stays(row)) continue;
    if (row.role != Role::Admin && in(before, row.chatId) && !in(next, row.chatId)) (void)t.put(row.chatId, Role::Unknown);
    else t.drop(row.chatId);
  }
  for (const Tenant& row : after.table.all()) {
    const Tenant* old = now.table.find(row.chatId);
    if (!old || !stays(*old)) (void)t.put(row.chatId, row.role);
  }
  return t;
}

// One change being saved: what was tried is put back when a later save fails, the last first. `now` is what is stored.
struct Saving {
  State& now;
  const State was;
  const Io& io;
  bool savedRows = false, triedOwners = false, triedAllow = false;

  bool rows(const TenantStore& t) {
    const std::string v = t.dump();
    if (v == now.table.dump()) return true;
    if (!io.table(v)) return false;
    now.table = t;
    return savedRows = true;
  }
  bool list(std::string State::*which, const std::function<bool(const std::string&)>& save, const std::string& v, bool& tried) {
    if (v == now.*which) return true;
    tried = true;   // a failed save may have lost the old value
    if (!save(v)) return false;
    now.*which = v;
    return true;
  }
  bool back() {
    if (triedAllow && io.allow(was.allow)) now.allow = was.allow;
    if (triedOwners && io.owners(was.owners)) now.owners = was.owners;
    if (savedRows && io.table(was.table.dump())) now.table = was.table;
    return false;
  }
};

}  // namespace

std::string ownerChat(const State& s) {
  const Ids allow = idsOf(s.allow);
  return nimbus::net::ownerChatOf(csvOf(idsOf(s.owners)), csvOf(allow), [&](const std::string& id) { return in(allow, id); });
}

Role roleOfRow(Role row, bool allowed, bool noList) {
  return row == Role::Admin && !allowed && !noList ? Role::Unknown : row;
}

Role roleOf(const State& s, const std::string& id) {
  const Ids allow = idsOf(s.allow);
  const bool allowed = in(allow, id);
  if (s.table.known(id)) return roleOfRow(s.table.roleOf(id), allowed, allow.empty());
  return roleWithoutRow(allowed, telegramOwnerOf(s.allow, s.owners, id), s.table.adminCount() > 0);
}

std::string ownerToFix(const State& s) {
  const std::string own = ownerChat(s);
  if (person(own)) return roleOf(s, own) == Role::Admin ? std::string() : own;
  const Ids allow = idsOf(s.allow);
  const auto it = std::find_if(allow.begin(), allow.end(), person);
  return it == allow.end() ? std::string() : *it;
}

bool mayFromChat(const State& s, const std::string& id, Role role) {
  return role == Role::Admin ? in(idsOf(s.allow), id) : id != ownerChat(s);
}

bool setFromChat(State& s, const std::string& id, Role role, std::string& err) {
  if (!mayFromChat(s, id, role)) return false;
  TenantStore t = writtenDown(s);
  if (!t.setRole(id, role, err)) return false;
  s.table = t;
  return true;
}

bool start(TenantStore& table, bool read, const std::string& blob, const std::string& owners, const std::string& allow) {
  table.load(read ? blob : std::string());
  if (!table.all().empty()) return false;
  const Ids allowed = idsOf(allow);
  Ids still;   // the owners' list may name a chat that was removed
  for (const std::string& id : idsOf(owners))
    if (in(allowed, id)) still.push_back(id);
  table.adoptLegacy(still, allowed);
  return read;
}

Plan plan(const State& now, const Change& c) {
  Plan p;
  Edit e(now);
  p.ok = edit(e, c);
  if (p.ok) {
    // An admin's row goes with its chat. It stays while the list has no admin at all: gone, it would hand the role to a
    // chat with no row (roleWithoutRow), and nobody named one.
    const std::vector<Tenant> rows = e.table.all();
    if (e.allow.empty() || !e.anAdmin().empty())
      for (const Tenant& t : rows)
        if (t.role == Role::Admin && !in(e.allow, t.chatId)) e.table.drop(t.chatId);
    p.after = State{csvOf(e.owners), csvOf(e.allow), e.table};
  }
  p.words = std::move(e.words);
  return p;
}

bool store(State& now, const State& after, const Io& io) {
  Saving s{now, now, io};
  if (!s.rows(between(now, after)) || !s.list(&State::owners, io.owners, after.owners, s.triedOwners) ||
      !s.list(&State::allow, io.allow, after.allow, s.triedAllow))
    return s.back();
  if (s.rows(after.table)) return true;
  // Only rows that go are left. A chat that left the list keeps nothing by its row (roleOfRow): the removal stands, and
  // the next change drops the row. A chat still on it keeps its role: nothing was changed.
  return s.triedAllow || s.back();
}

}  // namespace nimbus::orch::people
