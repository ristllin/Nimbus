// The signed price file (nimbus/orch/price_file.h; lane E2-PRC2).
#include "nimbus/orch/price_file.h"
#ifndef NIMBUS_PRICE_FILE
#error "price_file.h defines NIMBUS_PRICE_FILE: an #if on it must never read an undefined name as 0"
#endif

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "nimbus/ota/ota_logic.h"   // the caps it shares with the manifest's entry (header only: no ota object)

namespace nimbus {
namespace orch {

SigVerdict sigVerdictOf(int rc) {
  if (rc == 0) return SigVerdict::Good;
  // A malformed signature: ECP bad input plus an ASN.1 parse code (0x60..0x6C), not its allocation failure
  // (0x6A) and not an MPI one (0x10, a read that ran out of memory).
  const int low = -rc & 0x7F;
  const bool malformed = (-rc & 0xFF80) == -kMbedEcpBadInput && low >= 0x60 && low <= 0x6C && low != 0x6A;
  return rc == kMbedEcpVerifyFailed || rc == kMbedEcpSigLenMismatch || rc == kMbedPkSigLenMismatch || malformed
             ? SigVerdict::Bad
             : SigVerdict::Unavailable;
}

}  // namespace orch
}  // namespace nimbus

#if NIMBUS_PRICE_FILE

