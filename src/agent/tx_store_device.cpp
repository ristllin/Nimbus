#include "tx_store_device.h"

#include <Arduino.h>   // xPortCanYield, millis
#include <FS.h>
#include <esp_heap_caps.h>

#include <dirent.h>
#include <errno.h>

#include <cstdio>
#include <cstring>
#include <new>

#include <LittleFS.h>   // G13: the no-card routine tier

#include "fs_atomic.h"          // flashMounted
#include "memory_subsystem.h"   // the card lock, dataFs, haveSd
#include "nimbus/harness/schedule_fire.h"   // routineTier: the one tier rule (review of wave 2)
#include "nimbus/orch/tx/capped_card.h"   // G13: the flash tier's byte cap
#include "nimbus/sys/card_latch.h"         // heldUntilRestart
#include "nimbus/orch/tx/flash_tier.h"    // E2-Z8 G61: the no-card conversation tier
#include "nimbus/fault.h"       // FAULT sd_io
#include "nimbus/orch/schedule_tool.h"   // kStateDir - the routine files (lane E2-SCHED)
#include "nimbus/harness/turn_memory.h"  // PsramFirstScope - the flash tier's work off internal heap (E2-Z17 B6)

namespace agent::txdev {

namespace sch = nimbus::orch::schedule;

namespace {

// The card as tx::CardTxFiles needs it (the effect ring's CardFxFiles calls, one per method). G13: the same
// calls over internal flash (LittleFS) for the no-card routine tier.
class SdCard : public nimbus::orch::tx::CardOps {
 public:
  SdCard(fs::FS& (*fsOf)(), bool (*there)()) : fsOf_(fsOf), there_(there) {}
  bool present() override { return there_(); }
  bool mayWrite() override { return xPortCanYield() && !nimbus::fault::active(nimbus::fault::SD_IO); }
  uint32_t largestInternal() override {
    return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  }
  uint32_t nowMs() override { return (uint32_t)millis(); }
  void lock() override { memory::lock(); }
  void unlock() override { memory::unlock(); }
  void pace() override { vTaskDelay(1); }   // lane E2-Z72: one tick after each read, the lock released
  bool exists(const std::string& path) override { return fsOf_().exists(path.c_str()); }
  bool isDir(const std::string& path) override {
    File f = fsOf_().open(path.c_str(), FILE_READ);
    const bool d = f && f.isDirectory();
    if (f) f.close();
    return d;
  }
  bool mkdir(const std::string& path) override { return fsOf_().mkdir(path.c_str()); }
  size_t append(const std::string& path, const char* data, size_t len) override {
    File f = fsOf_().open(path.c_str(), FILE_APPEND);
    if (!f) return 0;
    const size_t n = f.write(reinterpret_cast<const uint8_t*>(data), len);
    f.close();
    return n;
  }
  bool readAt(const std::string& path, size_t offset, char* buf, size_t want, size_t& got) override {
    got = 0;
    File f = fsOf_().open(path.c_str(), FILE_READ);
    if (!f) return false;
    if (f.isDirectory()) {
      f.close();
      return false;
    }
    const size_t sz = f.size();
    if (offset >= sz) {   // at or past the end: nothing to read (the TxFiles contract)
      f.close();
      return true;
    }
    const bool sought = f.seek((uint32_t)offset);
    const int r = sought ? f.read(reinterpret_cast<uint8_t*>(buf), want) : -1;
    f.close();
    if (r < 0) return false;
    got = (size_t)r;
    return true;
  }
  bool fileSize(const std::string& path, size_t& out) override {
    File f = fsOf_().open(path.c_str(), FILE_READ);
    if (!f) return false;
    const bool dir = f.isDirectory();
    if (!dir) out = (size_t)f.size();
    f.close();
    return !dir;
  }
  size_t writeWhole(const std::string& path, const char* data, size_t len) override {
    File f = fsOf_().open(path.c_str(), FILE_WRITE);
    if (!f) return 0;
    const size_t w = f.write(reinterpret_cast<const uint8_t*>(data), len);
    f.close();
    return w;
  }
  bool rename(const std::string& from, const std::string& to) override {
    return fsOf_().rename(from.c_str(), to.c_str());
  }
  bool remove(const std::string& path) override { return fsOf_().remove(path.c_str()); }
  // Both listings walk the folder with POSIX readdir (lane E2-STORE): File::openNextFile ends
  // the walk on a refused allocation or a read error as if the folder ended, so a short
  // listing could not be told from a whole one. Here errno tells them apart.
  bool listFiles(const std::string& dir, std::vector<std::string>& names) override {
    return walk(dir, names, /*withFolders=*/false);
  }
  bool listNames(const std::string& dir, std::vector<std::string>& names) override {
    return walk(dir, names, /*withFolders=*/true);
  }

