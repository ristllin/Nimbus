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

#include "nimbus/orch/loop_delivery.h"   // telegramOwnerOf: yesterday's rule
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
bool person(const std::string& id) { return !id.empty() && id[0] != '-'; }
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
// What roleOfChat answered up to v6.1.0.
Role yesterday(const State& s, const std::string& id) {
  if (s.table.known(id)) return s.table.roleOf(id);
  return roleWithoutRow(has(split(s.allow), id), telegramOwnerOf(s.allow, s.owners, id), s.table.adminCount() > 0);
}
State restarted(const State& s, bool flashAnswers = true) {
  State n = s;
  (void)people::start(n.table, flashAnswers, s.table.dump(), s.owners, s.allow);
  return n;
}
bool admin(const State& s, const std::string& id) { return people::roleOf(s, id) == Role::Admin; }
// A list with a person on it has an owner, a person, who is an admin.
bool well(const State& s) {
  if (!anyPerson(s.allow)) return people::ownerToFix(s).empty();
  const std::string own = people::ownerChat(s);
  return person(own) && has(split(s.allow), own) && admin(s, own) && people::ownerToFix(s).empty();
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

void checkRoles(const State& was, const State& now, const Op& op, const Ids& ids) {
  const auto what = [&] { return op.name + " on " + text(was) + " gives " + text(now); };
  const Ids named = namedBy(was, op), list = split(now.allow);
  int made = 0;
  for (const std::string& id : ids) {
    const bool gained = admin(now, id) && !admin(was, id), lost = admin(was, id) && !admin(now, id);
    made += gained;
    if (gained) CHECK(has(named, id) && has(list, id), what());
    // Lost only by the chat the change is about, or by a removed admin: one that is not on the list, or was not.
    if (lost) CHECK(!has(list, id) || !has(split(was.allow), id) || (op.change.act != Act::Replace && id == op.change.id), what());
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

// Every state the changes can reach from a fresh device, whatever the order, restarts included: two people and a group with
// every way a save can end, three people with every role.
static const std::vector<Role> kRoles{Role::Admin, Role::User, Role::Guest, Role::Unknown};
static void test_every_order_leaves_one_owner_who_may() {
  for (const bool saves : {true, false}) {
    const Ids ids = saves ? Ids{kA, kB, kGroup} : Ids{kA, kB, kC};
    const std::vector<Op> ops = everyOp(ids, saves ? std::vector<Role>{Role::Admin, Role::User, Role::Unknown} : kRoles);
    std::set<std::string> seen;
    std::vector<State> todo{State{}};
    size_t changes = 0;
    while (!todo.empty()) {
      const State s = todo.back();
      todo.pop_back();
      if (!seen.insert(text(s)).second) continue;
      CHECK(well(s), text(s));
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
static void checkFieldDevice(const State& s, const Ids& ids, const std::vector<Op>& ops) {
  for (const std::string& id : ids) {
    const Role was = yesterday(s, id), now = people::roleOf(s, id);
    const bool removed = !s.allow.empty() && !has(split(s.allow), id);
    CHECK(now == (was == Role::Admin && removed ? Role::Unknown : was), text(s) + ", " + id);
  }
  for (const Op& op : ops) checkRoles(s, changed(s, op, false), op, ids);   // never a silent promotion
  const std::string fix = people::ownerToFix(s);
  CHECK(well(s) == fix.empty(), text(s));   // the page says so when, and only when, it is not well
  if (fix.empty()) return;
  const people::Plan p = people::plan(s, {Act::SetOwner, fix});   // the page's button
  CHECK(p.ok && well(p.after) && people::ownerChat(p.after) == fix, text(s));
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
    std::string owner;   // whose chat is the owner's, an admin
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
      {"only a group", device("", kGroup, {{kGroup, Role::Admin}}), "", ""},
      {"a move to a new account (the board's finding)", device("", kB, {{kA, Role::Admin}, {kB, Role::User}}), "", kB},
      {"the same, no row for the new one", device("", kB, {{kA, Role::Admin}}), "", kB},
  };
  for (const Field& f : fields) {
    const State s = restarted(f.s);   // the update's first start
    TEST_ASSERT_EQUAL_STRING_MESSAGE(f.fix.c_str(), people::ownerToFix(s).c_str(), f.name);
    if (!f.owner.empty()) TEST_ASSERT_TRUE_MESSAGE(people::ownerChat(s) == f.owner && admin(s, f.owner), f.name);
    for (const char* id : {kA, kB, kC, kGroup}) {
      const bool removed = !f.s.allow.empty() && !has(split(f.s.allow), id);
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
  // The list reads empty: a row stands as it is, the owner's first.
  State noList = s;
  noList.allow.clear();
  for (const char* id : {kA, kB, kC})
    TEST_ASSERT_EQUAL((int)s.table.roleOf(id), (int)people::roleOf(noList, id));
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
  const State g = people::plan(State{}, {Act::Allow, kGroup}).after;   // a group first: every member would be an admin
  TEST_ASSERT_EQUAL((int)Role::User, (int)people::roleOf(g, kGroup));
  TEST_ASSERT_TRUE(well(people::plan(g, {Act::Allow, kA}).after));
  TEST_ASSERT_FALSE(people::plan(g, {Act::SetOwner, kGroup}).ok);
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
  TEST_ASSERT_TRUE(role.find("people::roleOfRow(r, isChatAllowed(chatId), store::telegramAllowlist().length() == 0)") != std::string::npos);
  TEST_ASSERT_TRUE(orch.find("if (!nimbus::orch::people::setFromChat(s, chatId, r, err)) {") != std::string::npos);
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
  RUN_TEST(test_only_the_page_changes_the_owner);
  return UNITY_END();
}