namespace nimbus {
namespace orch {

namespace {

constexpr char kMsgHead[] = "nimbus-prices-v1\n";
constexpr char kDocHead[] = "nimbus-prices 1\n";
static_assert(kPriceFileMaxBytes == ota::kPricesMaxBytes, "the manifest's announced size and the file share one cap");
static_assert(kPriceSigB64Cap == sizeof(ota::PricesRef{}.sig), "the stored signature line holds the manifest's");

void copyCap(char* dst, size_t cap, const char* src, size_t n) {
  if (n >= cap) n = cap - 1;
  std::memcpy(dst, src, n);
  dst[n] = 0;
}

// A span of the document: [p, p + n).
struct Span {
  const char* p = nullptr;
  size_t      n = 0;
  bool is(const char* s) const { return std::strlen(s) == n && std::memcmp(p, s, n) == 0; }
};

// The next token of [at, end) up to `stop`: at moves past it and its one separator.
Span take(const char*& at, const char* end, char stop) {
  Span s{at, 0};
  while (at < end && *at != stop) ++at;
  s.n = (size_t)(at - s.p);
  if (at < end) ++at;
  return s;
}

// A price: 1 to 10 digits, at most UINT32_MAX. Anything else (a sign, a point, a letter) is malformed.
bool priceValue(Span v, uint32_t& out) {
  if (v.n == 0 || v.n > 10) return false;
  uint64_t x = 0;
  for (size_t i = 0; i < v.n; ++i) {
    if (v.p[i] < '0' || v.p[i] > '9') return false;
    x = x * 10 + (uint64_t)(v.p[i] - '0');
  }
  if (x > UINT32_MAX) return false;
  out = (uint32_t)x;
  return true;
}

// One parsed row before it is kept or held back.
struct RowIn {
  char         slot[16] = {0};
  char         model[kModelKeyCap] = {0};
  bool         fits = true;   // p and m fit their fields
  BuiltinPrice r{};
};

uint32_t* priceField(RowIn& in, Span k) {
  // No per-call price (kc): only a provider default row has one, and the file carries none (an old or future kc=
  // token is an unknown key, ignored).
  static const char* const kKeys[] = {"in", "out", "cr", "cw", "cw1h", "long"};
  uint32_t* const f[] = {&in.r.microIn,     &in.r.microOut,      &in.r.microCacheR,
                         &in.r.microCacheW, &in.r.microCacheW1h, &in.r.longOver};
  for (size_t i = 0; i < sizeof kKeys / sizeof kKeys[0]; ++i)
    if (k.is(kKeys[i])) return f[i];
  return nullptr;
}

// "key=value" tokens of a row line. False: a malformed price or no input price (the whole file is refused).
bool rowTokens(const char* at, const char* end, RowIn& in) {
  while (at < end) {
    const Span tok = take(at, end, ' ');
    const char* t = tok.p;
    const Span k = take(t, tok.p + tok.n, '=');
    const Span v{t, (size_t)(tok.p + tok.n - t)};
    const bool isP = k.is("p");
    if (isP || k.is("m")) {
      const size_t cap = isP ? sizeof in.slot : sizeof in.model;
      in.fits = in.fits && v.n < cap;
      copyCap(isP ? in.slot : in.model, cap, v.p, v.n);
    } else if (uint32_t* f = priceField(in, k)) {
      if (!priceValue(v, *f)) return false;
    }   // an unknown key is ignored
  }
  return in.r.microIn != 0;
}

// A provider slot a row may price: lowercase letters and '_'. Not "custom" (an endpoint the owner names has no
// built-in row to bound a price against; the generator never writes one).
bool slotOk(const char* s) {
  if (!*s || std::strcmp(s, "custom") == 0) return false;
  for (const char* p = s; *p; ++p)
    if (!((*p >= 'a' && *p <= 'z') || *p == '_')) return false;
  return true;
}

bool outsideTenfold(uint32_t file, uint32_t builtin) {
  if (!file || !builtin) return false;
  return (uint64_t)file * 10u < builtin || (uint64_t)file > (uint64_t)builtin * 10u;
}

// One column against the built-in row's: both unset, or both set within 1/10x..10x (no invented price on a
// built-in row, no price of the table dropped).
bool columnOff(uint32_t file, uint32_t builtin) { return (file == 0) != (builtin == 0) || outsideTenfold(file, builtin); }

// The sanity bound (ruling 3; the reviews of da57a4607 and be51a8c54): against the built-in row that prices this
// family (its own, or the family it extends by a version suffix), EVERY column (input, output, cache read,
// both writes, the size tier); for a new model, an output price where the slot's default bills one.
bool outsideBound(const char* slot, const char* family, const BuiltinPrice& r) {
  static uint32_t BuiltinPrice::* const kCols[] = {&BuiltinPrice::microIn,     &BuiltinPrice::microOut,
                                                  &BuiltinPrice::microCacheR,  &BuiltinPrice::microCacheW,
                                                  &BuiltinPrice::microCacheW1h, &BuiltinPrice::longOver};
  const BuiltinPrice* b = builtinSlotModel(slot, family);
  if (!b) {
    const BuiltinPrice* d = builtinSlotDefault(slot);
    return d && d->microOut && !r.microOut;
  }
  for (uint32_t BuiltinPrice::* c : kCols)
    if (columnOff(r.*c, b->*c)) return true;
  return false;
}

// A second row for a model the file already priced (the first one stands).
bool duplicate(const PriceFile& out, const RowIn& in) {
  for (uint16_t i = 0; i < out.count; ++i)
    if (std::strcmp(out.rows[i].slot, in.slot) == 0 && std::strcmp(out.rows[i].family, in.model) == 0) return true;
  return false;
}

void holdId(PriceFile& out, const char* id) {
  if (out.held < kPriceHeldMax) copyCap(out.heldIds[out.held], kModelKeyCap, id, std::strlen(id));
  ++out.held;
}

// A held-back row is listed by its model id; an id the device cannot key (it may hold any byte) as "?".
void holdBack(PriceFile& out, const RowIn& in) {
  const bool showable = in.fits && (std::strcmp(in.model, "*") == 0 || modelKeySafe(in.model));
  holdId(out, showable ? in.model : "?");
}

// The row of `family` + ":long" in the same slot, kept in the file.
bool hasTierRow(const PriceFile& f, const PriceFileRow& base) {
  char key[kModelKeyCap];
  const int n = std::snprintf(key, sizeof key, "%s%s", base.family, kLongTierSuffix);
  for (uint16_t i = 0; n > 0 && (size_t)n < sizeof key && i < f.count; ++i)
    if (std::strcmp(f.rows[i].slot, base.slot) == 0 && std::strcmp(f.rows[i].family, key) == 0) return true;
  return false;
}

// A size tier (long=) counts only with its ":long" row in the file (the review of be51a8c54, finding 1). Without
// it the row is listed as held back: a model the table gives a tier loses the row whole (its slot is cleared, so
// it prices nothing: the built-in row and its tier stay), any other becomes single-tier.
void tiersNeedRows(PriceFile& f) {
  for (uint16_t i = 0; i < f.count; ++i) {
    PriceFileRow& r = f.rows[i];
    if (!r.row.longOver || hasTierRow(f, r)) continue;
    holdId(f, r.family);
    const BuiltinPrice* b = builtinSlotModel(r.slot, r.family);
    if (b && b->longOver) r.slot[0] = 0;
    r.row.longOver = 0;
  }
}

// One row line into `out`. False refuses the whole file; a row the device cannot use is held back.
bool addRow(const char* at, const char* end, PriceFile& out) {
  RowIn in;
  if (!rowTokens(at, end, in)) return false;
  const bool keyed = in.fits && slotOk(in.slot) && modelKeySafe(in.model) && std::strcmp(in.model, "*") != 0;
  if (!keyed || out.count >= kPriceFileMaxRows || outsideBound(in.slot, in.model, in.r) || duplicate(out, in)) {
    holdBack(out, in);
    return true;
  }
  PriceFileRow& dst = out.rows[out.count++];
  std::memcpy(dst.slot, in.slot, sizeof dst.slot);
  std::memcpy(dst.family, in.model, sizeof dst.family);
  dst.row = in.r;
  dst.row.slot = dst.slot;
  dst.row.family = dst.family;
  return true;
}

// The lines after the header. nullptr, or the reason.
const char* parseLines(const char* at, const char* end, PriceFile& out) {
  bool rows = false;
  while (at < end) {
    const Span line = take(at, end, '\n');
    const char* l = line.p;
    const char* le = line.p + line.n;
    const Span kind = take(l, le, ' ');
    if (kind.is("date")) {
      if (out.date[0] || le - l != 10) return "date";
      copyCap(out.date, sizeof out.date, l, 10);
      if (!priceDateOk(out.date)) return "date";
    } else if (kind.is("row")) {
      rows = true;
      if (!addRow(l, le, out)) return "price";
    }   // an unknown line is ignored
  }
  if (!out.date[0]) return "date";
  return rows ? nullptr : "rows";
}

bool shaHexOk(const char* s) { return s && std::strlen(s) == 64 && std::strspn(s, "0123456789abcdef") == 64; }

// The document's sha256 as lowercase hex (out: 65 bytes), by the device's own hash.
bool shaHexOf(const char* doc, size_t n, const PriceCrypto& c, char* out) {
  static const char kHex[] = "0123456789abcdef";
  uint8_t d[32];
  if (!c.sha256) return false;
  c.sha256(reinterpret_cast<const uint8_t*>(doc), n, d);
  for (int i = 0; i < 32; ++i) {
    out[2 * i] = kHex[d[i] >> 4];
    out[2 * i + 1] = kHex[d[i] & 15];
  }
  out[64] = 0;
  return true;
}

// Append to buf at n (vsnprintf); the new length. A line that does not fit makes n >= cap.
size_t appendf(char* buf, size_t cap, size_t n, const char* fmt, ...) {
  if (n >= cap) return n;
  va_list ap;
  va_start(ap, fmt);
  const int w = std::vsnprintf(buf + n, cap - n, fmt, ap);
  va_end(ap);
  return w < 0 ? cap : n + (size_t)w;
}

// " N rows from the file were held back: a, b." (nothing when none was).
size_t heldPart(char* buf, size_t cap, size_t n, const PriceFile& f) {
  const unsigned held = f.held;
  for (unsigned i = 0; i < held && i < kPriceHeldMax; ++i)
    n = i ? appendf(buf, cap, n, ", %s", f.heldIds[i])
          : appendf(buf, cap, n, " %u %s held back: %s", held,
                    held == 1 ? "row from the file was" : "rows from the file were", f.heldIds[0]);
  return held ? appendf(buf, cap, n, ".") : n;   // the count says how many; the first kPriceHeldMax are named
}

std::atomic<const PriceFile*> g_active{nullptr};
// What g_active holds once it is known that no file is stored (lane E2-SML4: a mark, never read as a file).
const char kNoneStored = 0;
const PriceFile* noneStored() { return reinterpret_cast<const PriceFile*>(&kNoneStored); }

}  // namespace

bool priceDateOk(const char* d) {
  if (!d || std::strlen(d) != 10) return false;
  for (int i = 0; i < 10; ++i)
    if ((i == 4 || i == 7) ? d[i] != '-' : (d[i] < '0' || d[i] > '9')) return false;
  return true;
}

size_t pricesSigMessage(char* buf, size_t cap, const char* date, const char* shaHex) {
  if (!buf || !priceDateOk(date) || !shaHexOk(shaHex)) return 0;
  const size_t n = appendf(buf, cap, 0, "%s%s\n%s\n", kMsgHead, date, shaHex);
  return n < cap ? n : 0;
}

void PriceFile::clear() {
  date[0] = 0;
  count = held = 0;
}

const char* parsePriceDoc(const char* doc, size_t len, PriceFile& out) {
  out.clear();
  if (!doc || !len || len > kPriceFileMaxBytes) return "size";
  const size_t hl = sizeof kDocHead - 1;
  if (len < hl || std::memcmp(doc, kDocHead, hl) != 0) return "schema";
  const char* err = parseLines(doc + hl, doc + len, out);
  if (err) out.clear();
  else tiersNeedRows(out);
  return err;
}

size_t storedPricesHeader(char* buf, size_t cap, const char* sigB64) {
  const size_t n = appendf(buf, cap, 0, "%s\n", sigB64 ? sigB64 : "");
  const bool ok = n > 1 && n < cap && n <= kPriceSigB64Cap && std::strchr(buf, '\n') == buf + n - 1;
  return ok ? n : 0;   // one signature line
}

const char* acceptStoredPrices(const char* blob, size_t len, const PriceCrypto& c, PriceFile& out) {
  out.clear();
  const char* at = blob;
  const char* end = blob ? blob + len : nullptr;
  const Span sig = take(at, end, '\n');
  if (!blob || at == sig.p + sig.n || sig.n == 0 || sig.n >= kPriceSigB64Cap) return "stored";
  const size_t docLen = (size_t)(end - at);
  if (const char* err = parsePriceDoc(at, docLen, out)) return err;
  // The signed message, rebuilt from the document's own date and its computed sha256 (review ruling (a)).
  char sha[65], msg[96], b64[kPriceSigB64Cap];
  const size_t m = shaHexOf(at, docLen, c, sha) ? pricesSigMessage(msg, sizeof msg, out.date, sha) : 0;
  copyCap(b64, sizeof b64, sig.p, sig.n);
  const SigVerdict v = m && c.verify ? c.verify(msg, m, b64) : SigVerdict::Unavailable;
  if (v == SigVerdict::Good) return nullptr;
  out.clear();
  return v == SigVerdict::Bad ? "sig" : kPriceCheckUnavailable;
}

PriceLoad priceLoadVerdict(bool opened, size_t size, size_t got, const char* acceptErr) {
  if (!opened) return PriceLoad::Keep;
  if (size > kPriceStoredCap) return PriceLoad::Delete;   // content: no stored form is this big
  if (got != size) return PriceLoad::Keep;                // the read did not complete
  if (!acceptErr) return PriceLoad::InForce;
  return acceptErr == kPriceCheckUnavailable ? PriceLoad::Keep : PriceLoad::Delete;
}

void setActivePriceFile(const PriceFile* f) { g_active.store(f, std::memory_order_release); }
const PriceFile* activePriceFile() {
  const PriceFile* f = g_active.load(std::memory_order_acquire);
  return f == noneStored() ? nullptr : f;
}
void setPricesKnown() {
  const PriceFile* unknown = nullptr;   // a file in force stays
  (void)g_active.compare_exchange_strong(unknown, noneStored(), std::memory_order_acq_rel);
}
bool pricesKnown() { return g_active.load(std::memory_order_acquire) != nullptr; }

bool priceFileNewer(const PriceFile& f) { return std::strcmp(f.date, kBuiltinPricesAsOf) > 0; }

const BuiltinPrice* priceFileRow(const PriceFile& f, const char* slot, const char* model, size_t* famLen) {
  const BuiltinPrice* best = nullptr;
  size_t bestLen = 0;
  if (slot && model && *model)
    for (uint16_t i = 0; i < f.count; ++i) {
      const BuiltinPrice& p = f.rows[i].row;
      const size_t fl = std::strcmp(p.slot, slot) == 0 ? familyMatchLen(p.family, model) : 0;
      if (fl > bestLen) {
        best = &p;
        bestLen = fl;
      }
    }
  if (famLen) *famLen = bestLen;
  return best;
}

bool priceFetchDue(const char* announcedDate, const char* heldDate, const PriceTry& last, uint32_t nowMs) {
  if (!priceDateOk(announcedDate)) return false;
  if (heldDate && *heldDate && std::strcmp(announcedDate, heldDate) <= 0) return false;
  return std::strcmp(last.date, announcedDate) != 0 || nowMs - last.atMs >= kPriceRetryMs;
}

size_t priceStatusLine(char* buf, size_t cap, const PriceFile* active, const char* lastRefusal) {
  if (!buf || !cap) return 0;
  const bool file = active && active->date[0];
  size_t n = appendf(buf, cap, 0, "Prices: built-in table of %s", kBuiltinPricesAsOf);
  if (file) n = appendf(buf, cap, n, ", updated %s from the price file", active->date);
  n = appendf(buf, cap, n, ".");
  if (file) n = heldPart(buf, cap, n, *active);
  if (lastRefusal && *lastRefusal) n = appendf(buf, cap, n, " The last price file was not used: %s.", priceRefusalWords(lastRefusal));
  return n < cap ? n : 0;
}

// Four plain classes (the image ruling of 21 Dec): the log line keeps the machine reason.
const char* priceRefusalWords(const char* code) {
  if (!code) return "it was not a valid price file";
  if (std::strcmp(code, "sig") == 0) return "its signature did not verify";
  if (std::strcmp(code, "fetch") == 0 || std::strcmp(code, "flash-write") == 0)
    return "it could not be downloaded or saved";
  if (code == kPriceNotNewer || code == kPriceNotAnnounced) return "it was not a newer price file";
  if (code == kPriceUnreadable || code == kPriceCheckUnavailable) return "the device could not read or check it now";
  return "it was not a valid price file";
}

const char* fetchedDateProblem(const char* docDate, const char* heldDate, const char* announced) {
  if (!docDate || !announced || std::strcmp(docDate, announced) != 0) return kPriceNotAnnounced;
  return heldDate && *heldDate && std::strcmp(docDate, heldDate) <= 0 ? kPriceNotNewer : nullptr;
}

bool pricesMayFetch(bool known, uint8_t failedLoads) { return known || failedLoads >= kPriceLoadFailsToHeal; }

}  // namespace orch
}  // namespace nimbus
#endif  // NIMBUS_PRICE_FILE
