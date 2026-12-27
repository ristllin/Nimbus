// Lane E2-OWN1 (B4, owner, 15 Dec 2026): with the page open on the Assistant, Skills and Safety sections the device
// refused small network buffers and one large answer (/api/models) arrived with part of it twice. The page now
// reads the device one answer at a time (a GET of /api/ holds its turn until its body has arrived), fetches the model
// lists only when Models shows, and says so in the Models section when they fail to load.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';

const SHOT_DIR = process.env.SHOT_DIR || 'screenshots';
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
// The polls keep reading after a test's last check: stop answering them before the page closes.
test.afterEach(async ({ page }) => { await page.unrouteAll({ behavior: 'ignoreErrors' }); });

async function watchReads(page, { modelsFail = false } = {}) {
  const seen = { inFlight: 0, most: 0, models: 0, reads: 0 };
  await page.route('**/api/**', async (route) => {
    const path = new URL(route.request().url()).pathname;
    // Writes and the chat's own reads (its replies and its history) are not held: they keep their order with the chat.
    if (route.request().method() !== 'GET' || path.startsWith('/api/chat') || path.startsWith('/api/mem/episodic') || path.startsWith('/api/skills/get')) return route.continue();
    seen.inFlight++;
    seen.reads++;
    seen.most = Math.max(seen.most, seen.inFlight);
    try {
      if (path.endsWith('/api/models')) {
        seen.models++;
        if (modelsFail) {
          await sleep(60);
          return await route.fulfill({ status: 200, contentType: 'application/json', body: '{"providers":{"openai":{"models":[' });
        }
      }
      const resp = await route.fetch();
      await sleep(60);   // a slow device: answers overlap unless the page waits for each
      await route.fulfill({ response: resp });
    } finally {
      seen.inFlight--;
    }
  });
  return seen;
}

test('the page never has two reads of the device in flight, through a section visit and its polls', async ({ page }) => {
  const seen = await watchReads(page);
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=skills]').click();
  await page.locator('.subtab[data-sp=safety]').click();
  await page.waitForTimeout(6000);   // the 3 s, 5 s and 6 s polls run beside the visits
  expect(seen.reads).toBeGreaterThan(8);
  expect(seen.most).toBe(1);
});

test('the model lists are read only when Models shows', async ({ page }) => {
  const seen = await watchReads(page);
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=skills]').click();
  await page.waitForTimeout(1500);
  const before = seen.models;
  await page.locator('.subtab[data-sp=safety]').click();
  await page.locator('.subtab[data-sp=skills]').click();
  await page.waitForTimeout(1500);
  expect(seen.models).toBe(before);   // other tabs never read them
  await page.locator('.subtab[data-sp=llm]').click();
  await expect.poll(() => seen.models).toBe(before + 1);
});

test('a model list that fails to load says so in the Models section', async ({ page }, info) => {
  await watchReads(page, { modelsFail: true });
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=llm]').click();
  await expect(page.locator('#mdlFail')).toBeVisible();
  await expect(page.locator('#mdlFail')).toHaveText('Could not load the model lists. Open Models again to retry.');
  await page.locator('#mdlFail').scrollIntoViewIfNeeded();
  await page.screenshot({ path: `${SHOT_DIR}/109-models-failed-${info.project.name}.png` });
});

// Review web-1: on a slow link (1.5 s an answer) the timers keep asking, and the queue still never holds more than
// one read per address; reads stay one at a time.
test('with 1.5 s an answer the read queue stays bounded and reads stay one at a time', async ({ page }) => {
  test.setTimeout(45000);
  const seen = { inFlight: 0, most: 0, reads: 0 };
  await page.route('**/api/**', async (route) => {
    const path = new URL(route.request().url()).pathname;
    if (route.request().method() !== 'GET' || path.startsWith('/api/chat') || path.startsWith('/api/mem/episodic') || path.startsWith('/api/skills/get')) return route.continue();
    seen.inFlight++; seen.reads++; seen.most = Math.max(seen.most, seen.inFlight);
    try {
      const resp = await route.fetch();
      await sleep(1500);
      await route.fulfill({ response: resp });
    } finally { seen.inFlight--; }
  });
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  const lengths = [];
  for (let i = 0; i < 24; i++) {
    await page.waitForTimeout(1000);
    lengths.push(await page.evaluate(() => window._readQueueLength()));
  }
  const first = Math.max(...lengths.slice(0, 12)), second = Math.max(...lengths.slice(12));
  expect(seen.most).toBe(1);
  // One read per distinct address at most: it does not grow with time (the timers add about 1.3 reads a second).
  expect(second).toBeLessThanOrEqual(first + 3);
  expect(second).toBeLessThanOrEqual(40);
  expect(seen.reads).toBeGreaterThan(8);      // the page keeps reading: not stale
});

