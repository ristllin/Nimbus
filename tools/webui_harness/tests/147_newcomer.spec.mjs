// Lane E2-CURB: what somebody who never used an AI service reads on a Virtual Nimbus and on a device: no key, the connected
// apps, a sign-in that was refused, the words on Home, Spending and in Chat. Every answer below is the service's own shape.
import { test, expect } from './_test.mjs';
import { seedToken, openApp, goPage } from './_helpers.mjs';
import { STATES, useState, show } from './_states.mjs';

test.afterEach(async ({ page }) => { await page.unrouteAll({ behavior: 'ignoreErrors' }); });
const isPhone = (info) => info.project.name === 'phone';
// A state with some answers changed, and what the page posts.
async function start(page, name, over = {}) {
  const st = STATES[name];
  await seedToken(page);
  await useState(page, { ...st, abilities: st.abilities || name, api: { ...st.api, ...over } });
  const posts = [];
  await page.route('**/api/**', async (r) => {
    const q = r.request();
    if (q.method() !== 'POST') return r.fallback();
    posts.push([new URL(q.url()).pathname, new URLSearchParams(q.postData() || '')]);
    return r.fulfill({ json: { ok: true } });
  });
  await openApp(page);
  return posts;
}
const ai = async (page, info) => {
  if (!isPhone(info)) return show(page, 'assistant-llm', false);
  await goPage(page, 'settings');
  await page.locator('#pane-settings [data-t=ai]').click();
};
const conns = (name, over) => ({ '/api/connectors': { ...STATES[name].api['/api/connectors'], ...over } });
const found = (o = {}) => ({ mistral: { provider: 'mistral', phase: 'idle', checked: 1, total: 1, connected: 1, accounts: 1, refreshed: 1798800000, stopped: '', share: false,
  connectors: [{ name: 'gmail', id: 'id-gmail', title: 'Gmail', protocol: 'mcp', visibility: 'shared_global', checked: true, tools: 9, readOnly: 4,
    accounts: [{ cred: 'c1', title: 'household@example.test', scope: 'user', default: true, state: 'answers', handle: '', note: '', end: 200 }] }], ...o } });
const KNOWN = [
  { id: 'gmail', name: 'Gmail', providers: 'mistral,openai', kind: 'connector', cid: 'connector_gmail', cred: 'Token', desc: 'Read and search your mail.', docs: 'gmail' },
  { id: 'outlook', name: 'Outlook', providers: 'mistral', kind: 'connector', cid: '', cred: 'None', desc: 'Read your Outlook mail and calendar.', docs: 'outlook' },
  { id: 'todoist', name: 'Todoist', providers: 'any', kind: 'mcp', cid: '', cred: '', desc: 'Find, add, and complete tasks.', docs: 'todoist', url: 'https://ai.todoist.net/mcp', signin: true },
  { id: 'github', name: 'GitHub', providers: 'openai,anthropic,mistral', kind: 'mcp', cid: '', cred: 'Token', desc: 'Issues and pull requests.', docs: 'github', url: 'https://api.githubcopilot.com/mcp/' }];

for (const state of ['hosted_nokey', 'nokey']) {
  test(`${state}: every place says that a key is missing, and the first step is the AI`, async ({ page }, info) => {
    await start(page, state);
    await expect.poll(() => page.evaluate(() => hasAi())).toBe(false);
    if (isPhone(info)) {
      await goPage(page, 'settings');
      await expect(page.locator('#pane-settings [data-t=ai] small')).toHaveText('No key yet');
    }
    if (state === 'hosted_nokey') {
      await goPage(page, 'home');
      await expect(page.locator('#welcome')).toBeVisible();
      await expect(page.locator('#welSteps > *').first()).toHaveText('Choose the AI');
      await expect(page.locator('#welSteps')).not.toContainText('lighthouse');
      await expect(page.locator('#welSteps')).not.toContainText('coffee');
      await expect(page.locator('#welWorks')).toHaveText('Your assistant needs an AI service before it can answer.');
    }
    if (state === 'nokey') {   // no Welcome card on a device: Home's own list and its first button say it
      await goPage(page, 'home');
      const p = page.locator('#healthlist .row', { hasText: 'Providers' });
      await expect(p).toContainText('needs a look');
      await expect(p).toContainText('No key yet, so the assistant cannot answer.');
      await expect(p.locator('a')).toContainText('Choose the AI');
      await expect(page.locator('#homeAi')).toHaveCSS('order', '-1');   // before the others
    }
    await ai(page, info);
    await expect(page.locator('#aiNow')).toHaveText('No key yet, so the assistant cannot answer.');
    await expect(page.locator('#key_cumulo')).toBeVisible();
    await expect(page.locator('#prov_cumulo button', { hasText: 'Save & Verify' })).toBeVisible();
    await expect(page.locator('#prov_cumulo')).toContainText('app.cumulo-nimbus.ai');
    await expect(page.locator('#prov_cumulo')).toContainText('add credit');
    await expect(page.locator('#kinfo_openai')).toBeEmpty();
    if (isPhone(info)) for (const late of ['.mdls', 'button >> text=Clear']) await expect(page.locator('#prov_cumulo').locator(late)).toBeHidden();   // nothing to choose or clear yet
    await show(page, 'assistant-connectors', false);
    await expect(page.locator('#connhost')).toHaveText('No key yet, so the assistant cannot answer.');
  });
}

