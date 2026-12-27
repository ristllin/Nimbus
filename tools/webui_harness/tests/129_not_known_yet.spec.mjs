// Lane E2-PAGE1 (the owner, 24 Dec 2026: "the UI showed off, then after a refresh on"): until the device has answered, the
// page claims nothing. A control that shows a value of the device is off, its field or list is empty, its box is not
// there. Every control of every screen is asked; the ones a person fills in for something new are named here.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { STATES, VIEWS, useState, show } from './_states.mjs';

test.beforeEach(() => test.setTimeout(120_000));
test.afterEach(async ({ page }) => { await page.unrouteAll({ behavior: 'ignoreErrors' }); });
const SCREENS = VIEWS.filter(([v]) => v !== 'search');
// Nothing the device knows: what to write, find, add, send or play next, and the form of a new routine or budget.
const OWN = /^(chatInput|chatFile|prefsnew|memq|foldChat|filesProj|upProj|upFile|tgArcChat|tgArcDay|sfxSlug|ssid|pass|factoryEraseSd|tavKey|custKey|connBlob|tgToken|tgAddId|tgAddName|skId|skMd|lp\w+|price_prov|bud_\w+)$/;
const controls = () => [...document.querySelectorAll('.pane :is(input,select,textarea)')].filter((e) => e.offsetParent).map((e) => {
  const box = /^(checkbox|radio)$/.test(e.type), c = getComputedStyle(e);
  return { id: e.id || e.className || e.name, off: e.disabled, hidden: c.visibility === 'hidden', says: box || e.type === 'range' ? (c.visibility === 'hidden' ? '' : 'a box or a place') : e.value, wait: e.classList.contains('wait') };
});
const held = (page, path) => page.route(path, (r) => (r.request().method() === 'GET' ? undefined : r.fallback()));
const start = async (page, state) => { await useState(page, state); await seedToken(page); };

for (const [when, answer] of [['before any answer', null], ['when every answer is an error', { status: 500, json: { error: 'internal' } }]]) test(`${when} no control claims a state, and none that would can be changed`, async ({ page }) => {
  await start(page, 'own');
  if (answer) await page.route('**/api/**', (r) => (r.request().method() === 'GET' ? r.fulfill(answer) : r.fallback()));
  else await held(page, '**/api/**');
  await openApp(page);
  const bad = [];
  let asked = 0;
  for (const [view] of SCREENS) {
    await show(page, view);
    for (const c of await page.evaluate(controls)) {
      if (OWN.test(c.id)) continue;
      asked++;
      if (!c.off || c.says) bad.push(`${view} ${c.id}: ${c.off ? '' : 'can be changed, '}says "${c.says}"`);
    }
  }
  expect(bad).toEqual([]);
  expect(asked).toBeGreaterThan(35);
});

for (const state of Object.keys(STATES)) {
  test(`${state}: once the device has answered nothing is left closed`, async ({ page }) => {
    await start(page, state);
    await openApp(page);
    const left = [];
    for (const [view] of SCREENS) if (await show(page, view)) left.push(...(await page.evaluate(controls)).filter((c) => c.wait).map((c) => view + ' ' + c.id));
    expect(left).toEqual([]);
  });
}

const AB = ['searchOn', 'searchBy', 'imageOn', 'imageBy', 'voiceInOn', 'sttProv', 'ttsOn', 'ttsProv'];
const closed = async (page) => {
  for (const id of AB) await expect(page.locator('#' + id), id).toBeDisabled();
  for (const id of AB.filter((i) => /On$/.test(i))) { await expect(page.locator('#' + id), id).toBeHidden(); await expect(page.locator(`label:has(> #${id})`), 'the word On: ' + id).toBeHidden(); }
  for (const id of AB.filter((i) => !/On$/.test(i))) await expect(page.locator('#' + id), id).toHaveValue('');
};

test('Abilities: held back, then answered: the cards keep their place and say what is', async ({ page }) => {
  await start(page, 'own');
  let go; const wait = new Promise((ok) => { go = ok; });
  await page.route('**/api/abilities', async (r) => { await wait; await r.fallback(); });
  await openApp(page);
  await show(page, 'assistant-tools', false);
  await closed(page);
  await page.waitForTimeout(5500);                    // the settings are read again meanwhile, and open nothing
  await closed(page);
  const at = async () => (await page.locator('#subpane-tools h2').first().boundingBox()).height, before = await at();
  go();
  for (const id of AB) { await expect(page.locator('#' + id), id).toBeVisible(); await expect(page.locator('#' + id), id).toBeEnabled(); }
  await expect(page.locator('#searchOn')).toBeChecked();
  await expect(page.locator('#searchBy')).toHaveValue('anthropic');
  await expect(page.locator('#ttsProv')).toHaveValue('mistral');
  expect(await at(), 'nothing jumps').toBe(before);
});

