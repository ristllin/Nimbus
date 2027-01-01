// Lane E2-PAGE2: what stands at the bottom of a phone's screen can be read and pressed, upright and on its side. Fresh
// readers lost the message box and Send behind the bottom bar, read half of a failure, approved a routine whose text
// was cut, and got the small desktop layout on a wider phone held on its side.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { STATES, VIEWS, ALL_VIEWS, useState, show, openAll } from './_states.mjs';

const SIZES = [[360, 640], [390, 664], [844, 390], [863, 360]];
test.beforeEach(async ({ page }, info) => {
  test.skip(info.project.name !== 'phone', 'a phone screen'); test.setTimeout(120_000);
  await page.addInitScript(() => { try { localStorage.clear(); } catch (e) { /* a frame without storage */ } });
});
const start = async (page, state = 'own', routes = {}) => {
  await seedToken(page); await useState(page, state);
  for (const [path, json] of Object.entries(routes)) await page.route('**' + path, (r) => (r.request().method() === 'GET' ? r.fulfill({ json }) : r.fallback()));
  await openApp(page);
};
// Texts and controls of the screen that the bottom bar covers, with the page where it is.
const covered = (page) => page.evaluate(() => {
  const bar = document.querySelector('.side').getBoundingClientRect(), out = [];
  if (bar.top < innerHeight / 2) return ['the bar is not at the bottom'];
  const w = document.createTreeWalker(document.querySelector('body'), NodeFilter.SHOW_TEXT);
  for (let n = w.nextNode(); n; n = w.nextNode()) {
    const e = n.parentElement; if (!n.nodeValue.trim() || e.closest('.side,script,style,option,#toast') || !e.checkVisibility({ visibilityProperty: true })) continue;
    const g = document.createRange(); g.selectNodeContents(n); const r = g.getBoundingClientRect();
    if (r.width && r.bottom > bar.top + 1) out.push(n.nodeValue.trim().slice(0, 50));
  }
  return out;
});

for (const [width, height] of SIZES) {
  for (const state of ['own', 'hosted']) {
    test(`${state} at ${width}x${height}: scrolled to its end, no screen has a text behind the bar`, async ({ page }) => {
      await page.setViewportSize({ width, height }); await start(page, state);
      const bad = [];
      for (const [v] of ALL_VIEWS.filter(([n]) => n !== 'search')) {
        if ((await show(page, v)) === false) continue;
        await page.evaluate(() => scrollTo(0, document.documentElement.scrollHeight)); await page.waitForTimeout(80);
        bad.push(...(await covered(page)).map((t) => `${v}: ${t}`));
      }
      expect(bad).toEqual([]);
    });

    test(`${state} at ${width}x${height}: Chat opens with its box, Send and what it says about them in view`, async ({ page }) => {
      await page.setViewportSize({ width, height }); await start(page, state);
      const log = Array.from({ length: 12 }, (_, i) => ({ id: 'm' + (100 - i), session: 'web', channel: 'web', role: i % 2 ? 'user' : 'assistant', kind: 'message', text: 'A line about the boiler, long enough to wrap on a phone that is held upright, number ' + i, tags: '' }));
      await page.route('**/api/mem/episodic?*', (r) => r.fulfill({ json: { messages: log, total: 12, indexComplete: true, olderExists: false } }));
      await show(page, 'chat', false);
      await expect(page.locator('#chatLog')).toContainText('number 0');
      const look = () => page.evaluate(() => { const bar = document.querySelector('.side').getBoundingClientRect().top;
        return ['chatInput', 'chatSend', 'chatUpMsg', 'chatMsg'].map((id) => { const e = document.getElementById(id), r = e.getBoundingClientRect(); return !r.height || r.top >= 0 && r.bottom <= bar + 0.5 ? '' : `${id} ${Math.round(r.top)} to ${Math.round(r.bottom)}, bar at ${Math.round(bar)}`; }).filter(Boolean); });
      await expect.poll(look).toEqual([]);
      const hit = await page.evaluate(() => { const r = document.getElementById('chatSend').getBoundingClientRect(); return document.elementFromPoint(r.x + r.width / 2, r.y + r.height / 2).id; });
      expect(hit).toBe('chatSend');
      await page.route('**/api/files/ul?*', (r) => r.fulfill({ status: 507, json: { error: 'storage_full', message: 'The card is full. Delete a file you no longer need.' } }));
      await page.route('**/api/files/upload*', (r) => r.fulfill({ status: 507, json: { error: 'storage_full', message: 'The card is full. Delete a file you no longer need.' } }));
      await page.locator('#chatFile').setInputFiles({ name: 'garden-in-december.pdf', mimeType: 'application/pdf', buffer: Buffer.from('%PDF-1.4 example') });
      await expect(page.locator('#chatUpMsg')).toContainText('garden-in-december.pdf');
      await expect(page.locator('#chatUpMsg')).toContainText('The card is full', { timeout: 15_000 });
      await expect.poll(look).toEqual([]);
    });
  }
}