test('with a key nothing says that one is missing, and the balance is named', async ({ page }, info) => {
  await start(page, 'hosted');
  await ai(page, info);
  await expect(page.locator('#aiNow')).toContainText('The assistant runs on Cumulo Nimbus, paid from one balance.');
  await expect(page.locator('body')).not.toContainText('everything included');
  if (isPhone(info)) await expect(page.locator('#key_cumulo')).toBeHidden();
});

test('a message sent without a key stays in the chat', async ({ page }) => {
  await start(page, 'hosted_nokey');
  await page.route('**/api/chat**', (r) => r.fulfill({ json: r.request().method() === 'POST' ? { ok: true, turn: 7 }
    : { reply: 'Your assistant has no AI service yet. Add a Cumulo key under AI on your Virtual Nimbus page, then write here again.', done: true } }));
  await goPage(page, 'chat');
  await page.locator('#chatInput').fill('Hello, who are you?');
  await page.locator('#chatSend').click();
  await expect(page.locator('#chatLog')).toContainText('no AI service yet');
  await page.waitForTimeout(1600);   // the history is read again 0.9 s after an answer
  await expect(page.locator('#chatLog')).toContainText('Hello, who are you?');
  await expect(page.locator('#chatLog')).toContainText('no AI service yet');
});

test('once a key is there, the message sent without one no longer stands below every new answer', async ({ page }) => {
  await start(page, 'hosted_nokey');
  let orch = STATES.hosted_nokey.api['/api/orch'], reply = 'Your assistant has no AI service yet.', rows = [];
  await page.route('**/api/orch', (r) => r.request().method() === 'POST' ? r.fulfill({ json: { ok: true } }) : r.fulfill({ json: orch }));
  await page.route('**/api/chat**', (r) => r.fulfill({ json: r.request().method() === 'POST' ? { ok: true, turn: 7 } : { reply, done: true } }));
  await page.route('**/api/mem/episodic**', (r) => r.fulfill({ json: { total: rows.length, messages: rows } }));
  await goPage(page, 'chat');
  const says = async (words) => { await page.locator('#chatInput').fill(words); await page.locator('#chatSend').click(); };
  await says('Hello, who are you?');
  await expect(page.locator('#chatLog')).toContainText('no AI service yet');
  await page.waitForTimeout(1600);
  await expect(page.locator('#chatLog')).toContainText('Hello, who are you?');
  orch = STATES.hosted.api['/api/orch'];
  await page.evaluate(() => loadOrch());
  await expect.poll(() => page.evaluate(() => hasAi())).toBe(true);
  reply = 'I am Nimbus.';
  const row = (id, role, text) => ({ id, session: 'web', channel: 'web', kind: 'message', role, text, tags: '' });
  rows = [row('m0000012', 'assistant', reply), row('m0000011', 'user', 'And now?')];
  await says('And now?');
  await expect(page.locator('#chatLog')).toContainText(reply);
  await page.waitForTimeout(1600);
  await expect(page.locator('#chatLog')).not.toContainText('no AI service yet');
  expect((await page.locator('#chatLog').innerText()).trim().split('\n').pop()).toContain(reply);
});

// A key the service refused, and no other one that works: no place says that all is well, and the box to correct it is there.
const refused = (o = {}) => { const a = STATES.hosted.api['/api/orch'], none = STATES.hosted_nokey.api['/api/orch'].providers;
  return { '/api/orch': { ...a, providers: { ...none, cumulo: { ...a.providers.cumulo, verify: 0, vts: 1798800000, vfyReason: '' }, ...o } } }; };