test('Abilities: an error says so and leaves the controls closed', async ({ page }) => {
  await start(page, 'own');
  await page.route('**/api/abilities', (r) => r.fulfill({ status: 500, json: {} }));
  await openApp(page);
  await show(page, 'assistant-tools', false);
  await expect(page.locator('#abmsg')).toHaveText('Couldn\'t load what the assistant can do. Trying again.');
  await page.waitForTimeout(5500);
  await closed(page);
  await page.unroute('**/api/abilities');
  await page.locator('.tab[data-p=home]').click();
  await show(page, 'assistant-tools', false);
  await expect(page.locator('#searchOn')).toBeEnabled();
  await expect(page.locator('#abmsg')).toBeEmpty();
});

test('Abilities: a version without the route has its voice settings as before', async ({ page }) => {
  await start(page, 'own');
  await page.route('**/api/abilities', (r) => r.fulfill({ status: 404, body: '{"error":"not found"}' }));
  await openApp(page);
  await show(page, 'assistant-tools', false);
  for (const [id, v] of [['sttProv', 'mistral'], ['ttsProv', 'mistral']]) { await expect(page.locator('#' + id)).toBeEnabled(); await expect(page.locator('#' + id)).toHaveValue(v); }
  await expect(page.locator('#ttsOn')).toBeVisible();
  await expect(page.locator('#ttsOn')).toBeChecked();
  for (const id of ['searchOn', 'imageOn', 'voiceInOn']) await expect(page.locator('#' + id), id).toBeHidden();
});

test('right after a start the device does not know its spending limits: the page does not say they are on', async ({ page }) => {
  await start(page, 'own');
  const orch = structuredClone(STATES.own.api['/api/orch']);
  orch.usage.ceiling.loaded = false;
  await page.route('**/api/orch', (r) => (r.request().method() === 'GET' ? r.fulfill({ json: orch }) : r.fallback()));
  await openApp(page);
  await show(page, 'assistant-usage');
  await expect(page.locator('#ceil_on')).toBeHidden();
  for (const id of ['ceil_usd', 'ceilsave', 'daily_usd', 'dailysave']) await expect(page.locator('#' + id), id).toBeDisabled();
  orch.usage.ceiling.loaded = true;
  await expect(page.locator('#ceil_on')).toBeVisible({ timeout: 12_000 });
  await expect(page.locator('#ceil_on')).toBeChecked();
  await expect(page.locator('#ceil_usd')).toHaveValue('20');
});

test('the memory settings come when the device can read them again', async ({ page }) => {
  await start(page, 'own');
  let fail = true;
  await page.route('**/api/mem/config', (r) => (fail && r.request().method() === 'GET' ? r.fulfill({ status: 503, body: '{"error":"busy"}' }) : r.fallback()));
  await openApp(page);
  await show(page, 'memory');
  await expect(page.locator('#cfg_rc')).toBeDisabled();
  await expect(page.locator('#cfgsave')).toBeDisabled();
  fail = false;
  await expect(page.locator('#cfg_rc')).toHaveValue('8', { timeout: 12_000 });
  await expect(page.locator('#cfgsave')).toBeEnabled();
});

// The device was busy, restarted or answered with an error when the sub-tab opened: nobody has to load the page again.
const AWAY = { 'an error': { status: 500, json: { error: 'internal' } }, 'a busy card': { status: 503, headers: { 'Retry-After': '2' }, json: { error: 'busy' } }, 'no connection': null };
for (const [what, answer] of Object.entries(AWAY)) test(`after ${what} each sub-tab asks again by itself`, async ({ page }) => {
  await start(page, 'own');
  let away = true;
  await page.route('**/api/**', (r) => (!away || r.request().method() !== 'GET' ? r.fallback() : answer ? r.fulfill(answer) : r.abort()));
  await openApp(page);
  const left = [];                                    // the model lists say how: "Open Models again to retry."
  for (const [view] of SCREENS) {
    away = true;
    await show(page, view);
    await page.waitForTimeout(300);
    away = false;
    const closed = async () => [...(await page.evaluate(controls)).filter((c) => c.wait).map((c) => c.id),
      ...(await page.evaluate(() => [...document.querySelectorAll('.pane *')].filter((e) => !e.children.length && e.offsetParent && e.id !== 'mdlFail' && /Couldn't load|Could not load|unavailable|Reload the page|[Tt]ry(ing)? again/.test(e.textContent)).map((e) => e.textContent)))];
    for (let i = 0; i < 24 && (await closed()).length; i++) await page.waitForTimeout(500);
    left.push(...(await closed()).map((c) => `${view}: ${c}`));
  }
  expect(left).toEqual([]);
});
