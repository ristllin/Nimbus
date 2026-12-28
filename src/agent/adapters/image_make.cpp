#include "image_make.h"

#include <WiFiClientSecure.h>

#include <cstring>

#include "../../sys/agent_log.h"
#ifdef ARDUINO
#include "../../sys/net_util.h"      // tlsSetup, tlsClose, connectHost (on the host: device_fakes/WiFiClientSecure.h)
#endif
#include "../../sys/tls_arbiter.h"   // the one work slot
#include "../ability_device.h"       // view, doorOf, routeRefused
#include "../provider_gate.h"        // the one per-provider park
#include "b64_stream.h"              // base64 from the socket into memory
#include "nimbus/orch/file_aids.h"   // detail::join
#include "nimbus/orch/image_gen.h"
#include "nimbus/orch/router_refusals.h"   // readRouterAnswer
#include "nimbus/orch/seam_meter.h"

namespace agent {
namespace imagegen {

namespace {

namespace orch = nimbus::orch;
namespace tr = plain::image_tool::tool_results;
constexpr uint32_t kDeadlineMs = 120000;   // one clock over connecting, the wait and the download
// Of it, with the 5 s every request over Cumulo keeps, 30 s for the download: 3 MiB are 4.2 MB of base64, 30 s at 140 KB/s
// (the middle of the 90 to 220 KB/s measured for a board's uploads). A picture that is ready later would be paid for and cut.
constexpr uint32_t kDownloadMs = 25000;

bool before(uint32_t deadline) { return (int32_t)(millis() - deadline) < 0; }

// The next byte, or -1 when the answer ended or the clock did.
int nextByte(WiFiClientSecure& c, uint32_t deadline) {
  while (before(deadline)) {
    if (c.available()) return c.read();
    if (!c.connected()) return -1;
    vTaskDelay(1);
  }
  return -1;
}

std::string upTo(WiFiClientSecure& c, size_t max, uint32_t deadline) {
  std::string s;
  for (int b; s.size() < max && (b = nextByte(c, deadline)) >= 0;) s += char(b);
  return s;
}

// The status, with the headers read past; 0 = no answer.
int readStatus(WiFiClientSecure& c, uint32_t deadline) {
  std::string line;
  int status = 0;
  for (int b; (b = nextByte(c, deadline)) >= 0;) {
    if (b == '\r') continue;
    if (b != '\n') {
      if (line.size() < 64) line += char(b);
      continue;
    }
    if (line.empty()) return status;
    if (!status) status = line.find(' ') == std::string::npos ? 0 : atoi(line.c_str() + line.find(' ') + 1);
    line.clear();
  }
  return 0;
}

bool connectTo(WiFiClientSecure& c, const char* host, uint32_t deadline) {
  for (int a = 0; a < 3 && before(deadline); ++a) {
    if (connectHost(c, host, 443)) return true;
    tlsClose(c);
    if (a < 2) vTaskDelay(pdMS_TO_TICKS(400));
  }
  return false;
}

// False: too late for Cumulo, and nothing was written.
bool post(WiFiClientSecure& c, const ability::Door& door, const std::string& path, const std::string& body, uint32_t deadline) {
  bool late = false;
  const std::string until = providers::routedDeadlineLine(path, int32_t(deadline - millis() - kDownloadMs), &late);
  if (late) return false;
  c.printf("POST %s HTTP/1.0\r\nHost: %s\r\nAuthorization: Bearer %s\r\n%s", path.c_str(), door.host.c_str(),
           door.key.c_str(), until.c_str());
  c.printf("Content-Type: application/json\r\nContent-Length: %u\r\nConnection: close\r\n\r\n", (unsigned)body.size());
  c.print(body.c_str());
  return true;
}

// Reads on to the opening quote of "b64_json"'s value. What it read stays in `seen`: a usage may stand before it.
bool toPicture(WiFiClientSecure& c, std::string& seen, uint32_t deadline) {
  static const std::string kField = "\"b64_json\"";
  bool named = false;
  for (int b; seen.size() < 2048 && (b = nextByte(c, deadline)) >= 0;) {
    seen += char(b);
    if (b != '"') continue;
    if (named) return true;
    named = seen.size() >= kField.size() && !seen.compare(seen.size() - kField.size(), kField.size(), kField);
  }
  return false;
}

// The picture into `into`, decoded as it comes. Its usage stands behind it, else before it: `seen` holds both.
bool readPicture(WiFiClientSecure& c, uint8_t* into, size_t& len, std::string& seen, uint32_t deadline) {
  bool clean = false;
  if (!toPicture(c, seen, deadline)) return false;
  len = b64decodeToBuffer(c, into, kPictureMax, String(), deadline, clean);
  if (clean) seen = upTo(c, 1024, deadline) + "\n" + seen;
  return clean;
}

const char* usageIn(const std::string& seen) {
  const size_t u = seen.find("\"usage\"");
  const size_t brace = u == std::string::npos ? u : seen.find('{', u);
  return brace == std::string::npos ? nullptr : seen.c_str() + brace;
}

// Why a request was refused: Cumulo names its reason and charges nothing then; of a provider the status.
std::string refusedLine(int status, const std::string& reason) {
  if (reason.empty()) return tr::kRefused + std::to_string(status);
  return std::string(plain::texts::tool_results::kCumuloRefused) + " (" + reason + ")";
}

// One row of the table: its socket from first to last byte.
struct Row {
  const orch::AbilityRoute route;
  const plain::image_tool::Ask& ask;
  const uint32_t deadline;
  const char* payer() const { return orch::whoSlug(route.who); }
  void meter(const char* usage) const { orch::meterPicture(route, orch::imageQuality(route, ask.quality), usage); }