test('a refused key: every place says so, and the key box is there', async ({ page }, info) => {
  await start(page, 'hosted', { ...refused(), '/api/state': { ...STATES.hosted.api['/api/state'], welcome: '' },
    '/api/health': { ok: 1, degraded: 0, components: [{ key: 'provider', label: 'Provider', state: 'ok', detail: 'Cumulo Nimbus' }] } });
  const says = 'Cumulo Nimbus refused your key, so the assistant cannot answer.';
  await goPage(page, 'home');
  await expect(page.locator('#welWorks')).toHaveText(says);
  await expect(page.locator('#welSteps > *').first()).toHaveText('Choose the AI');
  await expect(page.locator('#healthpanel')).not.toContainText('everything works', { useInnerText: true });
  await expect(page.locator('#healthlist .row', { hasText: 'Provider' })).toContainText(says);
  if (isPhone(info)) {
    await goPage(page, 'settings');
    await expect(page.locator('#pane-settings [data-t=ai] small')).toHaveText('Key refused');
  }
  await ai(page, info);
  await expect(page.locator('#aiNow')).toHaveText(says);
  await expect(page.locator('#key_cumulo')).toBeVisible();
  await expect(page.locator('#prov_cumulo button').first()).toBeVisible();
});

test('a refused key beside one that works: the other one answers, so nothing is missing', async ({ page }, info) => {
  await start(page, 'hosted', refused({ mistral: STATES.hosted.api['/api/orch'].providers.mistral }));
  await expect.poll(() => page.evaluate(() => !!headNow())).toBe(true);
  expect(await page.evaluate(() => hasAi())).toBe(true);
});

for (const [name, first, saved, verdict, said] of [
  ['a refused one', 'hosted_nokey', 'cumulo', 0, 'Saved, but Cumulo Nimbus refused this key.'],
  ['a good one', 'hosted_nokey', 'cumulo', 1, 'Saved. Cumulo Nimbus answers.'],
  ['a refused one of another service', 'hosted', 'mistral', 0, 'Saved, but Mistral refused this key. Cumulo Nimbus answers.']]) {
  test(`what the page says of a key that was just saved: ${name}`, async ({ page }, info) => {
    await start(page, first);
    const before = STATES[first].api['/api/orch'], full = STATES.hosted.api['/api/orch'];
    let now = before;
    const as = (o) => ({ ...full, providers: { ...before.providers, [saved]: { ...full.providers.cumulo, label: before.providers[saved].label, keyField: undefined, ...o } } });
    await page.route('**/api/orch', (r) => { if (r.request().method() === 'POST') now = as({ verify: -1, vts: 0 }); return r.fulfill({ json: r.request().method() === 'POST' ? { ok: true } : now }); });
    await page.route('**/api/verify', (r) => { setTimeout(() => { now = as({ verify: verdict, vts: 1798800001 }); }, 1500); return r.fulfill({ json: { ok: true } }); });
    await page.evaluate(() => { window.__t = []; new MutationObserver(() => { const x = document.getElementById('toast').textContent; if (x && window.__t.at(-1) !== x) window.__t.push(x); })
      .observe(document.getElementById('toast'), { childList: true, characterData: true, subtree: true }); });
    await page.evaluate((p) => { document.getElementById('key_' + p).value = p === 'cumulo' ? 'cumulo_sk_test_newcomer' : 'example-key-for-the-test-only-00'; saveAndVerify(p); }, saved);
    await expect(page.locator('#toast')).toHaveText(said, { timeout: 9000 });
    const all = await page.evaluate(() => window.__t);
    if (verdict === 0 && saved === 'cumulo') expect(all.join('|')).not.toContain('answers');   // not for a moment
    if (verdict === 0) await expect(page.locator(`#pmsg_${saved}`)).toContainText('Check that you copied all of it');
  });
}

test('the line under the chat box names what the assistant reads', async ({ page }, info) => {
  await start(page, 'hosted');
  await goPage(page, 'chat');
  if (isPhone(info)) return;
  await expect(page.locator('#chatTypes')).toContainText('Word, Excel, PowerPoint');
  await expect(page.locator('#chatTypes')).toContainText('PDF');
  await expect(page.locator('#chatTypes')).not.toContainText('sub-agent');
});