 private:
  fs::FS& (*fsOf_)();
  bool (*there_)();
  static constexpr size_t kVfsPathMax = 160;
  // The bare names of `dir`'s entries; false on any failure (no partial answer).
  bool walk(const std::string& dir, std::vector<std::string>& names, bool withFolders) {
    names.clear();
    const char* mp = fsOf_().mountpoint();
    char vp[kVfsPathMax];
    if (!mp) return false;
    const int n = snprintf(vp, sizeof(vp), "%s%s", mp, dir.c_str());
    if (n <= 0 || n >= (int)sizeof(vp)) return false;
    DIR* d = opendir(vp);
    if (!d) return false;
    bool ok = true;
    for (;;) {
      errno = 0;
      struct dirent* e = readdir(d);
      if (!e) {
        ok = errno == 0;   // the end of the folder, or a read error
        break;
      }
      if (e->d_name[0] == '.' && (e->d_name[1] == '\0' || (e->d_name[1] == '.' && e->d_name[2] == '\0'))) continue;
      // Every name counts as present for the absence proof; files are the regular entries.
      if (!withFolders && e->d_type != DT_REG) continue;
      try {
        names.emplace_back(e->d_name);
      } catch (const std::bad_alloc&) {
        ok = false;
        break;
      }
    }
    closedir(d);
    if (!ok) names.clear();
    return ok;
  }
};

// E2-Z17 (B6): the flash tier's calls with small blocks PSRAM-first (PsramFirstScope). LittleFS takes each
// open file's cache with a plain malloc, and the tier's walks build name lists and paths; outside a turn those
// landed in internal heap between longer-lived blocks (the largest block fell to 8,180 B on the classic). The
// bytes themselves are unchanged; IDF's flash driver bounces a PSRAM buffer through its own internal one.
class PsramFirstOps : public nimbus::orch::tx::CardOps {
 public:
  explicit PsramFirstOps(nimbus::orch::tx::CardOps& in) : in_(in) {}
  bool present() override { return in_.present(); }
  bool mayWrite() override { return in_.mayWrite(); }
  uint32_t largestInternal() override { return in_.largestInternal(); }
  uint32_t nowMs() override { return in_.nowMs(); }
  void lock() override { in_.lock(); }
  void unlock() override { in_.unlock(); }
  void pace() override { in_.pace(); }
  bool exists(const std::string& p) override { PsramFirstScope s; return in_.exists(p); }
  bool isDir(const std::string& p) override { PsramFirstScope s; return in_.isDir(p); }
  bool mkdir(const std::string& p) override { PsramFirstScope s; return in_.mkdir(p); }
  size_t append(const std::string& p, const char* d, size_t n) override { PsramFirstScope s; return in_.append(p, d, n); }
  bool readAt(const std::string& p, size_t off, char* buf, size_t want, size_t& got) override {
    PsramFirstScope s;
    return in_.readAt(p, off, buf, want, got);
  }
  bool fileSize(const std::string& p, size_t& out) override { PsramFirstScope s; return in_.fileSize(p, out); }
  size_t writeWhole(const std::string& p, const char* d, size_t n) override {
    PsramFirstScope s;
    return in_.writeWhole(p, d, n);
  }
  bool rename(const std::string& a, const std::string& b) override { PsramFirstScope s; return in_.rename(a, b); }
  bool remove(const std::string& p) override { PsramFirstScope s; return in_.remove(p); }
  bool listFiles(const std::string& d, std::vector<std::string>& n) override { PsramFirstScope s; return in_.listFiles(d, n); }
  bool listNames(const std::string& d, std::vector<std::string>& n) override { PsramFirstScope s; return in_.listNames(d, n); }

