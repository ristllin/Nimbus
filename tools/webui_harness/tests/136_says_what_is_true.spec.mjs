// Lane E2-PAGE2: the page says what is true. Fresh readers were told that a button erases the assistant's memory (it
// erased nothing), that a conversation is forgotten (it is kept), that replies go to Telegram (they do not), that OpenAI
// searches the web (Cumulo Nimbus did), that Home says why (it said nothing); and buttons on Home opened other places.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { STATES, useState, show, openAll, withKeys } from './_states.mjs';

test.beforeEach(async ({ page }) => { await page.addInitScript(() => { try { localStorage.clear(); } catch (e) { /* a frame without storage */ } }); });
const start = async (page, state = 'own', routes = {}) => {
  const sent = [];
  await seedToken(page); await useState(page, state);
  await page.route('**/api/**', (r) => {
    const q = r.request(), path = new URL(q.url()).pathname;
    if (q.method() !== 'GET') sent.push(`${path} ${q.postData() || ''}`.trim());
    const a = routes[`${q.method()} ${path}`]; if (a) return r.fulfill(typeof a === 'function' ? a(q) : { json: a });
    return q.method() === 'GET' ? r.fallback() : r.fulfill({ json: { ok: true } });
  });
  await openApp(page);
  return sent;
};
const orchOf = (state, over) => ({ ...STATES[state].api['/api/orch'], ...over });
const dialog = (page) => page.locator('#modalOv.show #modalBody');

