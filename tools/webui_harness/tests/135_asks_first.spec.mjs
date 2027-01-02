// Lane E2-PAGE2: before something is deleted, cut off or handed over, the page asks, and the question names the thing.
// Fresh readers made a partner an Admin with one tap on the word "guest", and lost a memory, a routine and a rule to
// one. The class: every control whose words say that it takes something away sends nothing before a question was
// answered, and nothing at all after Cancel.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { VIEWS, STATES, useState, show, openAll } from './_states.mjs';
import { list } from './_press.mjs';

const TAKES = /^(x|×|✕|clear|delete|remove|erase|forget|unpair|revert|reset|factory|power off|restart|log ?out)\b|^(×|x)$/i;
// Takes away nothing a person has to type again or cannot get back with the same button. Each with why.
const NO_QUESTION = [
  [/^#priceRows \[Clear\]/, 'the price of the list is used again; the own one is typed again in a second'],
  [/^#memq/, 'empties a search box'],
  [/^#params \[Reset\]/, 'one setting goes back to its default; it is set again in the same row'],
];
const isGet = (r) => r.request().method() === 'GET';

test.beforeEach(async ({ page }) => { await page.addInitScript(() => { try { localStorage.clear(); } catch (e) { /* a frame without storage */ } }); });
const start = async (page, state, view) => {
  const sent = [];
  await seedToken(page); await useState(page, state);
  await page.route('**/api/**', (r) => { if (isGet(r)) return r.fallback(); sent.push(`${r.request().method()} ${r.request().url().replace(/^.*\/api/, '/api')} ${r.request().postData() || ''}`.trim()); return r.fulfill({ json: { ok: true } }); });
  await openApp(page); if (view && (await show(page, view)) === false) return null;
  await expect.poll(() => page.evaluate(() => _readQueueLength())).toBe(0);
  return sent;
};
const dialog = (page) => page.locator('#modalOv.show #modalBody');

for (const state of ['own', 'hosted']) for (const [view] of VIEWS.filter(([v]) => v !== 'search')) {
  test(`${state}: what takes something away on ${view} asks first`, async ({ page }) => {
    test.setTimeout(120_000);
    const sent = await start(page, state, view);
    if (!sent) return;
    await openAll(page);
    const bad = [];
    const named = await page.evaluate((keys) => Object.fromEntries(keys.map((k) => { const e = window.__ctl[k]; return [k, (e.tagName === 'SELECT' ? '' : e.textContent.trim()) + '|' + (e.getAttribute('aria-label') || e.title || '')]; })), (await list(page)).filter((k) => k.kind === 'button').map((k) => k.key));
    for (const [key, words] of Object.entries(named)) {
      if (!words.split('|').some((w) => TAKES.test(w)) || NO_QUESTION.some(([re]) => re.test(key))) continue;
      await list(page);
      if (!(await page.evaluate((k) => { const e = window.__ctl[k]; if (!e) return false; e.click(); return true; }, key))) continue;
      const asked = await dialog(page).waitFor({ state: 'visible', timeout: 1500 }).then(() => true, () => false);
      if (sent.length) bad.push(`${key}: sent ${sent.join(', ')} ${asked ? 'before the question was answered' : 'without a question'}`);
      if (asked) { await page.locator('#modalCancel').click(); await page.waitForTimeout(60); if (sent.length) bad.push(`${key}: Cancel sent ${sent.join(', ')}`); }
      sent.length = 0;
    }
    expect(bad).toEqual([]);
  });
}

// Each with the words that name the thing, and what is sent once the question is answered.
const L = STATES.own.api, NAMED = [
  ['assistant-routines', '#loopList button.del', L['/api/loops'][0].name, /\/api\/loops/],
  ['memory', '#memlist button.del', L['/api/mem/vector'].entries[0].content.slice(0, 40), /op=delete/],
  ['memory', '#prefslist a[data-pact=remove]', L['/api/prefs'].items[0].text, /\/api\/prefs/],
  ['assistant-connectors', '#tgChips a[aria-label^=Remove]', String(L['/api/telegram'].allow[0].id), /telegram\/remove/],
];
for (const [view, at, words, write] of NAMED) {
  test(`the question names what goes: ${at}`, async ({ page }) => {
    const sent = await start(page, 'own', view);
    await openAll(page);
    await page.locator(at).first().click();
    await expect(dialog(page)).toContainText(words);
    expect(sent).toEqual([]);
    await page.locator('#modalOk').click();
    await expect.poll(() => sent.length).toBe(1);
    expect(sent[0]).toMatch(write);
  });
}
test('Unpair says that the cloud link stops, also for the person who is using it now', async ({ page }) => {
  await start(page, 'own', 'device'); await openAll(page);
  await page.locator('#cloudUnpair').click();
  await expect(dialog(page)).toContainText('The cloud link stops working at once, also for a person who is using it now.');
});

// ---- Roles
const PEOPLE = { public: false, hasToken: true, pending: [], allow: [{ id: '1001', name: 'Sam', owner: true }, { id: '2002', name: 'Kim', owner: false }, { id: '-1003', name: 'Family', owner: false }] };
const people = async (page, state, tg, roles) => {
  await page.route('**/api/telegram', (r) => r.fulfill({ json: tg() }));
  await page.route('**/api/tenant', (r) => isGet(r) ? r.fulfill({ json: { admins: 1, tenants: Object.entries(roles).map(([id, role]) => ({ id, role, vectors: 0, bytes: 0, ttl: 0, pins: 0 })) } }) : r.fallback());
};
for (const [state, admin] of [['own', 'An Admin sees every file and every memory, changes settings and installs updates.'], ['hosted', 'This chat then shares your conversation here, your memories and your files.']]) {
  test(`${state}: a tap on a role opens a choice with what each may do, and Admin asks once more`, async ({ page }) => {
    const sent = await start(page, state);
    await people(page, state, () => PEOPLE, { 1001: 'admin', 2002: 'guest', '-1003': 'user' });
    await show(page, 'assistant-connectors'); await openAll(page);
    await page.evaluate(() => loadTenants().then(loadTelegram));
    const badge = page.locator('#tgChips .tgchip', { hasText: 'Kim' }).locator('.tgrole');
    await badge.click();
    await expect(page.locator('#modalTitle')).toHaveText('Role of Kim (2002)');
    const picks = page.locator('#modalBody .mpick');
    await expect(picks).toHaveCount(3);
    for (let i = 0; i < 3; i++) expect((await picks.nth(i).locator('span').innerText()).length, 'a line on what it may do').toBeGreaterThan(20);
    await expect(picks.nth(2)).toBeDisabled();   // guest is what it is now
    await expect(page.locator('#modalOk')).toBeHidden();
    await page.waitForTimeout(7600);             // the list is drawn again meanwhile: the choice stays open
    await picks.nth(0).click();
    await expect(dialog(page)).toContainText('Make Kim (2002) an Admin?');
    await expect(dialog(page)).toContainText(admin);
    await page.locator('#modalCancel').click();
    await page.waitForTimeout(100);
    expect(sent).toEqual([]);
    await badge.click(); await picks.nth(1).click();
    await expect.poll(() => sent).toEqual(['POST /api/tenant id=2002&role=user']);
    await badge.click(); await picks.nth(0).click(); await page.locator('#modalOk').click();
    await expect.poll(() => sent.length).toBe(2);
    expect(sent[1]).toBe('POST /api/tenant id=2002&role=admin');
    await page.locator('#tgChips .tgchip', { hasText: 'Family' }).locator('.tgrole').click(); await picks.nth(0).click();
    await expect(dialog(page)).toContainText('This is a group: it counts for everyone in it.');
  });
}
test('Escape and Cancel leave a role as it is, and the next question has its button again', async ({ page }) => {
  const sent = await start(page, 'own');
  await people(page, 'own', () => PEOPLE, { 1001: 'admin', 2002: 'guest', '-1003': 'user' });
  await show(page, 'assistant-connectors'); await openAll(page);
  await page.evaluate(() => loadTenants().then(loadTelegram));
  const chip = page.locator('#tgChips .tgchip', { hasText: 'Kim' });
  for (const leave of [() => page.keyboard.press('Escape'), () => page.locator('#modalCancel').click(), () => page.keyboard.press('Enter')]) {
    await chip.locator('.tgrole').click(); await leave(); await expect(page.locator('#modalOv')).not.toHaveClass(/show/);
  }
  await chip.locator('a[aria-label^=Remove]').click();
  await expect(page.locator('#modalOk')).toBeVisible(); await expect(page.locator('#modalOk')).toBeEnabled();
  expect(sent).toEqual([]);
});

// ---- Someone waits
const WAITS = { chatId: '3003', name: 'Alex', preview: 'hello?' };
test('a device with nobody yet: the row says that the first person becomes the owner', async ({ page }) => {
  let allow = [];
  await start(page, 'own'); await people(page, 'own', () => ({ ...PEOPLE, allow, pending: [WAITS] }), {});
  await show(page, 'assistant-connectors'); await openAll(page);
  await page.evaluate(() => loadTelegram());
  await expect(page.locator('#tgPending')).toContainText('The first person you approve becomes the owner: an Admin, who sees every file and every memory and changes settings.');
  allow = PEOPLE.allow;
  await page.evaluate(() => loadTelegram());
  await expect(page.locator('#tgPending')).not.toContainText('becomes the owner');
  await expect(page.locator('#tgPending button')).toHaveText(['Approve', 'Decline']);
});
test('hosted, no chat is the owner yet: "This is me" gives Admin after a question, "Someone else" a user', async ({ page }) => {
  const sent = await start(page, 'hosted');
  let allow = [];
  await people(page, 'hosted', () => ({ ...PEOPLE, allow, pending: [WAITS] }), {});
  await show(page, 'assistant-connectors'); await openAll(page);
  await page.evaluate(() => loadTelegram());
  const row = page.locator('#tgPending');
  await expect(row.locator('button')).toHaveText(['This is me', 'Someone else', 'Decline']);
  await expect(row).not.toContainText('becomes the owner');
  await row.getByRole('button', { name: 'This is me' }).click();
  await expect(dialog(page)).toContainText('Make Alex (3003) an Admin?');
  expect(sent).toEqual([]);
  await page.locator('#modalOk').click();
  await expect.poll(() => sent).toEqual(['POST /api/telegram/approve id=3003&name=Alex', 'POST /api/tenant id=3003&role=admin']);
  sent.length = 0;
  await row.getByRole('button', { name: 'Someone else' }).click();
  await expect.poll(() => sent).toEqual(['POST /api/telegram/approve id=3003&name=Alex']);
  allow = [{ id: '3003', name: 'Alex', owner: true }];
  await page.evaluate(() => loadTelegram());
  await expect(row.locator('button')).toHaveText(['Approve', 'Decline']);
});
