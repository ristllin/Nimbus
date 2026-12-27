#pragma once
#include "nimbus/net/page_split.h"   // the page and its script as two responses
#include <string>

#include "webui_page.h"  // generated: kWebUiParts[] / kWebUiPartCount

// web_ui - serve the REAL Nimbus web app from the hosted daemon (CUM-265).
//
// nimbusd is the device's engine compiled for POSIX, so a Virtual Nimbus can
// serve the SAME single-page app the desk device serves (Home / Chat / Memory /
// Assistant / Device) instead of the CUM-263 bare chat page. The page bytes are
// the device's blessed fragment assembly (nimbusd/tools/gen_webui.py extracts
// them from include/web/ui_*.h; the suite asserts they equal
// tools/webui_page.snapshot), streamed here as one document.
//
// Tunnel sign-in (auth seam): the device app gates every view on a per-device
// web token stored in the browser (localStorage 'nimbusTok'); with no token it
// shows a full-screen "Sign in / scan the QR" gate. Inside the cloud tunnel that
// gate would be a SECOND sign-in the owner cannot satisfy (there is no device
// screen to scan). The relay session has already authenticated the owner, so the
// served page seeds this instance's own web token the way the device's first-run
// setup signs a browser in automatically - one injected <script>, run before the
// app script. The API stays token-gated (the seeded token rides the
// X-Nimbus-Token header on every request); an empty gate (dev) seeds a sentinel
// so the app renders and the ungated API accepts it.
namespace nimbusd {

// Runs after the app script (appended last). A hosted instance answers a setting
// it cannot apply with 400 {"error":"Not available on a hosted Nimbus: <field>"}
// (CUM-543), but the shared page names only a storage-full (507) failure and
// shows a bare "Couldn't save - try again" for every other one. This keeps the
// server's sentence of the latest 400 and has the page's own failure text
// (saveFailText, behind every failed save's toast and status line) show it, so
// the owner reads WHY a control did not save. Hosted only; the device page is
// untouched. A missing saveFailText (renamed in the shared page) leaves the page's
// own wording, still honest; tests/test_webchat.cpp pins the name.
inline constexpr const char* kRefusalShim =
    "<script>/* Virtual Nimbus (CUM-543): show the instance's refusal sentence. */\n"
    "(function(){try{var f=window.fetch;"
    "window.fetch=function(){return f.apply(this,arguments).then(function(r){"
    "if(r.status!==400)return r;"
    "return r.clone().json().then(function(j){window.__nimbusRefusal=(j&&typeof j.error==='string')?j.error:'';return r;},"
    "function(){window.__nimbusRefusal='';return r;});});};"
    "var s=window.saveFailText;"
    "if(typeof s==='function')window.saveFailText=function(e,d){"
    "return(e===400&&window.__nimbusRefusal)?window.__nimbusRefusal:s(e,d);};"
    "}catch(e){}})();</script>";

// Build the app the browser stores its token under. `webToken` is this
// instance's web token (NIMBUSD_WEB_TOKEN); empty means the API is ungated (dev),
// so a sentinel is seeded purely to skip the client gate.
inline std::string buildWebUiPage(const std::string& webToken) {
  // The token becomes a JS string literal - escape the two characters that could
  // break out of it. Web tokens are alphanumeric in practice; this is belt-and-
  // suspenders so a hand-set token can never inject script.
  std::string tok;
  const std::string src = webToken.empty() ? std::string("tunnel") : webToken;
  for (char c : src) {
    if (c == '\\' || c == '\'') tok += '\\';
    if (c == '<') { tok += "\\x3c"; continue; }  // never emit a literal </script>
    tok += c;
  }
  // Runs before the app script (injected right after the page <title>): seed the
  // token so the client-side gate is already satisfied inside the tunnel, and set
  // the honest-UI flag (CUM-279) so the shared page hides device-only chrome (ring,
  // screen, mic, AP, ESP OTA) that is faked or dead on a hosted instance. The flag
  // is set synchronously before the app script, so no dead control ever flashes.
  const std::string bootstrap =
      "<script>/* Virtual Nimbus tunnel sign-in (CUM-265) + honest-UI flag "
      "(CUM-279): the relay session has already authenticated the owner, so sign "
      "this browser in as the device's first-run setup does, and mark this a hosted "
      "instance. */\n"
      "window.NIMBUS_HOSTED=true;\n"
      "try{localStorage.setItem('nimbusTok','" + tok + "');}catch(e){}</script>";

  // The page script goes out as its own response (GET /app.js, as on the device:
  // nimbus/net/page_split.h): each body must fit one relay frame, and the whole page
  // no longer does. The tag's script is parser-blocking, so the refusal shim appended
  // below still runs after it.
  const size_t last = kWebUiPartCount - 1;
  size_t off = 0, n = 0;
  const bool split = nimbus::net::pageScriptBody(
      kWebUiParts[last], std::char_traits<char>::length(kWebUiParts[last]), off, n);
  std::string page;
  const std::string tag = nimbus::net::pageScriptTag(kWebUiScriptV);
  size_t total = bootstrap.size() + tag.size();
  for (size_t i = 0; i < kWebUiPartCount; i++) total += std::char_traits<char>::length(kWebUiParts[i]);
  page.reserve(total);
  for (size_t i = 0; i < kWebUiPartCount; i++) {
    if (i == last && split) page += tag;
    else page += kWebUiParts[i];
  }

  // Inject the bootstrap directly after the page <title>, which sits at the very
  // top of the first fragment (ui_shell) - long before the single app <script> -
  // so localStorage is seeded before any app code reads nimbusTok().
  const std::string anchor = "<title>Nimbus</title>";
  const size_t at = page.find(anchor);
  if (at != std::string::npos)
    page.insert(at + anchor.size(), bootstrap);
  else
    page.insert(0, bootstrap);  // anchor moved: still seed (degrades, never fakes)
  page += kRefusalShim;
  return page;
}

// GET /app.js: the page script body (the last fragment without its tags), or ""
// when the fragment is not in the split shape (the page then carries it inline).
inline std::string buildWebUiScript() {
  const size_t last = kWebUiPartCount - 1;
  const size_t len = std::char_traits<char>::length(kWebUiParts[last]);
  size_t off = 0, n = 0;
  if (!nimbus::net::pageScriptBody(kWebUiParts[last], len, off, n)) return std::string();
  return std::string(kWebUiParts[last] + off, n);
}

}  // namespace nimbusd
