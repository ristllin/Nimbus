#pragma once
#include <cstddef>
#include <cstring>
#include <string>

// page_split - the config page is served as TWO responses (CUM-565): GET / sends the
// HTML fragments followed by a one-line script tag, and GET app.js sends the page
// script (the body of the last fragment, include/web/ui_js.h, without its <script>
// and </script> tags). The cloud relay buffers each tunneled response whole under
// kLoopbackMaxRespBody (cloud/loopback_target.h), so the biggest body is what must
// fit, and splitting the ~290 KB script from the ~85 KB HTML leaves room to grow
// where one ~375 KB page had about 400 bytes left.
// The script later reached 376 KB on its own; its comments now stay out of the
// served bytes (CUM-997, include/web/ui_js.h), so app.js is ~287 KB.
//
// The tag's URL is RELATIVE ("app.js", not "/app.js"): the cloud serves the device
// page under /d/<id>/, so an absolute path would leave the tunnel. A script that
// fails to load (the busy answer while memory is short) reloads the page after a
// pause, like the HTML busy page does.
//
// The script is asked for once per version (lane E2-PAGE1; on the bench it took 4 to 13 s on every open): the tag that
// is sent names its script, "app.js?v=<hash>" (pageScriptTag), and an answer to that very v may be kept for good
// (kPageScriptKeep). The HTML, and app.js without the v or with another one, stay no-store: a fresh page never meets
// an old script. The relay and the cloud pass the query and Cache-Control on as they are.
//
// Pure and host-tested: test_loopback_capacity measures both bodies from the blessed
// snapshot with these helpers. The hosted daemon splits the page with them at start; a
// device's two bodies are split and packed at build time (tools/gen_web_page.py) and
// test_web_page holds them against the same split.
namespace nimbus {
namespace net {

inline constexpr char kPageScriptOpen[] = "<script>";
inline constexpr char kPageScriptClose[] = "</script>\n";
inline constexpr char kPageScriptTag[] =
    "<script src=\"app.js\" onerror=\"setTimeout(function(){location.reload()},4000)\"></script>\n";

inline constexpr char kPageScriptKeep[] = "private, max-age=31536000, immutable";
inline std::string pageScriptTag(const char* v) {
  std::string tag = kPageScriptTag;
  return tag.insert(tag.find("app.js") + 6, std::string("?v=") + v);
}

inline constexpr size_t kPageScriptOpenLen = sizeof(kPageScriptOpen) - 1;
inline constexpr size_t kPageScriptCloseLen = sizeof(kPageScriptClose) - 1;
inline constexpr size_t kPageScriptTagLen = sizeof(kPageScriptTag) - 1;

// Where the script body sits inside the script fragment `frag` (`len` bytes): from
// `off`, `n` bytes. False when the fragment is not exactly <script>...</script>\n,
// in which case the caller serves the page whole (the old single response).
inline bool pageScriptBody(const char* frag, size_t len, size_t& off, size_t& n) {
  if (!frag || len < kPageScriptOpenLen + kPageScriptCloseLen) return false;
  if (std::memcmp(frag, kPageScriptOpen, kPageScriptOpenLen) != 0) return false;
  if (std::memcmp(frag + len - kPageScriptCloseLen, kPageScriptClose, kPageScriptCloseLen) != 0)
    return false;
  off = kPageScriptOpenLen;
  n = len - kPageScriptOpenLen - kPageScriptCloseLen;
  return true;
}

// The two response sizes for an assembled page of `pageLen` bytes whose script
// fragment is `scriptFragLen` bytes long: GET / (the HTML plus the tag) and GET
// app.js (the script body).
inline size_t splitHtmlBytes(size_t pageLen, size_t scriptFragLen) {
  return pageLen - scriptFragLen + kPageScriptTagLen;
}
inline size_t splitScriptBytes(size_t scriptFragLen) {
  return scriptFragLen - kPageScriptOpenLen - kPageScriptCloseLen;
}

}  // namespace net
}  // namespace nimbus
