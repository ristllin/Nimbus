// Lane E2-UI1 rework (review of f0d78cabb, group A): a mark never outlives the save that
// explains it, and no control shows a value the device does not have. One spec per class,
// on the harness clock:
//  1. a control that applies on change, whose write fails, goes back to the device value
//     on the next refresh and the failure is said (Open access first); its handler is
//     attached even when it is changed before the first refresh answers;
//  2. a Save that succeeds shows what the device stored (a value it clamped), whichever
//     function posted it (the battery pack posts its own form);
//  3. a Save that fails keeps the edit and says so; a "Saved." line goes the moment the
//     control is changed again;
//  4. a Save posts only its own subtab's fields (Models never posts an unsaved Tool use edit);
//  5. a refresh that left before a save and answers after it does not undo the save.
import { test, expect } from '@playwright/test';
import { seedToken, openApp } from './_helpers.mjs';
import { ORCH, STATE } from '../fixtures.mjs';

const SHOT_DIR = process.env.SHOT_DIR || 'screenshots';
const json = (body) => ({ status: 200, contentType: 'application/json', body: JSON.stringify(body) });
const tick = (page, ms = 8_000) => page.clock.runFor(ms);

async function orchDevice(page, over = {}) {
  const dev = { ...ORCH, fetchPol: 1, modInbound: 0, modOutbound: 0, modInjection: 0, loopRounds: 8, loopDeadline: 600, compactKB: 64, ...over };
  const st = { posts: [], hold: false, held: [] };
  await page.route('**/api/orch', (r) => {
    if (r.request().method() === 'POST') {
      const body = Object.fromEntries(new URLSearchParams(r.request().postData() || ''));
      st.posts.push(body);
      for (const [k, v] of Object.entries(body)) dev[k] = /^\d+$/.test(v) ? +v : v;
      return r.fulfill(json({ ok: true }));
    }
    if (st.hold) { st.held.push({ r, snap: JSON.stringify(dev) }); return undefined; }
    return r.fulfill(json(dev));
  });
  return { dev, st };
}

test('1. Open access: a failed write puts the box back to the device value and says so', async ({ page }, ti) => {
  await page.clock.install();
  let pub = true;
  await page.route('**/api/telegram', (r) => r.fulfill(json({ enabled: true, public: pub, allow: [], pending: [] })));
  await page.route('**/api/telegram/public', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"busy"}' }));
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=connectors]').click();
  const box = page.locator('#tgPublic');
  await box.evaluate((el) => { const d = el.closest('details'); if (d) d.open = true; });
  await tick(page);
  await expect(box).toBeChecked();
  await box.uncheck();
  await expect(page.locator('#toast')).toBeVisible();
  await expect(box).toBeChecked();   // re-read at once: the device still has open access on
  await page.locator('#tgPublic').evaluate((el) => el.closest('label').scrollIntoView({ block: 'center' }));
  await page.waitForTimeout(600);   // the toast has finished rising
  await page.screenshot({ path: `${SHOT_DIR}/ui1-apply-failed-${ti.project.name}.png` });
  await tick(page);
  await expect(box).toBeChecked();
});

test('1b. Open access changed before the first refresh answers is still posted', async ({ page }) => {
  await page.clock.install();
  let release;
  const first = new Promise((res) => { release = res; });
  let n = 0;
  const posts = [];
  await page.route('**/api/telegram', async (r) => { if (n++ === 0) await first; return r.fulfill(json({ enabled: true, public: posts.length > 0, allow: [], pending: [] })); });
  await page.route('**/api/telegram/public', (r) => { posts.push(r.request().postData() || ''); return r.fulfill(json({ ok: true })); });
  await seedToken(page);
  await page.goto('/');
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=connectors]').click();
  await page.locator('#tgPublic').evaluate((el) => { const d = el.closest('details'); if (d) d.open = true; });
  await page.locator('#tgPublic').check();
  await page.locator('#modalOk').click();
  await expect.poll(() => posts.some((p) => p.includes('on=1'))).toBe(true);
  release();
  await tick(page);
  await expect(page.locator('#tgPublic')).toBeChecked();
});

