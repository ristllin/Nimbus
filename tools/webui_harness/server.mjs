// server.mjs - a tiny host-side stand-in for the device web server. Serves the
// page (GET /), its script (GET /app.js) and the logo (GET /logo.svg) as the
// device does, the stored gzip bytes with Content-Encoding: gzip, and default JSON for the
// /api/* surface so the web app renders and happy-path flows run without a
// device. Playwright specs override individual endpoints with page.route() to
// exercise feedback states (pending / empty / error / slow).
//
// This is the T4 (sim-e2e) tier for the web app. The real-device-over-LAN tier
// (T5/HIL) is documented in tools/webui_harness/README.md and runs the same
// specs against BASE_URL=http://<device-ip>.
import { createServer } from 'node:http';
import { storedPage } from './concat.mjs';
import { DEFAULTS, OK } from './fixtures.mjs';

const PORT = Number(process.env.PORT || 8790);
const GZIP = { 'content-encoding': 'gzip' };
storedPage();   // a stale packed page stops the server here, with the command that cures it

function send(res, code, type, body, extra = {}) {
  res.writeHead(code, { 'content-type': type, 'cache-control': 'no-store', ...extra });
  res.end(body);
}

const server = createServer((req, res) => {
  const url = new URL(req.url, `http://localhost:${PORT}`);
  const path = url.pathname;

  if (path === '/' || path === '/index.html') {
    return send(res, 200, 'text/html', storedPage().html, GZIP);
  }
  if (path === '/app.js') {
    const { js, v } = storedPage();   // kept when it was asked for by its version (page_split.h kPageScriptKeep)
    const keep = url.searchParams.get('v') === v ? { 'cache-control': 'private, max-age=31536000, immutable' } : {};
    return send(res, 200, 'text/javascript; charset=utf-8', js, { ...GZIP, ...keep });
  }
  if (path === '/logo.svg') {
    return send(res, 200, 'image/svg+xml', storedPage().logo, GZIP);
  }
  if (path === '/api/qr') {
    // Stand-in QR SVG (the device renders a real one via nimbus::qr). Encodes
    // nothing scannable; the specs assert the endpoint is called with the code.
    const svg = '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 10" role="img" aria-label="QR code"><rect width="100%" height="100%" fill="#fff"/><rect x="1" y="1" width="3" height="3" fill="#000"/><rect x="6" y="1" width="3" height="3" fill="#000"/><rect x="1" y="6" width="3" height="3" fill="#000"/></svg>';
    return send(res, 200, 'image/svg+xml', svg);
  }
  if (path === '/healthz') {
    return send(res, 200, 'text/plain', 'ok');
  }
  if (path.startsWith('/api/')) {
    // Drain any request body (uploads/forms) so the socket closes cleanly.
    req.on('data', () => {});
    req.on('end', () => {
      const fixture = DEFAULTS[path] ?? OK;
      send(res, 200, 'application/json', JSON.stringify(fixture));
    });
    return;
  }
  return send(res, 404, 'text/plain', 'not found');
});

server.listen(PORT, () => {
  // eslint-disable-next-line no-console
  console.log(`webui harness on http://localhost:${PORT}`);
});
