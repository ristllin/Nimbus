// Lane E2-SML2 H: the device's owner lives in two stores, the Telegram lists and the role table (nimbus/orch/people.h). The
// class: every order of what the page, the assistant and a restart can do, from a fresh device, with every save cut short
// or failing: the owner's chat may always do what the owner may, and nobody gets the admin role unnamed.
#include <unity.h>

#include <algorithm>
#include <fstream>
#include <functional>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "nimbus/harness/plain/head_gate.h"   // chatOnDevice: whose chat hears the owner's lines
#include "nimbus/net/tg_owner.h"         // ownerChatOf: the notices' rule
#include "nimbus/orch/loop_delivery.h"   // deliveryWorld: the routines' rule
#include "nimbus/orch/people.h"

using namespace nimbus::orch;
using people::Act;
using people::Change;
using people::State;
using Ids = std::vector<std::string>;

void setUp() {}
void tearDown() {}

// A failure's text is made only when there is one: these run some million times.
#define CHECK(ok, say) do { if (!(ok)) TEST_FAIL_MESSAGE((say).c_str()); } while (0)

namespace {

const char kA[] = "1001", kB[] = "2002", kC[] = "3003", kGroup[] = "-100500";

Ids split(const std::string& csv) {
  Ids out;
  std::stringstream ss(csv);
  for (std::string id; std::getline(ss, id, ',');)
    if (!id.empty()) out.push_back(id);
  return out;
}
bool has(const Ids& v, const std::string& id) { return std::find(v.begin(), v.end(), id) != v.end(); }
bool person(const std::string& id) { return !id.empty() && id.find_first_not_of("0123456789") == std::string::npos; }
bool anyPerson(const std::string& csv) {
  const Ids v = split(csv);
  return std::any_of(v.begin(), v.end(), person);
}
std::string text(const State& s) {
  std::string t = "owners=" + s.owners + " allow=" + s.allow;
  for (const Tenant& r : s.table.all()) t += " " + r.chatId + ":" + roleName(r.role);
  return t;
}
bool same(const State& a, const State& b) { return a.owners == b.owners && a.allow == b.allow && a.table.dump() == b.table.dump(); }
State device(const std::string& owners, const std::string& allow, const std::vector<std::pair<const char*, Role>>& rows) {
  State s;
  s.owners = owners, s.allow = allow;
  for (const auto& r : rows) TEST_ASSERT_TRUE(s.table.put(r.first, r.second));
  return s;
}
// What roleOfChat answered up to v6.1.0: a row as it stands, else the owners' rule of then, groups too.
Role yesterday(const State& s, const std::string& id) {
  if (s.table.known(id)) return s.table.roleOf(id);
  const Ids allow = split(s.allow), owners = split(s.owners);
  const bool owner = owners.empty() ? !allow.empty() && allow[0] == id : has(owners, id) && has(allow, id);
  return roleWithoutRow(has(allow, id), owner, s.table.adminCount() > 0);
}
// Every road to the owner's chat gives one answer, never a group: the notices (public mode or not), the routines, whose
// chat hears the owner's lines.
bool oneOwner(const State& s) {
  const std::string own = people::ownerChat(s);
  const Ids allow = split(s.allow);
  const DeliveryWorld w = deliveryWorld("token", s.allow, s.owners);
  const auto listed = [&](const std::string& id) { return has(allow, id); };   // telegram.cpp ownerChat: the list, not public mode
  const bool roads = nimbus::net::ownerChatOf(s.owners, s.allow, listed) == own && w.ownerTelegram == own;
  const bool groups = std::none_of(w.ownerChats.begin(), w.ownerChats.end(), [](const std::string& id) { return !person(id); }) &&
                      !agent::plain::chatOnDevice(kGroup, kGroup).owner;
  return roads && groups && (own.empty() || (person(own) && has(allow, own)));
}
State restarted(const State& s, bool flashAnswers = true) {
  State n = s;
  (void)people::start(n.table, flashAnswers, s.table.dump(), s.owners, s.allow);
  return n;
}
bool admin(const State& s, const std::string& id) { return people::roleOf(s, id) == Role::Admin; }
// A list with a person on it has an owner, a person, who is an admin.
bool well(const State& s) {
  CHECK(oneOwner(s), text(s));
  if (!anyPerson(s.allow)) return people::ownerToFix(s).empty() && people::ownerChat(s).empty();
  const std::string own = people::ownerChat(s);
  return person(own) && has(split(s.allow), own) && admin(s, own) && people::ownerToFix(s).empty();
}

// The role table lost, for now (a flash that does not read) or for good (formatted): the lists alone say who the owner is.
// He is an admin still, and no group is one for standing before him (review Y3).
bool holdsWithoutTable(const State& s) {
  const auto holds = [&](bool reads) {
    State n = s;
    (void)people::start(n.table, reads, "", s.owners, s.allow);
    return admin(n, people::ownerChat(s)) && !admin(n, kGroup);
  };
  return !anyPerson(s.allow) || (holds(false) && holds(true));
}

// The stores, with a save that is cut (no save after it lands), or fails once, or from then on; a failed save of a list
// may have lost the old value (nimbus::store::writeShrinkSafe).
struct Stores {
  State s;
  int n = 0, cutAfter = -1, failAt = -1, failFrom = -1;
  bool loses = false;
  bool lands(std::string* list) {
    const int k = n++;
    if (cutAfter >= 0 && k >= cutAfter) return true;   // the power is off: nobody hears an answer
    if (k != failAt && !(failFrom >= 0 && k >= failFrom)) return true;
    if (list && loses) list->clear();
    return false;
  }
  bool dark() const { return cutAfter >= 0 && n > cutAfter; }
  people::Io io() {
    return {[this](const std::string& v) { return lands(nullptr) && (dark() || (s.table.load(v), true)); },
            [this](const std::string& v) { return lands(&s.owners) && (dark() || (s.owners = v, true)); },
            [this](const std::string& v) { return lands(&s.allow) && (dark() || (s.allow = v, true)); }};
  }
};

struct Op {
  std::string name;
  Change change;
  bool byAssistant = false;
};
std::vector<Op> everyOp(const Ids& ids, const std::vector<Role>& roles) {
  std::vector<Op> ops;
  for (const std::string& id : ids) {
    ops.push_back({"allow " + id, {Act::Allow, id}});
    ops.push_back({"remove " + id, {Act::Remove, id}});
    ops.push_back({"owner " + id, {Act::SetOwner, id}});
    for (const Role r : roles) {
      ops.push_back({"role " + id + " " + roleName(r), {Act::SetRole, id, r}});
      ops.push_back({"assistant " + id + " " + roleName(r), {Act::SetRole, id, r}, true});
    }
  }
  for (const std::string& a : ids) {
    ops.push_back({"list " + a, {Act::Replace, a}});
    for (const std::string& b : ids)
      if (a != b) ops.push_back({"list " + a + "," + b, {Act::Replace, a + "," + b}});
  }
  ops.push_back({"list of nobody", {Act::Replace, ""}});
  return ops;
}

// The assistant's tenant.set_role, as orchestrator_common.cpp tenantSetRole runs it.
bool assistantSets(State& s, const Change& c) {
  std::string err;
  return people::setFromChat(s, c.id, c.role, err);
}

// A whole new list names one of its people, when the owner is not on it and no admin is.
Ids namedByList(const State& s, const Ids& list) {
  if (anyPerson(s.allow) && has(list, people::ownerChat(s))) return {};
  for (const std::string& id : list)
    if (person(id) && admin(s, id) && has(split(s.allow), id)) return {};
  Ids named;   // checkRoles counts one at most
  std::copy_if(list.begin(), list.end(), std::back_inserter(named), person);
  return named;
}
// Who a change may make an admin: the one it names.
Ids namedBy(const State& s, const Op& op) {
  const Change& c = op.change;
  if (op.byAssistant || c.act == Act::SetRole) return c.role == Role::Admin ? Ids{c.id} : Ids{};
  if (c.act == Act::SetOwner) return {c.id};
  if (c.act == Act::Allow) return !anyPerson(s.allow) && person(c.id) ? Ids{c.id} : Ids{};
  return namedByList(s, split(c.id));
}

// The admin role is lost only by the chat the change is about, by a removed admin (one that is not on the list, or was
// not), or by a group that was one by its place alone, when a person is.
bool mayLose(const State& was, const State& now, const Op& op, const std::string& id) {
  const bool removed = !has(split(now.allow), id) || !has(split(was.allow), id), byPlace = !person(id) && !was.table.known(id);
  return removed || byPlace || (op.change.act != Act::Replace && id == op.change.id);
}

// What a change leaves in the stores: no trace of a chat that is gone, no owner's chat that may not own, nothing of a
// revoked one brought back unasked.
bool ownersAreAdmins(const State& s) {
  const DeliveryWorld w = deliveryWorld("token", s.allow, s.owners);   // routines may deliver to any of them
  return std::all_of(w.ownerChats.begin(), w.ownerChats.end(), [&](const std::string& id) { return admin(s, id); });
}
// No admin's row ahead of its chat, nor behind it (the assistant's change writes a role alone, and leaves an old one be).
void checkRowsLeft(const State& was, const State& now, bool byAssistant, const std::string& what) {
  for (const Tenant& t : now.table.all()) {
    const bool old = byAssistant && was.table.roleOf(t.chatId) == Role::Admin;
    CHECK(t.role != Role::Admin || has(split(now.allow), t.chatId) || old, what);
  }
}
void checkLeft(const State& was, const State& now, const Op& op, const std::string& what) {
  if (same(was, now)) return;
  checkRowsLeft(was, now, op.byAssistant, what);
  if (op.byAssistant) return;
  const Act act = op.change.act;
  if (act == Act::Remove) CHECK(!now.table.known(op.change.id) && !has(split(now.owners), op.change.id), what);
  CHECK((act != Act::SetOwner && !(well(was) && ownersAreAdmins(was))) || ownersAreAdmins(now), what);
  if (act != Act::Replace) return;
  for (const std::string& id : split(now.allow))   // a whole list names no chat its owner had turned away
    if (admin(now, id) && has(split(was.allow), id)) CHECK(people::roleOf(was, id) >= Role::User, what);
}

void checkRoles(const State& was, const State& now, const Op& op, const Ids& ids) {
  const auto what = [&] { return op.name + " on " + text(was) + " gives " + text(now); };
  checkLeft(was, now, op, what());
  const Ids named = namedBy(was, op), list = split(now.allow);
  int made = 0;
  for (const std::string& id : ids) {
    const bool gained = admin(now, id) && !admin(was, id), lost = admin(was, id) && !admin(now, id);
    made += gained;
    if (gained) CHECK(has(named, id) && has(list, id), what());
    if (lost) CHECK(mayLose(was, now, op, id), what());
    const bool about = op.change.act == Act::Replace ? has(list, id) != has(split(was.allow), id) : id == op.change.id;
    if (!about && !gained && !lost) CHECK(people::roleOf(was, id) == people::roleOf(now, id), what());
  }
  CHECK(made <= 1, what());
}

// Every way the saves of one change can end.
void checkSaves(const State& was, const State& after, const Op& op) {
  Stores whole{was};
  State now = was;
  TEST_ASSERT_TRUE(people::store(now, after, whole.io()));
  CHECK(same(after, whole.s), op.name + " on " + text(was));
  for (int k = 0; k < whole.n; ++k) {
    const auto what = [&](const State& got) { return op.name + " on " + text(was) + ", save " + std::to_string(k + 1) + ": " + text(got); };
    Stores cut{was};
    cut.cutAfter = k;
    State a = was;
    (void)people::store(a, after, cut.io());
    if (well(was)) CHECK(well(restarted(cut.s)), "cut: " + what(cut.s));
    for (const bool loses : {false, true}) {
      Stores once{was};
      once.failAt = k, once.loses = loses;
      State b = was;
      const bool landed = people::store(b, after, once.io());
      CHECK(same(once.s, b), what(b));   // it knows what is stored
      if (!landed) CHECK(same(was, once.s), what(once.s));
      else for (const char* id : {kA, kB, kC, kGroup})   // a removal stands; the row left over counts for nothing
        CHECK(people::roleOf(after, id) == people::roleOf(once.s, id), what(once.s));
      Stores on{was};
      on.failFrom = k, on.loses = loses;
      State d = was;
      (void)people::store(d, after, on.io());
      const State left = restarted(on.s);
      if (well(was) && !loses) CHECK(well(left), "fails on: " + what(left));
      // The old value lost and every later save refused: no order of saves keeps that. Nobody gains by it, an admin the
      // change keeps stays one, and the page offers the repair.
      for (const char* id : {kA, kB, kC, kGroup}) {
        if (admin(left, id)) CHECK(admin(was, id) || admin(after, id), "gained: " + what(left));
        if (admin(was, id) && admin(after, id) && has(split(left.allow), id)) CHECK(admin(left, id), "lost: " + what(left));
      }
      CHECK(well(left) || !people::ownerToFix(left).empty(), "unsaid: " + what(left));
    }
  }
}

State changed(const State& was, const Op& op, bool saves) {
  State now = was;
  if (op.byAssistant) {
    (void)assistantSets(now, op.change);
    return now;
  }
  const people::Plan p = people::plan(was, op.change);
  if (!p.ok) {
    CHECK(!p.words.empty(), op.name + " refused unsaid on " + text(was));
    return was;
  }
  if (saves) checkSaves(was, p.after, op);
  return p.after;
}

}  // namespace

