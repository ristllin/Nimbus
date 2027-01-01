// Lane E2-PHN1: a phone has four buttons and one Settings list, each row opens its topic alone; no word is cut in a
// long language; the setup asks one question about keys; a Virtual Nimbus shows its first steps on Home.
import { test, expect } from './_test.mjs';
import { seedToken, openApp, openSearch } from './_helpers.mjs';
import { STATES, ALL_VIEWS, useState, show } from './_states.mjs';
import { probe, lines } from './_phone.mjs';
import { ABILITIES } from '../fixtures.mjs';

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
  await expect(page.locator('#homeSys')).toBeVisible();
  await page.locator('#homeSys').click();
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
  const own = page.locator('#onb_how button', { hasText: 'Use my own keys' }), cumulo = page.locator('#onb_how button', { hasText: 'Use Cumulo, paid from one balance' });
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
const welcome = async (page, { mark = '', tools = [], apps = [], tg = false, says = '' } = {}) => {
  const posted = [], sent = [];
  await seedToken(page); await useState(page, 'hosted');
  const H = STATES.hosted.api;
  await page.route('**/api/state', (r) => r.fulfill({ json: { ...H['/api/state'], welcome: mark } }));
  await page.route('**/api/orch', (r) => (r.request().method() === 'GET' ? r.fulfill({ json: { ...H['/api/orch'], hasTg: tg, tgAllow: tg ? '12345' : '' } }) : r.fallback()));
  await page.route('**/api/tools', (r) => r.fulfill({ json: { count: tools.length, tools: tools.map((name) => ({ name, description: '', group: 'registry' })) } }));
  await page.route('**/api/connectors', (r) => r.fulfill({ json: { ...H['/api/connectors'], configured: apps, says, discovered: {} } }));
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
  const { posted } = await welcome(page, { tg: true, says: ' notion__search\n', apps: [{ name: 'notion', type: 'notion', prov: 'any', kind: 'mcp', url: 'https://mcp.notion.com/mcp', dev: 1, appr: 1, hasOauth: true, auth: 1, en: 1 }] });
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
  await expect(page.locator('#dashUpd')).toBeAttached();
  await expect.poll(() => page.locator('#devtiles').innerHTML()).not.toBe('');
  await expect(page.locator('#welcome')).toBeHidden();
});