// Review web-1: a read that hangs is aborted at 18 s, and only then does the next read start.
test('a hung read is aborted and the next read runs alone', async ({ page }) => {
  test.setTimeout(60000);
  let hungAt = 0, abortedAt = 0;
  const startedDuringHang = [];
  await page.route('**/api/**', async (route) => {
    const path = new URL(route.request().url()).pathname;
    if (route.request().method() !== 'GET' || path.startsWith('/api/chat') || path.startsWith('/api/mem/episodic') || path.startsWith('/api/skills/get')) return route.continue();
    if (path.endsWith('/api/models')) {
      hungAt = Date.now();
      return;   // never answered
    }
    if (hungAt && !abortedAt) startedDuringHang.push([path, Date.now()]);
    try { await route.continue(); } catch (e) {}
  });
  page.on('requestfailed', (r) => { if (r.url().includes('/api/models')) abortedAt = Date.now(); });
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=llm]').click();
  await expect.poll(() => abortedAt, { timeout: 25000 }).toBeGreaterThan(0);
  expect(abortedAt - hungAt).toBeGreaterThanOrEqual(17000);
  // Nothing ran beside the hung read. The next read starts at the abort, and the two reports reach this process in either order.
  expect(startedDuringHang.filter(([, t]) => t < abortedAt - 500)).toEqual([]);
  await expect.poll(async () => page.evaluate(() => window._readQueueLength()), { timeout: 10000 }).toBeLessThan(20);
});

// Writes, the skill editor's load and a read with its own abort signal never wait behind a queued timer read.
test('writes and the skill editor never wait behind a hung read', async ({ page }) => {
  test.setTimeout(45000);
  await page.route('**/api/models', () => {});   // hangs
  await page.route('**/api/skills/get**', (r) => r.fulfill({ status: 200, contentType: 'application/json', body: '{"id":"x","source":"sd","md":"x"}' }));
  await page.route('**/api/config', (r) => r.request().method() === 'POST'
    ? r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' }) : r.continue());
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=llm]').click();
  await page.waitForTimeout(500);   // the models read now holds the queue
  const ms = await page.evaluate(async () => {
    const t0 = Date.now();
    await fetch('/api/skills/get?id=x').then((r) => r.json());
    const fd = new FormData(); fd.append('k', 'v');
    await fetch('/api/config', { method: 'POST', body: fd });
    const c = new AbortController();
    await fetch('/api/state', { signal: c.signal });
    return Date.now() - t0;
  });
  expect(ms).toBeLessThan(3000);
});

// Second read 1: a card read (a download) carries its own signal: it is never cut at 18 s, never queued.
test('a slow 30 s download completes', async ({ page }) => {
  test.setTimeout(60000);
  await page.route('**/api/files/dl**', async (r) => { await sleep(30000); await r.fulfill({ status: 200, contentType: 'application/octet-stream', body: 'x'.repeat(5000) }); });
  await seedToken(page);
  await openApp(page);
  const dl = page.waitForEvent('download', { timeout: 45000 });
  const done = await page.evaluate(() => dlFile('p', 'n.bin').then(() => 'saved', (e) => 'failed ' + e));
  expect(done).toBe('saved');
  const d = await dl;
  expect(d.suggestedFilename()).toBe('n.bin');
  const fs = await import('node:fs');
  expect(fs.statSync(await d.path()).size).toBe(5000);
});