for (const state of ['own', 'hosted']) {
  test(`${state}: no button promises to erase the assistant's memory; the way to delete a memory is named and works`, async ({ page }) => {
    await start(page, state); await show(page, 'memory');
    await expect(page.locator('#clearmem')).toBeHidden();
    await expect(page.locator('#memview')).toBeHidden();
    await expect(page.locator('#memAt')).toHaveText('To delete what the assistant remembers, open Long-term memory below.');
    const fold = page.locator('details.setgroup', { has: page.locator('#memstat') });
    await fold.evaluate((d) => { d.open = false; });
    await page.locator('#memAt a').click();
    await expect(fold).toHaveAttribute('open', '');
    await expect(page.locator('#memlist')).toBeInViewport();
  });

  test(`${state}: a new conversation says that the earlier one is kept, and what really deletes it`, async ({ page }) => {
    const sent = await start(page, state); await show(page, 'memory');
    const b = page.locator('#clearconv');
    await expect(b).toHaveText('New Conversation');
    await expect(page.locator('#pane-mem')).not.toContainText(/Forget the current|Clear conversation/);
    await b.click();
    await expect(dialog(page)).toContainText('The assistant can still look the earlier one up.');
    if (state === 'own') await expect(dialog(page)).toContainText('To delete the earlier one for good, use ' + (test.info().project.name === 'phone' ? 'Settings > Power and erase' : 'Device > Danger zone') + ' > Erase Storage. That also erases every memory and every saved file.');
    else { await expect(dialog(page)).not.toContainText('Danger zone'); await expect(dialog(page)).toContainText('If your own Telegram chat is an Admin here, it starts a new conversation too.'); }
    expect(sent).toEqual([]);
    await page.locator('#modalOk').click();
    await expect.poll(() => sent.length).toBe(1);
    expect(sent[0]).toContain('clearConv');
    await expect(page.locator('#toast')).toHaveText('New conversation started');
  });

  test(`${state}: Chat does not promise replies on Telegram`, async ({ page }) => {
    await start(page, state); await show(page, 'chat');
    await expect(page.locator('#chatMsg')).toHaveText('Replies appear here.');
    await expect(page.locator('#pane-chat')).not.toContainText('Telegram, if connected');
  });

  test(`${state}: Home has a way to the guides, and no link leads to the old address`, async ({ page }) => {
    await page.addInitScript(() => { window.open = (u) => { window.__opened = u; return null; }; });
    await start(page, state);
    await page.getByRole('button', { name: 'Help', exact: true }).click();
    expect(await page.evaluate(() => window.__opened)).toBe('https://docs.cumulo-nimbus.ai/');
    for (const v of ['device', 'assistant-connectors']) await show(page, v);
    const old = await page.evaluate(() => [...document.querySelectorAll('a[href]')].map((a) => a.href).filter((h) => /ristllin\.github\.io|docs\.cumulo-nimbus\.ai\/docs\//.test(h)));
    expect(old).toEqual([]);
  });
}

// ---- Buttons on Home open what they name.
const OPENS = [['Add a file', '#pane-mem', 'Files'], ['Check for updates', '#pane-set', 'Software update'], ['Pair with the cloud', '#pane-set', 'Cloud access']];
for (const [name, pane, fold] of OPENS) {
  test(`Home: "${name}" opens the fold it names`, async ({ page }) => {
    const sent = await start(page, 'cumulo');
    await page.evaluate(() => { document.querySelector('#whatNext').style.display = ''; });
    await page.waitForFunction(() => !document.querySelector('#fwCheck').disabled);
    await page.locator('#pane-dash').getByRole('button', { name, exact: true }).click();
    await expect(page.locator(pane)).toBeVisible();
    const d = page.locator(`${pane} details.setgroup`, { has: page.locator(`summary:text("${fold}")`) }).first();
    await expect(d).toHaveAttribute('open', '');
    await expect(d.locator('summary').first()).toBeInViewport();
    if (name === 'Check for updates') await expect.poll(() => sent.join()).toContain('/api/ota');
  });
}
for (const name of ['Choose the AI', 'Add more providers or tools']) test(`Home: "${name}" opens Models`, async ({ page }) => {
  await start(page, 'nokey');
  await page.evaluate(() => { document.querySelector('#whatNext').style.display = ''; });
  await page.locator('#pane-dash').getByRole('button', { name, exact: true }).click();
  await expect(page.locator('#subpane-llm')).toBeVisible();
  await expect(page.locator('.subtab.on')).toHaveText('AI');
});

// ---- Hosted: a key is checked like on a device, with one verdict in words.
const VERDICTS = [
  [{ verify: 0, vfyReason: '' }, 'key rejected'],
  [{ verify: -1, vfyReason: 'nocredits' }, 'Needs credits or subscription'],
  [{ verify: -1, vfyReason: 'connectfail' }, "Couldn't reach the provider"],
  [{ verify: 1, vfyReason: '' }, ''],
];
for (const [is, words] of VERDICTS) test(`hosted: a saved key gets one verdict (${is.vfyReason || is.verify})`, async ({ page }) => {
  let p = { ...STATES.hosted.api['/api/orch'].providers.cumulo, vts: 5 };
  const sent = await start(page, 'hosted', { 'GET /api/orch': () => ({ json: orchOf('hosted', { providers: { ...STATES.hosted.api['/api/orch'].providers, cumulo: p } }) }),
    'POST /api/verify': () => { p = { ...p, ...is, vts: 99 }; return { json: { ok: true } }; } });
  await show(page, 'assistant-llm');
  const row = page.locator('#prov_cumulo'), b = page.locator('#vfy_cumulo');
  await expect(b).toHaveText('Verify');   // a key is there: it can be checked again without typing it
  await page.locator('#key_cumulo').fill('cumulo_sk_example_only');
  await b.click();
  await expect.poll(() => sent.filter((s) => s.startsWith('/api/verify')).length).toBe(1);
  await expect(b).toBeEnabled({ timeout: 8000 });
  await expect(row).not.toContainText('Key saved and applied');
  await expect(row).not.toContainText('Wi-Fi');
  if (words) await expect(row).toContainText(words); else await expect(row).toContainText('verified');
  expect(await page.evaluate((v) => vfyOutcome('cumulo', v).txt, is)).not.toMatch(/Wi-Fi|device/);   // the same in a sentence, for Abilities
});
test('hosted: with no key and none typed the button says so and asks nothing', async ({ page }) => {
  const sent = await start(page, 'hosted'); await show(page, 'assistant-llm');
  await page.locator('#vfy_openai').click();
  await expect(page.locator('#prov_openai')).toContainText('Type a key first.');
  expect(sent).toEqual([]);
});

test('Capability validation, Active: what a scheduled check costs', async ({ page }) => {
  await start(page); await show(page, 'assistant-tools'); await openAll(page);
  await page.locator('#capProbe').selectOption('2');
  await page.locator('#capProbeH').fill('12'); await page.locator('#capProbeH').blur();
  await expect(page.locator('#capProbeCost')).toHaveText('Checks each key about every 12 h. At OpenAI, Anthropic and Mistral a check costs a few tokens.');
});

// ---- Abilities
test('a chosen service without a key is not named while another does the work', async ({ page }) => {
  const st = withKeys('cumulo', ['cumulo']);
  await start(page, st, { 'GET /api/abilities': { abilities: [{ id: 'search', on: true, onField: 'searchOn', byField: 'searchBy', by: 'openai', now: 'cumulo', state: 'ok', price: 'About 2 credits a search', choices: [{ id: 'cumulo', ok: true }, { id: 'openai', ok: false }] }] } });
  await show(page, 'assistant-tools');
  const s = page.locator('[data-ab=search] select');
  expect(await s.evaluate((e) => e.selectedOptions[0].text)).toBe('Automatic (now: Cumulo Nimbus)');
});
for (const [what, usage, words] of [
  ['a token or call limit of its own', { byProvider: [{ prov: 'openai', over: true, calls: 9, tokIn: 1, tokOut: 1 }] }, 'Paused: OpenAI is at the limit you set. Change it under Spending.'],
  ['no reason the page knows', { byProvider: [] }, "Paused: OpenAI can't do this right now."],
]) test(`a paused ability never sends to a place that says nothing: ${what}`, async ({ page }) => {
  const st = withKeys('openai', ['openai'], { usage: { ...STATES.own.api['/api/orch'].usage, ceiling: {}, ...usage } });
  await start(page, st, { 'GET /api/abilities': { abilities: [{ id: 'image', on: true, onField: 'imageOn', byField: 'imageBy', by: 'openai', now: 'openai', state: 'paused', price: '', choices: [{ id: 'openai', ok: true }] }] } });
  await show(page, 'assistant-tools');
  await expect(page.locator('[data-ab=image] .abst')).toHaveText(words);
  expect(await page.evaluate(() => [...document.scripts].some((s) => s.textContent.includes('Home says why')))).toBe(false);
});

// ---- First setup, Finish
for (const [what, answer, words] of [
  ['no connection', null, "Couldn't reach the device. Check that this phone is on the same Wi-Fi, then press Finish again."],
  ['a step is open', { status: 409, json: { error: 'no verified provider' } }, "Couldn't finish: complete the Wi-Fi and provider steps."],
]) test(`setup, Finish: ${what}`, async ({ page }) => {
  await seedToken(page); await useState(page, 'own');
  await page.route('**/api/state', (r) => r.fulfill({ json: { ...STATES.own.api['/api/state'], needsOnboarding: true, provVerified: true, sta: true } }));
  await page.route('**/api/onboard/complete', (r) => (answer ? r.fulfill(answer) : r.abort()));
  await page.goto('/?onboard=done');
  await expect(page.locator('#onbTitle')).toBeVisible();
  await page.locator('#onbNext').click();
  await expect(page.locator('#onbov')).toContainText(words);
  await expect(page.locator('#onbov')).not.toContainText('TypeError');
  await expect(page.locator('#onbNext')).toBeEnabled();
});
