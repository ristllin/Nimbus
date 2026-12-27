// Lane E2-PAGE1: the page's script (about 100 KB packed) took 4 to 13 s on the bench, on every open. A browser now asks
// for it once per version, "app.js?v=<hash of the packed script>" (page_split.h; the device's own rule: test_web_page),
// and until it has run the page shows "Loading..." and nothing on it takes a tap.
import http from 'node:http';
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';

// Playwright's routes switch the browser's cache off, so this one counts on its way: a small server in front of the
// harness that can also play a device with a newer version.
async function between(baseURL) {
  const seen = { scripts: [], version: null };
  const srv = http.createServer((q, s) => {
    const own = new URL(q.url, baseURL), asked = own.searchParams.get('v');
    if (own.pathname === '/app.js') { seen.scripts.push(asked); if (seen.version && asked === seen.version) own.searchParams.set('v', seen.was); }
    const headers = { ...q.headers }; delete headers['accept-encoding'];
    const up = http.request(own, { method: q.method, headers: { ...headers, host: own.host } }, async (r) => {
      const h = { ...r.headers }; delete h['transfer-encoding'];
      if (own.pathname !== '/') { s.writeHead(r.statusCode, h); return r.pipe(s); }
      const { gunzipSync } = await import('node:zlib'), bytes = []; for await (const b of r) bytes.push(b);
      let html = gunzipSync(Buffer.concat(bytes)).toString('utf8');
      seen.was = /app\.js\?v=(\w+)/.exec(html)[1];
      if (seen.version) html = html.replace(seen.was, seen.version);
      delete h['content-encoding']; delete h['content-length'];
      s.writeHead(r.statusCode, h); s.end(html);
    });
    up.on('error', () => s.destroy());
    q.pipe(up);
  });
  await new Promise((ok) => srv.listen(0, '127.0.0.1', ok));
  return { seen, url: `http://127.0.0.1:${srv.address().port}/`, stop: () => { srv.closeAllConnections(); srv.close(); } };
}
const open = async (page, url) => { await page.goto(url); await expect(page.locator('#boot')).toHaveCount(0); await expect(page.locator('nav.tabs .tab').first()).toBeVisible(); };

test('the script is asked for once per version', async ({ context, baseURL }) => {
  const dev = await between(baseURL);
  try {
    for (let i = 0; i < 3; i++) { const p = await context.newPage(); await seedToken(p); await open(p, dev.url); await p.close(); }
    expect(dev.seen.scripts, 'three opens, one script').toEqual([dev.seen.was]);
    dev.seen.version = 'aaaabbbbcccc';                // the device was updated
    for (let i = 0; i < 2; i++) { const p = await context.newPage(); await seedToken(p); await open(p, dev.url); await p.close(); }
    expect(dev.seen.scripts, 'the new page never meets the old script').toEqual([dev.seen.was, 'aaaabbbbcccc']);
  } finally { dev.stop(); }
});

test('only the script of this version may be kept, never the page', async ({ request }) => {
  const rule = async (path) => (await request.get(path)).headers()['cache-control'];
  const v = /app\.js\?v=(\w{12})"/.exec(await (await request.get('/')).text())[1];
  expect(await rule('/app.js?v=' + v)).toBe('private, max-age=31536000, immutable');
  for (const path of ['/', '/?v=' + v, '/app.js', '/app.js?v=', '/app.js?v=' + v.slice(1)]) expect(await rule(path), path).toBe('no-store');
});

test('while the script is on its way the page says so and takes no tap', async ({ page }) => {
  await seedToken(page);
  const asked = [];
  page.on('request', (r) => asked.push(new URL(r.url()).pathname));
  let go; const wait = new Promise((ok) => { go = ok; });
  await page.route('**/app.js*', async (r) => { await wait; await r.fallback(); });
  await page.goto('/', { waitUntil: 'commit' });
  const said = page.getByRole('status').filter({ hasText: 'Loading...' });
  await expect(said).toBeVisible();
  // Every control there is, where it lies: nothing of it can be hit, focused or read out.
  await expect.poll(() => page.evaluate(() => document.querySelectorAll('button,input,select,a[href],summary').length)).toBeGreaterThan(100);
  expect(await page.evaluate(() => [...document.querySelectorAll('button,input,select,textarea,a[href],summary,label')].filter((e) => e.checkVisibility({ visibilityProperty: true })).map((e) => e.outerHTML.slice(0, 80)))).toEqual([]);
  const view = page.viewportSize();
  for (let y = 20; y < view.height; y += 60) for (let x = 20; x < view.width; x += 90) await page.mouse.click(x, y);
  for (let i = 0; i < 5; i++) await page.keyboard.press('Tab');
  expect(await page.evaluate(() => document.activeElement.tagName)).toBe('BODY');
  expect(asked.filter((p) => p.startsWith('/api'))).toEqual([]);
  go();
  await expect(said).toHaveCount(0);
  await expect(page.locator('nav.tabs .tab').first()).toBeVisible();
  await page.locator('.tab[data-p=assistant]').click();
  await expect(page.locator('#pane-harness')).toBeVisible();
});

test('a script that does not come is asked for again by the page itself', async ({ page }) => {
  await seedToken(page);
  let n = 0;
  await page.route('**/app.js*', (r) => (++n < 2 ? r.fulfill({ status: 503, headers: { 'Retry-After': '5', 'Cache-Control': 'no-store' }, body: 'busy' }) : r.fallback()));
  await page.goto('/');
  await expect(page.locator('#boot')).toBeVisible();
  await expect(page.locator('nav.tabs .tab').first()).toBeVisible({ timeout: 12_000 });
  expect(n).toBe(2);
});

test('without a token the sign-in stands alone, as before', async ({ page }) => {
  await page.goto('/');
  await expect(page.locator('#authgate')).toBeVisible();
  await expect(page.locator('#boot')).toHaveCount(0);
  await expect(page.locator('nav.tabs .tab').first()).toBeHidden();
});
