#pragma once
#include <cstddef>
#include <cstdint>

#include "nimbus/orch/model_key.h"              // kModelKeyCap
#include "nimbus/orch/model_price_defaults.h"   // BuiltinPrice, kBuiltinPricesAsOf

// The signed price file (lane E2-PRC2, v6.1.0 item P2): the project's price table as data the device refreshes
// between releases. Portable (NO Arduino, NO mbedtls): the ECDSA check is the device's (the same anchors and the
// same call as the firmware manifest), handed in as a SigVerifyFn; everything else is decided here.
//
// The route: the stable OTA manifest names the file in an optional "prices" entry {date, size, sha256, sig}
// (ota_logic.h PricesRef: the device reads date, size and sig); the file itself, prices.txt, sits beside
// manifest.json. The signed message is
//   "nimbus-prices-v1\n<date>\n<sha256-hex-lowercase>\n"
// (tools/make_manifest.py prices_message; golden-tested), always rebuilt on the device from the document's OWN date
// and its COMPUTED sha256, so the signature binds the bytes and the date of the document itself. The device stores
// what it accepted as ONE file, /data/prices.txt: the signature (base64) on its own line, then the document's
// bytes, and checks it again in full whenever it loads it, so a corrupted or altered file never becomes a price.
//
// The document is plain lines (tools/release/gen_price_file.py writes it from the built-in table):
//   nimbus-prices 1
//   date YYYY-MM-DD
//   row p=<provider> m=<model> in=<n> out=<n> [cr=<n>] [cw=<n>] [cw1h=<n>] [long=<n>]
// prices in micro-USD per 1M tokens, the built-in table's own unit (model_price_defaults.h);
// cr, cw, cw1h: cache read, 5-minute and 1-hour write; long: the request size over which "<model>:long" bills.
// An unknown line or key (a kc= per-call price included) is ignored.
//   Rejected whole (the last good file is kept): over kPriceFileMaxBytes, not "nimbus-prices 1", no date or a
//   bad one, no row, a price that is not 1 to 10 digits within 32 bits, an input price of 0.
//   Held back (listed for the owner, never silently dropped): a row whose model id the device cannot key, a
//   provider default ("*"), a row past kPriceFileMaxRows, a second row for one model, a row priced outside
//   1/10x..10x of the built-in row that prices its family (its own, or the family it extends by a version
//   suffix), and a row with no output price where that row (or, for a new model, the slot's default) bills one.
//
// Precedence (orch::priceFor): the owner's price > the router's > the owner's provider price > a FILE row >
// the built-in row > a model with no row at its slot's highest price > the slot's "*" row. For a model a built-in
// row prices (exactly or by the version-suffix rule) a file row wins only when the file's date is NEWER than
// kBuiltinPricesAsOf (an older file never lowers a price, a stale file never beats a newer firmware); a model no
// built-in row prices takes the file's row whatever its date (the main use). "*" rows, the unknown-model price
// and the cache shares stay the built-in table's; the long-tier filing key follows the same row (longTierKey).

// Engine 2 only (and the host): the earlier engine's image carries none of it (v6.1.0 image ruling, 20 Dec 2026).
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#define NIMBUS_PRICE_FILE 1
#else
#define NIMBUS_PRICE_FILE 0
#endif

