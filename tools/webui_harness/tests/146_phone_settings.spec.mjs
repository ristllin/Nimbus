// Lane E2-PHN1: a phone has four buttons and one Settings list, each row opens its topic alone; no word is cut in a
// long language; the setup asks one question about keys; a Virtual Nimbus shows its first steps on Home.
import { test, expect } from './_test.mjs';
import { seedToken, openApp, openSearch } from './_helpers.mjs';
import { STATES, ALL_VIEWS, useState, show } from './_states.mjs';
import { probe, lines } from './_phone.mjs';

test.afterEach(async ({ page }) => { await page.unrouteAll({ behavior: 'ignoreErrors' }); });
const start = async (page, state = 'own') => { await seedToken(page); await useState(page, state); await openApp(page); };
const phone = async ({ page }, info) => { test.skip(info.project.name !== 'phone', 'a phone screen'); await page.setViewportSize({ width: 360, height: 760 }); };

test('a row opens its topic alone, with the way back', async ({ page }, info) => {
  await phone({ page }, info); await start(page);
  await page.locator('.tab[data-p=settings]').click();
  await expect(page.locator('#pane-settings [data-t=ai] small')).toHaveText('Anthropic');
  await page.locator('#pane-settings [data-t=sound]').click();
  await expect(page.locator('#soundGroup')).toHaveAttribute('open', '');
  await expect(page.locator('#soundGroup')).toBeVisible();
  for (const gone of ['#idGroup', '#fwsec', '#pane-settings']) await expect(page.locator(gone)).toBeHidden();
  await expect(page.locator('#topicTitle')).toHaveText('Sound');
  await expect(page.locator('.tab.mset')).toHaveClass(/\bon\b/);
  await page.locator('#topicBack').click();
  await expect(page.locator('#pane-settings')).toBeVisible();
  await page.locator('#pane-settings [data-t=abil]').click();
  await expect(page.locator('[data-ab=search]')).toBeVisible();
  for (const gone of ['#advSec', '.subtabs', '#subpane-llm']) await expect(page.locator(gone).first()).toBeHidden();
  await page.locator('#topicBack').click();
  await page.locator('#pane-settings [data-t=people]').click();
  await expect(page.locator('#tgGroup')).toBeVisible();
  await expect(page.locator('#subpane-safety')).toBeVisible();
  await expect(page.locator('#connSec')).toBeHidden();
  await page.locator('#topicBack').click();
  await page.locator('#pane-settings [data-t=name]').click();
  await expect(page.locator('#devName')).toBeVisible();
  await expect(page.locator('#dashJobs')).toBeHidden();
  await page.locator('.tab[data-p=home]').click();
  await expect(page.locator('#dashJobs')).toBeVisible();   // nothing stays cut
});

test('the rows a Virtual Nimbus does not have are not shown', async ({ page }, info) => {
  await phone({ page }, info); await start(page, 'hosted');
  await page.locator('.tab[data-p=settings]').click();
  for (const k of ['ai', 'apps', 'updates', 'name']) await expect(page.locator(`#pane-settings [data-t=${k}]`)).toBeVisible();
  for (const k of ['display', 'ring', 'sound', 'battery', 'power']) await expect(page.locator(`#pane-settings [data-t=${k}]`)).toBeHidden();
});

test('the shortcuts and the search lead to the topic, by new and old words', async ({ page }, info) => {
  await phone({ page }, info); await start(page);
  await page.locator('#dashUpd').click();
  await expect(page.locator('#topicTitle')).toHaveText('Updates');
  await expect(page.locator('#fwsec')).toBeVisible();
  for (const [word, title] of [['Connectors', 'Connected apps'], ['models', 'AI']]) {
    await openSearch(page);
    await page.locator('#searchInput').fill(word);
    await page.locator('.sresult', { hasText: title }).first().click();
    await expect(page.locator('#topicTitle')).toHaveText(title);
  }
});