// Second read 2: a write ends the merging of reads that began before it; callers of one address each read their own
// body; a write completes while a read hangs.
test('a read after a write is a new request, and each caller parses its own body', async ({ page }) => {
  test.setTimeout(45000);
  let gets = 0;
  await page.route('**/api/wakeups', async (r) => {
    if (r.request().method() !== 'GET') return r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' });
    gets++;
    await sleep(1500);
    await r.fulfill({ status: 200, contentType: 'application/json', body: '{"n":' + gets + '}' });
  });
  await seedToken(page);
  await openApp(page);
  const out = await page.evaluate(async () => {
    const a = fetch('/api/wakeups').then((r) => r.json());
    const b = fetch('/api/wakeups').then((r) => r.json());   // merged with a: same answer, its own body
    const fd = new FormData(); fd.append('k', 'v');
    await fetch('/api/wakeups', { method: 'POST', body: fd });   // goes at once while a read waits
    const c = fetch('/api/wakeups').then((r) => r.json());   // after the write: a new request
    return [await a, await b, await c];
  });
  expect(out[0]).toEqual(out[1]);
  expect(out[2].n).toBeGreaterThan(out[0].n);
});

// Second read 2 in the merged page: the Safety moderation tick stays ticked after Save while a poll of /api/orch
// issued before the save is still in flight with the old value.
test('the moderation tick stays ticked after Save while an older /api/orch read is held', async ({ page }) => {
  test.setTimeout(60000);
  let saved = false;
  await page.route('**/api/orch', async (r) => {
    if (r.request().method() === 'POST') {
      saved = true;
      return r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' });
    }
    const resp = await r.fetch();
    const j = await resp.json();
    const before = !saved;
    j.modInbound = before ? false : true;
    if (before) await sleep(5000);   // an answer issued before the save, held in flight
    await r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(j) });
  });
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=safety]').click();
  await page.waitForTimeout(800);
  await page.locator('#modInbound').check();
  await page.locator('#modSave').click();
  await expect(page.locator('#modmsg')).toHaveText('Saved.', { timeout: 15000 });
  await page.waitForTimeout(12000);   // the held old answers land, and the 5 s polls run
  await expect(page.locator('#modInbound')).toBeChecked();
});

// Third read 1: a save made while a poll of an address is in flight must not leave the queue holding duplicates of
// that address. The old read's end removed the map entry by address, so it removed the newer read's entry and every
// later tick queued one more read of it, once per save. After the saves are worked off, the timer's reads of the
// address merge again: at most one of them waits.
test('after saves made while a poll is in flight, later polls of that address still merge', async ({ page }) => {
  test.setTimeout(60000);
  let gets = 0;
  await page.route('**/api/wakeups', async (r) => {
    if (r.request().method() !== 'GET') return r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' });
    gets++;
    await sleep(1000);
    await r.fulfill({ status: 200, contentType: 'application/json', body: '{"n":' + gets + '}' });
  });
  await seedToken(page);
  await openApp(page);
  await page.evaluate(async () => {
    window._tick = setInterval(() => { fetch('/api/wakeups').catch(() => {}); }, 250);
    const fd = () => { const f = new FormData(); f.append('k', 'v'); return f; };
    for (let i = 0; i < 3; i++) {
      await new Promise((r) => setTimeout(r, 300));
      await fetch('/api/wakeups', { method: 'POST', body: fd() });
    }
  });
  await page.waitForTimeout(8000);   // the reads queued by the saves are worked off
  const waiting = [];
  for (let i = 0; i < 12; i++) {
    await page.waitForTimeout(400);
    waiting.push(await page.evaluate(() => window._readQueueLength('/api/wakeups')));
  }
  await page.evaluate(() => clearInterval(window._tick));
  expect(Math.max(...waiting)).toBeLessThanOrEqual(1);
});