 private:
  nimbus::orch::tx::CardOps& in_;
};

fs::FS& cardFs() { return memory::dataFs(); }
fs::FS& flashFs() { return LittleFS; }

SdCard& sdCard() {
  static SdCard card(cardFs, memory::haveSd);
  return card;
}

// Ruling 130 item 6: the no-card routine state is at most 64 KB of internal flash.
constexpr size_t kFlashRoutineCap = 64 * 1024;

}  // namespace

nimbus::orch::tx::CardTxFiles& cardTxFiles() {
  static nimbus::orch::tx::CardTxFiles files(sdCard());
  return files;
}

nimbus::orch::tx::CardTxFiles& cardRoutineFiles() {
  static nimbus::orch::tx::CardTxFiles files(sdCard(), nimbus::orch::tx::kCardWriteInternalFloor,
                                             nimbus::orch::schedule::kStateDir);
  return files;
}

nimbus::orch::tx::CardTxFiles& flashRoutineFiles() {
  static SdCard flash(flashFs, flashMounted);
  static nimbus::orch::tx::CappedCard capped(flash, nimbus::orch::schedule::kStateDir, kFlashRoutineCap);
  static PsramFirstOps spill(capped);   // E2-Z17 (B6)
  static nimbus::orch::tx::CardTxFiles files(spill, nimbus::orch::tx::kCardWriteInternalFloor,
                                             nimbus::orch::schedule::kStateDir);
  return files;
}

// The one question of the storage tier (E2-Z10 replaces memory::haveSd with "is the card usable now?").
bool cardUsable() { return memory::haveSd(); }

// Review of wave 2: no card was fitted at boot (none mounted, none lost, no card fault, no latch held). A fitted
// card that went away is not "no card": its routines wait for it.
bool noCardAtBoot() {
  return !memory::haveSd() && !memory::sdLost() && !nimbus::fault::active(nimbus::fault::SD) &&
         !nimbus::card::heldUntilRestart();
}

// Ruling 133 items 1 and 2 (E2-Z15 item 12): a fitted card that never answered in this boot (the latch held it
// before the stores opened, until restart) is no card for this boot; one that answered and then stopped is not.
bool cardHeldFromBoot() { return !memory::haveSd() && nimbus::card::heldUntilRestart(); }
bool flashThisBoot() { return noCardAtBoot() || cardHeldFromBoot(); }

nimbus::orch::tx::TxFiles* routineFilesOrNull() {
  return sch::routineTier(cardUsable(), flashThisBoot(), cardRoutineFiles(), flashRoutineFiles());
}

namespace {
constexpr size_t kFlashTxCap = 384 * 1024, kFlashTxRoll = 48 * 1024;   // ruling 130 item 6
SdCard& flashCard() {
  static SdCard flash(flashFs, flashMounted);
  return flash;
}
nimbus::orch::tx::FlashTier& flashTier() {
  static nimbus::orch::tx::FlashTier tier(flashCard(), nimbus::orch::tx::kTxRoot, kFlashTxCap);
  return tier;
}
}  // namespace

nimbus::orch::tx::CardTxFiles& flashTxFiles() {
  static PsramFirstOps spill(flashTier());   // E2-Z17 (B6)
  static nimbus::orch::tx::CardTxFiles* files = [] {
    PsramFirstScope s;   // the files object and its later bookkeeping start in PSRAM
    auto* f = new nimbus::orch::tx::CardTxFiles(spill);
    f->setSegmentRoll(kFlashTxRoll);
    return f;
  }();
  return *files;
}

// The folders under /mem/tx on `f`; false: it could not be listed.
static bool foldersOn(SdCard& f, std::vector<std::string>& out) {
  std::vector<std::string> names;
  f.lock();
  const bool listed = f.listNames(nimbus::orch::tx::kTxRoot, names);
  if (listed)
    for (const std::string& n : names)
      if (f.isDir(std::string(nimbus::orch::tx::kTxRoot) + "/" + n)) out.push_back(n);
  f.unlock();
  return listed;
}
std::vector<std::string> flashFolders() {
  std::vector<std::string> out;
  (void)foldersOn(flashCard(), out);
  return out;
}
bool txFolders(std::vector<std::string>& out) {
  if (!flashThisBoot() && !cardUsable()) return false;
  return foldersOn(flashThisBoot() ? flashCard() : sdCard(), out);
}

uint64_t flashTierLeft() { return flashTier().evicted(); }
uint64_t flashTierClosedLeft() { return flashTier().closedEvicted(); }
uint32_t flashTierBulkLeft() { return flashTier().bulkEvictions(); }

std::string tierLine() {
  if (!flashThisBoot()) return "tier=card";
  size_t used = 0;
  SdCard& f = flashCard();
  f.lock();
  const bool read = flashTier().used(used);
  const size_t left = flashTier().left();   // E2-Z22: free under the cap (was the evicted bytes)
  f.unlock();
  char line[176];
  snprintf(line, sizeof line, "tier=flash%s used=%u cap=%u left=%u evicted=%u files=%u closed=%u",
           cardHeldFromBoot() ? "(held)" : "", read ? (unsigned)used : 0u, (unsigned)kFlashTxCap, (unsigned)left,
           (unsigned)flashTier().evicted(), (unsigned)flashTier().evictions(), (unsigned)flashTier().closedEvictions());
  return line;
}

}  // namespace agent::txdev
