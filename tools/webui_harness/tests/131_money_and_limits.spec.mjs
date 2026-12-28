// Money and limits (lane E2-PAGE2, the findings of the page review of 27 Dec 2026).
//   N1   A Virtual Nimbus stops at its monthly limit and says "raise it under Assistant > Usage": Usage has the limit.
//   N2   A first dollar budget of one service switches the untouched overall limit off (spend_ceiling_store.cpp
//        applyRulesLocked): the page asks first, keeps both on a yes, and says at the button what stands now.
//   A5   "Set a budget" posts all four figures of a service, so it shows all four before anything is saved.
//   A12  A limit with cents is shown and saved with its cents.
//   N11  Budgets stand before the long price table, and the words that point at one another are true.
import { readFileSync } from 'node:fs';
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { STATES, HOSTED_CEIL, useState, show } from './_states.mjs';
import { ABILITIES, CEILING } from '../fixtures.mjs';

const own = STATES.own.api['/api/orch'];
// The usage page of a state, answering GET /api/orch with what `now` says each time; every write is kept and
// answered by `write` (a status, a body, or 'lost'), and changes what the server holds as the server would.
async function usage(page, name, held, { status = 200, body = { ok: true } } = {}) {
  const posts = [];
  await useState(page, name);
  await page.route('**/api/orch', (r) => {
    if (r.request().method() === 'GET') {
      const o = STATES[name].api['/api/orch'];
      return r.fulfill({ json: { ...o, usage: { ...o.usage, byProvider: held.rows || o.usage.byProvider, ceiling: held.ceil } } });
    }
    const p = new URLSearchParams(r.request().postData() || '');
    posts.push(p);
    if (held.status) return held.status === 'lost' ? r.abort() : r.fulfill({ status: held.status, json: held.body || {} });
    const b = p.get('budget'), c = p.get('spendCeil');
    if (c === 'off') held.ceil = { ...held.ceil, limitCents: 0, active: false, ownerSet: true, frozen: false };
    else if (c) held.ceil = { ...held.ceil, limitCents: +c, active: true, ownerSet: true, frozen: held.ceil.spentCents >= +c };
    if (b) {
      const [prov, tok, call, day, cents] = b.split(':');
      const rows = held.rows || STATES[name].api['/api/orch'].usage.byProvider, at = rows.find((x) => x.prov === prov) || { prov };
      held.rows = rows.filter((x) => x.prov !== prov).concat({ ...at, tokenLimit: +tok, callLimit: +call, resetDay: +day, centsLimit: +cents });
      if (held.rows.some((x) => x.centsLimit > 0) && !held.ceil.ownerSet) held.ceil = { ...held.ceil, active: false };
    }
    return r.fulfill({ status, json: body });
  });
  await seedToken(page);
  await openApp(page);
  await show(page, 'assistant-usage', false);
  await expect(page.locator('#ceilMeter')).toContainText('this month');
  return posts;
}

test('the hosted fixture is what a hosted instance sends', () => {
  const src = readFileSync(new URL('../../../nimbusd/src/spend_ceiling_vn.h', import.meta.url), 'utf8');
  const fmt = src.slice(src.indexOf('std::string stateJson()'), src.indexOf('std::string setupText()'));
  expect(Object.keys(HOSTED_CEIL)).toEqual([...fmt.matchAll(/\\"(\w+)\\":/g)].map((m) => m[1]));
});

test('N1 a hosted instance at its limit shows the limit, the pause and the field that raises it', async ({ page }) => {
  const held = { ceil: { ...HOSTED_CEIL, spentCents: 2013, frozen: true } };
  const posts = await usage(page, 'hosted', held);
  await expect(page.locator('#ceilMeter')).toContainText('$20.13~ of $20.00 this month');
  await expect(page.locator('#ceilMeter')).toContainText('paid calls paused');
  for (const id of ['ceil_on', 'ceil_usd', 'ceilsave']) await expect(page.locator('#' + id), id).toBeVisible();
  // Nothing it does not have: provider budgets, prices, a daily warning or cap.
  for (const id of ['bud_prov', 'budsave', 'budgetRows', 'priceRows', 'daily_usd', 'f_mw', 'f_dc']) await expect(page.locator('#' + id), id).toBeHidden();
  const sub = page.locator('#subpane-usage');
  await expect(sub).not.toContainText('does not track prices or budgets');
  await expect(sub).toContainText('Prices are built-in estimates on this instance.');
  await expect(page.locator('#budgetsSec h2')).toHaveText('Monthly limit');
  await expect(page.locator('#budgetsSec .tip')).toBeHidden();
  await page.locator('#ceil_usd').fill('30');
  await page.locator('#ceilsave').click();
  await expect(page.locator('#ceilMeter')).toContainText('$20.13~ of $30.00');
  await expect(page.locator('#ceilMeter')).not.toContainText('paused');
  expect(posts.map(String)).toEqual(['spendCeil=3000']);
  await page.locator('#ceil_on').uncheck();
  await page.locator('#ceilsave').click();
  await expect(page.locator('#ceilmsg')).toHaveText('No monthly limit now. Paid calls never pause on this instance.');
  await expect(sub).not.toContainText(/provider limits/i);
});

