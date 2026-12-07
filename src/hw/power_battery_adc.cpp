#include "power_battery_adc.h"

#if defined(NIMBUS_HAS_BATTERY_ADC)
#include <Arduino.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>

namespace nimbus::hw {

bool AdcBatteryMonitor::begin(int adcPin, int dividerX100, int cells, int vbusPin,
                              bool probeSense) {
  adcPin_ = adcPin;
  sense_ = probeSense ? -1 : 2;
  dividerX100_ = dividerX100 > 0 ? dividerX100 : 320;
  cells_ = cells > 0 ? cells : 1;
  vbusPin_ = vbusPin;
  analogReadResolution(12);
  // 11 dB (≈12 dB on S3) → full-scale ~3.1 V, covering the ÷N divider node. The
  // eFuse calibration is applied by analogReadMilliVolts() so raw counts don't matter.
  analogSetPinAttenuation(adcPin_, ADC_11db);
  if (vbusPin_ >= 0) pinMode(vbusPin_, INPUT);
  ready_ = true;
  return true;
}

power::Sample AdcBatteryMonitor::sample() {
  power::Sample s;
  if (!ready_) return s;  // invalid: policy treats it as desk-powered
  // Average a few reads to knock down ADC noise; analogReadMilliVolts applies the
  // per-chip eFuse calibration, so this is already in millivolts at the pin.
  uint32_t acc = 0;
  const int kReads = 8;
  for (int i = 0; i < kReads; i++) acc += analogReadMilliVolts(adcPin_);
  const uint32_t nodeMv = acc / kReads;
  const uint32_t packMv = nodeMv * uint32_t(dividerX100_) / 100;  // undo the divider
  // Latch the computed pack mV for HTTP diagnostics BEFORE the checks below reject
  // it (an open sense line reads ~0, a real pack ~7000). Never a policy input.
  lastRawPackMv_ = uint16_t(packMv > 65535 ? 65535 : packMv);
  // The plausibility window and the driven check (lane E2-Z66) are one host-tested
  // decision (power::dividerSample): a pin with nothing on it, or a reading no pack
  // gives, is an invalid Sample, which every consumer treats as desk power.
  uint32_t openAfter = nodeMv;
  const uint32_t held = sense_ == 2 ? power::kNotProbed : heldNodeMv(openAfter);
  // Lane E2-Z69: the held reading must also be the FRACTION of the open one that the configured divider gives
  // (the classic's pin sits behind the divider's top resistor alone and held 440 mV, over the floor), judged
  // against the higher of the open levels before and after the held reads (its source steps between two levels).
  const bool divided = sense_ == 2 || power::senseLineDivided(nodeMv, held, openAfter, rtopOhm_, rbotOhm_);
  const int8_t now = sense_ == 2 ? 2 : int8_t(divided ? 1 : 0);
  if (now != sense_) {
    Serial.printf("power: battery pin %d reads %u mV held low of %u mV open: %s%s\n", adcPin_, unsigned(held),
                  unsigned(nodeMv > openAfter ? nodeMv : openAfter),
                  now ? "a battery divider, readings used" : "nothing on it, no battery",
                  power::fractionBoundUnavailable(rtopOhm_, rbotOhm_)
                      ? " (this divider cannot tell a lone top resistor from a divider: the 300 mV floor alone)"
                      : "");
    sense_ = now;
  }
  const int vbus = vbusPin_ >= 0 ? (digitalRead(vbusPin_) == HIGH ? 1 : 0) : -1;
  return power::dividerSample(packMv, divided ? held : 0, cells_, vbus);
}

// The pin read with the chip's pull-down on (openAfterMv: one open read after it), AFTER the sample's reads so a divider's
// filter capacitor (if any) is not pulled before them. A floating pin falls to ~0 in
// microseconds; a fitted divider holds its node near 0.4 of its voltage. The ADC pad
// is under the RTC mux on the S3, so both pull controls are set and both cleared.
uint32_t AdcBatteryMonitor::heldNodeMv(uint32_t& openAfterMv) {
  const gpio_num_t pin = gpio_num_t(adcPin_);
  const bool rtc = rtc_gpio_is_valid_gpio(pin);
  if (rtc) rtc_gpio_pulldown_en(pin);
  gpio_pulldown_en(pin);
  delayMicroseconds(100);
  // The higher of two reads: a read the ADC lock refused returns 0 (esp32-hal-adc.c), which halved the old
  // average (the classic logged 222 mV beside 444 mV).
  const uint32_t a = analogReadMilliVolts(adcPin_), b = analogReadMilliVolts(adcPin_);
  const uint32_t mv = a > b ? a : b;
  gpio_pulldown_dis(pin);
  if (rtc) rtc_gpio_pulldown_dis(pin);
  // The open level again right after the pull is released, so a step of the source during the probe is seen
  // (lane E2-Z69 closing round); 100 us lets the node climb back through the source's 220 kOhm.
  delayMicroseconds(100);
  openAfterMv = analogReadMilliVolts(adcPin_);
  return mv;
}

}  // namespace nimbus::hw
#endif  // NIMBUS_HAS_BATTERY_ADC