// Every state a device in the field can be in, whatever made it: lists and rows in every combination.
static Ids listsOf(const Ids& ids) {
  Ids lists{""};
  for (const std::string& a : ids) {
    lists.push_back(a);
    for (const std::string& b : ids) {
      if (a == b) continue;
      lists.push_back(a + "," + b);
      for (const std::string& c : ids)
        if (c != a && c != b) lists.push_back(a + "," + b + "," + c);
    }
  }
  return lists;
}
static State fieldDevice(const std::string& owners, const std::string& allow, const Ids& ids, int rows) {
  State s;
  s.owners = owners, s.allow = allow;
  for (const std::string& id : ids) {
    if (rows % 5) TEST_ASSERT_TRUE(s.table.put(id, (Role)(rows % 5 - 1)));
    rows /= 5;
  }
  return s;
}
// The devices whose owners' list has a name on it, and which are well. No change puts one there on a fresh device, so the
// orders of changes start from these too.
static std::vector<State> namedOwners(const Ids& ids) {
  std::vector<State> out;
  for (const std::string& owners : {ids[0], ids[0] + "," + ids[1], ids[1] + "," + ids[0]})
    for (const std::string& allow : listsOf(ids))
      for (int rows = 0; rows < 125; ++rows) {
        const State s = fieldDevice(owners, allow, ids, rows);
        if (!allow.empty() && anyPerson(allow) && well(s)) out.push_back(s);
      }
  return out;
}