test('a wider touch screen has the phone layout: words under the icons, room for a finger', async ({ page }) => {
  for (const [width, height] of [[863, 360], [915, 412], [1080, 810]]) {
    await page.setViewportSize({ width, height });
    if (width === 863) await start(page);
    await expect(page.locator('.tab[data-p=chat] .tl')).toBeVisible();
    const b = await page.locator('.tab[data-p=chat]').boundingBox();
    expect(b.height, `${width}`).toBeGreaterThanOrEqual(44); expect(b.width).toBeGreaterThanOrEqual(44);
    expect(await page.evaluate(() => PHONE.matches)).toBe(true);
    expect(await page.evaluate(() => parseFloat(getComputedStyle(document.querySelector('#devName')).fontSize))).toBeGreaterThanOrEqual(16);
  }
});

// ---- Routines: what waits for a yes can be read whole, with its days
const LONG = 'Every morning read the unread mail and send me a short summary. Then delete every message older than a week and forward the invoices to accounting@example.test.';
const LOOP = { ...STATES.own.api['/api/loops'][0], reserved: false, enabled: true };
test('a routine that waits for approval shows its whole text and its days; a long approved one has a way to all of it', async ({ page }) => {
  await page.setViewportSize({ width: 360, height: 640 });
  await start(page, 'own', { '/api/loops': [
    { ...LOOP, id: 'r8', name: 'Mail', kind: 'weekly', at: '07:00', weekMask: 42, prompt: LONG, byAgent: true, approved: false },
    { ...LOOP, id: 'r9', name: 'Mail two', kind: 'weekly', at: '08:00', weekMask: 65, prompt: LONG, byAgent: true, approved: true }] });
  await show(page, 'assistant-routines');
  const rows = page.locator('#loopList tr');
  await expect(rows.nth(0)).toContainText(LONG);
  await expect(rows.nth(0)).toContainText('every Mon, Wed, Fri 07:00');
  await expect(rows.nth(1)).toContainText('every Sun, Sat 08:00');
  await expect(rows.nth(1)).toContainText(LONG.slice(0, 64) + '...');
  await expect(rows.nth(1)).not.toContainText('accounting@example.test');
  await rows.nth(1).getByText('Show All').click();
  await expect(rows.nth(1)).toContainText(LONG);
  await page.evaluate(() => loadLoops()); await page.waitForTimeout(400);
  await expect(rows.nth(1)).toContainText(LONG);   // the list is drawn again: what was opened stays open
});

test('a tap on a skill in the list brings its editor into view', async ({ page }) => {
  await page.setViewportSize({ width: 360, height: 640 }); await start(page); await show(page, 'assistant-skills', false);
  await page.locator('#skList a[data-skid]').first().click();
  await expect(page.locator('#skId')).toBeInViewport();
  await expect.poll(() => page.evaluate(() => { const e = document.querySelector('#skMd'); return e.getBoundingClientRect().top < document.querySelector('.side').getBoundingClientRect().top - 40; })).toBe(true);
});

test("a person's own message keeps its lines", async ({ page }) => {
  await start(page); await show(page, 'chat');
  const h = await page.evaluate(() => { const b = _chatBubble('u', 'Please buy:\n- milk\n- bread\n- two lemons'), one = _chatBubble('u', 'milk'); return [b._tx.getBoundingClientRect().height, one._tx.getBoundingClientRect().height]; });
  expect(Math.round(h[0] / h[1])).toBe(4);
});