// Third read 2: the mic meter posts a capture every 250 ms; it changes nothing a read returns, so reads still merge,
// on the local network and through the cloud tunnel (the page under /d/<id>/: the address gains the base path).
async function micMeterMerges(page, baseURL, base) {
  let gets = 0;
  if (base) {
    await page.route(/\/d\/x\/(.*)$/, (r) => {
      const rest = new URL(r.request().url()).pathname.replace(/^\/d\/x\//, '');
      return r.continue({ url: `${baseURL}/${rest}` });
    });
  }
  await page.route('**/api/audio/mic', (r) => r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true,"rms":0,"peak":0}' }));
  await page.route('**/api/wakeups', async (r) => {
    gets++;
    await sleep(1500);
    await r.fulfill({ status: 200, contentType: 'application/json', body: '{"n":' + gets + '}' });
  });
  await seedToken(page);
  if (base) await page.goto('/d/x/'); else await openApp(page);
  await expect(page.locator('nav.tabs')).toBeVisible();
  const out = await page.evaluate(async () => {
    const a = fetch('/api/wakeups').then((r) => r.json());
    await fetch('/api/audio/mic', { method: 'POST' });
    const b = fetch('/api/wakeups').then((r) => r.json());
    await fetch('/api/audio/mic', { method: 'POST' });
    const c = fetch('/api/wakeups').then((r) => r.json());
    return [await a, await b, await c];
  });
  expect(out[1]).toEqual(out[0]);
  expect(out[2]).toEqual(out[0]);
  expect(gets).toBe(1);
}
test('reads still merge while the mic meter posts', async ({ page, baseURL }) => {
  test.setTimeout(45000);
  await micMeterMerges(page, baseURL, false);
});
test('reads still merge while the mic meter posts, under the cloud base path /d/<id>/', async ({ page, baseURL }) => {
  test.setTimeout(45000);
  await micMeterMerges(page, baseURL, true);
});

// Third read 3: a read sent while a write is in flight may be served from the state before the write; once the write
// has settled, a read is a new request.
test('a read after a write settles is new, even if one was sent while the write ran', async ({ page }) => {
  test.setTimeout(45000);
  let gets = 0;
  await page.route('**/api/wakeups', async (r) => {
    if (r.request().method() !== 'GET') { await sleep(800); return r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' }); }
    gets++;
    await sleep(1500);
    await r.fulfill({ status: 200, contentType: 'application/json', body: '{"n":' + gets + '}' });
  });
  await seedToken(page);
  await openApp(page);
  const out = await page.evaluate(async () => {
    const f = new FormData(); f.append('k', 'v');
    const w = fetch('/api/wakeups', { method: 'POST', body: f });
    await new Promise((r) => setTimeout(r, 100));
    const a = fetch('/api/wakeups').then((r) => r.json());   // sent while the write runs
    await w;
    const b = fetch('/api/wakeups').then((r) => r.json());   // after it settled: a new request
    return [await a, await b];
  });
  expect(out[1].n).toBeGreaterThan(out[0].n);
});

// Third read 4: the file upload goes through XMLHttpRequest; its completion ends merging too, so the list read after
// an upload is a new request, not the one issued before it.
test('a list read after an upload is a new request', async ({ page }) => {
  test.setTimeout(45000);
  let lists = 0;
  await page.route('**/api/files/upload**', async (r) => { await sleep(300); await r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' }); });
  await page.route('**/api/files/list**', async (r) => {
    lists++;
    await sleep(1500);
    await r.fulfill({ status: 200, contentType: 'application/json', body: '{"n":' + lists + ',"files":[]}' });
  });
  await seedToken(page);
  await openApp(page);
  const out = await page.evaluate(async () => {
    const a = fetch('/api/files/list?project=p').then((r) => r.json());   // issued before the upload
    await uploadFile(new File(['hello'], 'a.txt', { type: 'text/plain' }), 'p', null);
    const b = fetch('/api/files/list?project=p').then((r) => r.json());
    return [await a, await b];
  });
  expect(out[1].n).toBeGreaterThan(out[0].n);
});

// Final rebase (coordinator's low): the Health panel's audio tests record the mic and speaker verdicts /api/health
// reports, so the health reload after Mic Test is a new read, never one issued before the test.
test('the health reload after Mic Test is a new read', async ({ page }) => {
  test.setTimeout(45000);
  const healthAt = [];
  let micDone = 0;
  await page.route('**/api/audio/mic', async (r) => {
    await sleep(300);
    micDone = Date.now();
    await r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true,"rms":5,"peak":9}' });
  });
  await page.route('**/api/health', async (r) => {
    healthAt.push(Date.now());
    const resp = await r.fetch();
    await sleep(1500);
    await r.fulfill({ response: resp });
  });
  await seedToken(page);
  await openApp(page);
  await expect(page.locator('#hpMic')).toHaveCount(1);
  await page.evaluate(() => { fetch('/api/health').catch(() => {}); document.getElementById('hpMic').click(); });
  await expect(page.locator('#hpmsg')).toContainText('Mic test:', { timeout: 10000 });
  await expect.poll(() => healthAt.filter((t) => micDone && t >= micDone).length, { timeout: 4000 }).toBeGreaterThan(0);
});