// Every state the changes can reach from a fresh device and from one with owners named, whatever the order, restarts
// included: two people and a group with every way a save can end, three people with every role.
static const std::vector<Role> kRoles{Role::Admin, Role::User, Role::Guest, Role::Unknown};
static void test_every_order_leaves_one_owner_who_may() {
  for (const bool saves : {true, false}) {
    const Ids ids = saves ? Ids{kA, kB, kGroup} : Ids{kA, kB, kC};
    const std::vector<Op> ops = everyOp(ids, saves ? std::vector<Role>{Role::Admin, Role::User, Role::Unknown} : kRoles);
    std::set<std::string> seen;
    std::vector<State> todo = namedOwners(ids);
    todo.push_back(State{});
    size_t changes = 0;
    while (!todo.empty()) {
      const State s = todo.back();
      todo.pop_back();
      if (!seen.insert(text(s)).second) continue;
      CHECK(well(s), text(s));
      CHECK(holdsWithoutTable(s), text(s) + " without its table");
      todo.push_back(restarted(s));
      for (const std::string& id : ids)
        CHECK(people::roleOf(s, id) == people::roleOf(restarted(s), id), text(s));
      for (const Op& op : ops) {
        const State now = changed(s, op, saves);
        checkRoles(s, now, op, ids);
        todo.push_back(now);
        ++changes;
      }
    }
    TEST_ASSERT_TRUE_MESSAGE(seen.size() > 100, std::to_string(seen.size()).c_str());
    TEST_MESSAGE((std::to_string(seen.size()) + " states, " + std::to_string(changes) + " changes").c_str());
  }
}

