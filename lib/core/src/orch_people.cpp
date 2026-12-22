#include "nimbus/orch/people.h"

#include <algorithm>
#include <vector>

#include "nimbus/net/tg_owner.h"   // ownerChatOf: the owner rule every notice uses

namespace nimbus::orch::people {
namespace {

using Ids = std::vector<std::string>;

bool in(const Ids& v, const std::string& id) { return std::find(v.begin(), v.end(), id) != v.end(); }
bool person(const std::string& id) { return nimbus::net::isPerson(id); }
bool group(const std::string& id) { return !id.empty() && id[0] == '-' && person(id.substr(1)); }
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
const char kNotAnId[] = "That is not a chat ID. A chat ID is one number, like 123456789.";
const char kNotListed[] = "That chat is not on the list. Add it first.";
const char kFull[] = "The list of people is full. Remove someone first.";

// An allowed chat with no row gets one: the role it has (roleWithoutRow), written down. So every rule reads the table
// alone, and no change of another chat's row can hand this one a role, or take the owner's. A group that is an admin only
// by its place on the list gets no row: nobody made it one, and it is one no longer when a person is.
TenantStore writtenDown(const State& s) {
  TenantStore t = s.table;
  for (const std::string& id : idsOf(s.allow)) {
    const Role r = roleOf(s, id);
    if (!t.known(id) && !(r == Role::Admin && !person(id))) (void)t.put(id, r);
  }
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
  std::string firstPerson() const {
    const auto it = std::find_if(allow.begin(), allow.end(), person);
    return it == allow.end() ? std::string() : *it;
  }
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
  // With no owners named, the first person on the allowlist is the owner (ownerChatOf): `id` goes to the front, before a
  // group too (without a role table the first of the list is the admin). One save, no longer than the list was, so it
  // lands on a full storage when somebody leaves. With owners named, `id` goes first among them; behind it those who are
  // admins still (routines may deliver to them), and, for an `id` that is not on the old list, the owner who leaves: he
  // holds the place until the new allowlist is stored (store()).
  void setOwner(const std::string& id) {
    if (was.owners.empty()) {
      if (allow.front() == id) return;
      take(allow, id);
      allow.insert(allow.begin(), id);
      return;
    }
    const bool arrives = !in(idsOf(was.allow), id);
    Ids v{id};
    for (const std::string& o : owners)
      if (o != id && (admin(o) || (arrives && o == own))) v.push_back(o);
    owners = v;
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
  const bool first = person(id) && e.firstPerson().empty();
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
  if (concerns && next.empty() && !e.firstPerson().empty()) return e.words = kNeedsAdmin, false;
  if (e.own == id && !next.empty()) e.ownerMoved(next);
  take(e.owners, id);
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
  e.allow = idsOf(csv);
  for (const std::string& id : e.allow)
    if (!in(before, id)) e.arrives(id);
  if (e.firstPerson().empty()) return true;   // nobody to own it: the page is the owner's
  if (in(e.allow, e.own)) return e.setOwner(e.own), true;
  std::string next = e.anAdmin();
  if (next.empty()) next = e.firstUser();
  if (next.empty()) return e.words = kNeedsAdmin, false;
  if (!e.table.put(next, Role::Admin)) return e.words = kFull, false;
  e.setOwner(next);
  return true;
}

// The ids a change brings are chat ids, one each. An entry of another kind that is on the list already (an earlier version
// took any text) may stay on it, and be taken off.
bool idsAreIds(const Edit& e, const Change& c) {
  const auto isId = [](const std::string& id) { return person(id) || group(id); };
  if (c.act != Act::Replace) return isId(c.id) || (c.act == Act::Remove && in(e.allow, c.id));
  const Ids v = idsOf(c.id);
  return std::all_of(v.begin(), v.end(), [&](const std::string& id) { return isId(id) || in(e.allow, id); });
}

bool edit(Edit& e, const Change& c) {
  if (!idsAreIds(e, c)) return e.words = kNotAnId, false;
  switch (c.act) {
    case Act::Allow: return allowOne(e, c.id);
    case Act::Remove: return removeOne(e, c.id);
    case Act::SetOwner: return nameOwner(e, c.id);
    case Act::SetRole: return nameRole(e, c.id, c.role);
    case Act::Replace: return replaceList(e, c.id);
  }
  return false;
}

// After every change: an admin's row whose chat is not on the list goes; with nobody left to own the device, so do the
// owners named.
void settle(Edit& e) {
  if (e.firstPerson().empty()) e.owners.clear();
  const std::vector<Tenant> rows = e.table.all();
  for (const Tenant& t : rows)
    if (t.role == Role::Admin && !in(e.allow, t.chatId)) e.table.drop(t.chatId);
}

bool owned(const State& s) {   // is there an owner's chat, and an admin
  const std::string own = ownerChat(s);
  return !own.empty() && roleOf(s, own) == Role::Admin;
}
// Who is the owner was changed, or he is an admin only now: a group that is one still is said, since nobody sees it
// otherwise.
std::string groupsLeft(const Edit& e) {
  std::string out;
  for (const std::string& id : e.allow)
    if (group(id) && e.table.roleOf(id) == Role::Admin)
      out += " The group " + id + " is still an admin: every member of it can change settings. Set it to user if you do not want that.";
  return out;
}

// Rows on the way: the new table, where an admin of the old list who loses the role, or leaves, is one still, so the owner
// of every step is an admin; anyone else who leaves is turned away already (Unknown), and his row goes last.
TenantStore between(const State& now, const State& after) {
  const TenantStore was = writtenDown(now);   // the owner may have no row: he is one still
  TenantStore t = was;
  const Ids before = idsOf(now.allow), next = idsOf(after.allow);
  const std::vector<Tenant> rows = was.all();
  const auto stays = [&](const Tenant& row) { return row.role == Role::Admin && in(before, row.chatId); };
  for (const Tenant& row : rows) {
    if (after.table.known(row.chatId) || stays(row)) continue;
    if (in(before, row.chatId) && !in(next, row.chatId)) (void)t.put(row.chatId, Role::Unknown);
    else t.drop(row.chatId);
  }
  for (const Tenant& row : after.table.all()) {
    const Tenant* old = was.find(row.chatId);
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
  bool owners(const std::string& v) { return list(&State::owners, io.owners, v, triedOwners); }
  bool allow(const std::string& v) { return list(&State::allow, io.allow, v, triedAllow); }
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

bool ownerByPlace(const std::string& owners, const std::string& allow, const std::string& id) {
  const Ids named = idsOf(owners), allowed = idsOf(allow);
  return in(allowed, id) && (named.empty() ? allowed.front() == id : in(named, id));
}

Role roleOf(const TenantStore& table, const std::string& owners, const std::string& allow, bool read, const std::string& id) {
  const bool allowed = in(idsOf(allow), id);
  if (table.known(id)) {
    const Role row = table.roleOf(id);
    return row == Role::Admin && read && !allowed ? Role::Unknown : row;
  }
  return roleWithoutRow(allowed, ownerByPlace(owners, allow, id), table.adminCount() > 0);
}
Role roleOf(const State& s, const std::string& id) { return roleOf(s.table, s.owners, s.allow, true, id); }

std::string ownerToFix(const State& s) {
  const std::string own = ownerChat(s);
  const Role is = own.empty() ? Role::Unknown : roleOf(s, own);
  if (is == Role::Admin) return std::string();
  if (is == Role::User) return own;
  std::string best;
  for (const std::string& id : idsOf(s.allow))   // an admin, else a user, else the first: never a revoked chat before them
    if (person(id) && (best.empty() || roleOf(s, id) > roleOf(s, best))) best = id;
  return best;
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
  table = writtenDown(State{owners, allow, table});   // each chat the role it has by the lists: a start changes nobody's
  return read && !table.all().empty();
}

Plan plan(const State& now, const Change& c) {
  Plan p;
  Edit e(now);
  p.ok = edit(e, c);
  if (p.ok) {
    settle(e);
    p.after = State{csvOf(e.owners), csvOf(e.allow), e.table};
    if (c.act == Act::SetOwner || ownerChat(p.after) != e.own || owned(p.after) != owned(now)) e.words += groupsLeft(e);
  }
  p.words = e.words.compare(0, 1, " ") ? e.words : e.words.substr(1);
  return p;
}

bool store(State& now, const State& after, const Io& io) {
  Saving s{now, now, io};
  // An owners' list that is emptied goes after the allowlist, on which nobody is left: before, it would name another.
  const bool last = after.owners.empty();
  if (!s.rows(between(now, after)) || (!last && !s.owners(after.owners)) || !s.allow(after.allow) || !s.owners(after.owners))
    return s.back();
  return s.rows(after.table) || s.back();   // the rows that go
}

}  // namespace nimbus::orch::people
