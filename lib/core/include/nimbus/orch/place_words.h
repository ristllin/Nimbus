#pragma once
// place_words - where this Nimbus runs, for the words it says to a person (lane E2-ABL1, design v6.5.0 B11, item 52).
//
// A line that names the way out ("the device's web page", "Check the device's Wi-Fi.") is wrong on a Virtual Nimbus: it
// has no Wi-Fi and is no device. The line builders ask here; nobody replaces words in a finished text. The daemon sets
// Instance first thing in main(). The firmware is always Device: a constant there, so a device's text stays byte for
// byte and costs no RAM.
namespace nimbus {
namespace orch {

enum class Place { Device, Instance };

#ifdef ARDUINO
constexpr Place place() { return Place::Device; }
inline void setPlace(Place) {}
#else
inline Place& placeRef() {
  static Place p = Place::Device;
  return p;
}
inline Place place() { return placeRef(); }
inline void setPlace(Place p) { placeRef() = p; }
#endif

// Where the settings are ("... on the device's web page").
inline const char* thePage(Place at = place()) {
  return at == Place::Instance ? "your Nimbus page" : "the device's web page";
}
// The one next step after a call that did not get through.
inline const char* checkNet(Place at = place()) {
  return at == Place::Instance ? "Try again in a minute." : "Check the device's Wi-Fi.";
}

}  // namespace orch
}  // namespace nimbus
