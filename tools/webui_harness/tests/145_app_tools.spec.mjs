// Lane E2-ASK1 (A3): what a connector the device calls itself says each of its tools does, on its card, and how often such a tool ran
// after outside content, on the Safety page. The device sends both as plain lines (nimbus/orch/app_log.h):
// " <server>__<tool> <r|c|n>" (" <server>__ n": it has none), and "<days since 1970> <number> <app>__<tool> <c|n>", the last at the end, behind "@<server> <checksum>".
import { test, expect } from './_test.mjs';
import { seedToken, openApp, goPage, appsOpen } from './_helpers.mjs';
import { CONNECTORS, SAFETY } from '../fixtures.mjs';

test.beforeEach(({ page }) => appsOpen(page));

const json = (body) => ({ status: 200, contentType: 'application/json', body: JSON.stringify(body) });

async function openSub(page, sp) {
  await openApp(page);
  await goPage(page, 'assistant');
  await page.locator(`.subtab[data-sp=${sp}]`).click();
}
async function cardWith(page, server, says) {
  const d = structuredClone(CONNECTORS);
  if (says !== undefined) d.says = says;
  Object.assign(d.configured.find((c) => c.name === 'devtools'), server);
  await page.route('**/api/connectors', (route) => (route.request().method() === 'GET' ? route.fulfill(json(d)) : route.continue()));
  await openSub(page, 'connectors');
  return page.locator('#cc_devtools_tile');
}
async function safetyWith(page, apps) {
  const d = structuredClone(SAFETY);
  delete d.apps;
  if (apps !== undefined) d.apps = apps;
  await page.route('**/api/safety', (route) => route.fulfill(json(d)));
  await openSub(page, 'safety');
  await expect(page.locator('#safetyAllow')).not.toContainText('loading');   // the answer is in
  return page.locator('#safetyAppsSec');
}

test('an approved connector shows what it says of each tool: only reads, changes something, does not say', async ({ page }) => {
  await seedToken(page);
  const card = await cardWith(page, { appr: 1 }, ' devtools__find_mail r\n other__more r\n devtools__list_labels r\n devtools__send_mail c\n devtools__archive n\n');
  await expect(card.locator('[data-tools=r]')).toHaveText('Only reads: find_mail, list_labels');
  await expect(card.locator('[data-tools=c]')).toHaveText('Changes something: send_mail');
  await expect(card.locator('[data-tools=n]')).toHaveText('Does not say: archive');
  await expect(card).toContainText('What this connector says about its tools. Nimbus has not checked it.');
  await expect(card).not.toContainText('first 48');
});

test('a kind no tool has is left out', async ({ page }) => {
  await seedToken(page);
  const card = await cardWith(page, { appr: 1 }, ' devtools__send_mail c\n');
  await expect(card.locator('[data-tools]')).toHaveCount(1);
});

// A list that is not there has a reason, and the card gives the one the device knows: not read yet, none, or switched off.
test('with no tool to show the card says why', async ({ page }) => {
  await seedToken(page);
  const NOT_YET = 'No tools known yet. The device tries to read them when you write to the assistant, one connector per message. ' +
    'Open this tab again after that. If this stays, check the address and that the service is running.';
  for (const [server, says, words] of [
    [{ appr: 1 }, ' other__more r\n', NOT_YET],
    [{ appr: 1 }, '', NOT_YET],
    [{ appr: 1 }, ' other__ n\n devtools__ n\n', 'This connector offers no tools.'],
    [{ appr: 1, en: 0 }, ' devtools__send_mail c\n', 'This connector is off.'],
    [{ appr: 1, en: 0 }, '', 'This connector is off.'],
  ]) {
    const card = await cardWith(page, server, says);
    await expect(card.locator('[data-tools]')).toHaveCount(0);
    await expect(card.locator('.connsays')).toHaveText(words);
    await page.unroute('**/api/connectors');
  }
});

// The device takes 48 tools of one server and no more (connectors.cpp kMaxToolsPerSrv).
test('a card that shows as many tools as the device takes says that there are no more', async ({ page }) => {
  await seedToken(page);
  const list = (n) => Array.from({ length: n }, (_, i) => ` devtools__t${i} n\n`).join('');
  await expect(await cardWith(page, { appr: 1 }, list(48))).toContainText('Nimbus has not checked it. The device uses the first 48 tools of a connector and no more.');
  await page.unroute('**/api/connectors');
  await expect(await cardWith(page, { appr: 1 }, list(47))).not.toContainText('first 48');
});

test('a connector that waits for approval, or a page of an earlier version, shows no tools', async ({ page }) => {
  await seedToken(page);
  for (const [server, says] of [[{ appr: 0 }, ' devtools__send_mail c\n'], [{ appr: null }, ''], [{ appr: 1 }, undefined]]) {
    const card = await cardWith(page, server, says);
    await expect(card).toBeVisible();
    await expect(card.locator('[data-tools]')).toHaveCount(0);
    await expect(card).not.toContainText('No tools known yet');
    await page.unroute('**/api/connectors');
  }
});

