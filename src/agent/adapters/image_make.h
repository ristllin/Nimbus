#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "nimbus/harness/plain/image_tool.h"   // Ask, and the reasons a picture was not made

// image_make - one picture over the ability table (lane E2-ABL1, design v6.5.0 B4): whose key pays, over which wire and
// for which model is nimbus/orch/ability_route.h's; this file is the device's socket. Engine 2 only
// (tools/engine/engine2_only.txt); the earlier engine keeps image_gen.
//
// The picture is decoded into large memory while it is read, never into the ~266 KB internal heap and never onto the
// card during the read: the bus can't be held for a whole download. The caller stores it afterwards, under a brief lock.
namespace agent {
namespace imagegen {

struct FreeBytes {
  void operator()(uint8_t* p) const;
};
struct Picture {
  std::unique_ptr<uint8_t, FreeBytes> bytes;   // null: `why`
  size_t len = 0;
  std::string as;         // the size and model it was made with
  std::string why;
  bool account = false;   // `why` states the owner's account (a key, a credit, a limit)
};

// The largest picture taken.
constexpr size_t kPictureMax = 3u * 1024 * 1024;

// Blocks for up to 120 s: the turn task only, never the web server's. Touches no file.
Picture make(const plain::image_tool::Ask& ask);

}  // namespace imagegen
}  // namespace agent
