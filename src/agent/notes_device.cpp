#include "notes_device.h"

#include <Arduino.h>   // xPortCanYield
#include <FS.h>
#include <LittleFS.h>

#include <algorithm>
#include <vector>

#include <new>

#include "asks_device.h"                     // the desk of what waits for the owner (E2-ASK2)
#include "fs_atomic.h"                       // agent::writeFileAtomic, flashMounted
#include "memory_subsystem.h"                // the card lock, dataFs, haveSd
#include "tx_store_device.h"                 // flashThisBoot - a member's notes with no card this boot (E2-Z15)
#include "nimbus/harness/plain/flash_carry.h"   // mergeNotes - their carry to the card
#include "nimbus/fault.h"                    // FAULT sd_io
#include "../sys/psram_static.h"             // psramObject
#include "../sfx/sound_fx.h"                 // G41: the memory-saved cue
#include "nimbus/harness/plain/cues.h"       // G41: memSavedCue
#include "nimbus/harness/plain/request.h"    // toolDecl, declSchema
#include "nimbus/harness/turn_memory.h"      // PsramFirstScope

namespace agent::notesdev {

namespace notes = nimbus::orch::notes;

namespace {

constexpr char kOwnerDir[] = "/data/notes";
constexpr char kCardDir[] = "/mem/notes";

const char* extOf(notes::Shelf s) {
  switch (s) {
    case notes::Shelf::Pinned: return ".md";
    case notes::Shelf::More: return ".more.md";
    case notes::Shelf::Pending: return ".pending.md";
  }
  return ".md";
}

bool isOwner(const std::string& person) { return person == "owner"; }

// Read a whole file from `fs`: a missing file is true and empty.
bool readWhole(fs::FS& fs, const std::string& path, std::string& out) {
  out.clear();
  if (!fs.exists(path.c_str())) return true;
  File f = fs.open(path.c_str(), FILE_READ);
  if (!f || f.isDirectory()) return false;
  const size_t sz = f.size();
  out.resize(sz);
  const size_t got = sz ? f.read(reinterpret_cast<uint8_t*>(&out[0]), sz) : 0;
  f.close();
  if (got != sz) {
    out.clear();
    return false;
  }
  return true;
}

// The owner's files on internal flash and a member's on the card. Files are named by the person
// key alone (notes::personKey: "owner" or a chat id of [0-9-]), so no path comes from the model.
class DeviceNotesIo : public notes::NotesIo {
 public:
  bool available(const std::string& person) override {
    if (person.empty()) return false;
    return onFlash(person) ? flashMounted() : memory::haveSd();
  }

  bool read(const std::string& person, notes::Shelf s, std::string& out) override {
    if (!available(person) || !xPortCanYield()) return false;
    const std::string p = path(person, s);
    if (onFlash(person)) return readWhole(LittleFS, p, out);
    memory::Lock g;
    fs::FS& fs = memory::dataFs();
    // A write cut between its two renames leaves the old copy as the .bak file only; a bare temp
    // file (a cut mid-write) is never read.
    if (!fs.exists(p.c_str()) && fs.exists((p + ".bak").c_str())) return readWhole(fs, p + ".bak", out);
    return readWhole(fs, p, out);
  }

  bool write(const std::string& person, notes::Shelf s, const std::string& bytes) override {
    if (!available(person) || !xPortCanYield()) return false;
    const std::string p = path(person, s);
    if (onFlash(person)) {
      memory::Lock g;
      if (memory::erasing()) return false;   // Erase Storage holds this lock while it wipes /data/notes (E2-Z11)
      LittleFS.mkdir("/data");
      LittleFS.mkdir(kOwnerDir);
      return writeFileAtomic(p.c_str(), bytes, "notes");
    }
    return writeCard(p, bytes);
  }

  notes::Caps caps(const std::string& person) override {
    return isOwner(person) ? notes::kOwnerCaps : notes::kMemberCaps;
  }

 public:
  // E2-Z15 item 12 (ruling 133 item 1): with no card for this boot (none fitted, or one held from boot) a
  // member's notes are on internal flash beside the owner's, carried to the card at the first boot it answers.
  static bool onFlash(const std::string& person) { return isOwner(person) || txdev::flashThisBoot(); }
  static std::string path(const std::string& person, notes::Shelf s) {
    return std::string(onFlash(person) ? kOwnerDir : kCardDir) + "/" + person + extOf(s);
  }

