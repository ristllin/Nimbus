#include "nimbus/orch/place_text.h"

#ifndef ARDUINO
#include <map>
#include <mutex>
#include <string>

namespace nimbus {
namespace orch {
namespace {

// Longest first: a sentence whose step is another one there, then the names.
struct Words {
  const char* device;
  const char* instance;
};
const Words kWords[] = {
    {" If this keeps happening, unplug the power and battery for ten seconds, then plug it back in.", ""},
    {"Check the device's Wi-Fi, then send your message again.", "Send your message again in a minute."},
    {"Check the device's Wi-Fi.", nullptr},   // checkNet()
    {"; if this keeps happening, check the device's Wi-Fi.", "."},
    {"the device's web page", nullptr},   // thePage()
    {"on the Cumulo website", "at app.cumulo-nimbus.ai"},   // a link to tap, where the line is read on a phone (E2-DAY1)
    {"on the Cumulo site", "at app.cumulo-nimbus.ai"},
    // A voice line is as short as the device's screen; on an instance it is read in the chat, and names the way out.
    {"Not enough credit for a message this long. Try a shorter one.",
     "Not enough Cumulo credit for a voice note this long. Add credits at app.cumulo-nimbus.ai, or send a shorter one."},
    {"This reply is too long for the remaining credits.",
     "There is too little Cumulo credit to speak this reply. Add credits at app.cumulo-nimbus.ai."},
    {"Raise it on its website.", "Raise it at app.cumulo-nimbus.ai."},
    {"the device's owner", "the owner"},
    {"this device", "this Nimbus"},
    {"the device", "your Nimbus"},
    {"The device", "Your Nimbus"},
};

std::string onInstance(std::string s) {
  for (const Words& w : kWords) {
    const std::string from = w.device;
    const std::string to = w.instance ? w.instance : from == thePage(Place::Device) ? thePage(Place::Instance)
                                                                                    : checkNet(Place::Instance);
    for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) s.replace(at, from.size(), to);
  }
  return s;
}

}  // namespace

const char* placed(const char* words) {
  if (place() == Place::Device) return words;
  static std::mutex mx;
  static std::map<std::string, std::string>& kept = *new std::map<std::string, std::string>();   // a node never moves
  std::lock_guard<std::mutex> lk(mx);
  const auto found = kept.find(words);
  return (found != kept.end() ? found : kept.emplace(words, onInstance(words)).first)->second.c_str();
}

}  // namespace orch
}  // namespace nimbus
#endif  // !ARDUINO