// German sentences are about a third longer, with long words: put on every button, label, tab, fold and row.
const LONG = ['Einstellungen speichern', 'Benachrichtigungen bestätigen', 'Verbindungseinstellungen', 'Zurücksetzen und neu starten'];
for (const width of [360, 390]) {
  test(`a long language at ${width} px: no word broken, no label cut`, async ({ page }, info) => {
    await phone({ page }, info); test.setTimeout(180_000);
    await page.setViewportSize({ width, height: 844 }); await start(page);
    const found = [];
    for (const [view] of ALL_VIEWS.filter(([n]) => n !== 'search')) {
      if ((await show(page, view)) === false) continue;
      await page.evaluate((words) => {
        let i = 0;
        for (const e of document.querySelectorAll('button:not(.qh):not(.modeswitch button),summary,label,.tab .tl,#pane-settings .sgrp span'))
          for (const n of e.childNodes) if (n.nodeType === 3 && n.nodeValue.trim().length > 2) n.nodeValue = e.closest('.side') ? 'Bibliothek' : words[i++ % words.length];
      }, LONG);
      found.push(...lines(view, (await page.evaluate(probe)).filter((r) => /broken|cut|right edge|sideways/.test(r.kind))));
    }
    expect(found).toEqual([]);
  });
}

test('the setup asks one question about keys', async ({ page }) => {
  await useState(page, 'cumulo');
  await page.route('**/api/state', (r) => r.fulfill({ json: { ...STATES.cumulo.api['/api/state'], needsOnboarding: true, sta: true, staIp: '192.0.2.10' } }));
  await seedToken(page);
  await page.goto('/?onboard=provider');
  const own = page.locator('#onb_how button', { hasText: 'Use my own keys' }), cumulo = page.locator('#onb_how button', { hasText: 'Use Cumulo, everything included' });
  await expect(cumulo).toHaveClass(/\bon\b/);
  await expect(page.locator('#onb_prov')).toBeHidden();
  await expect(page.locator('#onb_key')).toBeVisible();
  await own.click();
  await expect(page.locator('#onb_prov')).toBeVisible();
  await expect(page.locator('#onb_prov')).toHaveValue('anthropic');
  await cumulo.click();
  await expect(page.locator('#onb_prov')).toBeHidden();
  await expect(page.locator('#onb_prov')).toHaveValue('cumulo');
});

// ---- the first minutes on a Virtual Nimbus
const welcome = async (page, { mark = '', tools = [], apps = [], tg = false } = {}) => {
  const posted = [], sent = [];
  await seedToken(page); await useState(page, 'hosted');
  const H = STATES.hosted.api;
  await page.route('**/api/state', (r) => r.fulfill({ json: { ...H['/api/state'], welcome: mark } }));
  await page.route('**/api/orch', (r) => (r.request().method() === 'GET' ? r.fulfill({ json: { ...H['/api/orch'], hasTg: tg, tgAllow: tg ? '12345' : '' } }) : r.fallback()));
  await page.route('**/api/tools', (r) => r.fulfill({ json: { count: tools.length, tools: tools.map((name) => ({ name, description: '', group: 'registry' })) } }));
  await page.route('**/api/connectors', (r) => r.fulfill({ json: { ...H['/api/connectors'], configured: apps } }));
  await page.route('**/api/config', (r) => (r.request().method() === 'POST' ? (posted.push(r.request().postData()), r.fulfill({ json: { ok: true } })) : r.fallback()));
  await page.route('**/api/chat', (r) => (r.request().method() === 'POST' ? (sent.push(r.request().postData()), r.fulfill({ json: { pending: true, turn: 1 } })) : r.fallback()));
  await openApp(page);
  return { posted, sent };
};

test('Home shows what works, an example starts a chat and ticks itself', async ({ page }) => {
  const { posted, sent } = await welcome(page, { tools: ['pdf_write'] });
  const card = page.locator('#welcome');
  await expect(card).toBeVisible();
  await expect(card.locator('button', { hasText: 'Make a PDF' })).toBeVisible();
  await expect(card.locator('button', { hasText: 'Search the web' })).toBeVisible();
  await expect(card.locator('summary')).toHaveText('Talk on Telegram');
  await card.locator('button', { hasText: 'Search the web' }).click();
  await expect(page.locator('#pane-chat')).toBeVisible();
  await expect.poll(() => sent.length).toBe(1);
  expect(decodeURIComponent(sent[0])).toContain('Search');
  expect(posted).toEqual(['welcome=s']);
  await page.locator('.tab[data-p=home]').click();
  await expect(card.locator('button', { hasText: 'Search the web' })).toContainText('✓');
});

