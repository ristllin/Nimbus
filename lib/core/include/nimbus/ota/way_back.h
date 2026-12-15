#pragma once
// The way back (lane E2-P-REL): the owner's `/update back` on an engine-2 device installs the
// stable release when it is older than the running firmware, which is how an engine-2 device
// (the v5.9.x line) goes back to a release of the earlier engine (v5.2.x) over the air.
//
// The rule: never automatic, never a version trick. The owner asks; the device leaves the
// candidate channel (the glue sets the stable channel first, fail closed, nimbus/ota/
// ota_channel.h), runs a fresh check of the stable manifest, says what it found, and on
// `/update back yes` installs it as a forced manual install (requestInstall force: the
// same path as the web page's force=1 and the cable, signature and type still checked).
// A forced install writes only the other app slot: the card, the files, the notes and the
// conversation stay; the earlier engine reads its own stores, which engine 2 never wrote
// over (src/agent/migrate_device.h).
//
// Header-only and portable: the decision and its owner lines, host-tested in
// test/test_ota_way_back; the glue is src/agent/commands_plain.cpp (engine 2 only).

#include <cstdint>
#include <cstring>
#include <string>

#include "nimbus/ota/ota_logic.h"   // compareVersions, parseVersion

namespace nimbus {
namespace ota {

enum class BackStep : uint8_t {
  Busy,          // an install runs
  Unsupported,   // this build cannot update itself
  StartCheck,    // no check of the stable manifest since the ask: start one
  Waiting,       // that check is still running
  CheckFailed,   // that check failed: the next ask starts another
  Offer,         // the stable release is older: ask for `/update back yes`
  Install,       // confirmed and older: forced install of the stable release
  NothingOlder,  // the stable release is not older (or its version unreadable): nothing to go back to
  NeedPower,     // confirmed and older, but the battery gate a normal install applies refuses (E2-REP4)
  NoImage,       // E2-Z65: the settled check found no stable image for this device's release type
  NoRelease,     // E2-Z65 round two: the settled check found no stable release published at all (HTTP 404)
};

struct BackAsk {
  bool confirm = false;          // the owner sent `/update back yes`
  bool installing = false;       // an install runs or waits on the poll task
  bool checkedOnStable = false;  // a check started by `/update back` on the stable channel
  const char* state = "";        // otaupd::statusStr()
  const char* running = "";      // NIMBUS_FW_VERSION
  const char* latest = "";       // otaupd::latestSeen(): that check's stable version
  bool needPower = false;        // the battery gate of a normal install refuses now (installGate NeedPower)
  const char* type = "";         // E2-Z65: the release type the check matched (otaupd::releaseType())
  CheckSettle settle = CheckSettle::Found;   // E2-Z65 round two: why the check settled (otaupd::lastSettle())
};

// The step once the stable check has settled (up-to-date or available).
inline BackStep settledStep(const BackAsk& a) {
  // E2-Z65: why the check settled decides first, so a version an earlier check left (a candidate's) never stands for
  // the stable release; a settled check with no version at all found no image either.
  if (a.settle == CheckSettle::NoRelease) return BackStep::NoRelease;
  const char* latest = a.latest ? a.latest : "";
  if (a.settle == CheckSettle::NoImage || !*latest) return BackStep::NoImage;
  int ma = 0, mi = 0, pa = 0;
  if (!parseVersion(latest, ma, mi, pa) || compareVersions(latest, a.running) >= 0) return BackStep::NothingOlder;
  if (!a.confirm) return BackStep::Offer;
  return a.needPower ? BackStep::NeedPower : BackStep::Install;   // E2-REP4: the forced install checks the battery too
}

inline BackStep backStep(const BackAsk& a) {
  const char* st = a.state ? a.state : "";
  if (a.installing) return BackStep::Busy;
  if (strcmp(st, "unsupported") == 0) return BackStep::Unsupported;
  if (!a.checkedOnStable || strcmp(st, "idle") == 0) return BackStep::StartCheck;
  if (strcmp(st, "checking") == 0) return BackStep::Waiting;
  if (strcmp(st, "up-to-date") != 0 && strcmp(st, "available") != 0) return BackStep::CheckFailed;
  return settledStep(a);
}

// E2-Z65: the stable release has no image for this release type. The type stays out of the owner's line (the copy
// pass of 15 Dec 2026: no slugs in a person's words); the way that works is the cable and the web flasher
// (docs/quick-start/flash.md: Chrome or Edge; a browser install starts the device's settings over).
inline std::string noImageLine(const char* type) {
  (void)type;
  return "This device can't go back over Wi-Fi. Connect it to a computer with a USB cable and open "
         "docs.cumulo-nimbus.ai/flash in Chrome or Edge to go back. That install starts the device's settings over. "
         "(ref U05)";
}

// The answer when "/update back yes" could not start its install (requestInstall's code): the cause's own
// step in words that fit going back, never the raw code (the copy pass of 15 Dec 2026, item 15). The
// unknown fallback alone carries (ref U03).
inline std::string backRefusalLine(const char* why) {
  const std::string w = why ? why : "";
  if (w == "need-power") return "Battery is low. Plug the device in, then send /update back yes again.";
  if (w == "unsupported") return noImageLine("");
  if (w == "not-available") return "The previous version isn't ready to install. Send /update back to check again.";
  if (w == "no-wifi" || w == "busy" || w == "low-heap") return installRefusalCopy(w.c_str(), /*chat=*/false, false);
  return "Couldn't start going back. Send /update back yes again in a few minutes. (ref U03)";
}

// The answer when "/update back" could not start its check: the screen's short line would name no step here.
inline std::string backCheckRefusalLine(const char* why) {
  const std::string w = why ? why : "";
  if (w == "unsupported") return noImageLine("");
  return checkRefusalCopy(why);
}

// The owner's line for a step (Telegram copy: plain, no '"', names the next step).
inline std::string backLine(BackStep s, const char* latest, const char* running, const char* type = "") {
  const std::string l = latest ? latest : "", r = running ? running : "";
  switch (s) {
    case BackStep::Busy: return "An update is already installing. Send /update back again when it is done.";
    case BackStep::Unsupported:
      return noImageLine(type);   // the same cause and way out
    case BackStep::StartCheck: return "Checking for the previous regular version. Send /update back again in a minute.";
    case BackStep::Waiting: return "Still checking. Send /update back again in a minute.";
    case BackStep::CheckFailed: return "Couldn't check for the previous version. Send /update back to try again. (ref U04)";
    case BackStep::Offer:
      return "You can go back to version " + l + " (you're on " + r +
             "). Your files, rules and conversations stay. The assistant won't use what it learned since " + r +
             " until you update again; nothing is deleted. Send /update back yes to go back.";
    case BackStep::Install:
      return "Going back to version " + l +
             ". The device restarts in about two minutes; keep it plugged in. Your files, rules and conversations stay.";
    case BackStep::NothingOlder:
      // The regular version is not older than this one (the same version, a newer one, or one it can't read).
      // Lane E2-FLIP: on v6.0.0 nothing older exists over Wi-Fi, and the web flasher installs the latest version
      // (v6.0.0 itself), so the line names neither; the cable way back for support is on its row (ref U08).
      return "There's no earlier version to go back to from this one (you're on " + r + "). (ref U08)";
    case BackStep::NeedPower:
      return "The battery is too low to go back to version " + l + ". Plug the device in, then send /update back yes again.";
    case BackStep::NoImage:
      return noImageLine(type);
    case BackStep::NoRelease:
      return "There's no earlier version to go back to yet.";
  }
  return std::string();
}

}  // namespace ota
}  // namespace nimbus