static bool saysTrue(const State& s, const std::string& fix) { return fix.empty() || !admin(s, people::ownerChat(s)); }
static void checkFieldDevice(const State& s, const Ids& ids, const std::vector<Op>& ops) {
  for (const std::string& id : ids) {
    const Role was = yesterday(s, id), now = people::roleOf(s, id);
    const bool removed = !has(split(s.allow), id);
    CHECK(now == (was == Role::Admin && removed ? Role::Unknown : was), text(s) + ", " + id);
  }
  for (const std::string& id : ids) CHECK(people::roleOf(restarted(s), id) == people::roleOf(s, id), text(s) + ", a start, " + id);
  for (const Op& op : ops) checkRoles(s, changed(s, op, false), op, ids);   // never a silent promotion
  for (const std::string& id : ids) {   // an admin just named is the owner where the owner's chat is no admin
    const people::Plan p = people::plan(s, {Act::SetRole, id, Role::Admin});
    if (person(id) && p.ok) CHECK(well(p.after), text(s) + " gives " + text(p.after));
  }
  const std::string fix = people::ownerToFix(s);
  CHECK(saysTrue(s, fix), text(s) + ": the owner's chat is an admin, and the page says it is not");
  CHECK(well(s) == fix.empty(), text(s));   // the page says so when, and only when, it is not well
  if (fix.empty()) return;
  const people::Plan p = people::plan(s, {Act::SetOwner, fix});   // the page's button
  CHECK(p.ok && well(p.after) && people::ownerChat(p.after) == fix, text(s));
  const bool group = has(split(s.allow), kGroup) && admin(p.after, kGroup);   // by a row somebody gave it, and it is said
  CHECK(!group || (s.table.roleOf(kGroup) == Role::Admin && p.words.find("The group -100500 is still an admin") != std::string::npos),
        text(s) + " gives " + text(p.after) + ": " + p.words);
}
static void test_every_device_of_today_keeps_its_roles_and_can_be_repaired() {
  const Ids ids{kA, kB, kGroup};
  const Ids owners{"", kA, kB, kGroup, std::string(kA) + "," + kB, std::string(kB) + "," + kA};
  const std::vector<Op> ops = everyOp(ids, kRoles);
  for (const std::string& allow : listsOf(ids))
    for (const std::string& o : owners)
      for (int rows = 0; rows < 125; ++rows) checkFieldDevice(fieldDevice(o, allow, ids, rows), ids, ops);
}