test('the card has no PDF example without a way to make one, ticks Telegram and an app, and closes', async ({ page }) => {
  const { posted } = await welcome(page, { tg: true, apps: [{ name: 'notion', type: 'notion', prov: 'any', kind: 'mcp', en: 1 }] });
  const card = page.locator('#welcome');
  await expect(card.locator('summary')).toHaveText('✓ Talk on Telegram');
  await expect(card.locator('button', { hasText: 'Connect an app' })).toContainText('✓');
  await expect(card.locator('button', { hasText: 'Make a PDF' })).toHaveCount(0);
  await page.locator('#welClose').click();
  await expect(card).toBeHidden();
  expect(posted).toEqual(['welcome=x']);
});

test('a closed card stays closed, and a device has none', async ({ page }) => {
  await welcome(page, { mark: 'x' });
  await expect(page.locator('#devtiles')).toBeVisible();
  await expect(page.locator('#welcome')).toBeHidden();
});

test('a device has no welcome card', async ({ page }) => {
  await start(page);
  await expect(page.locator('#devtiles')).toBeVisible();
  await expect(page.locator('#welcome')).toBeHidden();
});

test('the welcome card can be read and hit', async ({ page }, info) => {
  await phone({ page }, info);
  await welcome(page, { tools: ['pdf_write'] });
  await expect(page.locator('#welcome button').first()).toBeVisible();
  await page.locator('#welcome summary').click();
  expect(lines('welcome', await page.evaluate(probe))).toEqual([]);
});

// The box and the files of the person's own next message are theirs: an example goes out beside them, never over them.
test('an example leaves a half-written message and a waiting file where they are', async ({ page }) => {
  await page.route('**/api/files/upload**', (r) => r.fulfill({ json: { ok: true, project: 'chat', name: 'plan.txt' } }));
  const { sent } = await welcome(page);
  await page.locator('.tab[data-p=chat]').click();
  await page.locator('#chatInput').fill('Dear Sam, about the');
  await page.locator('#chatFile').setInputFiles({ name: 'plan.txt', mimeType: 'text/plain', buffer: Buffer.from('a plan') });
  await expect.poll(() => page.evaluate(() => _chatAtt.length)).toBe(1);
  await page.locator('.tab[data-p=home]').click();
  await page.locator('#welcome button', { hasText: 'Search the web' }).click();
  await expect.poll(() => sent.length).toBe(1);
  expect(new URLSearchParams(sent[0]).get('text')).toContain('Search the web');
  expect(new URLSearchParams(sent[0]).get('att') || '', 'the file is not in the example').toBe('');
  await expect(page.locator('#chatInput')).toHaveValue('Dear Sam, about the');
  expect(await page.evaluate(() => _chatAtt.length), 'the file still waits').toBe(1);
});

test('an example is ticked once the chat took it, and not before', async ({ page }) => {
  const { posted } = await welcome(page);
  let answer = { status: 503, json: { error: 'The instance is starting. Send it again in a moment.' } };
  const asked = [];
  await page.route('**/api/chat', (r) => (r.request().method() === 'POST' ? (asked.push(1), r.fulfill(answer)) : r.fallback()));
  const example = page.locator('#welcome button', { hasText: 'Search the web' });
  await example.click();
  await expect(page.locator('#chatLog')).toContainText('Send it again in a moment.');
  await page.locator('.tab[data-p=home]').click();
  await expect(example).not.toContainText('✓');
  expect(posted).toEqual([]);
  answer = { json: { pending: true, turn: 2 } };
  await page.locator('.tab[data-p=chat]').click();
  await page.locator('#chatLog button', { hasText: 'Send again' }).click();
  await expect.poll(() => asked.length).toBe(2);
  await page.locator('.tab[data-p=home]').click();
  await expect(example).toContainText('✓');
  expect(posted).toEqual(['welcome=s']);
});
