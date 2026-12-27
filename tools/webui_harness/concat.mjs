// concat.mjs - reconstruct the served web-app page host-side, exactly as the
// device's chunked "/" handler does: the ordered concatenation of the PROGMEM
// raw-string fragments listed in include/web_pages.h. Mirrors the logic in
// tools/webui_concat_check.py so the harness always tests the CURRENT source,
// not a stale snapshot.
//
// Lane N1 (Web app revamp). Owns include/web/* and the webui snapshot; this
// host harness lives beside the snapshot it exercises.
import { readFileSync } from 'node:fs';
import { gunzipSync } from 'node:zlib';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';

const HERE = dirname(fileURLToPath(import.meta.url));
export const ROOT = join(HERE, '..', '..');            // repo root (nimbus/)
const WEB = join(ROOT, 'include', 'web');
const MANIFEST = join(ROOT, 'include', 'web_pages.h');

// A fragment may be several adjacent raw-string literals (the compiler joins them): ui_js.h
// keeps its comments as C++ comments between literals so app.js does not carry them.
const RAWSTR = /R"=====\(([\s\S]*?)\)====="/g;

function fragmentPayload(name) {
  const txt = readFileSync(join(WEB, `${name}.h`), 'utf8');
  const m = [...txt.matchAll(RAWSTR)];
  if (!m.length) throw new Error(`no raw-string payload in ${name}.h`);
  return m.map((x) => x[1]).join('');
}

// Fragment include order, taken from web_pages.h (single source of truth).
export function fragmentOrder() {
  const manifest = readFileSync(MANIFEST, 'utf8');
  const order = [...manifest.matchAll(/#include "web\/(ui_\w+)\.h"/g)].map((m) => m[1]);
  if (!order.length) throw new Error('no fragment includes in web_pages.h');
  return order;
}

// The full page, byte-identical to the blessed snapshot (and to what Virtual Nimbus
// serves in one response).
export function buildPage() {
  return fragmentOrder().map(fragmentPayload).join('');
}

// CUM-565: the device serves the page as two responses
// (lib/core/include/nimbus/net/page_split.h): GET / is every fragment but the
// last plus a script tag that names the script by its hash `v` (kScriptV), and GET app.js
// is the last fragment's script body.
const SCRIPT_OPEN = '<script>';
const SCRIPT_CLOSE = '</script>\n';
export const SCRIPT_TAG =
  '<script src="app.js" onerror="setTimeout(function(){location.reload()},4000)"></script>\n';
export function buildSplitPage(v) {
  const parts = fragmentOrder().map(fragmentPayload);
  const last = parts.pop();
  if (!last.startsWith(SCRIPT_OPEN) || !last.endsWith(SCRIPT_CLOSE)) {
    throw new Error('the last fragment is not exactly <script>...</script>');
  }
  return {
    html: parts.join('') + SCRIPT_TAG.replace('app.js', `app.js?v=${v}`),
    js: last.slice(SCRIPT_OPEN.length, last.length - SCRIPT_CLOSE.length),
  };
}

// The gzip bytes an engine-2 image sends for the page's three routes
// (include/web/page_gz.h, src/net/web_page.cpp). Refused when they are not the page
// above: a fragment was edited and the packed page was not regenerated.
export function storedPage() {
  const txt = readFileSync(join(WEB, 'page_gz.h'), 'utf8');
  const bytes = (name) => {
    const m = new RegExp(`const uint8_t ${name}\\[\\] = \\{\\n([0-9,\\n]*)\\};`).exec(txt);   // engine 2's come first
    if (!m) throw new Error(`no ${name} in page_gz.h`);
    return Buffer.from(m[1].replace(/\n/g, '').split(',').filter(Boolean).map(Number));
  };
  const stored = { html: bytes('kHtml'), js: bytes('kScript'), logo: bytes('kLogo') };
  const v = /kScriptV\[\] = "(\w+)"/.exec(txt)[1];
  const source = { ...buildSplitPage(v), logo: logoSvg() };
  for (const k of Object.keys(stored)) {
    if (gunzipSync(stored[k]).toString('utf8') !== source[k]) {
      throw new Error(`include/web/page_gz.h (${k}) is stale: run python3 tools/gen_web_page.py`);
    }
  }
  return { ...stored, v };
}

// The dotted-ring logo served at GET /logo.svg (a C string literal, not a raw
// string) - unescape the \" so the browser gets valid SVG.
export function logoSvg() {
  const txt = readFileSync(join(WEB, 'ui_logo.h'), 'utf8');
  const m = /UI_LOGO_SVG\[\]\s*PROGMEM\s*=\s*"([\s\S]*?)";/.exec(txt);
  if (!m) throw new Error('no UI_LOGO_SVG literal in ui_logo.h');
  return m[1].replace(/\\"/g, '"').replace(/\\n/g, '\n');
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
  process.stdout.write(buildPage());
}
