#pragma once
#include <algorithm>
#include <functional>
#include <string>

#include "nimbus/harness/http.h"
#include "nimbus/orch/capture.h"
#include "nimbus/orch/rbac.h"
#include "nimbus/orch/provider_park.h"
#include "posix_files.h"
#include "posix_platform.h"

// hosted_helper_files - a file that a sub-agent made, brought into the store (lane E2-SUB1, engine 2): the hosted twin of the
// device's src/agent/adapters/provider_file_fetch.cpp. The address, the name and the check of a finished download are
// nimbus/orch/capture.h's. It costs nothing, but its request carries the key: a key that was refused, a paused provider or one
// that does not answer is not tried again for each file. Engine thread only.
namespace nimbusd {

class HelperFileFetch {
 public:
  static constexpr uint32_t kTimeoutMs = 60000;

  HelperFileFetch(agent::HttpTransport* http, PosixFiles* files, std::function<std::string(const std::string&)> key)
      : http_(http), files_(files), key_(std::move(key)) {}

  struct Made { const std::string &provider, &fileId, &fileName, &project, &job, &tag; };   // a file, and the job it came with

  // The outcome line for the report: "[saved: p/f]", why not, or "" for a provider without a way to fetch one.
  std::string operator()(const Made& made, const nimbus::orch::Principal& who) {
    namespace o = nimbus::orch;
    const o::CaptureSource from = o::captureSource(made.provider, made.fileId);
    if (!from.host) return *from.why ? failed(from.why) : std::string();
    const std::string had = files_->fetchedAs(made.provider, made.fileId);   // a restart came between this file and the end of its job
    if (!had.empty()) return "[saved: " + had + "]";
    const std::string key = key_(made.provider);
    if (key.empty()) return failed("no provider key");
    if (closed(made.provider, key)) return failed("its provider is paused");
    if (made.tag == deadJob_) return failed("its provider did not let the one before through");
    const size_t most = size_t(std::min<uint64_t>(o::kProviderFileCapBytes, files_->maxFileBytes()));
    agent::HttpResponse got;
    std::string err;
    if (!http_->exec(request(from, key, most), got, err)) got.status = 0;
    if (got.status == 0 || got.status == 401 || got.status == 403) deadJob_ = made.tag;
    const bool large = got.tooLong || got.body.size() > most;
    const o::CaptureVerdict v = o::captureVerdict(got.status, got.body.size(), SIZE_MAX, true, false);
    if (large) return failed("it is larger than " + std::to_string(most) + " bytes");
    if (!v.ok) return failed(v.reason);
    return store(made, who.owner ? std::string() : who.ns, got.body);
  }

 private:
  static std::string failed(const std::string& why) { return "[file FAILED: " + why + "]"; }

  static bool closed(const std::string& backend, const std::string& key) {
    namespace o = nimbus::orch;
    const o::ParkVerdict v = o::providerPark().peek(backend.c_str(), o::PaidSeam::Spawn, o::parkKeyFingerprint(key),
                                                    uint32_t(vclock::steadyMs()));
    return !v.open && (v.paused || v.kind == o::ParkKind::Auth);   // out of credit: a download is still served
  }

  static agent::HttpRequest request(const nimbus::orch::CaptureSource& from, const std::string& key, size_t most) {
    agent::HttpRequest r;
    r.method = "GET";
    r.host = from.host;
    r.path = from.path;
    if (from.anthropic) {
      r.headers = {{"x-api-key", key}, {"anthropic-version", nimbus::orch::kCaptureVersion},
                   {"anthropic-beta", nimbus::orch::kCaptureBeta}};
    } else {
      r.headers = {{"Authorization", "Bearer " + key}};
    }
    r.timeoutMs = kTimeoutMs;
    r.maxResponseBytes = most + 1;
    return r;
  }

  std::string store(const Made& made, const std::string& ns, const std::string& bytes) {
    const PosixFiles::Origin origin{made.provider, made.fileId};
    const std::string dir = nimbus::orch::FileStore::validSegment(made.project, 24) ? made.project : "files";
    std::string name = nimbus::orch::captureName(made.job, made.fileName, made.tag), err;
    std::lock_guard<std::recursive_mutex> g(files_->mutex());   // an upload on the page meanwhile
    for (unsigned n = 1; files_->has(dir + "/" + name); ++n) name = nimbus::orch::captureName(made.job, made.fileName, made.tag, n);
    if (!files_->put(dir, name, bytes, err, ns, &origin)) return failed(err);
    return "[saved: " + dir + "/" + name + "]";
  }

  agent::HttpTransport* http_;
  PosixFiles* files_;
  std::function<std::string(const std::string&)> key_;
  std::string deadJob_;   // the job whose provider did not answer or refused the key: its other files are not asked for
};

}  // namespace nimbusd