namespace nimbus {
namespace orch {

inline constexpr size_t   kPriceFileMaxBytes = 16u * 1024u;   // the document, hard cap
inline constexpr size_t   kPriceFileMaxRows = 96;
inline constexpr size_t   kPriceHeldMax = 8;                  // held-back model ids kept for the owner
inline constexpr size_t   kPriceDateCap = 11;                 // "YYYY-MM-DD"
inline constexpr size_t   kPriceSigB64Cap = 112;              // base64 of a DER ECDSA P-256 signature (<= 72 B)
inline constexpr char     kPriceCheckUnavailable[] = "sig-unavailable";
inline constexpr char     kPriceFilePath[] = "/data/prices.txt";
inline constexpr char     kPriceFileName[] = "prices.txt";
inline constexpr uint32_t kPriceRetryMs = 24u * 60u * 60u * 1000u;   // one try per announced date per day

// A date the file carries: exactly "YYYY-MM-DD", digits where they belong.
bool priceDateOk(const char* d);
// The canonical signed message; its length, or 0 when buf is too small or an argument is malformed.
size_t pricesSigMessage(char* buf, size_t cap, const char* date, const char* shaHex);

struct PriceFileRow {
  char         slot[16] = {0};
  char         family[kModelKeyCap] = {0};
  BuiltinPrice row{};   // slot and family point into this object
};

// One accepted price file. Not copyable (its rows point into themselves); the device keeps it in PSRAM.
struct PriceFile {
  char         date[kPriceDateCap] = {0};
  uint16_t     count = 0;
  uint16_t     held = 0;                              // rows held back (all of them, counted)
  char         heldIds[kPriceHeldMax][kModelKeyCap] = {};   // the first kPriceHeldMax of them
  PriceFileRow rows[kPriceFileMaxRows];
  PriceFile() = default;
  PriceFile(const PriceFile&) = delete;
  PriceFile& operator=(const PriceFile&) = delete;
  void clear();
};

// Parse and validate a document. nullptr on success (out filled), else the reason: "size", "schema", "date",
// "rows", "price". No allocation.
const char* parsePriceDoc(const char* doc, size_t len, PriceFile& out);

// The device's crypto (its mbedtls, the firmware manifest's own calls): SHA-256, and the ECDSA check of the
// signature (base64 DER, as published) over `msg` against the OTA trust anchors. Its verdict tells a signature
// that does not verify (Bad: the file is refused, a stored one deleted) from a check that could not run
// (Unavailable: no memory, a key that would not load; the file is kept and the check runs again later).
enum class SigVerdict : uint8_t { Good, Bad, Unavailable };
using SigVerifyFn = SigVerdict (*)(const char* msg, size_t n, const char* sigB64);

// The verdict of one mbedtls_pk_verify result (the device static_asserts these codes against mbedtls): 0 is
// Good; a signature that does not verify (ECP verify failed, a signature of the wrong length, a malformed DER
// signature: ECP bad input with an ASN.1 parse code) is Bad; anything else (an allocation failure, a key that would
// not parse, bad input with no ASN.1 code) is Unavailable. Built in both engines: the manifest's verify reads it.
inline constexpr int kMbedEcpVerifyFailed = -0x4E00;
inline constexpr int kMbedEcpSigLenMismatch = -0x4C00;
inline constexpr int kMbedPkSigLenMismatch = -0x3900;
inline constexpr int kMbedEcpBadInput = -0x4F80;
SigVerdict sigVerdictOf(int mbedtlsRc);
struct PriceCrypto {
  void (*sha256)(const uint8_t* data, size_t n, uint8_t out[32]) = nullptr;
  SigVerifyFn verify = nullptr;
};

// The stored form's head: the signature (base64) on its own line; the device streams the document right after
// it. Its length, or 0 when the signature is empty, holds a newline, or does not fit.
size_t storedPricesHeader(char* buf, size_t cap, const char* sigB64);

// THE one acceptance path, for a fetched file and for the stored file at load: the signature line, the document
// (parsePriceDoc), then the signature over the message rebuilt from the document's date and its computed sha256.
// nullptr on success, else the reason ("stored", parsePriceDoc's, "sig"), or kPriceCheckUnavailable when the
// signature check could not run (the caller keeps the file and tries again).
const char* acceptStoredPrices(const char* blob, size_t len, const PriceCrypto& crypto, PriceFile& out);

// What a load does with the stored file (the review of be51a8c54, finding 3): only a content failure after a
// COMPLETE read deletes it (too big, the document, a bad signature); a file that would not open, a read that
// did not complete, no memory or a signature check that could not run keep it for the next check (reason
// kPriceUnreadable or kPriceCheckUnavailable on the status line), the built-in rows meanwhile.
enum class PriceLoad : uint8_t { InForce, Keep, Delete };
inline constexpr size_t kPriceStoredCap = kPriceFileMaxBytes + 256;   // the stored form: header and document
inline constexpr char   kPriceUnreadable[] = "unreadable";
PriceLoad priceLoadVerdict(bool opened, size_t size, size_t got, const char* acceptErr);

// The file in force (nullptr: none, the built-in rows alone). Set once the file is accepted; read on any task
// (an atomic pointer: the device swaps between two buffers, so a reader never sees a half-written table).
void setActivePriceFile(const PriceFile* f);
const PriceFile* activePriceFile();

// Lane E2-SML4: whether the stored file's state is known since the start: one is in force, or there is none. Until then what the
// usage ledger says of this month is priced by the built-in rows alone, so nothing that only ever rises may take it over.
#if NIMBUS_PRICE_FILE
void setPricesKnown();
bool pricesKnown();
#else
inline bool pricesKnown() { return true; }
#endif

// True when `f`'s date is newer than the built-in table's: only then does its row replace a built-in one.
bool priceFileNewer(const PriceFile& f);

// The file row pricing (slot, bare model) by the built-in table's family rule (builtinSlotModel), its matched
// family length in *famLen; nullptr when none.
const BuiltinPrice* priceFileRow(const PriceFile& f, const char* slot, const char* model, size_t* famLen);

// Whether the device should fetch the announced file now: the manifest names one, it is newer than the file
// held (heldDate "" = none), and this date was not tried within kPriceRetryMs (nowMs: uptime).
struct PriceTry {
  char     date[kPriceDateCap] = {0};
  uint32_t atMs = 0;
};
bool priceFetchDue(const char* announcedDate, const char* heldDate, const PriceTry& last, uint32_t nowMs);

// The owner's status line (the device's update panel and device.status):
//   "Prices: built-in table of <date>[, updated <date> from the price file].[ N rows from the file were held back:
//   a, b.][ The last price file was not used: <priceRefusalWords>.]"
// Returns the length (0 when buf is too small).
size_t priceStatusLine(char* buf, size_t cap, const PriceFile* active, const char* lastRefusal);
// The plain words for a refusal code (the owner sees words, never the code: AGENTS.md section 6).
const char* priceRefusalWords(const char* code);

// The fetch path's date rule (the review of 149a2e7a0, finding 1: no downgrade): a fetched document is taken only
// when its own (signed) date equals the date the manifest announced and is strictly newer than the file held
// (heldDate "" when none is in force). nullptr, or kPriceNotAnnounced / kPriceNotNewer. A stored file at load is
// not judged by it: it is what the device held.
inline constexpr char kPriceNotNewer[] = "not-newer";
inline constexpr char kPriceNotAnnounced[] = "not-announced";
const char* fetchedDateProblem(const char* docDate, const char* heldDate, const char* announced);

// Whether a check may fetch: the stored state is known (no file, the file in force, a bad one deleted), or the stored
// file could not be read kPriceLoadFailsToHeal checks in a row (the review's finding 3: a verified file whose date is
// the announced one may then replace it; the counter is RAM, reset on a known state).
inline constexpr uint8_t kPriceLoadFailsToHeal = 3;
bool pricesMayFetch(bool known, uint8_t failedLoads);

}  // namespace orch
}  // namespace nimbus