// The devices in the field by name.
static void test_the_devices_in_the_field() {
  struct Field {
    const char* name;
    State s;
    std::string owner;   // whose chat is the owner's, an admin ("": none)
    std::string fix;
  };
  const std::vector<Field> fields = {
      {"one owner with an admin row", device("", kA, {{kA, Role::Admin}}), kA, ""},
      {"a device from before roles", device("", std::string(kA) + "," + kB, {}), kA, ""},
      {"from before roles, an owner named", device(kB, std::string(kA) + "," + kB, {}), kB, ""},
      {"an owner approved with no row", device("", kA, {{kC, Role::User}}), kA, ""},
      {"two admins", device("", std::string(kA) + "," + kB, {{kA, Role::Admin}, {kB, Role::Admin}}), kA, ""},
      {"an empty list", device("", "", {}), "", ""},
      {"an owner and a group", device("", std::string(kA) + "," + kGroup, {{kA, Role::Admin}, {kGroup, Role::User}}), kA, ""},
      {"a group before the owner", device("", std::string(kGroup) + "," + kA, {{kGroup, Role::Admin}, {kA, Role::User}}), "", kA},
      {"a group before an admin", device("", std::string(kGroup) + "," + kA, {{kA, Role::Admin}}), kA, ""},
      {"a group, a revoked chat, an admin", device("", std::string(kGroup) + "," + kC + "," + kA, {{kC, Role::Unknown}, {kA, Role::Admin}}), "", kA},
      {"owners who are gone", device(kC, std::string(kB) + "," + kA, {{kA, Role::Admin}, {kB, Role::User}}), "", kA},
      {"text that is no chat id before the owner (review Y6)", device("", std::string("1001 2002,") + kA, {{kA, Role::Admin}}), kA, ""},
      {"only a group", device("", kGroup, {{kGroup, Role::Admin}}), "", ""},
      {"a move to a new account (the board's finding)", device("", kB, {{kA, Role::Admin}, {kB, Role::User}}), "", kB},
      {"the same, no row for the new one", device("", kB, {{kA, Role::Admin}}), "", kB},
  };
  for (const Field& f : fields) {
    const State s = restarted(f.s);   // the update's first start
    TEST_ASSERT_EQUAL_STRING_MESSAGE(f.fix.c_str(), people::ownerToFix(s).c_str(), f.name);
    if (!f.owner.empty()) TEST_ASSERT_TRUE_MESSAGE(people::ownerChat(s) == f.owner && admin(s, f.owner), f.name);
    else if (f.fix.empty()) TEST_ASSERT_EQUAL_STRING_MESSAGE("", people::ownerChat(s).c_str(), f.name);   // a group is nobody's
    TEST_ASSERT_TRUE_MESSAGE(oneOwner(s), f.name);
    for (const char* id : {kA, kB, kC, kGroup}) {
      const bool removed = !has(split(f.s.allow), id);
      if (!removed) TEST_ASSERT_EQUAL_MESSAGE((int)yesterday(restarted(f.s), id), (int)people::roleOf(s, id), f.name);
    }
  }
}