test('the raw box sends its entries as a change by name, one or several', async ({ page }) => {
  const posts = await start(page, 'own');
  await show(page, 'assistant-connectors', false);
  await page.evaluate(() => { document.getElementById('connRaw').open = true; });
  await expect(page.locator('#connRaw')).toContainText('every other app stays');
  const one = '{"name":"home","prov":"","kind":"mcp","url":"https://tools.example.test/mcp","dev":1,"en":1}';
  await page.locator('#connBlob').fill(one);
  await page.locator('#connRaw button').click();
  await expect.poll(() => posts.filter(([p]) => p === '/api/connectors').length).toBe(1);
  expect(posts[0][1].get('patch')).toBe(one);
  expect(posts[0][1].get('blob')).toBe(null);
});

test('who answers: Cumulo can be chosen, and a saved key says who does', async ({ page }, info) => {
  const posts = await start(page, 'hosted');
  await show(page, 'assistant-llm', false);
  await page.evaluate(() => { document.querySelectorAll('#subpane-llm details').forEach((d) => { d.open = true; }); });
  await expect(page.locator('#orchHost option[value=cumulo]')).toHaveText('Cumulo Nimbus');
  await expect(page.locator('#orchHost option[value=cumulo]')).toBeEnabled();
  await expect(page.locator('#orchHost option[value=zai]')).toHaveCount(0);
  await page.evaluate(() => { document.querySelectorAll('.tcut').forEach((e) => e.classList.remove('tcut')); });
  await page.evaluate(() => { const k = document.getElementById('key_mistral'); k.value = 'example-key-for-the-test-only-00'; saveAndVerify('mistral'); });
  await expect.poll(() => posts.some(([p, b]) => p === '/api/orch' && b.get('mistKey'))).toBe(true);
  await expect(page.locator('#toast')).toHaveText('Saved. Cumulo Nimbus answers.');
});

test('a Mistral app leads to the accounts found with the key, and promises reading only', async ({ page }) => {
  await start(page, 'hosted', conns('hosted', { known: KNOWN, configured: [], keyed: { cumulo: true }, discovered: {} }));
  await show(page, 'assistant-connectors', false);
  const card = page.locator('#cc_gmail_tile');
  await card.locator('> summary').click();
  await expect(card.locator('ol li').first()).toContainText('Add a Mistral key');
  await expect(card).toContainText('Connect your account in Mistral Studio');
  await expect(card).toContainText('Press Refresh');
  await expect(card).toContainText('The assistant can read there and change nothing.');
  await expect(card.locator('#cc_gmail_en')).toBeHidden();
  await expect(card.getByRole('button', { name: 'Save', exact: true })).toBeHidden();
  await expect(card).not.toContainText('made on a computer');
  await card.locator('details', { hasText: 'Set up by hand' }).locator('summary').first().click();
  await expect(card).toContainText('Mistral runs all of its tools without asking you');
  await expect(card.locator('#cc_gmail_en')).toBeVisible();
  await page.locator('#cc_outlook_tile > summary').click();
  await expect(page.locator('#cc_outlook_tile')).toContainText('The assistant can read there and change nothing.');
});

test('found already: no steps are left; set up by hand: the card stays and says what Mistral does', async ({ page }) => {
  await start(page, 'hosted', conns('hosted', { known: KNOWN, configured: [{ name: 'outlook', type: 'outlook', prov: 'mistral', kind: 'connector', cid: 'outlook', en: 1, ws: 'ok', auth: 1, byHand: true }],
    keyed: { cumulo: true, mistral: true }, discovered: found() }));
  await show(page, 'assistant-connectors', false);
  await page.locator('#cc_gmail_tile > summary').click();
  await expect(page.locator('#cc_gmail_tile')).toContainText('Already reached through your Mistral key above.');
  await expect(page.locator('#cc_gmail_tile ol')).toHaveCount(0);
  await page.locator('#cc_outlook_tile > summary').click();
  await expect(page.locator('#cc_outlook_tile')).toContainText('Mistral runs all of its tools without asking you, also those that send or change something.');
  await expect(page.locator('#cc_outlook_en')).toBeChecked();
});

