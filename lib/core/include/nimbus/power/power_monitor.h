#pragma once
#include <cstdint>

// power_monitor - the seam between battery hardware (which does not exist yet)
// and Nimbus's power policy. Firmware ships against this interface today:
//   NullPowerMonitor  - no hardware: reports desk-powered, battery UI hidden.
//   SimPowerMonitor   - host tests + serial debug: scriptable samples.
//   Max17048Monitor   - later, in src/hw/, when a fuel gauge + VBUS sense land
//                       (possibly delivered by solide-drivers; see plan Q1).

namespace nimbus::power {

struct Sample {
  bool     valid = false;          // false: no battery telemetry available
  uint8_t  percent = 0;            // 0-100, meaningful only when valid
  uint16_t millivolts = 0;         // meaningful only when valid
  bool     onExternalPower = true; // VBUS / USB present
  bool     charging = false;
};

class Monitor {
 public:
  virtual ~Monitor() = default;
  virtual Sample sample() = 0;
  // The most recent COMPUTED pack millivolts, latched before any plausibility
  // gate rejects it - diagnostics only, never a policy input. A voltage monitor
  // whose sense line is open reads ~0 here while a real pack reads ~7000, so an
  // open sense line and a low battery can be told apart over the wire (they both
  // otherwise collapse to an invalid Sample). 0 = no reading / not a voltage
  // monitor; the base default suits NullMonitor and SimMonitor.
  virtual uint16_t lastRawPackMv() const { return 0; }
};

// No battery hardware: behaves as permanently desk-powered.
class NullMonitor : public Monitor {
 public:
  Sample sample() override {
    Sample s;
    s.valid = false;
    s.onExternalPower = true;
    return s;
  }
};

// Scriptable monitor for host tests and the serial debug command: the caller
// sets the sample; sample() returns it verbatim.
class SimMonitor : public Monitor {
 public:
  void set(const Sample& s) { current_ = s; }
  void setBattery(uint8_t percent, bool external = false, bool charging = false) {
    current_.valid = true;
    current_.percent = percent;
    current_.millivolts = uint16_t(3300 + (uint32_t(percent) * 900) / 100);
    current_.onExternalPower = external;
    current_.charging = charging;
  }
  Sample sample() override { return current_; }