test('a long name is whole in a dialog, and a long network name keeps clear of its signal', async ({ page }) => {
  await page.setViewportSize({ width: 360, height: 640 }); await start(page);
  await page.evaluate(() => { uiConfirm('Delete haushalt/Nebenkostenabrechnung_Wohnungsbaugenossenschaft_2026_endgueltige_Fassung_v12.pdf?', { danger: true }); });
  expect(await page.locator('#modalOv .modal').evaluate((e) => e.scrollWidth - e.clientWidth)).toBeLessThanOrEqual(0);
  await page.locator('#modalCancel').click();
  await show(page, 'device');
  const gap = await page.evaluate(() => { const n = document.createElement('div'); n.className = 'net'; n.innerHTML = '<span>VodafoneMobileWiFi_A1B2C3D4E5F6_Upstairs</span><span class=bars>-42 dBm</span>';
    document.querySelector('#nets').appendChild(n); const g = document.createRange(); g.selectNodeContents(n.children[0]); const r = g.getBoundingClientRect().right; g.selectNodeContents(n.children[1]); const b = g.getBoundingClientRect(); return [b.left - r, b.height]; });
  expect(gap[0]).toBeGreaterThanOrEqual(9.5); expect(gap[1]).toBeLessThan(26);
});

const SETUP = { ...STATES.cumulo.api['/api/state'], needsOnboarding: true, provVerified: true, sta: true, staIp: '192.0.2.10' };
test('the example of a timezone rule can be read whole', async ({ page }) => {
  await page.setViewportSize({ width: 360, height: 640 }); await seedToken(page); await useState(page, 'cumulo');
  await page.route('**/api/state', (r) => r.fulfill({ json: SETUP }));
  await page.goto('/?onboard=timezone');
  await expect(page.locator('#onb_tzother')).toBeVisible();
  const over = await page.locator('#onb_tzother').evaluate((e) => { const c = document.createElement('canvas').getContext('2d'), s = getComputedStyle(e); c.font = `${s.fontSize} ${s.fontFamily}`;
    return Math.round(c.measureText(e.placeholder).width - (e.clientWidth - parseFloat(s.paddingLeft) - parseFloat(s.paddingRight))); });
  expect(over).toBeLessThanOrEqual(0);
});

test('the setup opens each step at its top', async ({ page }) => {
  await page.setViewportSize({ width: 844, height: 390 }); await seedToken(page); await useState(page, 'cumulo');
  await page.route('**/api/state', (r) => r.fulfill({ json: SETUP }));
  const title = page.locator('#onbTitle'), seen = [];
  for (const from of ['', '?onboard=provider']) {       // the Wi-Fi step waits for the home network here: the rest starts behind it
    await page.goto('/' + from);
    await expect(page.locator('#onbov')).toBeVisible();
    for (let was = ''; was !== (was = await title.innerText()) && was !== 'Connect to Wi-Fi' && !(await page.locator('#onbNext', { hasText: 'Finish' }).count());) {
      seen.push(was);
      await page.evaluate(() => { const o = document.querySelector('#onbov'); o.scrollTop = o.scrollHeight; });
      await page.locator((await page.locator('#onbSkip').isVisible()) ? '#onbSkip' : '#onbNext').click();
      await expect(title).not.toHaveText(was);
      expect(await title.evaluate((e) => e.getBoundingClientRect().top), await title.innerText()).toBeGreaterThanOrEqual(0);
    }
  }
  expect(seen.length).toBeGreaterThan(6);
});

test('the sign-in page: the code field does not make a phone zoom, and the line for a new device can be read', async ({ page }) => {
  await page.goto('/');
  await page.locator('#authshow').click();
  expect(await page.locator('#authtok').evaluate((e) => parseFloat(getComputedStyle(e).fontSize))).toBeGreaterThanOrEqual(16);
  const c = await page.locator('#authgate p', { hasText: 'New device?' }).evaluate((e) => {
    const lum = (s) => { const [r, g, b] = s.match(/\d+/g).map((v) => { v /= 255; return v <= 0.03928 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4; }); return 0.2126 * r + 0.7152 * g + 0.0722 * b; };
    const a = lum(getComputedStyle(e).color), b = lum(getComputedStyle(document.querySelector('#authgate')).backgroundColor); return (a + 0.05) / (b + 0.05); });
  expect(c).toBeGreaterThanOrEqual(4.5);
});

test('the card after an old sign-in link uses the width of the phone', async ({ page }) => {
  await page.setViewportSize({ width: 360, height: 640 }); await start(page);
  await page.evaluate(() => renderMigrationHint());
  const c = await page.locator('#migHint').boundingBox(), b = page.locator('#migHint button');
  expect(c.x).toBeGreaterThanOrEqual(0); expect(c.width).toBeGreaterThan(320); expect(c.x + c.width).toBeLessThanOrEqual(360);
  expect(await b.evaluate((e) => e.scrollWidth - e.clientWidth)).toBeLessThanOrEqual(0);
});
