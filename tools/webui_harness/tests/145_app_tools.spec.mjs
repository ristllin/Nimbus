// Lane E2-ASK1 (A3): what a connected service says each of its tools does, on its card, and how often such a tool ran
// after outside content, on the Safety page. The device sends both as plain lines (nimbus/orch/app_log.h):
// " <server>__<tool> <r|c|n>", and "<days since 1970> <number> <app>__<tool> <c|n>", the last at the end, behind "@<server> <checksum>".
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { CONNECTORS, SAFETY } from '../fixtures.mjs';

const json = (body) => ({ status: 200, contentType: 'application/json', body: JSON.stringify(body) });

async function openSub(page, sp) {
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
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

test('an approved service shows what it says of each tool: only reads, changes something, does not say', async ({ page }) => {
  await seedToken(page);
  const card = await cardWith(page, { appr: 1 }, ' devtools__find_mail r\n other__more r\n devtools__list_labels r\n devtools__send_mail c\n devtools__archive n\n');
  await expect(card.locator('[data-tools=r]')).toHaveText('Only reads: find_mail, list_labels');
  await expect(card.locator('[data-tools=c]')).toHaveText('Changes something: send_mail');
  await expect(card.locator('[data-tools=n]')).toHaveText('Does not say: archive');
  await expect(card).toContainText('What this service says about its tools. Nimbus has not checked it.');
});

test('a kind no tool has is left out, and a list not read yet says when it is', async ({ page }) => {
  await seedToken(page);
  const card = await cardWith(page, { appr: 1 }, ' devtools__send_mail c\n');
  await expect(card.locator('[data-tools]')).toHaveCount(1);
  await page.unroute('**/api/connectors');
  const later = await cardWith(page, { appr: 1 }, ' other__more r\n');
  await expect(later.locator('[data-tools]')).toHaveCount(0);
  await expect(later).toContainText('No tools known yet. The device reads them with your next message to the assistant.');
});

test('a service that waits for approval, or a page of an earlier version, shows no tools', async ({ page }) => {
  await seedToken(page);
  for (const [server, says] of [[{ appr: 0 }, ' devtools__send_mail c\n'], [{ appr: 1 }, undefined]]) {
    const card = await cardWith(page, server, says);
    await expect(card).toBeVisible();
    await expect(card.locator('[data-tools]')).toHaveCount(0);
    await expect(card).not.toContainText('No tools known yet');
    await page.unroute('**/api/connectors');
  }
});

test('the Safety page shows what ran after outside content, the newest first', async ({ page }) => {
  await seedToken(page);
  const sec = await safetyWith(page, '@mail abc\n0 1 mail__send_mail c\n20815 1 linear__save_issue__now n\n20816 3 mail__send_mail c\n');
  await expect(sec).toBeVisible();
  const rows = sec.locator('.apprun');
  await expect(rows).toHaveCount(3);
  await expect(rows.nth(0)).toContainText('mail: send_mail');
  await expect(rows.nth(0)).toContainText('3 times');
  await expect(rows.nth(0)).toContainText('changes something');
  await expect(rows.nth(0)).toContainText('2026');   // 29 December 2026, in the reader's own way of writing a date
  await expect(rows.nth(1)).toContainText('linear: save_issue__now');
  await expect(rows.nth(1)).toContainText('once');
  await expect(rows.nth(1)).toContainText('does not say if it changes something');
  await expect(rows.nth(2)).toContainText('Day not known');
});

test('nothing counted says so, and a device that does not count shows no section', async ({ page }) => {
  await seedToken(page);
  await expect(await safetyWith(page, '@mail abc\n')).toContainText('None in the last 30 days.');
  await page.unroute('**/api/safety');
  await expect(await safetyWith(page, undefined)).toBeHidden();
});

test('what a service calls its tools is shown as text, never as page code', async ({ page }) => {
  await seedToken(page);
  const bad = '<img/src=x/onerror=window.__hit=1>';
  const card = await cardWith(page, { appr: 1 }, ` devtools__${bad} c\n`);
  await expect(card.locator('[data-tools=c]')).toContainText(bad);
  const sec = await safetyWith(page, `20816 2 ${bad}__${bad} c\n`);
  await expect(sec.locator('.apprun')).toContainText(bad);
  expect(await page.evaluate(() => window.__hit)).toBeUndefined();
});
