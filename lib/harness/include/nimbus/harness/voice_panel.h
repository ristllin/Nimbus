#pragma once
#include <string>

// voice_panel - what the panel shows of a spoken question's answer (lane E2-LAT2; the new engine). The panel holds one
// text, and each message for it took the last one's place. The reply now goes out before its check, so what the check
// found comes as a second message a second or two later: a message of the turn that runs joins what the turn showed
// already; one from outside a voice turn (an agent's report, a notice) takes its place, as before. Turn task only.
namespace agent {

class VoicePanel {
 public:
  // A turn starts (`voice`: a spoken question's) or is over (false).
  void turn(bool voice) {
    inTurn_ = voice;
    shown_.clear();
  }
  // The panel's whole text once `message` is on it.
  const std::string& show(const std::string& message) {
    if (inTurn_ && !shown_.empty())
      shown_ += "\n\n" + message;
    else
      shown_ = message;
    return shown_;
  }

 private:
  bool        inTurn_ = false;
  std::string shown_;
};

}  // namespace agent
