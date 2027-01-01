#pragma once
#include <cstdint>
#include <cstdio>
#include <functional>
#include <random>
#include <string>
#include <utility>

#include "hosted_paid.h"
#include "nimbus/harness/plain/image_tool.h"
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/image_gen.h"
#include "nimbus/orch/own_name.h"
#include "nimbus/orch/router_refusals.h"   // readRouterAnswer
#include "nimbus/orch/seam_meter.h"
#include "nimbus/orch/turn_images.h"       // sniffImageMime
#include "posix_files.h"

// hosted_image - one picture on a hosted instance (lane E2-HST1, design v6.5.0 B4, B9): the hosted twin of the device's
// src/agent/adapters/image_make.cpp and files_subsystem.cpp makeImage. Whose key pays, over which wire and for which
// model is nimbus/orch/ability_route.h's; the words are plain/image_tool.h's. Here stand the request, what an answer
// means for the provider and the limits, and the store. Engine thread only: a picture holds it for up to 90 seconds.
namespace nimbusd {

struct HostedImage {
  static constexpr uint32_t kDeadlineMs = 90000;                   // one clock over every try of one picture
  static constexpr size_t kPictureMax = 3u * 1024 * 1024;          // the largest picture taken
  // Of the whole answer: OpenAI sends an "encrypted_edit_state" of 1.3 to 2.5 MB beside a picture of 0.2 (28 Dec 2026).
  static constexpr size_t kAnswerMax = 16u * 1024 * 1024;
  static constexpr uint64_t kFilesMax = 48u * 1024 * 1024;         // no new picture once the files would pass this

  PaidDoor door;
  PosixFiles* files = nullptr;
  std::function<nimbus::orch::AbilityView()> view;
  std::function<void()> gone;   // Cumulo refused its last way: closed until its next list
  // What a stored picture shows (image_generate's describe); "" when nobody could read it.
  std::function<std::string(const std::string& bytes, const char* mime, const std::string& prompt)> shows;

  using Ask = agent::plain::image_tool::Ask;
  using Made = agent::plain::image_tool::Made;

  Made make(const Ask& ask, const nimbus::orch::Principal& who) const {
    namespace it = agent::plain::image_tool;
    Made m;
    if (files->totalBytes() + kPictureMax > kFilesMax) return failed(m, it::tool_results::kNoRoom);
    std::string bytes;
    m.why = it::tool_results::kNoPicture;
    const uint32_t start = paidNow();
    const bool closed = nimbus::orch::eachImageRoute(view(), ask.model, [&](const nimbus::orch::AbilityRoute& r) {
      return Try{*this, r, ask, start}.run(m, bytes);
    });
    if (closed && gone) gone();
    return bytes.empty() ? m : store(ask, who, bytes, m);
  }

 private:
  static Made& failed(Made& m, const std::string& why, bool account = false) {
    m.ok = false;
    m.why = why;
    m.account = account;
    return m;
  }

