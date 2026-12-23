// The device side of the earlier engine's import (migrate_device.h), lane E2-MIG.
#include "migrate_device.h"

#include <Arduino.h>
#include <LittleFS.h>

#include <memory>
#include <new>
#include <vector>

#include "../sys/agent_log.h"
#include "files_subsystem.h"     // files::saveText - the export of the old summary
#include "fs_atomic.h"           // writeFileAtomic, flashMounted
#include "memory_subsystem.h"    // memory::Lock, memory::episodic
#include "nimbus/harness/turn_memory.h"   // PsramFirstScope
#include "nimbus/orch/compact.h"          // FoldStore
#include "nimbus/orch/rbac.h"
#include "nimbus/orch/tx/export_pre_v2.h"   // the earlier engine's scratchpad and open questions (G83)
#include "notes_device.h"        // notesdev::notebook
#include "orchestrator.h"        // orchestrator::utcOffsetAt
#include "nimbus/orch/owner_prefs.h"   // kPrefsPath - the earlier engine's rules file
#include "prefs_subsystem.h"     // prefs::saves - a change of the rules file (E2-P-SKILL)
#include "tx_store_device.h"     // txdev::cardTxFiles - is there a transcript yet

namespace agent::migratedev {

namespace tx = nimbus::orch::tx;

namespace {

const char kChatsumPath[] = "/data/chatsum.txt";
const char kRulesMarkerPath[] = "/data/notes/rules_import.txt";
constexpr uint32_t kIndexWaitMs = 10u * 60u * 1000u;   // the longest a first start waits for the index

std::string readFlash(const char* path) {
  if (!flashMounted()) return std::string();
  File f = LittleFS.open(path, FILE_READ);
  if (!f) return std::string();
  String s = f.readString();
  f.close();
  return std::string(s.c_str(), s.length());
}

// A flash file read whole (lane E2-FIX3, findings R5 and R7): false when it cannot be opened or the
// read came back shorter than the file (a refused allocation inside readString). `size` is the
// file's own length, also on false when it was open.
bool readFlashWhole(const char* path, std::string& out, size_t& size) {
  out.clear();
  size = 0;
  if (!flashMounted()) return false;
  File f = LittleFS.open(path, FILE_READ);
  if (!f) return false;
  size = f.size();
  String s = f.readString();
  f.close();
  out.assign(s.c_str(), s.length());
  return out.size() == size;
}

// The fold record, read only: save is never called by a read of it, and does nothing here.
class ReadOnlyFoldIO : public nimbus::orch::FoldStoreIO {
 public:
  std::string load() override { return readFlash(kChatsumPath); }
  void save(const std::string&) override {}
};

std::unique_ptr<tx::EpisodicRowSource> s_rows;   // the last fill's (tg_poll only)

const char kFoldCopyDir[] = "/mem/tx-pre-e2";
const char kFoldCopyPath[] = "/mem/tx-pre-e2/chatsum.txt";

// The earlier engine's fold record as it stood before engine 2 first ran, kept once on the card,
// byte for byte. Never overwritten. Engine 2 no longer writes /data/chatsum.txt (lane E2-FIX2B,
// finding P5); an earlier engine-2 build mirrored its digests into it, and this copy is what
// putBackFoldRecord restores from.
void keepFoldCopy(const std::string& blob) {
  if (blob.empty() || !memory::haveSd()) return;
  memory::Lock lk;
  fs::FS& fs = memory::dataFs();
  if (fs.exists(kFoldCopyPath)) return;
  fs.mkdir("/mem");
  fs.mkdir(kFoldCopyDir);
  File f = fs.open(kFoldCopyPath, FILE_WRITE);
  if (!f) return;
  const size_t w = f.write(reinterpret_cast<const uint8_t*>(blob.data()), blob.size());
  f.close();
  if (w != blob.size()) fs.remove(kFoldCopyPath);   // a short copy is no copy: tried again next boot
}

// The copy above, whole ("" when absent or unreadable).
std::string readFoldCopy() {
  if (!memory::haveSd()) return std::string();
  memory::Lock lk;
  fs::FS& fs = memory::dataFs();
  File f = fs.open(kFoldCopyPath, FILE_READ);
  if (!f) return std::string();
  String s = f.readString();
  const size_t want = f.size();
  f.close();
  return s.length() == want ? std::string(s.c_str(), s.length()) : std::string();
}

// P5: a chat's record that an earlier engine-2 build replaced with its mirror is put back from the
// copy, once (the record then has the earlier engine's shape again). True when it was.
bool putBackFoldRecord(const std::string& chatId, const std::string& blob, size_t fileSize) {
  const std::string copy = readFoldCopy();
  std::string restored;
  if (copy.empty() || !tx::restoreFoldRecordFrom(blob, fileSize, copy, chatId, restored)) return false;
  const bool ok = writeFileAtomic(kChatsumPath, restored, "chatsum");
  alogf("e2: import: the fold record of chat %s was engine 2's mirror: %s from %s", chatId.c_str(),
        ok ? "put back" : "NOT put back", kFoldCopyPath);
  return ok;
}

// One export of the earlier engine's working notes (lane E2-Z3, G83; PRD section 9): its scratchpad
// and its open questions, each into project export-pre-v2 when that file is absent and the store holds
// something. Once, ever (lane E2-Z11): the marker tx::kExportPreV2MarkerPath is written when both are
// done, so neither Erase Storage nor a deleted export brings them back; a refused save is told in the
// log and tried again at the next boot. The earlier engine's own files are only read.
tx::ExportOutcome exportOne(const char* path, const std::string& text) {
  std::string err;
  const tx::ExportOutcome o = tx::exportInto(
      path, text,
      [](const std::string& project, const std::string& name) {
        memory::Lock lk;
        return memory::dataFs().exists(files::absPath(project, name).c_str());
      },
      [&err](const std::string& project, const std::string& name, const std::string& t) {
        return files::saveText(project, name, t, err);
      });
  if (o == tx::ExportOutcome::Saved) alogf("e2: import: the earlier engine's %s was exported (%u B)", path, (unsigned)text.size());
  if (o == tx::ExportOutcome::Refused) alogf("e2: import: the earlier engine's %s was not exported (%s)", path, err.c_str());
  return o;
}

void exportEarlierNotesOnce() {
  static bool done = false;
  if (done || !files::available() || !flashMounted()) return;
  done = true;
  if (LittleFS.exists(tx::kExportPreV2MarkerPath)) return;   // exported on an earlier boot
  std::string scratch;
  {
    memory::Lock lk;
    scratch = tx::scratchpadExport(memory::scratchpad());
  }
  const tx::ExportOutcome scratchDone = exportOne(tx::kScratchpadExportPath, scratch);
  std::string openq;
  (void)prefs::withOpenQStore([&](nimbus::orch::OpenQuestions& q) { openq = tx::openQuestionsExport(q.entries()); });
  const tx::ExportOutcome openqDone = exportOne(tx::kOpenQuestionsExportPath, openq);
  if (tx::exportComplete(scratchDone, openqDone)) {
    LittleFS.mkdir("/data");
    if (!writeFileAtomic(tx::kExportPreV2MarkerPath, std::string("done\n"), "export_pre_v2"))
      alog("e2: import: the pre-v2 export marker was not saved; the export is checked again next boot");
  }
}

}  // namespace

namespace {
// The earlier engine's fold record of the chat (its first conversation alone).
void fillFold(tx::MigrateDeps& m) {
  {
    ReadOnlyFoldIO io;
    keepFoldCopy(io.load());
    nimbus::orch::FoldStore folds;
    folds.begin(&io);
    m.fold = tx::oldFoldOf(folds.get(m.chatKey));
  }
  bool mirrored = false;
  if (!tx::dropMirroredPointer(*s_rows, m.fold, mirrored).ok() || !mirrored) return;
  ReadOnlyFoldIO io;
  std::string blob;
  size_t size = 0;
  // R7: the shared record file is rewritten only from a read of its full length; a short one does nothing.
  if (!readFlashWhole(kChatsumPath, blob, size))
    alogf("e2: import: %s read short (%u of %u B): no put-back", kChatsumPath, (unsigned)blob.size(), (unsigned)size);
  if (putBackFoldRecord(m.chatKey, blob, size)) {   // the earlier engine's own record, read again
    nimbus::orch::FoldStore folds;
    folds.begin(&io);
    m.fold = tx::oldFoldOf(folds.get(m.chatKey));
    mirrored = false;
    (void)tx::dropMirroredPointer(*s_rows, m.fold, mirrored);
  }
  if (mirrored)
    alogf("e2: import: the fold record of chat %s is engine 2's own mirror; its pointer is not used", m.chatKey.c_str());
}
}  // namespace

bool fill(tx::MigrateDeps& m) {
  exportEarlierNotesOnce();
  // E2-SML3: the first look after a /clear looks for its row, which only a whole index can say is not there.
  if (m.cleared && !historyReady(m.chatKey, /*quiet=*/true)) return false;
  s_rows.reset(new (std::nothrow) tx::EpisodicRowSource(
      m.chatId, [](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
        std::vector<nimbus::orch::EpisodicMessage> rows;
        {
          memory::Lock lk;
          rows = memory::episodic().query(q, &info);
        }
        vTaskDelay(1);   // lane E2-Z72 closing round: one tick between the import's pages, outside the lock
        return rows;
      }));
  if (!s_rows) return false;
  m.rows = s_rows.get();
  if (!m.cleared) fillFold(m);
  m.tzMinutes = (int16_t)orchestrator::utcOffsetAt((uint32_t)time(nullptr));
  m.exportText = [](const std::string& path, const std::string& text) {
    const size_t slash = path.find('/');
    if (slash == std::string::npos) return false;
    std::string err;
    const bool ok = files::saveText(path.substr(0, slash), path.substr(slash + 1), text, err);
    if (!ok) {
      (void)files::noteRefusal(err);   // a full store raises its one owner notice
      alogf("e2: import: the old summary was not exported (%s)", err.c_str());
    }
    return ok;
  };
  return true;
}

bool historyReady(const std::string& chatKey, bool quiet) {
  if (memory::episodicIndexComplete()) return true;
  // An index that stopped (its row cap, read errors) never completes: after kIndexWaitMs the import
  // runs over what the store answers, named in the log.
  if (millis() > kIndexWaitMs) {
    if (!quiet) alogf("e2: import of chat %s runs over an episodic index that is not complete", chatKey.c_str());
    return true;
  }
  bool reentry = false;
  if (!tx::isReentry(txdev::cardTxFiles(), chatKey, reentry).ok()) return true;   // no card: nothing to import
  if (!reentry && !quiet) alogf("e2: import of chat %s waits for the episodic index", chatKey.c_str());
  return reentry;
}

namespace {
// The chat's newest rows on the card's store, `limit` at most; false: there is no such store (`cannotTell` when its index is
// still being built).
bool newestOnCard(const std::string& chatKey, int limit, std::vector<nimbus::orch::EpisodicMessage>& out, bool& cannotTell) {
  if (!memory::haveSd()) return false;
  cannotTell = !memory::episodicIndexComplete();
  if (cannotTell) return true;
  nimbus::orch::MsgQuery q;
  q.sessionId = chatKey;
  q.limit = limit;
  memory::Lock lk;
  out = memory::episodic().query(q);
  return true;
}
}  // namespace

bool importDue(const std::string& chatKey) {
  std::vector<nimbus::orch::EpisodicMessage> rows;
  bool cannotTell = false;
  return newestOnCard(chatKey, 1, rows, cannotTell) && (cannotTell || !rows.empty());
}

bool earlierRows(const std::string& chatKey) {
  std::vector<nimbus::orch::EpisodicMessage> rows;
  bool cannotTell = false;
  return newestOnCard(chatKey, (int)tx::kEarlierLook, rows, cannotTell) &&
         (cannotTell || tx::holdsEarlierRows(rows, tx::kEarlierLook));
}

uint32_t lastQueries() { return s_rows ? s_rows->queries() : 0; }

void importRulesOnce() {
  // Lane E2-P-SKILL: at start, then again after each save of the rules file (the web Rules page,
  // /prefs), so a rule changed there applies to the next turn; the import is a sync (added, updated,
  // removed by its record), so running it again changes only what changed.
  static bool started = false;
  static uint32_t seen = 0;
  const uint32_t saves = prefs::saves();
  if (started && saves == seen) return;
  started = true;
  memory::Lock lk;   // E2-Z15 item 6: the pinned notes' read-modify-write, one writer at a time
  seen = saves;
  if (!flashMounted()) return;
  const uint32_t t0 = millis();
  // R5: the rules from the file itself, read under the store's lock and checked whole; a read that
  // is not whole changes no note (an unopened file is not read at all).
  std::string blob;
  size_t size = 0;
  bool opened = false;
  {
    memory::Lock lk;
    opened = readFlashWhole(nimbus::orch::kPrefsPath, blob, size) || size > 0;
  }
  if (!opened) return;
  const tx::RulesRead read = tx::oldRulesFrom(blob, size);
  if (!read.whole)
    alogf("e2: rules import: %s not read whole (%u of %u B): no rule note changed", nimbus::orch::kPrefsPath,
          (unsigned)blob.size(), (unsigned)size);
  const std::string marker = readFlash(kRulesMarkerPath);
  std::string next;
  tx::RulesImportOutcome out;
  {
    const PsramFirstScope psram;
    const nimbus::orch::Principal owner = nimbus::orch::principalForRole("owner", nimbus::orch::Role::Admin);
    tx::importRules(read, marker, notesdev::notebook(), owner, next, out);
  }
  bool saved = true;
  if (next != marker) {
    memory::Lock lk;   // serialized with Erase Storage's wipe of /data/notes (lane E2-Z11)
    if (memory::erasing()) {
      saved = false;
    } else {
      LittleFS.mkdir("/data");
      LittleFS.mkdir("/data/notes");
      saved = writeFileAtomic(kRulesMarkerPath, next, "rules_import");
    }
  }
  alogf("e2: rules import: %u rules, added=%u updated=%u kept=%u removed=%u refused=%u marker=%s %u ms%s%s",
        (unsigned)read.rules.size(), (unsigned)out.added, (unsigned)out.updated, (unsigned)out.kept,
        (unsigned)out.removed, (unsigned)out.refused, saved ? "ok" : "NOT saved", (unsigned)(millis() - t0),
        out.firstError.empty() ? "" : " first refusal: ", out.firstError.c_str());
}

#ifdef NIMBUS_TEST
std::string setAside(const std::string& chatIn) {
  std::string chat = chatIn;
  while (!chat.empty() && (chat.back() == ' ' || chat.back() == '\r' || chat.back() == '\n')) chat.pop_back();
  if (!tx::chatKeyOk(chat)) return "TXASIDE ERR bad chat key";
  if (orchestrator::turnInFlight()) return "TXASIDE ERR a turn is running";
  if (!memory::haveSd()) return "TXASIDE ERR no card";
  const std::string from = "/mem/tx/" + chat;
  const std::string to = "/mem/tx-aside/" + chat + "-" + std::to_string((unsigned long)time(nullptr));
  memory::Lock lk;
  fs::FS& fs = memory::dataFs();
  if (!fs.exists(from.c_str())) return "TXASIDE NONE " + from;
  fs.mkdir("/mem/tx-aside");
  const bool ok = fs.rename(from.c_str(), to.c_str());
  return std::string(ok ? "TXASIDE OK " : "TXASIDE ERR rename ") + from + " -> " + to;
}

namespace {

// A name in /mem/tx that belongs to `chat`: its base folder, a closed generation <chat>_c<digits>, or its kept
// waiting list <chat>.wait.json (and that file's .tmp and .unread-N companions).
bool dropName(const std::string& name, const std::string& chat) {
  if (name == chat) return true;
  if (name.compare(0, chat.size(), chat) != 0) return false;
  const std::string rest = name.substr(chat.size());
  if (rest.size() > 2 && rest.compare(0, 2, "_c") == 0 && rest.find_first_not_of("0123456789", 2) == std::string::npos)
    return true;
  return rest.compare(0, 10, ".wait.json") == 0;
}

struct DropCount {
  unsigned folders = 0, files = 0, failed = 0;
  unsigned long long bytes = 0;
};

// One path removed, a folder with everything in it; the card lock taken per file (the loop's timed take) and a
// yield between files.
void dropPath(fs::FS& fs, const std::string& path, DropCount& c, int depth = 0) {
  bool dir = false;
  std::vector<std::pair<std::string, bool>> kids;
  {
    memory::LoopLock lk(5000);
    if (!lk) { ++c.failed; return; }
    File f = fs.open(path.c_str());
    if (!f) { ++c.failed; return; }
    dir = f.isDirectory();
    if (dir)
      for (File e = f.openNextFile(); e; e = f.openNextFile()) {
        std::string n = e.name();
        const size_t slash = n.rfind('/');
        if (slash != std::string::npos) n = n.substr(slash + 1);
        kids.emplace_back(path + "/" + n, e.isDirectory());
        e.close();
      }
    if (!dir) {
      const size_t size = f.size();
      f.close();
      if (fs.remove(path.c_str())) ++c.files, c.bytes += size;
      else ++c.failed;
    }
  }
  if (!dir) { delay(1); return; }
  for (const auto& k : kids)
    if (depth < 4) dropPath(fs, k.first, c, depth + 1);
    else ++c.failed;
  memory::LoopLock lk(5000);
  if (lk && fs.rmdir(path.c_str())) ++c.folders;
  else ++c.failed;
  delay(1);
}

void dropIn(fs::FS& fs, const std::string& chat, DropCount& c) {
  std::vector<std::string> hits;
  {
    memory::LoopLock lk(5000);
    if (!lk) { ++c.failed; return; }
    File d = fs.open(tx::kTxRoot);
    if (!d || !d.isDirectory()) return;
    for (File e = d.openNextFile(); e; e = d.openNextFile()) {
      std::string n = e.name();
      const size_t slash = n.rfind('/');
      if (slash != std::string::npos) n = n.substr(slash + 1);
      if (dropName(n, chat)) hits.push_back(std::string(tx::kTxRoot) + "/" + n);
      e.close();
    }
  }
  for (const std::string& h : hits) dropPath(fs, h, c);
}

}  // namespace

std::string dropChat(const std::string& chatIn) {
  std::string chat = chatIn;
  while (!chat.empty() && (chat.back() == ' ' || chat.back() == '\r' || chat.back() == '\n')) chat.pop_back();
  if (!tx::chatKeyOk(chat)) return "TXDROP ERR bad chat key";
  if (orchestrator::turnInFlight()) return "TXDROP ERR a turn is running";
  DropCount card, flash;
  if (memory::haveSd()) dropIn(memory::dataFs(), chat, card);
  if (flashMounted()) dropIn(LittleFS, chat, flash);
  char line[200];
  std::snprintf(line, sizeof line,
                "TXDROP %s card folders=%u files=%u bytes=%llu failed=%u flash folders=%u files=%u bytes=%llu "
                "failed=%u restart needed",
                chat.c_str(), card.folders, card.files, card.bytes, card.failed, flash.folders, flash.files,
                flash.bytes, flash.failed);
  return line;
}
#endif

}  // namespace agent::migratedev
