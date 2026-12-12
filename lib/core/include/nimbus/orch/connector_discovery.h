#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/orch/connector_registry.h"

// connector_discovery - the resumable job that fills a ConnectorRegistry from a Mistral key
// (ruling 152 item 3, lane E2-C1). Portable: no Arduino, no clock, no network. The device
// (src/agent/connector_discovery_dev.cpp) and the hosted daemon (nimbusd rig.h) drive the same
// object: ask next() for one request, send it with the TLS slot taken for that request only,
// feed() the answer's body as it arrives, then finish(). One request a pass; a turn that starts
// mid-answer abandons that answer (finish with complete=false) and the same request is asked
// again later, so the sweep resumes where it stopped instead of restarting.
//
// A full sweep: the connector list in pages of kListPageSize read by its cursor (the owner's
// 18 connectors take 5 pages), then the three credentials scopes of every listed connector
// (54 requests): 59 requests. A connector's tools are read only when asked for (askTools), not
// in the sweep. Every answer is parsed item by item as it streams (JsonScan): the list answer
// (323 KB at page_size 100) is never held whole, whatever the page size.
namespace nimbus {
namespace orch {

// ---- a streaming JSON scanner --------------------------------------------------------------
// Walks JSON fed in arbitrary chunks and reports each scalar with the chain of containers it
// sits in, holding no more than one string at a time (capped at kMaxStr). Containers past
// kMaxDepth are walked but not reported. Malformed input sets failed().
class JsonScan {
 public:
  static constexpr int kMaxDepth = 10;
  static constexpr size_t kMaxStr = 512;
  static constexpr size_t kMaxKey = 40;
  static constexpr size_t kPart = 256;   // a streamed string's piece (lane E2-C2)
  struct Frame {
    bool array = false;
    bool expectKey = false;   // an object's next string is a member key
    bool haveMember = false;  // a member key was read ("" is a legal key)
    std::string key;          // the member key that named this container ("" for an array element)
    std::string member;       // an object's member being read
  };
  struct Sink {
    // A scalar: `key` is its member key ("" inside an array); `text` the decoded string, or the
    // literal's text (true, false, null, a number) when !isString; `clipped` when longer than
    // kMaxStr.
    virtual void onValue(const JsonScan& s, const std::string& key, const std::string& text, bool isString,
                         bool clipped) = 0;
    // A container about to close; frame(depth()-1) is the one closing.
    virtual void onClose(const JsonScan& s) = 0;
    // Lane E2-C2: a string value the sink wants in parts (an answer's long text, a payload it only counts):
    // true here and its decoded bytes come to onPart in pieces of at most kPart, never held whole and never
    // clipped; onValue then follows with an empty text.
    virtual bool streams(const JsonScan& s, const std::string& key) {
      (void)s;
      (void)key;
      return false;
    }
    virtual void onPart(const JsonScan& s, const std::string& key, const char* p, size_t n) {
      (void)s;
      (void)key;
      (void)p;
      (void)n;
    }

   protected:
    ~Sink() = default;
  };

  explicit JsonScan(Sink& sink) : sink_(sink) {}
  void reset();
  void feed(const char* p, size_t n);
  bool failed() const { return failed_; }
  bool done() const { return done_; }   // the root value is complete
  int depth() const { return (int)stack_.size(); }
  const Frame& frame(int i) const { return stack_[(size_t)i]; }
  // frame(i).key == k, for i within depth.
  bool keyAt(int i, const char* k) const { return i >= 0 && i < depth() && stack_[(size_t)i].key == k; }

 private:
  enum class St : uint8_t { Value, Str, Esc, Uni, Lit };
  void put(char c);
  void putString(char c);
  void putEscape(char c);
  void putUnicode(char c);
  void putStructural(char c);
  void putComma();
  void beginString();
  void beginLiteral(char c);
  void beginContainer(bool array);
  void endContainer(bool array);
  void endScalar(bool isString);
  void appendCode(uint32_t cp);
  void flushPart();
  Sink& sink_;
  bool streaming_ = false;   // the string being read goes to onPart (lane E2-C2)
  std::vector<Frame> stack_;
  St st_ = St::Value;
  bool strIsKey_ = false;
  bool clipped_ = false;
  bool failed_ = false;
  bool done_ = false;
  int overDepth_ = 0;   // containers open past kMaxDepth: walked, not stored
  std::string buf_;
  uint32_t uni_ = 0;
  int uniLeft_ = 0;
  uint32_t highSurrogate_ = 0;
};

// ---- the HTTP answer of one request ---------------------------------------------------------
// The device reads the raw HTTP/1.0 answer: this splits the status line and headers from the
// body as bytes arrive, and passes body bytes on.
class HttpAnswer {
 public:
  using OnBody = std::function<void(const char*, size_t)>;
  explicit HttpAnswer(OnBody b) : onBody_(std::move(b)) {}
  void feed(const char* p, size_t n);
  int status() const { return status_; }       // 0 until the status line is read
  bool inBody() const { return inBody_; }