test('N1 a paused ability never says that a person set the built-in limit', async ({ page }) => {
  for (const [name, ceil] of [['hosted', HOSTED_CEIL], ['cumulo', CEILING]]) {
    await useState(page, name);
    const o = STATES[name].api['/api/orch'], ab = ABILITIES[name];
    await page.route('**/api/orch', (r) => r.fulfill({ json: { ...o, usage: { ...o.usage, ceiling: { ...ceil, spentCents: 2013, frozen: true, stop: 'month' } } } }));
    await page.route('**/api/abilities', (r) => r.fulfill({ json: { ...ab, abilities: ab.abilities.map((a) => ({ ...a, state: 'paused' })) } }));
    await seedToken(page);
    await openApp(page);
    await show(page, 'assistant-tools', false);
    const line = page.locator('[data-ab=search] .abst');
    await expect(line, name).toContainText('the monthly limit is reached');
    await expect(line, name).not.toContainText('you set');
    await page.unrouteAll({ behavior: 'ignoreErrors' });
  }
});

const none = (rows) => rows.map((b) => ({ ...b, centsLimit: 0 }));
test('N2 the first dollar budget asks about the overall limit, and keeps both on a yes', async ({ page }) => {
  const held = { ceil: { ...CEILING }, rows: none(own.usage.byProvider) }, posts = await usage(page, 'own', held);
  const set = async () => { await page.locator('#bud_prov').selectOption('openai'); await page.locator('#bud_usd').fill('10'); await page.locator('#budsave').click(); };
  await set();
  await expect(page.locator('#modalBody')).toContainText('This replaces the $20 monthly limit for all services. Keep it too?');
  await expect(page.locator('#modalOk')).toHaveText('Keep Both');
  await page.locator('#modalCancel').click();
  await expect(page.locator('#bud_usd')).toHaveValue('10');
  expect(posts.length, 'nothing is posted before the answer').toBe(0);
  await page.locator('#budsave').click();
  await page.locator('#modalOk').click();
  await expect(page.locator('#budmsg')).toHaveText('Budget saved for OpenAI. The $20 limit for everything stays on.');
  expect([posts[0].get('budget'), posts[0].get('spendCeil')]).toEqual(['openai:0:0:1:1000', '2000']);
  await expect(page.locator('#ceilMeter')).toContainText('of $20.00 this month');
});

test('N2 the other answer replaces the overall limit and says so at the button', async ({ page }) => {
  const held = { ceil: { ...CEILING }, rows: none(own.usage.byProvider) }, posts = await usage(page, 'own', held);
  await page.locator('#bud_prov').selectOption('openai');
  await page.locator('#bud_usd').fill('10');
  await page.locator('#budsave').click();
  await page.locator('#modalAlt').click();
  await expect(page.locator('#budmsg')).toHaveText('Budget saved for OpenAI. The $20 limit for everything is now off.');
  expect(String(posts[0])).toBe('budget=openai%3A0%3A0%3A1%3A1000');
});

test('N2 no question where the overall limit stays as it is', async ({ page }) => {
  // tokens alone; a limit the person set; a limit that is off already
  for (const [ceil, field] of [[CEILING, 'bud_tok'], [{ ...CEILING, ownerSet: true }, 'bud_usd'], [{ ...CEILING, active: false }, 'bud_usd']]) {
    const held = { ceil: { ...ceil }, rows: none(own.usage.byProvider) }, posts = await usage(page, 'own', held);
    await page.locator('#bud_prov').selectOption('mistral');
    await page.locator('#' + field).fill('10');
    await page.locator('#budsave').click();
    await expect(page.locator('#budmsg')).toHaveText('Budget saved for Mistral.');
    await expect(page.locator('#modalOv')).not.toHaveClass(/show/);
    expect(posts.length).toBe(1);
    expect(posts[0].has('spendCeil')).toBe(false);
    await page.unrouteAll({ behavior: 'ignoreErrors' });
  }
});