test('2. a Save that succeeds shows the value the device stored (battery pack, clamped)', async ({ page }) => {
  await page.clock.install();
  const batt = { ...STATE.batt, sleepMv: 6000, wakeMv: 6500, sleepOvr: false, brightOvr: false, capMah: 3500, chem: 'liion', cells: 1, curve: '', rtop: 220000, rbot: 100000 };
  await page.route('**/api/state', (r) => r.fulfill(json({ ...STATE, batt })));
  await page.route('**/api/config', (r) => r.fulfill(json({ ok: true, warn: 'Kept 1S (board limit)' })));
  await seedToken(page);
  await openApp(page);
  await page.locator('nav.tabs .tab[data-p=device]').click();
  await page.locator('#battsec > summary').click();
  await tick(page, 4_000);
  await expect(page.locator('#battCells')).toHaveValue('1');
  await page.locator('#battCells').selectOption('2');
  await tick(page, 4_000);
  await expect(page.locator('#battCells')).toHaveValue('2');   // kept while unsaved
  await page.locator('#protSave').click();
  await tick(page, 4_000);
  await expect(page.locator('#battCells')).toHaveValue('1');   // what the device stored
});

test('3. a failed Save keeps the edit and says so; "Saved." goes when the control changes again', async ({ page }) => {
  await page.clock.install();
  const { st } = await orchDevice(page);
  await page.route('**/api/orch', (r) => (r.request().method() === 'POST' && st.fail
    ? r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"busy"}' }) : r.fallback()));
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=safety]').click();
  await page.locator('#modOutbound').check();
  await page.locator('#modSave').click();
  await expect(page.locator('#modmsg')).toHaveText('Saved.');
  await page.locator('#modInjection').check();
  await expect(page.locator('#modmsg')).toHaveText('');
  st.fail = true;
  await page.locator('#modSave').click();
  await expect(page.locator('#modmsg')).toHaveText("Couldn't save. Your changes are kept; try again.");
  await tick(page, 16_000);
  await expect(page.locator('#modInjection')).toBeChecked();
});

test('4. the Models Save posts only Models fields, never an unsaved Tool use edit', async ({ page }) => {
  await page.clock.install();
  const { st } = await orchDevice(page);
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=tools]').click();
  await page.locator('#subpane-tools details.setgroup', { hasText: 'Tool use' }).locator('summary').click();
  await page.locator('#loopRounds').fill('2');
  await page.locator('.subtab[data-sp=llm]').click();
  await page.locator('#orchsave').evaluate((el) => { let d = el.closest('details'); while (d) { d.open = true; d = d.parentElement.closest('details'); } });
  await page.locator('#orchsave').click();
  await expect.poll(() => st.posts.length).toBe(1);
  expect(st.posts[0]).not.toHaveProperty('loopRounds');
  expect(st.posts[0]).not.toHaveProperty('tlsVerify');
  await page.locator('.subtab[data-sp=tools]').click();
  await expect(page.locator('#loopRounds')).toHaveValue('2');   // still waiting for its own Save
});

test('5. a refresh that left before a Save and answers after it does not undo the Save', async ({ page }) => {
  await page.clock.install();
  const { st } = await orchDevice(page);
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=safety]').click();
  await page.locator('#modInbound').check();
  st.hold = true;
  await tick(page, 6_000);                     // a refresh leaves and is held, carrying modInbound 0
  await expect.poll(() => st.held.length).toBeGreaterThan(0);
  const stale = st.held.length;               // refreshes after the Save stay held too
  await page.locator('#modSave').click();
  await expect(page.locator('#modmsg')).toHaveText('Saved.');
  for (const h of st.held.slice(0, stale)) await h.r.fulfill({ status: 200, contentType: 'application/json', body: h.snap });
  await page.waitForTimeout(500);
  await expect(page.locator('#modInbound')).toBeChecked();
  st.hold = false;
  for (const h of st.held.slice(stale)) await h.r.fulfill({ status: 200, contentType: 'application/json', body: h.snap });
  await tick(page);
  await expect(page.locator('#modInbound')).toBeChecked();
});