// An owner moves to a new Telegram account, in both orders, by the page's own buttons.
static void test_an_owner_moves_to_a_new_account() {
  const State old = device("", kA, {{kA, Role::Admin}});
  State s = people::plan(old, {Act::Remove, kA}).after;   // the old one off, then the new one approved
  TEST_ASSERT_EQUAL_STRING("owners= allow=", text(s).c_str());
  s = people::plan(s, {Act::Allow, kB}).after;
  TEST_ASSERT_TRUE_MESSAGE(well(s) && people::ownerChat(s) == kB && !admin(s, kA), text(s).c_str());

  s = people::plan(old, {Act::Allow, kB}).after;   // the new one first
  TEST_ASSERT_TRUE(people::ownerChat(s) == kA && people::roleOf(s, kB) == Role::User);
  const people::Plan no = people::plan(s, {Act::Remove, kA});   // a member would be the owner, unsaid
  TEST_ASSERT_FALSE(no.ok);
  TEST_ASSERT_EQUAL_STRING("The device needs an admin. Make another chat an admin first.", no.words.c_str());
  s = people::plan(s, {Act::SetRole, kB, Role::Admin}).after;
  const people::Plan gone = people::plan(s, {Act::Remove, kA});
  TEST_ASSERT_TRUE(gone.ok && well(gone.after) && people::ownerChat(gone.after) == kB && !admin(gone.after, kA));
  TEST_ASSERT_EQUAL_STRING("The owner's chat is now 2002.", gone.words.c_str());
  // The old account allowed again later is a user, not the admin it was.
  TEST_ASSERT_EQUAL((int)Role::User, (int)people::roleOf(people::plan(gone.after, {Act::Allow, kA}).after, kA));

  const people::Plan named = people::plan(people::plan(old, {Act::Allow, kB}).after, {Act::SetOwner, kB});
  TEST_ASSERT_TRUE(named.ok && people::ownerChat(named.after) == kB && admin(named.after, kB) && admin(named.after, kA));
  TEST_ASSERT_EQUAL_STRING("The earlier owner's chat, 1001, is still an admin. Set it to user, or remove it if you no longer use it.",
                           named.words.c_str());
}

// A store that does not answer never takes the owner's role, and nothing is stored over what nobody could read.
static void test_a_silent_store_never_locks_the_owner_out() {
  const State s = device(std::string(kB) + "," + kA, std::string(kC) + "," + kA + "," + kB,
                         {{kA, Role::Admin}, {kB, Role::Admin}, {kC, Role::Unknown}});
  TenantStore t;
  TEST_ASSERT_FALSE(people::start(t, false, "", s.owners, s.allow));   // not stored
  State dark = s;
  dark.table = t;
  TEST_ASSERT_TRUE(well(dark) && people::ownerChat(dark) == kB);
  // The lists could not be read: a row stands as it is, the owner's first. An empty list that was read is another matter.
  for (const char* id : {kA, kB, kC}) {
    TEST_ASSERT_EQUAL((int)s.table.roleOf(id), (int)people::roleOf(s.table, "", "", false, id));
    TEST_ASSERT_EQUAL((int)Role::Unknown, (int)people::roleOf(s.table, "", "", true, id));
  }
  // Neither answers: nobody is made an admin either, and the page is the owner's without a list (roleOfChat, "web").
  State nothing;
  for (const char* id : {kA, kB, kC, kGroup}) TEST_ASSERT_EQUAL((int)Role::Unknown, (int)people::roleOf(nothing, id));
  // The flash answers again: the stored rows, a revoked chat's included.
  TEST_ASSERT_FALSE(people::start(t, true, s.table.dump(), s.owners, s.allow));
  TEST_ASSERT_EQUAL((int)Role::Unknown, (int)t.roleOf(kC));
  // No file yet is an answer: the lists' roles are stored.
  TEST_ASSERT_TRUE(people::start(t, true, "", s.owners, s.allow));
}

static void test_the_rows_a_full_table_and_a_group() {
  State s = device("", kA, {{kA, Role::Admin}});
  for (int k = 0; (int)s.table.all().size() < (int)TenantStore::kMaxTenants; ++k)
    TEST_ASSERT_TRUE(s.table.put(std::to_string(5000 + k), Role::Unknown));
  s = people::plan(s, {Act::Remove, kA}).after;
  TEST_ASSERT_TRUE(s.table.put("7777", Role::Unknown));   // full of chats that were turned away
  const people::Plan p = people::plan(s, {Act::Allow, kB});
  TEST_ASSERT_FALSE(p.ok);
  TEST_ASSERT_EQUAL_STRING("The list of people is full. Remove someone first.", p.words.c_str());
}