  orch::Tried failed(Picture& p, const std::string& why, bool account = false) const {
    p.why = why;
    p.account = account;
    p.bytes.reset();
    alogf("image: %s %s: %s", payer(), route.model.c_str(), why.c_str());
    return orch::Tried();
  }

  // A refusal: its status and code decide whether the next row is tried. A model that is not there says nothing about
  // the key, so the park is not told of it: a 403 would close the key before the next row is asked.
  orch::Tried refused(Picture& p, int status, const std::string& body, const String& key) const {
    const std::string reason = orch::readRouterAnswer(body).reason;
    const bool late = orch::routerTimedOut(reason);   // ended at the time it was given: a silence, not the account
    const bool account = (!reason.empty() && !late) || status == 401 || status == 402 || status == 403;
    orch::Tried t = failed(p, late ? std::string(tr::kNoAnswer) : refusedLine(status, reason), account);
    t.status = status;
    t.code = orch::refusalCode(body);
    if (orch::nextAttempt(status, t.code)) gate::handBack(payer());
    else gate::noteAnswer(payer(), orch::PaidSeam::ImageGen, key, status, body.c_str());
    return t;
  }

  orch::Tried run(Picture& p) const;   // holds the one work slot from before its connection to after it

  orch::Tried exchange(WiFiClientSecure& c, const ability::Door& door, Picture& p, std::unique_ptr<uint8_t, FreeBytes> room) const {
    if (!post(c, door, orch::routedPath(route), orch::imageRequestBody(route, ask.prompt, ask.size, ask.quality), deadline)) {
      gate::handBack(payer());
      return failed(p, tr::kNoAnswer);
    }
    const int status = readStatus(c, deadline);
    if (status == 0) {   // sent, no answer: it may have been made and billed, so it counts
      gate::noteAnswer(payer(), orch::PaidSeam::ImageGen, door.key, 0, "");
      meter(nullptr);
      return failed(p, tr::kNoAnswer);
    }
    if (status < 200 || status >= 300) return refused(p, status, upTo(c, 512, deadline), door.key);
    gate::noteAnswer(payer(), orch::PaidSeam::ImageGen, door.key, status, "");
    std::string seen;
    size_t len = 0;
    const bool whole = readPicture(c, room.get(), len, seen, deadline);
    meter(whole ? usageIn(seen) : nullptr);
    if (!whole) return failed(p, len >= kPictureMax ? tr::kTooLarge : tr::kNoPicture);
    p.bytes = std::move(room);
    p.len = len;
    p.as = orch::aids::detail::join({orch::imageSizeFor(ask.size), ", ", route.model});   // E2-SAY1
    alogf("image: %s %s, %u bytes", payer(), route.model.c_str(), (unsigned)len);
    orch::Tried t;
    t.ok = true;
    return t;
  }
};

orch::Tried Row::run(Picture& p) const {
  const ability::Door door = ability::doorOf(route.who);
  const orch::ParkVerdict gv = gate::check(payer(), orch::PaidSeam::ImageGen, door.key);
  if (!gv.open) return failed(p, gate::words(payer(), gv).c_str(), true);
  // Before the connection: a failure here costs no call.
  std::unique_ptr<uint8_t, FreeBytes> room((uint8_t*)ps_malloc(kPictureMax));
  arbiter::WorkSlot slot(10000);
  if (!room || !slot) {
    gate::handBack(payer());
    return failed(p, tr::kBusy);
  }
  WiFiClientSecure c;
  tlsSetup(c);
  c.setHandshakeTimeout(12);
  c.setConnectionTimeout(kDeadlineMs);
  if (!connectTo(c, door.host.c_str(), deadline)) {
    gate::handBack(payer());
    return failed(p, tr::kNoConnection);
  }
  const orch::Tried t = exchange(c, door, p, std::move(room));
  tlsClose(c);
  return t;
}

}  // namespace

void FreeBytes::operator()(uint8_t* p) const { free(p); }

Picture make(const plain::image_tool::Ask& ask) {
  Picture p;
  p.why = tr::kNoPicture;
  const uint32_t deadline = millis() + kDeadlineMs;
  const orch::AbilityView v = ability::viewToCall(orch::Ability::ImageMake);
  const orch::AbilityState s = orch::abilityState(orch::Ability::ImageMake, v);
  if (s == orch::AbilityState::Paused || s == orch::AbilityState::NotRead) {
    p.why = plain::texts::tool_results::kAbilityPaused;
    p.account = true;
    return p;
  }
  const bool gone = orch::eachImageRoute(v, ask.model, [&](const orch::AbilityRoute& r) {
    return Row{r, ask, deadline}.run(p);
  });
  if (gone) ability::routeRefused(orch::Ability::ImageMake);
  return p;
}

}  // namespace imagegen
}  // namespace agent