// ---- Second read of 4a2f05b7c (ui2-1, ui2-3, ui2-5, ui2-6, ui2-7, the counted-write bound) ----
const openSub = async (page, sp) => { await page.locator('.tab[data-p=assistant]').click(); await page.locator(`.subtab[data-sp=${sp}]`).click(); };
const openAll = (loc) => loc.evaluate((el) => { let d = el.closest('details'); while (d) { d.open = true; d = d.parentElement.closest('details'); } });

test('6. ui2-1: under the cloud base path /d/<id>/ a late refresh still cannot undo a Save', async ({ page, baseURL }) => {
  await page.clock.install();
  const { st } = await orchDevice(page);
  await page.route(/\/d\/x\/(.*)$/, (r) => {
    const rest = new URL(r.request().url()).pathname.replace(/^\/d\/x\//, '');
    return r.continue({ url: `${baseURL}/${rest}` });
  });
  await page.route('**/d/x/api/orch', (r) => r.fallback({ url: `${baseURL}/api/orch` }));
  await seedToken(page);
  await page.goto('/d/x/');
  await expect(page.locator('nav.tabs')).toBeVisible();
  await openSub(page, 'safety');
  await page.locator('#modInbound').check();
  st.hold = true;
  await tick(page, 6_000);
  await expect.poll(() => st.held.length).toBeGreaterThan(0);
  const stale = st.held.length;
  await page.locator('#modSave').click();
  await expect(page.locator('#modmsg')).toHaveText('Saved.');
  for (const h of st.held.slice(0, stale)) await h.r.fulfill({ status: 200, contentType: 'application/json', body: h.snap });
  await page.waitForTimeout(500);
  await expect(page.locator('#modInbound')).toBeChecked();
  st.hold = false;
  for (const h of st.held.slice(stale)) await h.r.fulfill({ status: 200, contentType: 'application/json', body: h.snap });
});

test('7. ui2-7: the key-verify poll obeys the same ordering', async ({ page }) => {
  await page.clock.install();
  const { st, dev } = await orchDevice(page);
  await seedToken(page);
  await openApp(page);
  await openSub(page, 'llm');
  await openAll(page.locator('#vfy_anthropic'));
  await page.locator('#vfy_anthropic').click();          // starts the 2 s verify poll
  await openSub(page, 'safety');
  await page.locator('#modInbound').check();
  st.hold = true;
  dev.providers = { ...dev.providers, anthropic: { ...dev.providers.anthropic, vts: 1999999999 } };   // its verdict lands
  await tick(page, 2_500);                              // a verify poll leaves and is held
  await expect.poll(() => st.held.length).toBeGreaterThan(0);
  const stale = st.held.length;
  await page.locator('#modSave').click();
  await expect(page.locator('#modmsg')).toHaveText('Saved.');
  for (const h of st.held.slice(0, stale)) await h.r.fulfill({ status: 200, contentType: 'application/json', body: h.snap });
  await page.waitForTimeout(500);
  await expect(page.locator('#modInbound')).toBeChecked();
  st.hold = false;
  for (const h of st.held.slice(stale)) await h.r.fulfill({ status: 200, contentType: 'application/json', body: h.snap });
});

test('8. ui2-5: a slider that keeps focus after a failed write is still put back', async ({ page }) => {
  await page.clock.install();
  await orchDevice(page, { sfxVol: 60 });
  await page.route('**/api/orch', (r) => (r.request().method() === 'POST'
    ? r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"busy"}' }) : r.fallback()));
  await seedToken(page);
  await openApp(page);
  await page.locator('nav.tabs .tab[data-p=device]').click();
  await openAll(page.locator('#sfxVol'));
  await tick(page, 6_000);
  await expect(page.locator('#sfxVol')).toHaveValue('60');
  await page.locator('#sfxVol').fill('0');
  await expect(page.locator('#sfxVol')).toBeFocused();
  await tick(page, 6_000);
  await expect(page.locator('#sfxVol')).toHaveValue('60');
});

test('9. ui2-3: an edit made while a Save is in flight keeps its mark', async ({ page }) => {
  await page.clock.install();
  const { st } = await orchDevice(page);
  let release;
  const gate = new Promise((res) => { release = res; });
  await page.route('**/api/orch', async (r) => { if (r.request().method() === 'POST') await gate; return r.fallback(); });
  await seedToken(page);
  await openApp(page);
  await openSub(page, 'tools');
  await page.locator('#subpane-tools details.setgroup', { hasText: 'Tool use' }).locator('summary').click();
  await page.locator('#loopRounds').fill('4');
  await page.locator('#toolusesave').click();
  await page.locator('#compactKB').fill('300');
  await page.locator('#loopRounds').focus();
  release();
  await expect(page.locator('#toolusemsg')).toContainText('saved');
  await tick(page, 6_000);
  await expect(page.locator('#compactKB')).toHaveValue('300');   // typed during the save, still waiting for its own
  expect(st.posts[0].compactKB).toBe('64');
});

test('10. ui2-6: the directive Save reports on its own line', async ({ page }) => {
  await page.clock.install();
  const { st } = await orchDevice(page);
  await page.route('**/api/orch', (r) => (r.request().method() === 'POST' && st.fail
    ? r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"busy"}' }) : r.fallback()));
  await seedToken(page);
  await openApp(page);
  await page.locator('nav.tabs .tab[data-p=memory]').click();
  await openAll(page.locator('#directive'));
  await page.locator('#directive').fill('Answer in one line.');
  st.fail = true;
  await page.locator('#savedir').click();
  await expect(page.locator('#dirmsg')).toContainText('Save failed');
  st.fail = false;
  await page.locator('#savedir').click();
  await expect(page.locator('#dirmsg')).toContainText('Directive saved');
});

test('11. a counted write that never answers stops holding refreshes after its bound', async ({ page }) => {
  await page.clock.install();
  const { dev } = await orchDevice(page);
  await page.route('**/api/orch', (r) => (r.request().method() === 'POST' ? undefined : r.fallback()));
  await seedToken(page);
  await openApp(page);
  await openSub(page, 'safety');
  await page.locator('#modInbound').check();
  await page.locator('#modSave').click();                // never answered
  dev.modOutbound = 1;
  await tick(page, 30_000);
  await expect(page.locator('#modOutbound')).toBeChecked();
});

// ---- Third read of fc4bb0bdd (ui3-5): the cut-off ----
test('12. a settings write with no answer in 25 s says so without calling it a failure', async ({ page }) => {
  await page.clock.install();
  await orchDevice(page);
  await page.route('**/api/orch', (r) => (r.request().method() === 'POST' ? undefined : r.fallback()));
  await seedToken(page);
  await openApp(page);
  await openSub(page, 'safety');
  await page.locator('#modInbound').check();
  await page.locator('#modSave').click();
  await tick(page, 26_000);
  await expect(page.locator('#modmsg')).toHaveText('No answer in time. Reload to see what was stored.');
  await expect(page.locator('#modInbound')).toBeChecked();
});

test('13. the embedding save waits 120 s before it is cut off, and then never says failed', async ({ page }) => {
  test.setTimeout(120_000);   // two minutes of page clock run through every poll
  await page.clock.install();
  await page.route('**/api/mem/embedverify', (r) => r.fulfill(json({ ok: true, dims: 1024 })));
  await page.route('**/api/mem/embedcfg', () => undefined);             // never answers
  await seedToken(page);
  await openApp(page);
  await page.locator('nav.tabs .tab[data-p=memory]').click();
  await openAll(page.locator('#embsave'));
  await page.locator('#embsave').click();
  await expect(page.locator('#embmsg')).toContainText('Verified');
  await tick(page, 30_000);
  await expect(page.locator('#embmsg')).not.toContainText('No answer in time');
  await expect(page.locator('#embmsg')).not.toContainText('failed');
  await tick(page, 91_000);
  await expect(page.locator('#embmsg')).toHaveText('No answer in time. Reload to see what was stored.');
});