 private:
  Sample current_;
};

// Reject an absent/floating divider before it becomes battery telemetry. A real
// Li-ion pack is physically plausible only in this broad per-cell window; the
// normal operating/SoC range (3.2-4.2 V) sits comfortably inside it. This guard
// is deliberately wider than the low-battery sleep floor: a genuinely depleted
// 2S pack at 5.5 V remains valid and protected, while a USB-only board's floating
// ADC reading (live-observed as a false 3.02 V *pack*) is treated like no gauge.
inline bool plausibleLiIonPackMv(uint32_t packMv, int cells) {
  if (cells <= 0) return false;
  const uint32_t cellMv = packMv / uint32_t(cells);
  return cellMv >= 2500 && cellMv <= 4500;
}

// Is anything driving the sense pin (lane E2-Z66)? The window above cannot tell a
// pin with nothing on it from a pack: on the USB-powered Nimbus Classic (no divider,
// no pack) GPIO4 floated anywhere from 0 to about 2.5 V, so one boot read "78%" and
// another sent the owner "Battery low: ~0% (5.43 V)" (2715 mV a cell, inside the
// window, under the 6000 mV sleep floor). heldNodeMv is the pin read with the chip's
// own pull-down (about 45 kOhm) switched on: a floating pin falls to about 0, while
// a fitted 220k/100k divider on any pack of 5.0 V or more still reads 600 mV or more
// (the pull-down against the divider's 69 kOhm). kNotProbed skips the check (a board
// with a fixed onboard divider of unknown resistance, or an owner-set divider too high in
// impedance for the threshold, probeTellsPackFromNothing, takes the reading as before).
constexpr uint32_t kSenseHeldMinMv = 300;
constexpr uint32_t kNotProbed = 0xFFFFFFFFu;
inline bool senseLineDriven(uint32_t heldNodeMv) {
  return heldNodeMv == kNotProbed || heldNodeMv >= kSenseHeldMinMv;
}

// The held reading a divider (rtopOhm over rbotOhm, owner-set on a hand-built board)
// gives for packMv with a pull-down of pullOhm: packMv x (Rbot||Rpd) / (Rtop + Rbot||Rpd).
inline uint32_t heldNodeMvFor(uint32_t packMv, uint32_t rtopOhm, uint32_t rbotOhm,
                              uint32_t pullOhm) {
  const uint64_t num = uint64_t(packMv) * rbotOhm * pullOhm;
  const uint64_t den = uint64_t(rtopOhm) * (uint64_t(rbotOhm) + pullOhm) +
                       uint64_t(rbotOhm) * pullOhm;
  return den ? uint32_t(num / den) : 0;
}
// The S3 datasheet gives the pad pull-down as 45 kOhm typical, no limits; the check
// takes 30 to 60 kOhm. The probe is used only when a pack at the window's low end
// (2500 mV a cell) still holds the threshold with either: otherwise the reading is
// taken as before (a high-impedance divider would read a real low pack as "nothing").
constexpr uint32_t kPullDownStrongOhm = 30000;
constexpr uint32_t kPullDownWeakOhm = 60000;
inline bool probeTellsPackFromNothing(uint32_t rtopOhm, uint32_t rbotOhm, int cells) {
  if (cells <= 0) return false;
  const uint32_t lowPackMv = 2500u * uint32_t(cells);
  return heldNodeMvFor(lowPackMv, rtopOhm, rbotOhm, kPullDownStrongOhm) >= kSenseHeldMinMv &&
         heldNodeMvFor(lowPackMv, rtopOhm, rbotOhm, kPullDownWeakOhm) >= kSenseHeldMinMv;
}

// Lane E2-Z69: the held reading against the open one. Measured on the Nimbus Classic (no pack, no bottom
// resistor): GPIO4 reads 1.3 to 2.5 V open and 0.177 of that with the pad's pull-down on, every time: a source
// behind about 220 kOhm (the divider's top resistor to a BAT+ net with no pack), so the held reading (220 to
// 440 mV) passes the 300 mV floor on its own. A fitted divider (Rtop over Rbot, Thevenin Rtop||Rbot) holds at least
// Rpd / (Rpd + Rtop||Rbot) of the open node with the strongest pull-down; the top resistor alone holds at most
// Rpd / (Rpd + Rtop) with the weakest. The reading counts when it is over the 300 mV floor AND its fraction is over
// the midpoint of the two (stock 220k/100k: 304 and 214 per mille, so 259). A divider whose two cases overlap keeps
// the floor alone. Pure fractions: the pack voltage cancels out.
inline uint32_t heldFractionMinPermille(uint32_t rtopOhm, uint32_t rbotOhm) {
  if (!rtopOhm || !rbotOhm) return 0;
  const uint64_t rth = uint64_t(rtopOhm) * rbotOhm / (uint64_t(rtopOhm) + rbotOhm);
  const uint64_t fitted = uint64_t(kPullDownStrongOhm) * 1000u / (kPullDownStrongOhm + rth);
  const uint64_t topOnly = uint64_t(kPullDownWeakOhm) * 1000u / (kPullDownWeakOhm + uint64_t(rtopOhm));
  return fitted > topOnly ? uint32_t((fitted + topOnly) / 2) : 0;
}
inline bool senseLineDivided(uint32_t nodeMv, uint32_t heldNodeMv, uint32_t rtopOhm, uint32_t rbotOhm) {
  if (heldNodeMv == kNotProbed) return true;
  if (!senseLineDriven(heldNodeMv)) return false;
  const uint32_t minPermille = heldFractionMinPermille(rtopOhm, rbotOhm);
  return !minPermille || uint64_t(heldNodeMv) * 1000u >= uint64_t(minPermille) * nodeMv;
}
// Closing round (review claim 2): the classic's source steps between two levels (about 1,304 and 2,490 mV open), so
// an open average taken before a low-to-high step and held reads after it can pass the fraction. One more open read
// right after the pull-down is released brackets the held reads; the fraction is judged against the HIGHER open
// level. A real pack's node is steady across the probe, so nothing changes for it.
inline bool senseLineDivided(uint32_t openBeforeMv, uint32_t heldNodeMv, uint32_t openAfterMv, uint32_t rtopOhm,
                             uint32_t rbotOhm) {
  return senseLineDivided(openBeforeMv > openAfterMv ? openBeforeMv : openAfterMv, heldNodeMv, rtopOhm, rbotOhm);
}
// Review claim 3: a configured divider with Rtop <= Rbot has no fraction bound (a lone top resistor and the divider
// overlap over the 30 to 60 kOhm pull-down spread), so the probe runs on the 300 mV floor alone. The boot's log line
// says so; the spread is not narrowed (the datasheet gives no limits).
inline bool fractionBoundUnavailable(uint32_t rtopOhm, uint32_t rbotOhm) {
  return rtopOhm && rbotOhm && heldFractionMinPermille(rtopOhm, rbotOhm) == 0;
}

// Rough per-cell Li-ion state-of-charge from a RESTING cell voltage (mV). Piecewise-
// linear over the flat Li-ion/LiPo discharge curve (3.20-4.20 V); approximate under
// load (voltage sags), so treat it as a coarse gauge, not a coulomb counter. Clamped
// 0-100. Portable + host-tested; the device's ADC monitor divides the pack voltage by
// the series cell count and calls this. (An I2C fuel gauge like the MAX17048 does this
// modelling in hardware - this is the resistor-divider approximation.)
inline uint8_t liIonPercent(uint16_t cellMv);

// The divider monitor's one decision, from the reading to the Sample the policy, the
// battery model, the low-battery message and the health line all read. packMv: the
// averaged reading times the divider. heldNodeMv: senseLineDriven's input. vbusLevel:
// a wired USB-present pin (1 high, 0 low), -1 when there is none.
inline Sample dividerSample(uint32_t packMv, uint32_t heldNodeMv, int cells, int vbusLevel) {
  Sample s;
  if (!senseLineDriven(heldNodeMv) || !plausibleLiIonPackMv(packMv, cells)) return s;
  s.valid = true;
  s.millivolts = uint16_t(packMv > 65535 ? 65535 : packMv);
  s.percent = liIonPercent(uint16_t(packMv / uint32_t(cells)));
  // Only a wired VBUS pin is authoritative; without one the BatteryModel infers the
  // charge state from the voltage trend (power_battery_model.cpp).
  s.onExternalPower = vbusLevel == 1;
  s.charging = s.onExternalPower && s.percent < 99;
  return s;
}

// The resting per-cell voltage→SoC curve, high-mV first. Both liIonPercent() and its
// inverse read this ONE table.
// ⚠ battery-measurement TODO: these are the generic Li-ion approximation. The
// full-charge→cutoff drain campaign (the Battery Lab tooling) produces a MEASURED
// ADC-reported resting curve for the actual LiitoKala INR18650-35E 2S packs - replace
// the points below with aggregate.py's generated array (then a truly-full pack the S3
// ADC reads ~3950 mV/cell maps to ~100% natively, fixing "reads 73% when full").
struct LiIonCurvePoint { uint16_t mv; uint8_t pct; };
static const LiIonCurvePoint kLiIonCurve[] = {
    {4200, 100}, {4100, 90}, {4000, 80}, {3900, 68}, {3800, 55},
    {3700, 42},  {3600, 28}, {3500, 15}, {3400, 6},  {3300, 2}, {3200, 0}};
static constexpr int kLiIonCurveN = int(sizeof(kLiIonCurve) / sizeof(kLiIonCurve[0]));

// LiFePO4 (lithium iron phosphate) resting per-cell curve. The chemistry is much
// flatter than Li-ion/LiPo: nominal 3.2 V, resting-full ~3.35 V, cutoff ~2.5 V, so
// its whole usable band sits BELOW the Li-ion ADC-compression knee (3.8 V) - the
// top-band stretch is naturally inert and this curve is used directly. Coarse (a
// resistor-divider gauge on a flat chemistry is approximate by nature); documented
// as such in docs/reference/battery-estimation.md.
static const LiIonCurvePoint kLiFePO4Curve[] = {
    {3400, 100}, {3350, 95}, {3330, 90}, {3320, 80}, {3300, 60}, {3280, 40},
    {3260, 25},  {3230, 15}, {3130, 8},  {3000, 3},  {2500, 0}};
static constexpr int kLiFePO4CurveN = int(sizeof(kLiFePO4Curve) / sizeof(kLiFePO4Curve[0]));

// Battery chemistry an owner can select. The series-cell count (1S/2S) is a
// SEPARATE, orthogonal setting (pack mV / cells = per-cell mV); this picks the
// per-cell voltage->SoC curve + calibration behaviour.
enum class Chemistry : uint8_t { LiIonLipo = 0, LiFePO4 = 1 };
inline const char* chemistrySlug(Chemistry c) {
  return c == Chemistry::LiFePO4 ? "lifepo4" : "liion";
}
// Parse a stored slug; anything unrecognized falls back to Li-ion (the default,
// = current behaviour). Machine slug is frozen once shipped.
inline Chemistry chemistryFromSlug(const char* s) {
  if (s && (s[0] == 'l' || s[0] == 'L') && (s[1] == 'i' || s[1] == 'I') &&
      (s[2] == 'f' || s[2] == 'F'))
    return Chemistry::LiFePO4;
  return Chemistry::LiIonLipo;
}

// Generic piecewise-linear SoC from a RESTING per-cell voltage over any high-mV-
// first curve. liIonPercent() is exactly this over kLiIonCurve; percentFor() for a
// non-Li-ion / custom curve calls it directly. Clamped 0..100.
inline uint8_t socForCurve(uint16_t cellMv, const LiIonCurvePoint* k, int n) {
  if (n <= 0) return 0;
  if (cellMv >= k[0].mv) return k[0].pct;   // at/above the top anchor (100 on standard curves)
  if (cellMv <= k[n - 1].mv) return k[n - 1].pct;
  for (int i = 1; i < n; i++) {
    if (cellMv >= k[i].mv) {  // interp between k[i] (lower mV) and k[i-1] (higher mV)
      long span = k[i - 1].mv - k[i].mv;
      long p = k[i].pct + (long)(cellMv - k[i].mv) * (k[i - 1].pct - k[i].pct) / span;
      return uint8_t(p);
    }
  }
  return 0;
}

// Inverse: the RESTING per-cell voltage (mV) for a target SoC % over any curve.
inline uint16_t mvForPctCurve(uint8_t pct, const LiIonCurvePoint* k, int n) {
  if (n <= 0) return 0;
  if (pct >= k[0].pct) return k[0].mv;
  if (pct <= k[n - 1].pct) return k[n - 1].mv;
  for (int i = 1; i < n; i++) {
    if (pct >= k[i].pct) {  // interp between k[i] (lower pct) and k[i-1] (higher pct)
      long span = k[i - 1].pct - k[i].pct;
      long mv = k[i].mv + (long)(pct - k[i].pct) * (k[i - 1].mv - k[i].mv) / span;
      return uint16_t(mv);
    }
  }
  return k[n - 1].mv;
}

// Curve table for a chemistry (the fallback when no custom curve is configured).
inline void curveFor(Chemistry c, const LiIonCurvePoint*& pts, int& n) {
  if (c == Chemistry::LiFePO4) { pts = kLiFePO4Curve; n = kLiFePO4CurveN; }
  else                         { pts = kLiIonCurve;   n = kLiIonCurveN; }
}

inline uint8_t liIonPercent(uint16_t cellMv) { return socForCurve(cellMv, kLiIonCurve, kLiIonCurveN); }

// Inverse of liIonPercent: the RESTING per-cell voltage (mV) for a target SoC %.
// Used by STORAGE mode to target ~70% (~3.80 V/cell) on a Li-ion pack.
inline uint16_t liIonCellMvForPct(uint8_t pct) { return mvForPctCurve(pct, kLiIonCurve, kLiIonCurveN); }

// Max custom-curve points an owner may configure (bounds the model's storage).
inline constexpr int kMaxCurvePoints = 12;
// Parse an owner custom curve from "mv:pct,mv:pct,..." (high-mV first). Writes at
// most kMaxCurvePoints into out and returns the count, or 0 if the string is
// malformed or not strictly descending in mV with pct monotonic non-increasing
// and within 0..100. Portable + host-tested; no <string>, no allocation.
int parseCurveCsv(const char* csv, LiIonCurvePoint* out, int maxN);

}  // namespace nimbus::power