  // The file's name follows its bytes; a name that is taken is never written over, and one that was never comes back.
  Made store(const Ask& ask, const nimbus::orch::Principal& who, const std::string& bytes, Made& m) const {
    namespace it = agent::plain::image_tool;
    const char* mime = nimbus::orch::sniffImageMime(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    if (!*it::fileExt(mime)) return failed(m, it::tool_results::kNoPicture);
    const std::string project = ask.project.empty() ? it::tool_results::kProject : ask.project;
    const std::string stem = nimbus::orch::ownName(it::fileStem(ask.name, ask.prompt), std::random_device{}());
    std::string name, err;
    unsigned n = 0;
    do name = it::fileName(stem, n++, mime);
    while (files->has(project + "/" + name));
    if (!files->put(project, name, bytes, err, who.ns)) return failed(m, std::string(it::tool_results::kNotStored) + ": " + err);
    m.ok = true;
    m.why.clear();
    m.path = project + "/" + name;
    m.bytes = bytes.size();
    if (ask.describe && shows) m.shows = shows(bytes, mime, ask.prompt);
    return m;
  }

  // One row of the ability table: its request, and what the answer means.
  struct Try {
    const HostedImage& h;
    const nimbus::orch::AbilityRoute& route;
    const Ask& ask;
    const uint32_t start;

    const char* payer() const { return nimbus::orch::whoSlug(route.who); }
    void meter(const std::string& usage) const {
      nimbus::orch::meterPicture(route, nimbus::orch::imageQuality(route, ask.quality), usage.c_str());
    }
    nimbus::orch::Tried no(Made& m, const std::string& why, bool account = false) const {
      (void)failed(m, why, account);
      std::fprintf(stderr, "[nimbusd] picture: %s %s: %s\n", payer(), route.model.c_str(), why.c_str());
      return nimbus::orch::Tried();
    }

    nimbus::orch::Tried run(Made& m, std::string& bytes) const {
      namespace tr = agent::plain::image_tool::tool_results;
      const uint32_t used = paidNow() - start;
      if (used + kPaidTryMinMs > kDeadlineMs) return no(m, tr::kNoAnswer);
      PaidPost post;
      post.contentType = "application/json";
      post.body = nimbus::orch::imageRequestBody(route, ask.prompt, ask.size, ask.quality);
      post.timeoutMs = kDeadlineMs - used;
      post.maxBytes = kAnswerMax;
      const PaidAnswer a = postPaid(h.door, route, nimbus::orch::PaidSeam::ImageGen, std::move(post));
      switch (a.end) {
        case PaidAnswer::End::Parked: return no(m, a.parked, a.account);
        case PaidAnswer::End::NotSent: return no(m, tr::kNoConnection);
        case PaidAnswer::End::NoAnswer:   // it may have been made and billed: it counts, and nobody else is asked for it
          meter(std::string());
          return no(m, tr::kNoAnswer);
        case PaidAnswer::End::TimedOut: return no(m, tr::kNoAnswer);
        case PaidAnswer::End::Refused:
          (void)no(m, a.credit.empty() ? refusedLine(a.tried.status, a.tried.code, a.resp.body) : a.credit, a.account);
          return a.tried;
        case PaidAnswer::End::Answered: break;
      }
      return answered(m, a.resp, bytes);
    }

    static std::string refusedLine(int status, const std::string& code, const std::string& body) {
      if (!nimbus::orch::readRouterAnswer(body).reason.empty())
        return std::string(agent::plain::texts::tool_results::kCumuloRefused) + " (" + code + ")";
      return agent::plain::image_tool::tool_results::kRefused + std::to_string(status) + (code.empty() ? "" : " (" + code + ")");
    }

    // An answer was paid for whatever it holds, so it counts before it is looked at. A picture that is whole is kept, also
    // when the reading stopped behind it (resp.tooLong): then only its usage is not known.
    nimbus::orch::Tried answered(Made& m, const agent::HttpResponse& resp, std::string& bytes) const {
      namespace tr = agent::plain::image_tool::tool_results;
      nimbus::orch::ImageAnswer a = nimbus::orch::parseImageAnswer(resp.body);
      meter(a.usageJson);
      if (a.bytes.size() > kPictureMax || (!a.ok() && resp.body.size() > agent::base64Len(kPictureMax)))
        return no(m, tr::kTooLarge);
      if (!a.ok()) return no(m, tr::kNoPicture);
      bytes = std::move(a.bytes);
      m.as = std::string(nimbus::orch::imageSizeFor(ask.size)) + ", " + route.model;
      std::fprintf(stderr, "[nimbusd] picture: %s %s, %zu bytes\n", payer(), route.model.c_str(), bytes.size());
      nimbus::orch::Tried t;
      t.ok = true;
      return t;
    }
  };
};

}  // namespace nimbusd
