#include "nimbus/orch/store_full.h"

// A full file store, said once (see store_full.h). Pure state and strings; no I/O.
namespace nimbus {
namespace orch {

bool StoreFullEpisode::refused(bool full) {
  if (full) refusing_.store(true);
  if (full && !active_.exchange(true)) notice_.store(true);
  return full;
}

bool StoreFullEpisode::reclaimed() {
  const bool first = !active_.exchange(true);
  if (first && !notice_.load()) reclaimNotice_.store(true);
  return first;
}

void StoreFullEpisode::room() {
  active_.store(false);
  refusing_.store(false);
  notice_.store(false);
  reclaimNotice_.store(false);
}

bool StoreFullEpisode::takeNotice() { return notice_.exchange(false); }

bool StoreFullEpisode::takeReclaimNotice() { return reclaimNotice_.exchange(false); }

// The owner's copy pass of 15 Dec 2026 (lane E2-COPYA). Telegram puts the device's name before each ("Lumi: ..."),
// which the coordinator's ruling keeps.
const char kStoreFullNotice[] =
    "File storage is full, so new photos and files aren't being saved. Delete files you don't need on the device's "
    "web page (Library > Files), then send them again.";

// E2-COPYA asked for the log only and a quiet line in the Files section; that line does not exist yet (deferred
// row background:storage.file_store_reclaimed), so the notice stays, in the same plain words.
const char kStoreReclaimNotice[] =
    "Older copies of received photos and files were cleared to make room. Your own files weren't touched.";

std::string storeFullFact(bool photo, bool inHistory) {
  std::string out =
      "\n[Not saved to the file store: it is full. The device has already sent the owner a "
      "message saying so, with the steps to make room and send it again, so do not explain "
      "it, say how to make room or offer to save it later: at most say in a few words that it "
      "was not saved. Do not ask which files to delete (only the owner can, on the device web "
      "page).";
  if (inHistory) out += std::string(" The ") + (photo ? "photo" : "file") + " itself stays in this chat's history.";
  return out + "]";
}

bool mediaRowLanded(bool captured, bool sdLog, bool lastAppendOk, int heldRows) {
  if (!captured) return false;
  return !sdLog || (lastAppendOk && heldRows == 0);
}

const char kStoreFullToolNote[] =
    " The file store is full. The device tells the owner once, with how to make room; say "
    "in a few words that this was not saved, and do not explain the store or ask which "
    "files to delete.";

}  // namespace orch
}  // namespace nimbus