 private:
  OnBody onBody_;
  std::string head_;
  int status_ = 0;
  bool inBody_ = false;
};

constexpr int kListPageSize = 4;
constexpr int kDiscoveryMaxFailures = 3;   // in a row on one request, then the sweep stops

class DiscoveryJob : private JsonScan::Sink {
 public:
  explicit DiscoveryJob(ConnectorRegistry& reg);
  // Begin a sweep (a key saved or verified, once after boot, the page's button). A sweep that
  // is running goes on as it is.
  void start();
  // Restore a sweep a restart interrupted (the registry's persisted phase): the list phase
  // starts again from its first page; the credentials phase resumes at its connector.
  void resume();
  bool running() const { return reg_.phase != SweepPhase::Idle || !toolsWanted_.empty(); }
  // Read `connector`'s tools the next time the job runs (first asked for).
  void askTools(const std::string& connector);
  // The request to send now (a GET path on api.mistral.ai); false when idle.
  bool next(std::string& path) const;
  // One answer: begin() before its body, feed() the body as it arrives, then finish() with the
  // HTTP status (0 when the request never got an answer, kYielded when it was given up for a
  // turn) and whether the body arrived whole. A yielded request is asked again and spends none
  // of the kDiscoveryMaxFailures.
  void begin();
  void feed(const char* p, size_t n);
  enum class Step : uint8_t { Advanced, Retry, Stopped, Done };
  Step finish(int status, bool complete, uint64_t nowEpoch);
  // Progress for the page: connectors whose accounts this sweep has read, of those listed.
  size_t checked() const { return reg_.checkedCount(); }
  size_t total() const { return reg_.connectors.size(); }
  int failures() const { return failures_; }
  // Throw away the sweep's progress (a changed key: the caller also clears the registry).
  void abandon();

 private:
  enum class Ask : uint8_t { None, List, Credentials, Tools };
  Ask current() const;
  void onValue(const JsonScan& s, const std::string& key, const std::string& text, bool isString,
               bool clipped) override;
  void onClose(const JsonScan& s) override;
  void onListValue(const JsonScan& s, const std::string& key, const std::string& text, bool isString, bool clipped);
  void onListFlag(const std::string& key, const std::string& text);
  void onCredentialValue(const JsonScan& s, const std::string& key, const std::string& text, bool isString);
  void onListClose(const JsonScan& s);
  bool seenName(const std::string& name) const;
  void onCredentialClose(const JsonScan& s);
  Step finishList(uint64_t nowEpoch);
  Step finishCredentials(uint64_t nowEpoch);
  Step finishTools();
  Step fail(int status, bool complete);
  Step stop(const char* why);
  Step endSweep(uint64_t nowEpoch);
  void mergeAccounts(DiscoveredConnector& c);

  ConnectorRegistry& reg_;
  JsonScan scan_;
  // list phase (RAM only)
  std::string cursor_;
  std::string nextCursor_;
  bool cursorClipped_ = false;
  std::vector<DiscoveredConnector> staged_;   // the whole pages read so far
  std::vector<DiscoveredConnector> answer_;   // the page being read
  DiscoveredConnector item_;
  // credentials phase (RAM only)
  uint8_t scope_ = 0;   // 0 user, 1 workspace, 2 organization
  std::vector<DiscoveredAccount> found_;         // the scopes read whole so far
  std::vector<DiscoveredAccount> answerAccts_;   // the scope being read
  DiscoveredAccount acct_;
  // tools (RAM only)
  std::vector<std::string> toolsWanted_;
  int toolCount_ = 0;
  int readOnlyCount_ = 0;
  // the answer being read
  bool sawShape_ = false;
  int failures_ = 0;
  int pages_ = 0;      // list pages read in this sweep (bounded)
  bool cut_ = false;   // this sweep found more than the bounds keep
};

constexpr int kYielded = -1;

// The URL path segment for a connector name (percent-encodes anything but [A-Za-z0-9_.-]).
std::string pathSegment(const std::string& s);

// The card-ticking answer (connectors_wire.h MistralWorkspace) the registry implies: every
// listed connector by name and id, and the ones with an account as signed in. It replaces the
// single 323 KB probe that only ticked hand-entered cards.
struct MistralWorkspace;
void workspaceFromRegistry(const ConnectorRegistry& r, MistralWorkspace& ws);

}  // namespace orch
}  // namespace nimbus