// A group that is an admin only because it was approved first (v6.1.0 kept no row) is one no longer when a person is the
// owner; a group somebody made one stays one, and the page says so.
static void test_a_group_is_never_the_owner_nor_an_admin_unsaid() {
  const std::string both = std::string(kGroup) + "," + kA;
  for (const bool byRow : {false, true}) {
    State s = device("", both, {{kA, Role::User}});
    if (byRow) TEST_ASSERT_TRUE(s.table.put(kGroup, Role::Admin));
    TEST_ASSERT_TRUE(admin(s, kGroup));
    for (const Change& c : {Change{Act::SetOwner, kA}, Change{Act::SetRole, kA, Role::Admin}}) {
      const people::Plan p = people::plan(s, c);
      TEST_ASSERT_TRUE(p.ok && well(p.after));
      TEST_ASSERT_EQUAL(byRow, admin(p.after, kGroup));
      const bool said = p.words.find("The group -100500 is still an admin: every member of it can change settings.") != std::string::npos;
      TEST_ASSERT_EQUAL_MESSAGE(byRow, said, p.words.c_str());
    }
  }
  // The first person approved beside a group somebody made an admin: said too (review Y7), once.
  const State alone = device("", kGroup, {{kGroup, Role::Admin}});
  const people::Plan first = people::plan(alone, {Act::Allow, kA});
  TEST_ASSERT_TRUE(first.ok && first.words.find("The group -100500 is still an admin") != std::string::npos);
  TEST_ASSERT_EQUAL_STRING("", people::plan(first.after, {Act::Allow, kB}).words.c_str());
  // The last person leaves and a group stays: no owner's chat, until a person is approved.
  State s = people::plan(people::plan(State{}, {Act::Allow, kA}).after, {Act::Allow, kGroup}).after;
  s = people::plan(s, {Act::Remove, kA}).after;
  TEST_ASSERT_TRUE_MESSAGE(well(s) && s.allow == kGroup && people::ownerChat(s).empty() && !admin(s, kGroup), text(s).c_str());
  s = people::plan(s, {Act::Allow, kB}).after;
  TEST_ASSERT_TRUE_MESSAGE(well(s) && people::ownerChat(s) == kB, text(s).c_str());
  const State g = people::plan(State{}, {Act::Allow, kGroup}).after;   // a group first: every member would be an admin
  TEST_ASSERT_EQUAL((int)Role::User, (int)people::roleOf(g, kGroup));
  TEST_ASSERT_TRUE(well(people::plan(g, {Act::Allow, kA}).after));
  TEST_ASSERT_FALSE(people::plan(g, {Act::SetOwner, kGroup}).ok);
}

// The page's fields take any text: what is not one chat id is refused with a sentence, and nothing is changed. Two ids in
// one ("5,6") would be two chats on the list and an admin's row for neither.
static void test_only_a_chat_id_gets_on_the_list() {
  const std::vector<State> devices{State{}, device("", std::string(kA) + "," + kB, {{kA, Role::Admin}, {kB, Role::User}})};
  for (const State& s : devices)
    for (const char* junk : {"5,6", "5 6", "", " ", ",", "1001,", "1001,2002", "@roy", "12a", "-", "--5", "1001\n", "123456789012345678901"})
      for (const Change& c : {Change{Act::Allow, junk}, Change{Act::Remove, junk}, Change{Act::SetOwner, junk},
                              Change{Act::SetRole, junk, Role::Admin}, Change{Act::SetRole, junk, Role::Unknown}}) {
        const people::Plan p = people::plan(s, c);
        TEST_ASSERT_FALSE_MESSAGE(p.ok, junk);
        TEST_ASSERT_EQUAL_STRING("That is not a chat ID. A chat ID is one number, like 123456789.", p.words.c_str());
      }
  for (const char* list : {"@roy", "1001,12a", "1001;2002", "10 01"})
    for (const State& s : devices) TEST_ASSERT_FALSE_MESSAGE(people::plan(s, {Act::Replace, list}).ok, list);
  TEST_ASSERT_TRUE(well(people::plan(State{}, {Act::Replace, " 1001 , 2002 ,"}).after));
  // An entry an earlier version took: it is nobody, the page offers the person beside it, and it can go.
  const State old = restarted(device("", std::string("@roy,") + kA, {}));
  TEST_ASSERT_EQUAL_STRING(kA, people::ownerToFix(old).c_str());
  TEST_ASSERT_TRUE(people::plan(old, {Act::Replace, std::string("@roy,") + kA + "," + kB}).ok);
  const people::Plan gone = people::plan(people::plan(old, {Act::SetOwner, kA}).after, {Act::Remove, "@roy"});
  TEST_ASSERT_TRUE(gone.ok && well(gone.after) && gone.after.allow == kA);
}

// A settings storage with no room takes no new key and no longer value. Whoever leaves, leaves: one save that shrinks.
static void test_a_removal_lands_on_a_full_storage() {
  const std::vector<std::pair<const char*, Role>> rows{{kA, Role::Admin}, {kB, Role::User}, {kC, Role::Admin}};
  for (const char* owners : {"", "1001", "1001,3003"}) {
    State s = device(owners, "1001,2002,3003", rows);
    const people::Plan p = people::plan(s, {Act::Remove, kA});
    TEST_ASSERT_TRUE(p.ok);
    const auto fits = [](const std::string& now, const std::string& v) { return v.size() <= now.size(); };
    State d = s;
    const people::Io io{[&](const std::string& v) { return d.table.load(v), true; },
                        [&](const std::string& v) { return fits(d.owners, v) && (d.owners = v, true); },
                        [&](const std::string& v) { return fits(d.allow, v) && (d.allow = v, true); }};
    State now = s;
    TEST_ASSERT_TRUE_MESSAGE(people::store(now, p.after, io), owners);
    TEST_ASSERT_TRUE_MESSAGE(well(d) && people::ownerChat(d) == kC && !admin(d, kA), text(d).c_str());
  }
}