test('a device has no welcome card', async ({ page }) => {
  await start(page);
  await expect(page.locator('#dashUpd')).toBeAttached();
  await expect.poll(() => page.locator('#devtiles').innerHTML()).not.toBe('');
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

// ---- Connected apps: a list of apps in plain words, the details of one after a tap
const known = (id, name, providers, kind, desc, o = {}) => ({ id, name, providers, kind, desc, docs: id, cred: 'Token', ...o });
const APPS = [known('github', 'GitHub', 'openai,anthropic,mistral', 'mcp', 'Issues and pull requests.'), known('gmail', 'Gmail', 'openai,mistral', 'connector', 'Read and draft email.', { mcid: 'gmail' }),
  known('gcal', 'Google Calendar', 'openai,mistral', 'connector', 'See your day.', { mcid: 'google_calendar' }), known('notion', 'Notion', 'mistral,openai,anthropic', 'mcp', 'Find and write pages.', { mcid: 'notion' }),
  known('slack', 'Slack', 'mistral', 'mcp', 'Read and post messages.', { mcid: 'slack' }), known('linear', 'Linear', 'openai,anthropic,mistral', 'mcp', 'Issues and projects.', { mcid: 'linear' }),
  known('web_search', 'Web Search (Mistral built-in)', 'mistral', 'builtin', 'Hosted web search.')];
const apps = async (page, over = {}) => {
  await seedToken(page); await useState(page, 'hosted');
  const body = { configured: [], known: APPS, keyed: { cumulo: true }, host: 'cumulo', headNow: 'cumulo', mistralTools: 0, discovered: {}, ...over };
  await page.route('**/api/connectors', (r) => (r.request().method() === 'GET' ? r.fulfill({ json: body }) : r.fulfill({ json: { ok: true } })));
  await openApp(page);
  await page.evaluate(() => _goSub('connectors'));
  await expect(page.locator('#cc_notion_tile')).toBeVisible();
};
// What a person reads there without a tap.
const words = (page) => page.locator('#subpane-connectors').evaluate((e) => [...e.children].filter((c) => c.id !== 'tgGroup' && c.offsetParent).map((c) => c.innerText).join('\n'));

test('Connected apps: a fresh instance shows a list of apps in plain words, nothing to fill in before a tap', async ({ page }, info) => {
  await apps(page);
  expect((await words(page)).match(/connector|\bMCP\b|AI tab|built-in|sessions|cumulo are/gi) || []).toEqual([]);
  await expect(page.locator('#conncards :is(input,select,ol)').filter({ visible: true })).toHaveCount(0);
  await expect(page.locator('#conncards .badge').filter({ visible: true })).toHaveCount(0);
  if (info.project.name === 'phone') expect(await page.evaluate(() => document.documentElement.scrollHeight)).toBeLessThan(1000);
});

test('Connected apps: a tap shows the next step, a second one the technical part, and both stay open when the list is read again', async ({ page }) => {
  await apps(page);
  const card = page.locator('#cc_notion_tile');
  await card.locator('summary').first().click();
  await expect(card).toContainText('Add a Mistral key');
  await expect(card.getByRole('button', { name: 'Save', exact: true })).toBeVisible();
  await expect(page.locator('#cc_notion_prov')).toBeHidden();
  await card.locator('summary', { hasText: 'Technical details' }).click();
  await expect(page.locator('#cc_notion_prov')).toBeVisible();
  await page.evaluate(() => loadConnectors());
  await page.waitForTimeout(300);
  await expect(page.locator('#cc_notion_prov')).toBeVisible();
  await expect(page.locator('#cc_slack_tile').getByRole('button', { name: 'Save', exact: true })).toBeHidden();
});

test('Connected apps: what is connected stands first with its state, also an account the Mistral key reaches', async ({ page }) => {
  const found = { name: 'mail_example', id: 'i1', title: 'Example Mail', protocol: 'mcp', visibility: 'shared_global', checked: true, tools: 7, readOnly: 3, marksRead: true,
    marks: [{ name: 'list_messages', noArgs: true }], accounts: [{ cred: 'c1', title: 'household@example.test', scope: 'user', default: true, state: 'answers', end: 200, handle: '', note: '' }] };
  await apps(page, { keyed: { cumulo: true, mistral: true }, configured: [{ name: 'notion', type: 'notion', prov: 'mistral', kind: 'connector', cid: 'notion', en: 1, auth: 1 }],
    discovered: { mistral: { provider: 'mistral', phase: 'idle', checked: 1, total: 1, connected: 1, accounts: 1, refreshed: 1767000000, stopped: '', share: false, connectors: [found] } } });
  await expect(page.locator('#conncards details').first()).toHaveAttribute('id', 'cc_notion_tile');
  await expect(page.locator('#cc_notion_tile > summary')).toContainText('On');
  const mail = page.locator('#conndisc details', { hasText: 'Example Mail' });
  await expect(mail.locator('summary')).toContainText('1 account answers');
  await expect(mail.getByRole('button', { name: 'Check', exact: true })).toBeHidden();
  await mail.locator('summary').click();
  await expect(mail.getByRole('button', { name: 'Check', exact: true })).toBeVisible();
});

test('AI on a phone: who answers now and its models; keys and the rest stand under More', async ({ page }, info) => {
  await phone({ page }, info); await start(page);
  await page.evaluate(() => openTopic('ai'));
  await expect(page.locator('#aiNow')).toContainText('Anthropic');
  await expect(page.locator('#orchM_anthropic')).toBeVisible();
  await expect(page.locator('#provs :is(input,button)').filter({ visible: true })).toHaveCount(0);
  await expect(page.locator('#orchM_openai')).toBeHidden();
  for (const gone of ['#custBase', '#orchHost']) expect(await page.locator(gone).evaluate((e) => !!e.closest('.tcut'))).toBe(true);
  await page.locator('#aiKeys').click();
  await expect(page.locator('#topicTitle')).toHaveText('Use my own keys');
  await expect(page.locator('#key_openai')).toBeVisible();
});

test('AI on a phone without a key says so, and leads to where one is given', async ({ page }, info) => {
  await phone({ page }, info); await start(page, 'nokey');
  await page.locator('.tab[data-p=settings]').click();
  await expect(page.locator('#pane-settings [data-t=ai] small')).toHaveText('No key yet');
  await page.locator('#pane-settings [data-t=ai]').click();
  await expect(page.locator('#aiNow')).toContainText('No key yet');
  await page.locator('#aiKeys').click();
  await expect(page.locator('#key_cumulo')).toBeVisible();
});

// ---- Finding the way: back, reload, search, a screen reader, a turned tablet
const list = (page, k) => page.locator(`#pane-settings [data-t=${k}]`);
test('the back gesture goes one screen back, and a reload opens the same one', async ({ page }, info) => {
  await phone({ page }, info); await start(page);
  const url = page.url();
  await page.locator('.tab[data-p=settings]').click();
  await list(page, 'skills').click();
  await expect(page.locator('#topicTitle')).toBeFocused();
  await page.goBack();
  await expect(page.locator('#pane-settings')).toBeVisible();
  await expect(list(page, 'skills')).toBeFocused();
  await list(page, 'routines').click();
  await page.reload();
  await expect(page.locator('#topicTitle')).toHaveText('Routines');
  await expect(page.locator('#subpane-routines')).toBeVisible();
  await page.locator('#topicBack').click();
  await expect(page.locator('#pane-settings')).toBeVisible();
  await page.goBack();
  await expect(page.locator('#pane-dash')).toBeVisible();
  expect(page.url()).toBe(url);
});

test('a screen reader hears the title of a topic, the chosen tab and the chosen answer', async ({ page }, info) => {
  await phone({ page }, info); await start(page);
  await page.locator('.tab[data-p=settings]').click();
  await expect(page.locator('.tab.mset')).toHaveAttribute('aria-current', 'page');
  await expect(page.locator('.tab[data-p=home]')).not.toHaveAttribute('aria-current', /.*/);
  await list(page, 'spend').click();
  await expect(page.getByRole('heading', { name: 'Spending', level: 1 })).toBeVisible();
  await page.route('**/api/state', (r) => r.fulfill({ json: { ...STATES.cumulo.api['/api/state'], needsOnboarding: true, sta: true, staIp: '192.0.2.10' } }));
  await page.goto('/?onboard=provider');
  const own = page.locator('#onb_how button', { hasText: 'Use my own keys' });
  await expect(own).toHaveAttribute('aria-pressed', 'false');
  await own.click();
  await expect(own).toHaveAttribute('aria-pressed', 'true');
});

test('a finger finds the search in Settings, and Safety opens its topic', async ({ page }, info) => {
  await phone({ page }, info); await start(page);
  await page.locator('.tab[data-p=settings]').click();
  await page.locator('#setSearch').click();
  await page.locator('#searchInput').fill('safety');
  await page.locator('.sresult', { hasText: 'Safety' }).first().click();
  await expect(page.locator('#topicTitle')).toHaveText('People and safety');
  await expect(page.locator('#subpane-safety')).toBeVisible();
  await expect(page.locator('.subtabs')).toBeHidden();
});

test('a tablet that is turned keeps its place', async ({ page }, info) => {
  await phone({ page }, info); await start(page);
  await page.setViewportSize({ width: 820, height: 1180 });
  await page.locator('.tab[data-p=settings]').click();
  await page.setViewportSize({ width: 1180, height: 820 });
  await expect(page.locator('#pane-settings')).toBeHidden();
  await expect(page.locator('.tab[data-p=assistant]')).toHaveClass(/\bon\b/);
  await page.setViewportSize({ width: 820, height: 1180 });
  await expect(page.locator('#topicHead')).toBeVisible();
  await page.evaluate(() => openTopic('name'));
  await page.setViewportSize({ width: 1180, height: 820 });
  await expect(page.locator('.tab[data-p=device]')).toHaveClass(/\bon\b/);
  await expect(page.locator('#pane-dash')).toBeHidden();
});

// ---- What a row and a screen say
test('the rows say what is true: money spent, what is on, the saved name', async ({ page }, info) => {
  await phone({ page }, info); await start(page);
  await expect(page.locator('#homeSpent')).toContainText('$6.40~ of $20 this month');
  await page.locator('.tab[data-p=settings]').click();
  await expect(list(page, 'spend').locator('small')).toContainText('$6.40~ of $20 this month');
  await expect(list(page, 'abil').locator('small')).toHaveText(/^\d+ on$/);       // asked for when the list opens
  await expect(list(page, 'skills').locator('small')).toHaveText(/^\d+ skills?$/);
  await expect(list(page, 'routines').locator('small')).toHaveText(/^\d+ routines?$/);
  const saved = await list(page, 'name').locator('small').innerText();
  await list(page, 'name').click();
  await page.locator('#devName').fill('Not saved');
  await page.locator('#topicBack').click();
  await page.waitForTimeout(3500);
  await expect(list(page, 'name').locator('small')).toHaveText(saved);
  await list(page, 'spend').click();
  await expect(page.locator('#spTop')).toContainText('$6.40~ of $20 this month');
  expect((await page.locator('#spTop').boundingBox()).y).toBeLessThan(200);
});

test('Name and connection opens on the name: the groups are folded and no sign-in code stands open', async ({ page }, info) => {
  await phone({ page }, info); await start(page);
  await page.evaluate(() => openTopic('name'));
  await expect(page.locator('#devName')).toBeVisible();
  for (const shut of ['#idToken', '#cxToken', '#cloudPair']) await expect(page.locator(shut)).toBeHidden();
  await page.locator('#idGroup > summary').click();
  await expect(page.locator('#idToken')).toBeVisible();
});

test('long words leave the price table inside the screen on a small tablet', async ({ page }, info) => {
  await phone({ page }, info); await start(page);
  for (const [width, height] of [[768, 1024], [740, 360]]) {
    await page.setViewportSize({ width, height });
    await page.evaluate(() => openTopic('spend'));
    await expect(page.locator('#priceRows button').first()).toBeVisible();
    await page.evaluate((w) => document.querySelectorAll('#priceRows button').forEach((b, i) => { b.textContent = w[i % 2 * 2]; }), LONG);
    const over = await page.evaluate(() => [...document.querySelectorAll('#priceRows *')].filter((e) => e.getBoundingClientRect().right > document.querySelector('#pricesSec').getBoundingClientRect().right + 1).length);
    expect(over, `${width} px`).toBe(0);
  }
});

// A sentence names a place by a word that stands on both sizes: a phone has no "Assistant" and no "Device" page.
test('no sentence of the page names a place that is gone', async ({ page }) => {
  await start(page);
  const js = await page.evaluate(async () => (await Promise.all([...document.scripts].map((s) => (s.src ? fetch(s.src).then((r) => r.text()) : s.textContent)))).join('\n') + document.documentElement.outerHTML);
  expect(js.match(/.{0,40}(Assistant (>|→|&gt;|&rarr;) |under (Assistant|Models|Usage|Connectors)\b|on the AI tab|Memory > |(Memory|Models|Usage|Connectors) (page|tab)\b).{0,40}/g) || []).toEqual([]);
});

// ---- The welcome card keeps up with the instance
test('the examples come by themselves once a new instance was told its abilities', async ({ page }) => {
  test.setTimeout(60_000);
  const told = ABILITIES.hosted;
  let wait = true;
  await welcome(page, { tools: ['pdf_write'] });
  await page.route('**/api/abilities', (r) => r.fulfill({ json: wait ? { abilities: told.abilities.map((a) => ({ ...a, on: true, state: 'not_told', now: '' })) } : told }));
  await page.reload();
  await expect(page.locator('#welWorks')).toContainText('getting ready');
  await expect(page.locator('#welcome button', { hasText: 'Search the web' })).toHaveCount(0);
  wait = false;
  await expect(page.locator('#welcome button', { hasText: 'Search the web' })).toBeVisible({ timeout: 15_000 });
  await expect(page.locator('#welWorks')).not.toContainText('getting ready');
});

test('without a key the card promises nothing and leads to the choice of the AI', async ({ page }) => {
  await seedToken(page); await useState(page, 'hosted');
  const H = STATES.hosted.api, off = (o) => Object.fromEntries(Object.entries(o).map(([k, v]) => [k, { ...v, hasKey: false, verify: undefined }]));
  await page.route('**/api/state', (r) => r.fulfill({ json: { ...H['/api/state'], welcome: '' } }));
  await page.route('**/api/orch', (r) => r.fulfill({ json: { ...H['/api/orch'], orchHost: '', orchHostEff: 'mistral', providers: off(H['/api/orch'].providers) } }));
  await page.route('**/api/abilities', (r) => r.fulfill({ json: { abilities: ABILITIES.hosted.abilities.map((a) => ({ ...a, on: true, state: 'no_key', now: '' })) } }));
  await page.route('**/api/tools', (r) => r.fulfill({ json: { count: 1, tools: [{ name: 'pdf_write', description: '', group: 'registry' }] } }));
  await openApp(page);
  await expect(page.locator('#welcome button', { hasText: 'Choose the AI' })).toBeVisible();
  await expect(page.locator('#welcome')).not.toContainText('These work already');
  await expect(page.locator('#welcome button', { hasText: 'Make a PDF' })).toHaveCount(0);
  await page.locator('#welcome button', { hasText: 'Choose the AI' }).click();
  await expect(page.locator('#subpane-llm')).toBeVisible();
});

test('"Connect an app" ticks itself during the visit, when the app has answered', async ({ page }) => {
  const apps = [];
  await welcome(page, { apps, says: ' notion__search\n' });
  const step = page.locator('#welcome button', { hasText: 'Connect an app' });
  await expect(step).not.toContainText('✓');
  await step.click();
  await expect(page.locator('#conncards')).toBeVisible();
  // One that Mistral offers and nobody signed in to is no account (E2-CURB).
  apps.push({ name: 'gcal', type: 'gcal', prov: 'mistral', kind: 'connector', cid: 'google_calendar', en: 1, auth: 1 });
  await page.evaluate(() => loadConnectors());
  await expect(step).not.toContainText('✓');
  apps.push({ name: 'notion', type: 'notion', prov: 'any', kind: 'mcp', url: 'https://mcp.notion.com/mcp', dev: 1, appr: 1, hasOauth: true, auth: 1, en: 1 });
  await page.evaluate(() => loadConnectors());
  await page.locator('.tab[data-p=home]').click();
  await expect(step).toContainText('✓');
});

test('the Telegram step leads to where a person is approved', async ({ page }, info) => {
  await welcome(page);
  await page.locator('#welcome summary').click();
  await page.locator('#welcome li a[href="#"]').click();
  await expect(page.locator('#tgGroup')).toHaveAttribute('open', '');
  await expect(page.locator('#tgReady')).toContainText('No bot connected yet');
  if (info.project.name === 'phone') await expect(page.locator('#topicTitle')).toHaveText('People and safety');
});

test('Home on a phone: a greeting, what was spent, shortcuts; the system part after a tap, or by itself while something does not work', async ({ page }, info) => {
  await phone({ page }, info);
  let degraded = 0;
  await start(page);
  await page.route('**/api/health', (r) => r.fulfill({ json: { ok: 1, degraded, absent: 0, components: [{ label: 'Provider', state: degraded ? 'degraded' : 'ok', detail: 'Anthropic' }] } }));
  await page.evaluate(() => loadHealth());
  await expect(page.locator('#homeHi')).toHaveText(/^Good (morning|afternoon|evening)$/);
  await expect(page.locator('#homeSpent')).toContainText('this month');
  for (const shut of ['#devtiles', '#info', '#healthpanel', '#homeJobs']) await expect(page.locator(shut)).toBeHidden();
  degraded = 1;
  await page.evaluate(() => loadHealth());
  await expect(page.locator('#healthlist [data-fix=llm]')).toBeVisible();
  await expect(page.locator('#devtiles')).toBeHidden();
  await page.locator('#homeSys').click();
  await expect(page.locator('#homeSys')).toHaveAttribute('aria-expanded', 'true');
  await expect(page.locator('#devtiles')).toBeVisible();
});

test('"Abilities > Tool use" is a way a phone has too', async ({ page }, info) => {
  await phone({ page }, info); await start(page);
  await page.evaluate(() => openTopic('abil'));
  await page.locator('#abTech').click();
  await expect(page.locator('#topicTitle')).toHaveText('Technical');
  await expect(page.locator('#advSec summary', { hasText: 'Tool use' })).toBeVisible();
});