const FIELDS = { bud_tok: 'tokenLimit', bud_call: 'callLimit', bud_usd: 'centsLimit', bud_reset: 'resetDay' };
test('A5 one figure changed is one figure changed: for every service and every field', async ({ page }) => {
  const rows = ['openai', 'anthropic', 'cumulo', 'mistral', 'zai', 'tavily'].map((prov, i) => ({ prov, tokens: 1000, calls: 3, tokenLimit: 1000000 + i, callLimit: 100 + i, centsLimit: 1250 + i, resetDay: 5 + i, tokIn: 900, tokOut: 100, estCents: 5 }));
  const held = { ceil: { ...CEILING, active: false }, rows }, posts = await usage(page, 'own', held);
  await expect(page.locator('#bud_usd'), 'filled when the figures arrive, before any choice').toHaveValue('12.5');
  for (const name of ['Tokens per month', '$ per month', 'Calls per month', 'Resets on day']) await expect(page.getByLabel(name, { exact: true }), 'a filled field still says what it is').toBeVisible();
  for (const { prov } of rows) {
    for (const [id, name] of Object.entries(FIELDS)) {
      const before = held.rows.find((r) => r.prov === prov);
      await page.locator('#bud_prov').selectOption(prov === 'openai' ? 'zai' : 'openai');
      await page.locator('#bud_prov').selectOption(prov);
      await page.locator('#' + id).fill('9');
      const n = posts.length;
      await page.locator('#budsave').click();
      await expect.poll(() => posts.length).toBe(n + 1);
      const want = { ...before, [name]: name === 'centsLimit' ? 900 : 9 };
      expect(posts[n].get('budget'), `${prov} ${id}`).toBe([prov, want.tokenLimit, want.callLimit, want.resetDay, want.centsLimit].join(':'));
      await expect(page.locator('#budmsg')).toContainText('Budget saved for');
    }
  }
});

test('A5 a figure being typed outlives a refresh, and never goes to another service', async ({ page }) => {
  const held = { ceil: { ...CEILING, active: false } };
  await usage(page, 'own', held);
  await page.locator('#bud_prov').selectOption('anthropic');
  await expect(page.locator('#bud_tok')).toHaveValue('5000000');
  await page.locator('#bud_usd').fill('7');
  await page.evaluate(() => { document.activeElement.blur(); loadOrch(); });
  await page.waitForTimeout(400);
  await expect(page.locator('#bud_usd')).toHaveValue('7');
  await page.locator('#bud_prov').selectOption('tavily');
  await expect(page.locator('#bud_usd')).toHaveValue('');
  await expect(page.locator('#bud_call')).toHaveValue('1000');
});

test('A12 a monthly limit keeps its cents', async ({ page }) => {
  const held = { ceil: { ...CEILING, limitCents: 1250, ownerSet: true } }, posts = await usage(page, 'own', held);
  await expect(page.locator('#ceil_usd')).toHaveValue('12.5');
  await page.locator('#ceilsave').click();
  await expect(page.locator('#ceilmsg')).toHaveText('Monthly spend ceiling set to $12.50.');
  expect(posts[0].get('spendCeil')).toBe('1250');
  expect(await page.locator('#ceil_usd').evaluate((e) => { e.value = '19.99'; return e.checkValidity(); })).toBe(true);
});

test('a limit the server refuses is not said to be saved, and stays typed', async ({ page }) => {
  const held = { ceil: { ...CEILING, active: false } };
  await usage(page, 'own', held);
  const rows = [['ceil_usd', 'ceilsave', 'ceilmsg', '40'], ['daily_usd', 'dailysave', 'dailymsg', '4'], ['bud_usd', 'budsave', 'budmsg', '9']];
  await page.locator('#ceil_on').check();
  for (const [field, save, line, v] of rows) {
    await page.locator('#' + field).fill(v);
    await page.locator('#' + save).click();
    await expect(page.locator('#' + line)).toContainText(/set to|saved for/);
  }
  for (const status of [400, 503, 507, 'lost']) {
    held.status = status; held.body = status === 400 ? { error: 'The device refused this amount.' } : {};
    for (const [field, save, line, v] of rows) {
      await page.locator('#' + field).fill(v + '1');
      await page.locator('#' + save).click();
      await expect(page.locator('#' + line), `${save} ${status}`).toContainText(/couldn't|refused|busy|full/i);
      await expect(page.locator('#' + line), `${save} ${status}`).not.toContainText(/set to|saved for/);
      await expect(page.locator('#' + field), `${save} ${status}`).toHaveValue(v + '1');
    }
  }
});

test('N11 Usage opens with a true line, budgets come before prices, and the words point the right way', async ({ page }) => {
  await usage(page, 'cumulo', { ceil: { ...CEILING } });
  await expect(page.locator('#subpane-usage > .plede')).toHaveText('What the assistant used, and what it costs.');
  await expect(page.locator('#usageTiles')).toContainText('since the last restart');
  const y = (id) => page.locator('#' + id).evaluate((e) => e.getBoundingClientRect().top);
  expect(await y('budgetsSec')).toBeLessThan(await y('pricesSec'));
  const words = await page.locator('#subpane-usage').evaluate((e) => e.textContent);
  expect(words).not.toMatch(/caps below|price above|prices above/);
  const src = readFileSync(new URL('../../../include/web/ui_js.h', import.meta.url), 'utf8');
  expect(src).not.toMatch(/Set a price above|Set your prices above|last restarted/);
});
