#include "prefs_subsystem.h"

#include <LittleFS.h>

#include <atomic>

#include "fs_atomic.h"                  // writeFileAtomic / flashMounted
#include "memory_subsystem.h"           // Lock + nowHours + scratchpad + vectors
#include "orchestrator.h"               // inScheduledTurn + the turn taint accessor
#include "telegram.h"                   // the owner notice channel
#include "device_notice.h"              // E2-NTC1: the one route
#include "../sys/agent_log.h"
#include "nimbus/orch/history_rows.h"   // kClockValidHours
#include "nimbus/orch/rbac.h"           // Role

namespace agent {
namespace prefs {

namespace {

std::atomic<uint32_t> g_saves{0};   // lane E2-P-SKILL: saves of the rules file since boot

// The file seam over LittleFS (/data/prefs.txt): atomic writes, tolerated
// absence (the first boot's seed marker).
class LittleFsPrefsIO : public nimbus::orch::PrefsStoreIO {
 public:
  bool load(std::string& out) override {
    if (!flashMounted()) return false;
    memory::Lock g;   // the same recursive lock the engines take (withStore re-enters)
    File f = LittleFS.open(nimbus::orch::kPrefsPath, FILE_READ);
    if (!f) return false;
    out.resize(f.size() > nimbus::orch::kPrefsFileMax ? nimbus::orch::kPrefsFileMax : f.size());
    const size_t got = out.empty() ? 0 : f.read((uint8_t*)out.data(), out.size());
    f.close();
    out.resize(got);
    return true;
  }
  bool saveChecked(const std::string& blob) override {
    const bool ok = writeFileAtomic(nimbus::orch::kPrefsPath, blob, "prefs");
    if (ok) g_saves.fetch_add(1, std::memory_order_release);
    return ok;
  }
};

LittleFsPrefsIO g_io;
nimbus::orch::OwnerPrefs g_prefs;
bool g_begun = false;

// Lane POL2: the open-question list over /data/openq.txt, the same seam.
class LittleFsOpenQIO : public nimbus::orch::PrefsStoreIO {
 public:
  bool load(std::string& out) override {
    if (!flashMounted()) return false;
    memory::Lock g;   // the same recursive lock the engines take
    File f = LittleFS.open(nimbus::orch::kOpenQPath, FILE_READ);
    if (!f) return false;
    out.resize(f.size() > nimbus::orch::kOpenQFileMax ? nimbus::orch::kOpenQFileMax : f.size());
    const size_t got = out.empty() ? 0 : f.read((uint8_t*)out.data(), out.size());
    f.close();
    out.resize(got);
    return true;
  }
  bool saveChecked(const std::string& blob) override {
    return writeFileAtomic(nimbus::orch::kOpenQPath, blob, "openq");
  }
};

LittleFsOpenQIO g_openq_io;
nimbus::orch::OpenQuestions g_openq;
bool g_openq_begun = false;

void notifyOwner(const std::string& text) {
  // E2-NTC1: the one route; the standing rules it lists were written by a person or a model: fenced.
  notice::toOwner(String(text.c_str()), orchestrator::firstAllowedChat, /*block=*/false, /*outside=*/true);
}

}  // namespace

void begin() {
  if (!g_begun) {
    g_prefs.begin(&g_io);
    g_begun = true;
  }
  if (!g_openq_begun) {
    g_openq.begin(&g_openq_io);
    g_openq_begun = true;
  }
}

nimbus::orch::OwnerPrefs& store() { return g_prefs; }

uint32_t saves() { return g_saves.load(std::memory_order_acquire); }

bool withStore(const std::function<void(nimbus::orch::OwnerPrefs&)>& fn) {
  if (!flashMounted()) return false;
  memory::Lock g;
  begin();
  fn(g_prefs);
  return true;
}

nimbus::orch::PrefsToolContext context() {
  nimbus::orch::PrefsToolContext c;
  c.withPrefs = [](const std::function<void(nimbus::orch::OwnerPrefs&)>& fn) {
    return withStore(fn);
  };
  c.inScheduledTurn = [] { return orchestrator::inScheduledTurn(); };
  c.externalContentSeen = [] { return orchestrator::turnReadOutsideContent(); };
  c.nowHours = [] { return memory::nowHours(); };
  c.notify = [](const std::string& text) { notifyOwner(text); };
  return c;
}

std::string blockForRole(bool ownerFacing) {
  if (!ownerFacing) return std::string();   // the rules are the owner's (D5)
  if (!flashMounted()) return std::string();
  memory::Lock g;
  begin();
  return g_prefs.renderBlock();
}

// Lane POL2: the active rule texts, for the loops' standing gate
// (orch::standingBlocksFire). Snapshotted under the store's own lock; the loops
// tick calls this BEFORE taking its lock, so the two locks never nest.
std::vector<std::string> activeRuleTexts(std::vector<uint32_t>* ids) {
  std::vector<std::string> out;
  if (!flashMounted()) return out;
  memory::Lock g;
  begin();
  for (const nimbus::orch::PrefEntry& e : g_prefs.entries())
    if (!e.pending && !e.moved && !e.evicted) {
      out.push_back(e.text);
      if (ids) ids->push_back(e.id);
    }
  return out;
}

uint32_t filtersForRole(bool ownerFacing) {
  if (!ownerFacing || !flashMounted()) return 0;
  memory::Lock g;
  begin();
  return g_prefs.activeFilters();
}

nimbus::orch::OpenQuestions& openQStore() { return g_openq; }

bool withOpenQStore(const std::function<void(nimbus::orch::OpenQuestions&)>& fn) {
  if (!flashMounted()) return false;
  memory::Lock g;
  begin();
  fn(g_openq);
  return true;
}

nimbus::orch::OpenQToolContext openQContext() {
  nimbus::orch::OpenQToolContext c;
  c.withOpenQ = [](const std::function<void(nimbus::orch::OpenQuestions&)>& fn) {
    return withOpenQStore(fn);
  };
  c.inScheduledTurn = [] { return orchestrator::inScheduledTurn(); };
  c.externalContentSeen = [] { return orchestrator::turnReadOutsideContent(); };
  c.nowHours = [] { return memory::nowHours(); };
  return c;
}

std::string openQBlockForRole(bool ownerFacing) {
  if (!ownerFacing) return std::string();   // the list is the owner's
  if (!flashMounted()) return std::string();
  memory::Lock g;
  begin();
  return g_openq.renderBlock();
}

std::string observeOwnerTurn(const std::string& ownerText, const std::string& reply) {
  if (!flashMounted()) return std::string();
  memory::Lock g;
  begin();
  return nimbus::orch::observeOpenQ(g_openq, ownerText, reply);
}

namespace {

// Lane CTX: the one-time move of rules that are dated one-off facts (a 16 Oct entry
// stored as rule p1 rode every prompt on Lumi and was counted again on 26 Oct). Each
// leaves the prompt at once (state moved, still in the file: /prefs restore brings it
// back), is queued as an owner memory with no network call (stored when the queue
// next drains), is logged, and the owner is told once. Runs on every boot until the
// file records it ran (dated=1).
void moveDatedFacts() {
  std::vector<nimbus::orch::PrefEntry> moved;
  nimbus::orch::PrefErr e;
  {
    memory::Lock g;
    begin();
    // No file yet: no rules to check, and the first-boot seed (which never lifts a
    // dated fact) must still see a fresh device.
    if (g_prefs.datedChecked() || !g_prefs.fileExisted()) return;
    e = g_prefs.moveDatedFacts(&moved);
  }
  if (e != nimbus::orch::PrefErr::Ok) {
    alogf("prefs: dated-fact check not saved (%s); it runs again next boot", nimbus::orch::prefErrWords(e));
    return;
  }
  if (moved.empty()) return;
  std::string lines;
  bool allKept = true;
  for (const nimbus::orch::PrefEntry& m : moved) {
    // The memory keeps the rule's own date when a set clock stamped it (the fact is
    // as old as the rule).
    const uint32_t dated = m.createdHours >= nimbus::orch::kClockValidHours ? m.createdHours : 0;
    const std::string why = memory::queueFact(m.text, nimbus::orch::kOwnerNs, 0.6f, "months", dated);
    alogf("prefs: rule %s was a dated fact - moved out of the standing rules, memory %s", m.idStr().c_str(),
          why.empty() ? "queued" : ("not queued: " + why).c_str());
    lines += "(" + m.idStr() + ") " + m.text + (why.empty() ? "" : " (not kept as a memory: " + why + ")") + "\n";
    allKept = allKept && why.empty();
  }
  notifyOwner(std::string("Standing rules are for things that apply every time. These read as one-off dated "
                          "facts, so they are no longer rules") +
              (allKept ? " and were kept as memories instead" : "") + ":\n" + lines +
              "To make one a rule again, send /prefs restore and its id (for example /prefs restore " +
              moved.front().idStr() + ").");
}

}  // namespace

void seedFirstBoot(const std::string& devName) {
  if (!flashMounted()) return;
  moveDatedFacts();
  {
    memory::Lock g;
    begin();
    if (g_prefs.seeded() || g_prefs.fileExisted()) return;   // only the very first boot
  }
  // Candidates: every stored memory (pinned ones first by the picker's sort) and
  // the scratchpad's long tier - the standing rules the owner already gave, in
  // whatever tier they happened to land in (L19-50: the 19 Oct drink default
  // lived only in RAM; pinned rules and standing defaults both qualify).
  std::vector<nimbus::orch::SeedCandidate> cands;
  const std::string dev = devName;
  {
    memory::Lock g;
    memory::vectors().forEachEntry([&](size_t, const nimbus::orch::VectorMemory::EntryView& v) {
      nimbus::orch::SeedCandidate c;
      c.text = v.content;
      c.pinned = v.permanentFlag;
      c.importance = v.importance;
      c.createdHours = v.createdAtHours;
      cands.push_back(std::move(c));
    });
    for (const std::string& t : memory::scratchpad().items(nimbus::orch::Tier::Long)) {
      nimbus::orch::SeedCandidate c;
      c.text = t;
      c.pinned = true;   // the long tier is the model's own "keep this forever" slot
      cands.push_back(std::move(c));
    }
  }
  const std::vector<std::string> picked = nimbus::orch::pickSeedRules(cands, dev);
  std::vector<std::string> ids;
  {
    memory::Lock g;
    const nimbus::orch::PrefErr e = g_prefs.seed(picked, memory::nowHours(), &ids);
    if (e != nimbus::orch::PrefErr::Ok) {
      alogf("prefs: first-boot seed not saved (%s)", nimbus::orch::prefErrWords(e));
      return;
    }
  }
  alogf("prefs: first-boot seed added %d standing rule(s)", (int)ids.size());
  // The one listing (owed even when the seed added nothing, so the seed never
  // runs again and the owner is told once either way).
  std::string listing;
  {
    memory::Lock g;
    listing = nimbus::orch::seedListingText(g_prefs);
    if (g_prefs.listingOwed()) g_prefs.markListed();
  }
  if (!listing.empty()) notifyOwner(listing);
  else
    alog("prefs: first-boot seed found no standing rules; nothing listed");
}

}  // namespace prefs
}  // namespace agent
