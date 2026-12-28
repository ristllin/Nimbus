#pragma once
#include <cstddef>
#include <cstdint>

// OTA update - the PURE, host-tested core. Owns every decision the device glue
// (src/sys/ota_update.cpp) must not improvise: version compare, manifest
// parse+validation, the canonical signed message, the update state machine,
// install eligibility, and the boot-health/rollback + auto-install policies.
// NO Arduino, NO mbedtls - crypto (SHA-256 stream, ECDSA verify) and flash IO
// stay in the device glue; everything decidable from plain data lives here.

namespace nimbus {
namespace ota {

// --- version ----------------------------------------------------------------
// Accepts "v2.10.0" / "2.10.0"; anything after a '-' or '+' is ignored
// ("v2.10.0-rc1" parses as 2.10.0). Returns false on malformed input.
bool parseVersion(const char* s, int& maj, int& min, int& pat);

// <0 if a<b, 0 if equal, >0 if a>b. An unparseable side compares OLDER than a
// parseable one (a device with a garbage version should still accept updates);
// two unparseable versions compare equal.
int compareVersions(const char* a, const char* b);

// --- manifest ---------------------------------------------------------------
inline constexpr uint32_t kMinFwBytes = 512u * 1024u;       // sanity floor
inline constexpr uint32_t kMaxFwBytes = 0x640000u;          // one 6.5 MB app slot
inline constexpr uint8_t  kMaxSigLen  = 80;                 // DER ECDSA P-256 <= 72

struct VariantInfo {
  char     url[224]   = {0};      // https only, length-bounded
  uint32_t size       = 0;        // exact firmware.bin byte count
  uint8_t  sha256[32] = {0};      // decoded from manifest hex
  char     shaHex[65] = {0};      // lowercase hex (kept for the signed message)
  uint8_t  sig[kMaxSigLen] = {0}; // DER ECDSA signature (decoded from base64)
  uint8_t  sigLen     = 0;
};

// holdHeads (RB-OTA1): the heads a release must not install itself on. An array of
// "host/model" entries, where model is an exact id, a prefix ending in '*', or "*",
// host is a provider slug or "*", and a leading '!' excepts instead of holding; for
// each head the LAST matching entry decides. Rendered from the head qualification
// table (nimbus/orch/head_qual.h) by tools/make_manifest.py --hold-line.
// It is an AVAILABILITY control, not a security one: it sits outside the signed
// message (buildSigMessage is unchanged, so v5.1.1 and v5.1.2 devices still verify
// these manifests, and their parser filters the field out unread). Whoever can alter
// the manifest in transit can add a hold (the device then waits for a manual
// install) or drop one (the device then auto-installs an image the owner's key
// signed, which it would accept anyway). The signature still binds every image.
inline constexpr uint8_t kMaxHoldHeads   = 24;
inline constexpr size_t  kHoldEntryMax   = 63;    // bytes per entry, '!' included
inline constexpr size_t  kHoldHeadsCap   = 512;   // the entries, '\n'-separated

// prices (lane E2-PRC2): the signed price file the stable manifest names (nimbus/orch/price_file.h). Optional
// and outside the firmware's signed message: it carries its own signature, over
// "nimbus-prices-v1\n<date>\n<sha256>\n". A malformed entry is dropped (present false, the reason in err) and
// never fails the manifest: a price problem never holds a firmware update. Firmware before v6.1.0 filters the
// field out unread.
inline constexpr uint32_t kPricesMaxBytes = 16u * 1024u;   // the price document's hard cap
struct PricesRef {   // plain data: a value-initialized one ({}) is all zero
  bool        present;
  const char* err;          // why an entry was dropped ("prices-entry"); nullptr when none or kept
  char        date[11];     // "YYYY-MM-DD"
  uint32_t    size;         // the document's exact byte count
  char        sig[112];     // base64 DER ECDSA, as published
};

struct ManifestInfo {
  char version[24]    = {0};      // e.g. "v2.11.0"
  char build[40]      = {0};
  char notes[96]      = {0};      // human line for web UI / Telegram
  char minVersion[24] = {0};      // "" = no floor; gates AUTO install only
  VariantInfo v;                  // the requested variant only
  uint8_t holdCount   = 0;        // entries in holdHeads (0 = no hold)
  char holdHeads[kHoldHeadsCap] = {0};   // validated entries, '\n'-separated
  char holdLine[3]    = {0};      // "e1"/"e2": the line the hold guards against moving onto; "" = absent or malformed
  PricesRef prices;               // set (zeroed first) by parseManifest before the variant is looked up
};

// Parse + validate manifest JSON for one variant. On failure returns false and
// (if errOut) points errOut at a static reason string ("schema", "version",
// "variant", "url", "size", "sha256", "sig", "holdHeads"). A holdHeads that is not
// an array of valid entries, or holds more than kMaxHoldHeads, rejects the whole
// manifest: no update rather than a guessed hold. Accepts only schema==2 (typed
// manifests; see the device-type slugs below), an https URL, size in
// [kMinFwBytes, kMaxFwBytes], 64-hex sha256, base64 DER sig. The "variant"
// argument is the device TYPE (e.g. "nimbus-tft", "freenove-28"); an untyped
// device passes "" and never matches, which the glue reports as "no update".
bool parseManifest(const char* json, size_t len, const char* variant,
                   ManifestInfo& out, const char** errOut = nullptr);

// --- head hold (RB-OTA1) -------------------------------------------------------
// True when the manifest holds the head (host, model) back from the AUTOMATIC
// install. A manifest with no holdHeads entry holds nothing. With entries, an
// unknown head (empty host or model) is held: fail closed. A manual install (web
// page, /update, the device menu) never consults this.
bool headHeld(const ManifestInfo& m, const char* host, const char* model);
// Lane E2-FLIP: whether the hold applies to a device running `runningLine` ("e1"/"e2"). The
// manifest's optional holdLine (outside the signed message; v5.2.x's filter drops it) names the
// line the hold guards against moving onto: a device already on that line is not held by it.
// Absent or malformed holdLine: the hold applies (fail safe).
bool holdApplies(const ManifestInfo& m, const char* runningLine);
// The one owner line a held release sends instead of the "available" notice.
// `host`/`model` name the held head (kept in the log, not in the line). `autoUpdate`:
// the owner's automatic updates (only then does a hold keep it from installing by
// itself). Returns the length, or 0 when buf is too small.
size_t holdNotice(char* buf, size_t cap, const char* version, const char* host,
                  const char* model, bool autoUpdate);
// The owner line for a release whose minimum version is above this one (it can't install
// over Wi-Fi here): "Version X is ready. " + the min-version refusal, no /update step.
// Returns the length, or 0 when buf is too small.
size_t minVersionNotice(char* buf, size_t cap, const char* version);

// --- update channel (RB-OTA1) ---------------------------------------------------
// /data/ota_channel.txt holding "candidate" puts the device on the candidate
// channel: it also reads manifest-candidate.json beside the stable manifest and
// treats it as any signed manifest. Missing, unreadable or any other text is the
// stable channel. Firmware before RB-OTA1 reads neither file.
enum class Channel : uint8_t { Stable = 0, Candidate = 1 };
inline constexpr char kChannelPath[] = "/data/ota_channel.txt";
inline constexpr char kCandidateManifestName[] = "manifest-candidate.json";
Channel parseChannel(const char* text, size_t len);
const char* channelSlug(Channel c);   // "stable" / "candidate"

// The candidate manifest's URL: the stable URL with its last path segment replaced
// by kCandidateManifestName. False (buf "") unless the stable URL is https with a
// path and the result fits.
bool candidateUrl(const char* stableUrl, char* buf, size_t cap);
// Any file beside the stable manifest (the candidate manifest, the price file prices.txt): the stable URL
// with its last path segment replaced by `name`. Same rules as candidateUrl.
bool siblingUrl(const char* stableUrl, const char* name, char* buf, size_t cap);

// Which fetched manifest a check uses. The candidate is used only when it parsed
// and verified AND the stable one did not, or it is strictly newer; a candidate
// that failed in any way contributes nothing.
enum class Pick : uint8_t { None = 0, Stable, Candidate };
Pick pickManifest(bool stableOk, const char* stableVersion, bool candOk,
                  const char* candVersion);

// --- download verdict -------------------------------------------------------------
// What the streamed install saw, before the signature re-check. nullptr = the
// bytes are the signed image; else the failure ("slot", "flash-write", "download",
// "sha-fail"). A short or overlong body is "download": nothing is flipped.
struct DownloadOutcome {
  bool     slotOpened  = false;
  bool     writeFailed = false;
  int      httpCode    = 0;
  uint32_t bytes       = 0;
  uint32_t expected    = 0;
  bool     shaMatches  = false;
};
const char* downloadVerdict(const DownloadOutcome& d);

// --- device type ------------------------------------------------------------
// The four frozen OTA device-type slugs the typed manifest keys on. Every real
// device is exactly one of these; e-ink / untyped devices carry "" and get no
// updates.
inline constexpr const char* kTypeNimbusTft = "nimbus-tft";
inline constexpr const char* kTypeFreenove28 = "freenove-28";
inline constexpr const char* kTypeFreenove35 = "freenove-35";
inline constexpr const char* kTypeFreenove40 = "freenove-40";

// True when this firmware build may run under the given type slug. isFreenove =
// (SOLIDE_BOARD==freenove_s3). A Solide build accepts only "nimbus-tft"; a
// Freenove build accepts only the "freenove-*" sizes. Any unknown slug (incl.
// "", legacy build tags, or a mismatched family) returns false, so a misseeded
// otaType can never pull a wrong-pinout image. Legacy compile-time build tags
// ("test", "test-cyd") are handled by the glue's fallback, not here.
bool typeAllowedForBoard(const char* type, bool isFreenove);

// Derive the OTA device type from hardware identity during the transition boot
// (existing devices that carry no otaType yet). isFreenove = SOLIDE_BOARD==
// freenove_s3; screenIsTft = storedScreenIsTft(stored scrModel). Solide+tft -> "nimbus-tft"
// (the Solide family has exactly one type, so hardware identity fixes it);
// Solide+eink -> "" (frozen: e-ink gets no more updates); Freenove -> "" as well,
// because the Freenove family has three sizes (28/35/40) that identity cannot
// tell apart, and guessing one could push a mis-sized image (CUM-417). A real
// Freenove is seeded with its exact size by the flasher, so an "" here only ever
// refuses an UNSEEDED Freenove, which reflashes with an explicit size rather than
// being guessed. Writes buf, returns its length (0 for every untyped case, which
// the glue leaves unset -> no update offered).
size_t deriveDeviceType(char* buf, size_t cap, bool isFreenove, bool screenIsTft);

// Lane E2-Z65: the stored screen model as the derivation reads it, the same rule as store::screenModel: absent
// ("" or null) or "tft" is the colour panel; any other stored value (a real e-ink board) is not. Before E2-Z65 an
// absent key read as e-ink, so a classic that never stored scrModel (flashed by cable, not by the web flasher) kept
// its build tag "esp32s3" and found no image in the typed manifest ("(none found)" on /update back).
bool storedScreenIsTft(const char* stored);

// The type a check matches the typed manifest against (src/sys/ota_update.cpp otaVariant, host-testable):
// the stored otaType when there is one (refused, "", when it is not this board family's); with none, and
// mayDerive (a product build), the transition derivation from the stored screen model (derived = true: the
// glue stores it); otherwise the build's own tag (buildTag: "esp32s3", "test", ...), which no typed
// manifest carries.
// Lane E2-Z65 round two: why a check settled. Found: a manifest for this type was read. NoImage: the manifest has no
// image for this release type ("variant", or no type at all). NoRelease: no stable manifest is published (HTTP 404,
// "no-release"). Error: any other failure (the check is retried).
enum class CheckSettle : uint8_t { Found, NoImage, NoRelease, Error };
CheckSettle settleOf(const char* err);
// The refusal a check gives before any fetch when this build has no release type at all (a stored type of the wrong
// family resolves to ""): "variant", so it settles as no image, never as a failed check. nullptr when a type exists.
const char* typeRefusal(const char* type);
// The reason a check returns when no manifest was picked (lane E2-Z65, closing check). Off the candidate channel:
// the stable one. On it: a real error of the candidate fetch (a timeout, a 5xx) wins over a settled stable reason, so a
// network failure stays an error that is retried, never a settled "no image"; a candidate "no-release" next to a stable
// "variant" settles as "no-release". Otherwise the stable reason.
const char* noPickReason(const char* stableErr, const char* candErr, bool onCandidate);

struct TypeResolution {
  char type[24] = {0};
  bool derived = false;
};
TypeResolution resolveDeviceType(const char* storedType, const char* storedScreen, bool isFreenove,
                                 const char* buildTag, bool mayDerive);

// --- signed message ---------------------------------------------------------
// The canonical payload CI signs and the device verifies:
//   "nimbus-ota-v2\n<version>\n<type>\n<sha256-hex-lowercase>\n"
// Golden-tested against tools/make_manifest.py --print-message. Returns the
// message length, or 0 if buf is too small.
size_t buildSigMessage(char* buf, size_t cap, const char* version,
                       const char* variant, const char* shaHex);

// --- decoding helpers (exposed for tests + tooling) -------------------------
// Lowercase/uppercase hex -> bytes. Returns false unless src is exactly
// 2*dstLen hex chars.
bool decodeHex(const char* src, uint8_t* dst, size_t dstLen);
// Standard base64 (no url-safe, padding required) -> bytes. Returns decoded
// length, or 0 on any malformed input / overflow of dstCap.
size_t decodeB64(const char* src, uint8_t* dst, size_t dstCap);

// --- state machine ----------------------------------------------------------
enum class State : uint8_t {
  Idle = 0,       // nothing known yet
  Checking,       // manifest fetch in flight
  UpToDate,       // checked; nothing newer
  Available,      // checked; a newer (or forced-visible) release exists
  Downloading,    // install task streaming to the inactive slot
  Verifying,      // stream done; sha + signature check
  ReadyToReboot,  // committed; restart imminent
  Error,          // last operation failed (reason in device glue)
  Unsupported,    // build has no NIMBUS_OTA_VARIANT tag
};
const char* stateStr(State s);

// A check may start from any settled state; never while an install runs.
bool canCheck(State s);
// An install may start only from a settled post-check state. (The force path
// still requires a completed check so a manifest is loaded.)
bool canInstall(State s);

// --- eligibility ------------------------------------------------------------
enum class Eligibility : uint8_t {
  Newer = 0,            // manifest > current
  Same,                 // equal - install only with force
  Older,                // downgrade - install only with force
  BlockedMinVersion,    // current < manifest.minVersion - AUTO path must skip
};
Eligibility eligibility(const char* currentVersion, const ManifestInfo& m);
// True when the AUTO path may install this manifest (strictly newer AND the
// minVersion floor, if any, is satisfied). Manual installs consult force.
bool autoEligible(Eligibility e);
// The automatic path's one verdict: strictly newer, the minVersion floor met, and
// no hold on any head the device may answer with (headHeld).
inline bool autoMayInstall(Eligibility e, bool held) { return autoEligible(e) && !held; }

// --- boot-health / rollback policy ------------------------------------------
inline constexpr uint8_t kOtaMaxBootAttempts = 3;

// pending = the NVS otaPend flag; bootCount AFTER this boot's increment.
// True => flip back to the previous slot now.
bool shouldRollback(bool pending, uint8_t bootCount);
// The boot guard's verdict when it also knows whether this boot's attempt was STORED.
// An attempt counter that cannot be stored counts as over budget: a crash-looping
// image on a full NVS would otherwise never use up its attempts and never roll back.
inline bool rollbackOnBoot(bool pending, uint8_t bootCount, bool countStored) {
  return pending && (!countStored || shouldRollback(true, bootCount));
}

// The install's guard read-back (before the boot pointer flips): the guard is armed
// only when the stored previous slot, attempt count and pending flag read back as
// written. If one did not land, the install refuses with kStorageFullRefusal instead
// of flipping to an image that could never roll back.
struct GuardReadback {
  const char* prevWant   = "";   // the running slot the install recorded
  const char* prevStored = "";   // what otaPrev reads back as
  int         bootsStored = -1;
  int         pendStored  = -1;
};
inline bool guardArmed(const GuardReadback& g) {
  if (!g.prevWant || !g.prevStored || !g.prevWant[0]) return false;
  for (const char *a = g.prevWant, *b = g.prevStored;; ++a, ++b) {
    if (*a != *b) return false;
    if (!*a) break;
  }
  return g.bootsStored == 0 && g.pendStored == 1;
}
inline constexpr char kStorageFullRefusal[] = "storage_full";

// When the running (freshly-updated) image may mark itself valid. With WiFi
// up once, 120 s crash-free suffices; a WiFi-dead site self-validates after
// 600 s so a fine image on a moved/renamed network never false-rollbacks.
bool bootHealthy(uint32_t uptimeS, bool wifiEverUp);

// --- battery install gate ---------------------------------------------------
// Both the manual and the auto install paths consult this gate before flashing:
// an interrupted write on a dying pack can leave a slot unbootable. Install is
// allowed when the pack level is at or above kManualBattFloorPct, OR the device is
// on external power, OR battery monitoring is disabled (there is no pack to
// protect). Otherwise the caller shows the one next step ("Connect power"). The
// owner can still force past a NeedPower stop ("Install anyway, I am charging")
// because this board has no VBUS sense line to prove the charger on its own.
//
// The battery HEALTH figure is an estimate learned from discharge history (a desk
// device that rarely runs down reads low and cannot correct it), so it is advisory
// only (owner decision, Oct 2026): it never blocks an install. healthAdvisory() says
// when the install should carry kHealthAdvisoryNote instead.
enum class InstallGate : uint8_t {
  Allowed = 0,       // level fine, on external power, or monitoring off
  NeedPower,         // pack below the level floor -> "Connect power"
};
inline constexpr int     kManualBattFloorPct   = 40;
inline constexpr uint8_t kManualHealthFloorPct = 60;   // below it: the advisory note

struct InstallGateInput {
  bool    battMonEnabled  = true;   // false => no pack, gate is a no-op
  bool    onExternalPower = false;  // BatteryEstimate.onExternalPower
  int     battPct         = 0;      // calibrated SoC
  uint8_t healthPct       = 100;    // estimated capacity health
};
InstallGate installGate(const InstallGateInput& in);
const char* installGateStr(InstallGate g);  // "allowed"/"need-power"
// True when an install on battery runs with a low health ESTIMATE: it goes ahead, with
// the plain note below for the owner.
bool healthAdvisory(const InstallGateInput& in);
inline constexpr char kHealthAdvisoryNote[] =
    "Keep the device plugged in until the update finishes; the battery may not last.";

// --- auto-install idle window ------------------------------------------------
struct IdleSnapshot {
  bool     turnInFlight    = false;  // orchestrator turn / tool loop running
  bool     voiceActive     = false;  // hold-to-talk capture or STT in flight
  bool     audioPlaying    = false;  // SFX/TTS speaker output
  bool     onExternalPower = false;  // BatteryEstimate.onExternalPower
  bool     battMonEnabled  = true;   // battery monitoring on (false => no pack)
  int      battPct         = 0;      // calibrated SoC
  uint8_t  healthPct       = 100;    // estimated capacity health (advisory, never gates)
  uint32_t internalFreeB   = 0;      // free INTERNAL heap
};
inline constexpr int      kAutoBattFloorPct  = 50;
inline constexpr uint32_t kAutoHeapFloorB    = 24u * 1024u;
bool autoInstallAllowed(const IdleSnapshot& s);
// The battery sense pin was proven to have nothing on it (lane E2-Z66): there is no
// pack to protect, and the board runs on external power. A driven pin keeps its gate.
// Proven only with no evidence a pack ever worked here (a valid reading this boot, or a
// stored model that counts): a pack whose sense lead came loose reads "not driven" too,
// and keeps the battery gate.
inline bool noPackProven(bool monitoringOn, bool senseNotDriven, bool packEvidence) {
  return monitoringOn && senseNotDriven && !packEvidence;
}
inline void noPackOnSensePin(IdleSnapshot& s, bool senseNotDriven) {
  if (!senseNotDriven) return;
  s.battMonEnabled = false;
  s.onExternalPower = true;
}

// --- definitive check result ------------------------------------------------
// A completed /api/ota/check ALWAYS resolves to one of these, so a caller that
// polls the check never hangs on "checking": UpToDate (reachable, nothing
// newer), NewVersion (reachable, a newer release with notes), Unreachable (the
// release feed could not be fetched at all), or Failed (reached the server but
// the manifest was rejected). Derived from the settled State plus whether the
// last fetch actually reached the server. Pending = still checking / never ran.
enum class CheckResult : uint8_t { Pending = 0, UpToDate, NewVersion, Unreachable, Failed };
CheckResult checkResult(State settled, bool reachedServer);
const char* checkResultStr(CheckResult r);  // "pending"/"up-to-date"/"new-version"/"unreachable"/"failed"

// Inverse of stateStr(): the one-word status ("idle"/"checking"/...) back to the
// State. Lets the device glue - which exposes the status only as a string - drive
// updateView() below without duplicating the vocabulary. Any unknown word (incl.
// nullptr) maps to Idle, the safe "nothing known" default.
State stateFromStr(const char* s);

// --- update UI view (CUM-193) -----------------------------------------------
// The single source of truth for how an update state is SHOWN to the owner, so
// the device screen and the web UI describe the same states in the same words.
// Pure: given the state plus the live strings it interpolates (`latest` version,
// `err` reason, `fwVersion` = the running version; "" / nullptr when N/A) and the
// download progress (`pct`, 0..100 while downloading else -1), it fills one
// printable-ASCII status line (the device screen is ~48 chars) and the affordance
// flags the UI needs: `busy` = show an in-progress affordance (a check or an
// install is running), `showInstall` = offer the Install action (a newer release
// is staged). `line` is empty ONLY for Idle, where the caller keeps the control's
// default help text.
struct UpdateView {
  bool busy = false;
  bool showInstall = false;
  int  pct = -1;
  char line[48] = {0};
};
// `installFailed`: the Error came from an install, not a check (otaupd::lastErrorWasInstall()).
UpdateView updateView(State s, int pct, const char* latest, const char* err,
                      const char* fwVersion, bool installFailed = false);

// The owner-facing reason a "Check for updates" was REFUSED (the device glue's
// requestCheck() returns false -> HTTP 409). A refusal is always local (no
// Wi-Fi, low memory, an update already running, or this build carries no OTA
// variant); it is never "the network", so the copy names the real cause instead
// of blaming the connection. `why` is the machine token from requestCheck()
// ("no-wifi"/"low-heap"/"unsupported"/"busy"/"in-progress"); unknown/nullptr
// yields a safe generic retry. One source for both the device screen and the
// web UI (served in the 409 body). (CUM-197)
const char* checkRefusalCopy(const char* why);

// The owner-facing reason an INSTALL was refused (requestInstall()'s machine token:
// "need-power", "no-wifi", "unsupported", "busy" (a check or an install holds the claim),
// "low-heap", "not-available", "not-newer", "min-version", anything else; the check-only
// codes and the automatic path's "held" never reach an install caller).
// Each cause gets its own next step, chosen by the token, never by words; the
// unknown fallback alone carries (ref U03). `chat`: the answer to /update (the next
// step names the command); otherwise the device screen and the web page ("try again").
// One source for /update, the menu's Install and POST /api/ota/apply (review of 15 Dec).
// `autoUpdate`: the owner's auto-update setting (agent::store::otaAutoUpdate()); only with it on
// does the need-power line say the update installs by itself once the device is plugged in.
const char* installRefusalCopy(const char* why, bool chat, bool autoUpdate);

// True when a persisted OTA "last result" record ("ok vX" / "rollback vX" / ...)
// no longer pertains to the image now running: its trailing version token names
// a DIFFERENT firmware version than `runningVersion`. The current image then
// arrived by some path other than the OTA that wrote the record (e.g. a later
// dev/USB flash), so the record is stale and misleading (the owner saw "ok
// v4.2.0" on a v4.3.0 device). Records whose trailing token is not a parseable
// version (mid-operation or non-version labels) are left alone. (CUM-197)
bool lastResultStale(const char* lastResult, const char* runningVersion);

// True when a stored "installing <version>" names the version that runs: that install is done, and the device still
// watches the new version before it marks it good (the record then reads "ok <version>"). An install over the cable names
// no version ("installing usb"): it is done unless `state` (stateStr) says one is under way. The web page has the same
// rule (ui_js.h fwLast). (E2-FIX651)
bool newVersionRuns(const char* lastResult, const char* runningVersion, const char* state);

// The prefix every HIL simulation seam stamps onto the persisted "last result"
// (simArm writes "sim-arm <slot>"). A production build has no way to WRITE one -
// the seams are #ifdef NIMBUS_TEST - but a unit that ran a test-console build in
// the past can carry the residue in NVS across a later production reflash, and
// then the owner-facing update panel shows a meaningless "sim-arm ..." line
// (CUM-264). Anything carrying this prefix is a test artifact, never a real OTA
// outcome, so it must never reach an owner surface.
constexpr const char* kSimResultPrefix = "sim-";

// True when a persisted "last result" is a HIL simulation artifact (see above) -
// the class rule for the boot-clear and the production render filter, so a NEW
// sim seam that keeps the prefix is caught with no extra guard.
bool isSimResult(const char* lastResult);

}  // namespace ota
}  // namespace nimbus