  // FAT cannot rename over a file: the temp is written whole, the old file renamed to .bak, the
  // temp renamed into place, the .bak removed. Every cut leaves the old or the new copy readable.
  static bool writeCard(const std::string& p, const std::string& bytes) {
    if (nimbus::fault::active(nimbus::fault::SD_IO)) return false;
    memory::Lock g;
    fs::FS& fs = memory::dataFs();
    if (!fs.exists(kCardDir)) {
      fs.mkdir("/mem");
      if (!fs.mkdir(kCardDir) && !fs.exists(kCardDir)) return false;
    }
    const std::string tmp = p + ".tmp", bak = p + ".bak";
    if (!writeTemp(fs, tmp, bytes)) return false;
    const bool had = fs.exists(p.c_str());
    if (had) {
      if (fs.exists(bak.c_str())) fs.remove(bak.c_str());
      if (!fs.rename(p.c_str(), bak.c_str())) return fs.remove(tmp.c_str()), false;
    }
    if (!fs.rename(tmp.c_str(), p.c_str())) {
      if (had) fs.rename(bak.c_str(), p.c_str());   // the old copy back in place
      fs.remove(tmp.c_str());
      return false;
    }
    if (had) fs.remove(bak.c_str());
    return true;
  }
  static bool writeTemp(fs::FS& fs, const std::string& tmp, const std::string& bytes) {
    File f = fs.open(tmp.c_str(), FILE_WRITE);
    if (!f) return false;
    const size_t w = f.write(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    f.close();
    if (w == bytes.size()) return true;
    fs.remove(tmp.c_str());
    return false;
  }
};

DeviceNotesIo& deviceIo() {
  static DeviceNotesIo io;
  return io;
}

// One member's shelf from flash to the card: pinned and unpinned merged by key (the flash copy is the newer);
// the pending shelf only onto an empty card shelf (its ids are the person's own). The flash file goes once the
// card holds the result; false keeps it on flash.
bool carryShelf(const std::string& person, notes::Shelf s) {
  const std::string flashPath = std::string(kOwnerDir) + "/" + person + extOf(s);
  const std::string cardPath = std::string(kCardDir) + "/" + person + extOf(s);
  std::string fresh, onCard;
  if (!readWhole(LittleFS, flashPath, fresh) || fresh.empty()) return false;
  {
    memory::Lock g;
    if (!readWhole(memory::dataFs(), cardPath, onCard)) return false;
  }
  if (s == notes::Shelf::Pending && !onCard.empty()) return false;   // kept on flash, never mixed
  const std::string merged = s == notes::Shelf::Pending ? fresh : agent::plain::mergeNotes(onCard, fresh);
  if (!DeviceNotesIo::writeCard(cardPath, merged)) return false;
  memory::Lock g;
  return LittleFS.remove(flashPath.c_str());
}

}  // namespace

uint32_t carryMemberNotes() {
  if (!memory::haveSd() || !flashMounted()) return 0;
  std::vector<std::string> people;
  {
    memory::Lock g;
    File dir = LittleFS.open(kOwnerDir);
    for (File f = dir ? dir.openNextFile() : File(); f; f = dir.openNextFile()) {
      const std::string name = f.name();
      const size_t dot = name.find('.');
      const std::string person = name.substr(0, dot);
      if (!isOwner(person) && !person.empty() && std::find(people.begin(), people.end(), person) == people.end())
        people.push_back(person);
    }
  }
  uint32_t carried = 0;
  for (const std::string& p : people)
    for (notes::Shelf s : {notes::Shelf::Pinned, notes::Shelf::More, notes::Shelf::Pending}) carried += carryShelf(p, s);
  return carried;
}

notes::Notebook& notebook() {
  static notes::Notebook& nb = ::nimbus::psramObject<notes::Notebook>(deviceIo());
  return nb;
}

void registerNote(nimbus::orch::ToolRegistry& reg, notes::OriginFn origin) {
  const auto* decl = agent::plain::toolDecl("note");
  if (!decl) return;
  notes::OriginFn from = origin ? std::move(origin) : notes::OriginFn([] { return notes::Origin::Unattended; });
  reg.add(
      "note", decl->description,
      [from](ArduinoJson::JsonObjectConst args, const nimbus::orch::Principal& who) {
        const PsramFirstScope psram;
        const notes::Origin origin = from();
        nimbus::orch::ToolResult r;
        {
          memory::Lock lk;   // E2-Z15 item 6: the notes' read-modify-write under the card lock (the LAN's held note)
          r = notebook().call(args, who, origin);
        }
        if (origin != notes::Origin::Attended) asksdev::dirty();   // kept: it waits for the owner (E2-ASK2)
        // G41: a note stored now (not one kept for approval) plays engine 1's "memory saved" cue.
        if (agent::plain::memSavedCue(r.success, origin, args["op"] | "")) ::sfx::fire(nimbus::sfx::Ev::MemSaved);
        return r;
      },
      agent::plain::declSchema(*decl, false));
}

std::string pinnedNotesFor(const nimbus::orch::Principal& who) {
  const PsramFirstScope psram;
  try {
    return notebook().pinnedBlock(who);
  } catch (const std::bad_alloc&) {
    return std::string();
  }
}

}  // namespace agent::notesdev