test('the line above the apps and the switch say what happens, in the names people read', async ({ page }) => {
  await start(page, 'hosted', conns('hosted', { known: KNOWN, configured: [], keyed: { cumulo: true, mistral: true }, discovered: found() }));
  await show(page, 'assistant-connectors', false);
  await expect(page.locator('#connhost')).toBeVisible();
  await expect(page.locator('#connhost')).toHaveText('Your assistant runs on Cumulo Nimbus. It uses your apps itself. For an app set up to run at an AI provider, it asks a helper there.');
  await page.evaluate(() => { const o = structuredClone(ORCH); for (const n of ['openai', 'cumulo']) o.providers[n].hasKey = n === 'openai'; o.orchHostEff = o.orchHost = 'openai'; applyOrch(o); });
  await page.route('**/api/connectors', (r) => r.fulfill({ json: { ...STATES.hosted.api['/api/connectors'], host: 'openai', headNow: 'openai', known: KNOWN, configured: [] } }));
  await page.evaluate(() => loadConnectors());   // his own OpenAI key runs such an app by itself
  await expect(page.locator('#connhost')).toHaveText('Your assistant runs on OpenAI. It uses your apps itself. For an app set up to run at another AI provider, it asks a helper there.');
  const box = page.locator('#connshare');
  await expect(box.locator('#connShareSays')).toBeVisible();
  await expect(box.locator('p:visible')).toHaveCount(1);
  await expect(box.getByText('stays in the conversation')).toBeHidden();
  await box.locator('summary').click();
  await expect(box.getByText('stays in the conversation')).toBeVisible();
});

test('a service that refuses the sign-in says so in red, with what to do', async ({ page }) => {
  const own = (o) => ({ prov: '', kind: 'mcp', en: 1, dev: 1, appr: 1, byHand: true, auth: 0, ...o });
  await start(page, 'hosted', conns('hosted', { known: KNOWN, says: '', configured: [
    own({ name: 'github', type: 'github', url: 'https://api.githubcopilot.com/mcp/', hasTok: true }), own({ name: 'todoist', type: 'todoist', url: 'https://ai.todoist.net/mcp', hasOauth: true })] }));
  await show(page, 'assistant-connectors', false);
  const red = await page.evaluate(() => { const e = document.createElement('i'); e.style.color = 'var(--crit)'; document.body.append(e); const c = getComputedStyle(e).color; e.remove(); return c; });
  for (const [id, todo] of [['github', 'Paste a new token and press Save.'], ['todoist', 'Press Sign in again.']]) {
    await expect(page.locator(`#cc_${id}_ps`)).toHaveText('Refused');
    await expect(page.locator(`#cc_${id}_ps`)).toHaveCSS('color', red);
    await page.locator(`#cc_${id}_tile > summary`).click();
    await expect(page.locator(`#cc_${id}_tile`)).toContainText(todo);
  }
});

test('before the sign-in a card offers the sign-in alone', async ({ page }) => {
  await start(page, 'hosted', conns('hosted', { known: KNOWN, configured: [] }));
  await show(page, 'assistant-connectors', false);
  const card = page.locator('#cc_todoist_tile');
  await card.locator('> summary').click();
  await expect(card.getByRole('button', { name: 'Sign in' })).toBeVisible();
  await expect(card.getByRole('button', { name: 'Save', exact: true })).toBeHidden();
  await expect(card.locator('#cc_todoist_en')).toBeHidden();
});

test('good news after a sign-in does not stand in a warning box', async ({ page }) => {
  await start(page, 'hosted');
  await page.route('**/api/connectors/oauth/status', (r) => r.fulfill({ json: { conn: 'todoist', phase: 'connected', who: '' } }));
  await page.evaluate(() => { location.hash = '#connect?state=s&code=c'; connReturn(); });
  await expect(page.locator('#connret')).toContainText('is connected');
  await expect(page.locator('#connret')).not.toHaveClass(/warnbox/);
  await page.route('**/api/connectors/oauth/status', (r) => r.fulfill({ json: { conn: 'todoist', phase: 'failed', error: 'The service said no.' } }));
  await page.evaluate(() => { location.hash = '#connect?state=s&code=c'; connReturn(); });
  await expect(page.locator('#connret')).toContainText('is not connected');
  await expect(page.locator('#connret')).toHaveClass(/warnbox/);
});

test('Home of a Virtual Nimbus: no hardware it has not, no alarm, what waits is named', async ({ page }, info) => {
  await start(page, 'hosted_nokey', { '/api/state': { ...STATES.hosted_nokey.api['/api/state'], asks: 2 } });
  await goPage(page, 'home');
  await expect(page.locator('#homeAsks')).toBeVisible();
  await expect(page.locator('#homeAsks')).toContainText('2 things wait for your answer');
  if (isPhone(info)) await page.locator('#homeSys').click();
  for (const gone of ['Ring', 'Battery', 'Display', 'Audio', 'absent']) await expect(page.locator('#healthpanel')).not.toContainText(gone);
  await expect(page.locator('#devtiles')).toContainText('Assistant');
  await expect(page.locator('#devtiles')).not.toContainText('Orch');
  await expect(page.locator('#devtiles')).not.toContainText('active session');
  await expect(page.locator('#devtiles')).not.toContainText('external power');
  const bar = await page.evaluate(() => { const t = [...document.querySelectorAll('#devtiles .tile')].find((x) => x.textContent.startsWith('Memory')); return parseFloat(t.querySelector('.g i').style.width); });
  expect(bar).toBeLessThan(20);
  await page.locator('#homeAsks button').first().click();
  await expect(page.locator('#pane-chat')).toBeVisible();
});