// Lane E2-ASK2: the owner's two ticks of a connector, for the tools that do not only read. Each is saved at once, apart from the
// card's own Save, and a new approval starts without them.
test('a connector offers its two ticks for the tools that change something, and saves each at once', async ({ page }) => {
  await seedToken(page);
  const sent = [];
  await page.route('**/api/connectors', (route) => {
    if (route.request().method() === 'GET') return route.fallback();
    sent.push(JSON.parse(new URLSearchParams(route.request().postData()).get('patch')));
    return route.fulfill(json({ ok: true }));
  });
  const d = structuredClone(CONNECTORS);
  d.says = ' devtools__find_mail r\n devtools__send_mail c\n devtools__archive n\n';
  Object.assign(d.configured.find((c) => c.name === 'devtools'), { appr: 1, free: ['archive'] });
  await page.route('**/api/connectors', (route) => (route.request().method() === 'GET' ? route.fulfill(json(d)) : route.fallback()));
  await openSub(page, 'connectors');
  const ticks = page.locator('#cc_devtools_tile .connticks');
  await expect(ticks.locator('input')).toHaveCount(3);
  await expect(ticks).toContainText('Never right for mail');
  await expect(ticks).not.toContainText('find_mail');
  await expect(ticks.locator('input[value=archive]')).toBeChecked();
  await ticks.locator('input[value=send_mail]').check();
  await ticks.locator('input').first().check();
  await expect.poll(() => sent.length).toBe(2);
  expect(sent[0]).toEqual({ name: 'devtools', own: 0, free: ['send_mail', 'archive'] });
  expect(sent[1]).toEqual({ name: 'devtools', own: 1, free: ['send_mail', 'archive'] });
  await expect(page.locator('#cc_devtools_st')).not.toContainText('not saved');
});

test('a connector that waits, is off or only reads offers no tick, and a new approval starts without them', async ({ page }) => {
  await seedToken(page);
  for (const [server, says] of [[{ appr: null }, ' devtools__send_mail c\n'], [{ appr: 1, en: 0 }, ' devtools__send_mail c\n'], [{ appr: 1 }, ' devtools__find_mail r\n'], [{ appr: 1 }, '']]) {
    const card = await cardWith(page, server, says);
    await expect(card).toBeVisible();
    await expect(card.locator('.connticks')).toHaveCount(0);
    await page.unroute('**/api/connectors');
  }
  let patch;
  const card = await cardWith(page, { appr: null, free: ['send_mail'], own: 1 }, '');
  await page.route('**/api/connectors', (route) => {
    if (route.request().method() === 'GET') return route.fallback();
    patch = JSON.parse(new URLSearchParams(route.request().postData()).get('patch'));
    return route.fulfill(json({ ok: true }));
  });
  await card.getByRole('button', { name: 'Approve' }).click();
  await expect.poll(() => patch).toEqual({ name: 'devtools', appr: 1, own: 0, free: [] });
});

test('the Safety page shows what ran after outside content, the newest first', async ({ page }) => {
  await seedToken(page);
  const sec = await safetyWith(page, '@mail abc\n0 1 mail__send_mail c\n20815 1 linear__save_issue__now n\n20816 3 mail__send_mail c\n');
  await expect(sec).toBeVisible();
  const rows = sec.locator('.apprun');
  await expect(rows).toHaveCount(3);
  await expect(rows.nth(0)).toContainText('mail: send_mail');
  await expect(rows.nth(0)).toContainText('3 times');
  await expect(rows.nth(0)).toContainText(/changes something$/);
  await expect(rows.nth(0)).toContainText('2026');   // 29 December 2026, in the reader's own way of writing a date
  await expect(rows.nth(1)).toContainText('linear: save_issue__now');
  await expect(rows.nth(1)).toContainText('once');
  await expect(rows.nth(1)).toContainText('not known if it changes something');
  await expect(rows.nth(2)).toContainText('Day not known');
});

test('the newest five stand open, the older ones behind one line', async ({ page }) => {
  await seedToken(page);
  const days = (n) => Array.from({ length: n }, (_, i) => `${20800 + i} 1 mail__t${i} c\n`).join('');
  let sec = await safetyWith(page, days(5));
  await expect(sec.locator('.apprun')).toHaveCount(5);
  await expect(sec.locator('details')).toHaveCount(0);
  await page.unroute('**/api/safety');
  sec = await safetyWith(page, days(12));
  await expect(sec.locator('.apprun').filter({ visible: true })).toHaveCount(5);
  await expect(sec.locator('.apprun').first()).toContainText('mail: t11');
  await sec.locator('summary').click();
  await expect(sec.locator('summary')).toHaveText('Show 7 older');
  await expect(sec.locator('.apprun').filter({ visible: true })).toHaveCount(12);
  await expect(sec.locator('.apprun').last()).toContainText('mail: t0');
});

// The answer comes after the page is drawn: what it adds stands under everything a hand may already be on its way to.
test('the count stands last on the page and says that it only counts', async ({ page }) => {
  await seedToken(page);
  const sec = await safetyWith(page, '20816 3 mail__send_mail c\n');
  await expect(page.locator('#subpane-safety > .sec').last()).toHaveId('safetyAppsSec');
  await expect(sec).toContainText('This only counts. Nothing was stopped, and there is nothing you need to do.');
  await expect(page.locator('#subpane-safety > .plede')).toContainText('The scanner never checks your own messages or the web page.');
});

test('nothing counted says so, and a device that does not count shows no section', async ({ page }) => {
  await seedToken(page);
  await expect(await safetyWith(page, '@mail abc\n')).toContainText('None counted yet.');
  await page.unroute('**/api/safety');
  await expect(await safetyWith(page, undefined)).toBeHidden();
});

test('what a connector calls its tools is shown as text, never as page code', async ({ page }) => {
  await seedToken(page);
  const bad = '<img/src=x/onerror=window.__hit=1>';
  const card = await cardWith(page, { appr: 1 }, ` devtools__${bad} c\n`);
  await expect(card.locator('[data-tools=c]')).toContainText(bad);
  const sec = await safetyWith(page, `20816 2 ${bad}__${bad} c\n`);
  await expect(sec.locator('.apprun')).toContainText(bad);
  expect(await page.evaluate(() => window.__hit)).toBeUndefined();
});