// The device's side (Arduino only): the page's routes go through the one change, a chat and a tool never do, and the
// device's own channels are the owner's before any store is read.
static std::string source(const char* path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  TEST_ASSERT_FALSE_MESSAGE(ss.str().empty(), path);
  return ss.str();
}
static size_t count(const std::string& s, const std::string& n) {
  size_t c = 0;
  for (size_t p = s.find(n); p != std::string::npos; p = s.find(n, p + 1)) ++c;
  return c;
}
static void test_only_the_page_changes_the_owner() {
  const std::string web = source("src/net/webui.cpp"), orch = source("src/agent/orchestrator_common.cpp");
  for (const char* use : {"people::Act::Remove, id)", "people::Act::SetOwner : nimbus::orch::people::Act::SetRole, id)",
                          "people::Act::SetRole, sid, role, err)", "people::Act::Replace, std::string(v.c_str())"})
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)count(web, use), use);
  TEST_ASSERT_EQUAL(1, (int)count(source("src/agent/telegram.cpp"), "people::Act::Allow, id"));
  for (const char* chat : {"src/agent/memory_subsystem.cpp", "src/agent/commands_plain.cpp", "src/agent/orchestrator_plain.cpp",
                           "src/agent/tools_plain_device.cpp"})
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)count(source(chat), "changePeople("), chat);
  const std::string role = orch.substr(orch.find("nimbus::orch::Role roleOfChat(const String& chatId) {"));
  const size_t own = role.find("if (chatId == \"web\" || chatId == \"serial\" || chatId == \"voice\") return Role::Admin;");
  TEST_ASSERT_TRUE_MESSAGE(own != std::string::npos && own < role.find("TenantLock lk;"), "the page, the menu's voice and the console");
  TEST_ASSERT_TRUE(role.find("return nimbus::orch::people::roleOf(g_tenants, owners, allow, read, id);") != std::string::npos);
  TEST_ASSERT_TRUE(orch.find("if (!nimbus::orch::people::setFromChat(s, chatId, r, err)) {") != std::string::npos);
  // Both ways to approve answer with the planner's sentence, refused or not (review Y7).
  TEST_ASSERT_EQUAL(2, (int)count(web, "#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2\n    sendPeople(r, save, ok, words);\n#else"));
  // A revoked chat is nobody's owner (review Y5), whoever asks: the notices, any task, the routines.
  const std::string tg = source("src/agent/telegram.cpp");
  TEST_ASSERT_EQUAL(1, (int)count(tg, "if (agent::orchestrator::accessEnded(own)) return String();"));
  TEST_ASSERT_EQUAL(1, (int)count(orch, "return accessEnded(own) ? String() : own;"));
  TEST_ASSERT_EQUAL(1, (int)count(source("src/agent/loops_subsystem.cpp"),
                                  "if (orchestrator::accessEnded(String(w.ownerTelegram.c_str()))) w.ownerTelegram.clear();"));
  TEST_ASSERT_EQUAL(1, (int)count(web, "agent::orchestrator::firstAllowedChat() + \"\\\"\";   // who gets the owner's messages today"));
  TEST_ASSERT_TRUE_MESSAGE(tg.find("[](const std::string& c) { return listed(String(c.c_str())); })") != std::string::npos,
                           "public mode allows every chat; the owner's is on the list");
  TEST_ASSERT_EQUAL_MESSAGE(3, (int)count(orch, "!storeTenants()) {"), "a role, a limit, a row");
  TEST_ASSERT_TRUE_MESSAGE(orch.find("static bool storeTenants() { return g_tenantsRead && LittleFsTenantStoreIO::saveChecked") !=
                               std::string::npos, "never over a table nobody could read");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_order_leaves_one_owner_who_may);
  RUN_TEST(test_every_device_of_today_keeps_its_roles_and_can_be_repaired);
  RUN_TEST(test_the_devices_in_the_field);
  RUN_TEST(test_an_owner_moves_to_a_new_account);
  RUN_TEST(test_a_silent_store_never_locks_the_owner_out);
  RUN_TEST(test_the_rows_a_full_table_and_a_group);
  RUN_TEST(test_a_group_is_never_the_owner_nor_an_admin_unsaid);
  RUN_TEST(test_a_removal_lands_on_a_full_storage);
  RUN_TEST(test_only_a_chat_id_gets_on_the_list);
  RUN_TEST(test_only_the_page_changes_the_owner);
  return UNITY_END();
}