test('Home of a device: the mode by its name, helpers only while there are some, nothing normal in red', async ({ page }, info) => {
  await start(page, 'own', { '/api/state': { ...STATES.own.api['/api/state'], jobs: 2, asks: 0 } });
  await goPage(page, 'home');
  if (isPhone(info)) await page.locator('#homeSys').click();
  await expect(page.locator('#devtiles')).toContainText('2 helpers at work');
  await expect(page.locator('#homeAsks')).toBeHidden();
  await expect(page.locator('#healthlist')).toContainText('Notifier broker');
  const [r, g] = await page.evaluate(() => { const s = [...document.querySelectorAll('#healthlist .badge')].find((b) => b.textContent === 'not there'); return getComputedStyle(s).color.match(/\d+/g).map(Number); });
  expect(r - g).toBeLessThan(40);   // no red
});

test('Telegram: the first steps lead to the guide', async ({ page }) => {
  await start(page, 'hosted_nokey');
  await goPage(page, 'home');
  await page.locator('#welSteps details summary').click();
  await expect(page.locator('#welSteps details a', { hasText: 'step by step' })).toHaveAttribute('href', 'https://docs.cumulo-nimbus.ai/cloud/virtual-nimbus-telegram');
});
test('Connect an app is ticked only when an account answers', async ({ page }) => {
  const quiet = found({ connectors: [{ ...found().mistral.connectors[0], accounts: [{ cred: 'c1', title: 'a', scope: 'user', default: true, state: 'not checked', handle: '', note: '' }] }] });
  await start(page, 'hosted', { ...conns('hosted', { known: KNOWN, configured: [], discovered: quiet }), '/api/state': { ...STATES.hosted.api['/api/state'], welcome: '' } });
  await goPage(page, 'home');
  const row = page.locator('#welSteps > button').last();
  await expect(row).toHaveText('Connect an app');
  await page.route('**/api/connectors', (r) => r.fulfill({ json: { ...STATES.hosted.api['/api/connectors'], known: KNOWN, configured: [], discovered: found() } }));
  await page.evaluate(() => loadConnectors());
  await expect(row).toHaveText('✓ Connect an app');
});

test('Spending of a Virtual Nimbus shows what it knows, and the word for a credit', async ({ page }) => {
  await start(page, 'hosted');
  await show(page, 'assistant-usage', false);
  await expect(page.locator('#usageTiles')).toContainText('tokens');
  await expect(page.locator('#usageSummary')).toBeHidden();
  await expect(page.locator('#usageChart')).toBeHidden();
  await expect(page.locator('#subpane-usage')).toContainText('1 credit is 0.01 USD');
  await expect(page.locator('#spTop')).toContainText('$6.40');
});

test('Open access is not offered on a Virtual Nimbus; people are approved or declined', async ({ page }, info) => {
  await start(page, 'hosted');
  await show(page, 'assistant-connectors', true);
  await expect(page.locator('#tgPublic')).toBeHidden();
  await expect(page.locator('#subpane-connectors')).not.toContainText('Anyone who finds this bot', { useInnerText: true });
  await expect(page.locator('#tgPending')).toContainText('Decline');
});

test('Approve and Decline are the two words for every answer', async ({ page }, info) => {
  await start(page, 'own');
  await show(page, 'assistant-routines', true);
  await expect(page.locator('#subpane-routines')).toContainText('Decline');
  await show(page, 'assistant-skills', true);
  await expect(page.locator('#skList')).toContainText('Decline');
  const words = await page.evaluate(() => { const b = document.createElement('div'); b._tx = document.createElement('span'); document.body.append(b); _askButtons(b, [9, '5'], Date.now() / 1e3, 'x'); return [...b.querySelectorAll('button')].map((x) => x.textContent); });
  expect(words).toEqual(['Approve', 'Decline']);
  const html = await page.evaluate(() => document.documentElement.innerHTML);
  for (const old of ['>Deny<', '>Drop<', '>Drop it<', '>Run it<']) expect(html).not.toContain(old);
});
