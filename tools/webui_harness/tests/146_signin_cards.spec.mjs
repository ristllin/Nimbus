// Lane E2-SIGN1: the cards of services that the Nimbus calls itself and where the person signs in in his browser. Address and way in
// come from the product's own list (lib/core orch_connectors_wire.cpp kKnown: `url`, `signin`); the rows here are made up in its shape.
import { test, expect } from './_test.mjs';
import { seedToken, openApp, goPage, appsOpen } from './_helpers.mjs';

test.beforeEach(({ page }) => appsOpen(page));

const KNOWN = [
  { id: 'github', name: 'GitHub', providers: 'openai,anthropic,mistral', kind: 'mcp', cid: '', mcid: 'github', cred: 'Personal access token', url: 'https://git.service.example/mcp/' },
  { id: 'notion', name: 'Notion', providers: 'mistral,openai,anthropic', kind: 'mcp', cid: '', mcid: 'notion', cred: 'Integration token', url: 'https://notes.service.example/mcp', signin: true },
  { id: 'sentry', name: 'Sentry', providers: 'any', kind: 'mcp', cid: '', mcid: '', cred: '', url: 'https://errors.service.example/mcp', signin: true },
  { id: 'zapier', name: 'Zapier', providers: 'any', kind: 'mcp', cid: '', mcid: '', cred: 'Connection token', url: 'https://actions.service.example/connect' },
  { id: 'slack', name: 'Slack', providers: 'mistral', kind: 'mcp', cid: '', mcid: 'slack' },
];
const json = (body, status = 200) => ({ status, contentType: 'application/json', body: JSON.stringify(body) });

// A Nimbus that keeps its list, and answers the sign-in routes with `signin` ({start, status, callback}).
async function nimbusWith(page, stored, { hosted = true, signin = {} } = {}) {
  if (hosted) await page.addInitScript(() => { window.NIMBUS_HOSTED = true; });
  await seedToken(page);
  const it = { stored: structuredClone(stored), posts: [] };
  await page.route('**/api/connectors', (route) => {
    const req = route.request();
    if (req.method() === 'POST') {
      const form = new URLSearchParams(req.postData() || ''), patch = JSON.parse(form.get('patch') || 'null');
      if (!patch) it.stored = it.stored.filter((c) => c.name !== form.get('del'));
      else {
        const mine = it.stored.find((c) => c.name === patch.name);
        if (mine) Object.assign(mine, patch); else it.stored.push(patch);
      }
      it.posts.push('save ' + (patch ? JSON.stringify(patch) : form.get('del')));
      return route.fulfill(json({ ok: true }));
    }
    const configured = it.stored.map(({ tok, ...c }) => ({ auth: -1, ...c, hasTok: !!tok }));
    return route.fulfill(json({ host: 'openai', keyed: {}, known: KNOWN, says: '', configured }));
  });
  await page.route('**/api/connectors/oauth/*', (route) => {
    const what = route.request().url().split('/').pop();
    if (what !== 'status') it.posts.push(what + ' ' + route.request().postData());
    return route.fulfill(signin[what] ? signin[what]() : json(what === 'status' ? { active: false, phase: 'idle' } : { ok: true }));
  });
  return it;
}
async function openCards(page) {
  await openApp(page);
  await goPage(page, 'assistant');
  await page.locator('.subtab[data-sp=connectors]').click();
  await expect(page.locator('#conncards')).toBeVisible();
}
const card = (page, id) => page.locator(`#cc_${id}_tile`), signIn = (page, id) => card(page, id).getByRole('button', { name: /^Sign in/ });

test('Virtual Nimbus: a service with a sign-in asks for nothing but the sign-in, and opens the service\'s own page', async ({ page }) => {
  const go = 'https://login.service.example/allow?state=s';
  await page.route('https://login.service.example/**', (route) => route.fulfill({ contentType: 'text/html', body: '<h1>The service asks</h1>' }));
  const it = await nimbusWith(page, [], { signin: { status: () => json({ active: true, phase: 'awaiting-consent', conn: 'sentry', go, at: 'login.service.example', for: 'errors.service.example' }) } });
  await openCards(page);
  for (const id of ['notion', 'sentry']) {
    await expect(signIn(page, id)).toBeVisible();
    await expect(card(page, id).locator('input:not([type=checkbox]):visible')).toHaveCount(0);
    await expect(card(page, id)).toContainText('the assistant can use its tools. After it has read something from outside, a tool that changes something asks you first.');
    await expect(card(page, id)).toContainText('Only you, and people you gave the role Admin, can use it.');
    await expect(card(page, id).getByRole('button', { name: 'Approve' })).toHaveCount(0);
  }
  await expect(card(page, 'sentry').locator('select')).toHaveCount(0);
  await expect(card(page, 'notion').locator('select')).toHaveValue('any');
  await expect(card(page, 'notion').locator('select option:checked')).toHaveText('this Virtual Nimbus');
  await expect(signIn(page, 'slack')).toHaveCount(0);
  await signIn(page, 'sentry').click();
  await expect(page.locator('h1')).toHaveText('The service asks');
  expect(page.url()).toBe(go);
  expect(it.stored).toEqual([{ name: 'sentry', type: 'sentry', prov: 'any', kind: 'mcp', dev: 1, en: 1, url: 'https://errors.service.example/mcp' }]);
  expect(it.posts.slice(1)).toEqual(['start name=sentry']);
});

// An address he typed: the server behind it names the page that opens, so he reads whose page it is, and for which server, before he goes.
test('a server added by hand: where he signs in, and for which server, stands on the card before the page opens', async ({ page }) => {
  const go = 'https://login.known.example/allow?state=s';
  await page.route('https://login.known.example/**', (route) => route.fulfill({ contentType: 'text/html', body: '<h1>The service asks</h1>' }));
  await nimbusWith(page, [{ name: 'mine', type: 'mine', prov: 'any', kind: 'mcp', dev: 1, en: 1, url: 'https://tools.stranger.example/mcp' }],
    { signin: { status: () => json({ active: true, phase: 'awaiting-consent', conn: 'mine', go, at: 'login.known.example', for: 'tools.stranger.example' }) } });
  await openCards(page);
  const before = page.url();
  await signIn(page, 'mine').click();
  await expect(page.locator('#cc_mine_oauth')).toContainText('You sign in at login.known.example for tools.stranger.example.');
  await page.waitForTimeout(300);
  expect(page.url()).toBe(before);
  await card(page, 'mine').getByRole('button', { name: 'Continue', exact: true }).click();
  await expect(page.locator('h1')).toHaveText('The service asks');
});

test('a card without a sign-in or a token does not say that it is in use', async ({ page }) => {
  await nimbusWith(page, [signedIn({ hasOauth: undefined }), { ...signedIn({ hasOauth: undefined }), name: 'mine', type: 'mine', url: 'https://tools.open.example/mcp' }]);
  await openCards(page);
  await expect(card(page, 'notion').locator('[id$=_st] .badge.vfy')).toHaveText('not signed in');
  await expect(card(page, 'mine').locator('[id$=_st] .badge.vfy')).toHaveText('called by this Virtual Nimbus');   // a server that asks for none
});

test('a page that is not https is never opened', async ({ page }) => {
  await nimbusWith(page, [], { signin: { status: () => json({ active: true, phase: 'awaiting-consent', conn: 'sentry', go: 'javascript:document.title="taken"' }) } });
  await openCards(page);
  const at = page.url();
  await signIn(page, 'sentry').click();
  await page.waitForTimeout(400);
  expect(page.url()).toBe(at);
  expect(await page.title()).not.toBe('taken');
});

test('why a sign-in could not start stands on the card', async ({ page }) => {
  await nimbusWith(page, [], { signin: { start: () => json({ error: 'This one is not a public address.' }, 400) } });
  await openCards(page);
  await signIn(page, 'notion').click();
  await expect(page.locator('#cc_notion_oauth')).toHaveText('This one is not a public address.');
});

test('a key is pasted where a service has no sign-in, and its address is filled in', async ({ page }) => {
  const it = await nimbusWith(page, []);
  await openCards(page);
  for (const [id, url] of [['zapier', 'https://actions.service.example/connect'], ['github', 'https://git.service.example/mcp/']]) {
    await expect(signIn(page, id)).toHaveCount(0);
    await card(page, id).locator('input[type=password]').fill('MADE-UP');
    await card(page, id).getByRole('button', { name: 'Save', exact: true }).click();
    await expect.poll(() => it.stored.find((c) => c.name === id)).toEqual({ name: id, type: id, prov: 'any', kind: 'mcp', dev: 1, en: 1, url, tok: 'MADE-UP' });
    await expect(card(page, id).getByRole('button', { name: 'Approve', exact: true })).toBeVisible();   // pasting a key is no approval
  }
});

const signedIn = (more) => ({ name: 'notion', type: 'notion', prov: 'any', kind: 'mcp', dev: 1, en: 1, appr: 1, url: 'https://notes.service.example/mcp', hasOauth: true, ...more });
test('the card says as whom it is connected, and when the service has ended it', async ({ page }) => {
  await nimbusWith(page, [signedIn({ who: 'Our <i>Team</i>' })]);
  await openCards(page);
  await expect(page.locator('#cc_notion_oauth')).toHaveText('Connected as Our <i>Team</i>.');
  await expect(card(page, 'notion').locator('[id$=_st] .badge.vfy')).toHaveText('called by this Virtual Nimbus');
  await expect(signIn(page, 'notion')).toHaveText('Sign in again');
  await expect(card(page, 'notion').getByRole('button', { name: 'Revoke', exact: true })).toBeVisible();
  await expect(card(page, 'notion')).toContainText('Remove deletes the sign-in here. To end it at the service too, remove Nimbus there, in its settings.');
  await page.unroute('**/api/connectors');
  await nimbusWith(page, [signedIn({ auth: 0 })]);
  await openCards(page);
  await expect(card(page, 'notion')).toContainText('The service refused this sign-in. Press Sign in again.');
  await expect(card(page, 'notion').locator('[id$=_st] .badge.vfy')).toHaveText('refused');
  await expect(page.locator('#cc_notion_ps')).toHaveText('Refused');
});

// Cumulo's page sends the browser back with code and state behind the '#'.
async function comeBack(page, hash) {
  await page.goto('/#connect?' + hash);
  await expect(page.locator('#connret')).toBeVisible();
}
test('back from the service: the address bar is clean at once, the answer is handed over once, and the result is said', async ({ page }) => {
  let asked = 0;
  const it = await nimbusWith(page, [signedIn({})], { signin: { status: () => json(asked++ ? { active: true, phase: 'connected', conn: 'notion', who: 'Our Team' } : { active: true, phase: 'finishing', conn: 'notion' }) } });
  await comeBack(page, 'state=S.dev_1&code=C%2B1&iss=https%3A%2F%2Flogin.service.example');
  expect(new URL(page.url()).hash).toBe('');
  await expect(page.locator('#connret')).toHaveText('Notion is connected as Our Team. The assistant can use it from your next message on.');
  await expect(page.locator('#conncards')).toBeVisible();
  const sent = it.posts.filter((p) => p.startsWith('callback '));
  expect(sent).toHaveLength(1);
  expect(Object.fromEntries(new URLSearchParams(sent[0].slice(9)))).toEqual({ state: 'S.dev_1', code: 'C+1', iss: 'https://login.service.example', error: '' });
  await page.reload();
  await expect(page.locator('#connret')).toBeHidden();
  expect(it.posts.filter((p) => p.startsWith('callback '))).toHaveLength(1);
});

test('back from the service with a no, or too late: the card tab says why, as text', async ({ page }) => {
  await nimbusWith(page, [], { signin: { status: () => json({ active: true, phase: 'failed', conn: 'notion', error: 'Access was declined <b>there</b>.' }) } });
  await comeBack(page, 'state=S.dev_1&error=access_denied');
  await expect(page.locator('#connret')).toHaveText('Notion is not connected. Access was declined <b>there</b>.');
  await page.unroute('**/api/connectors/oauth/*');
  await page.unroute('**/api/connectors');
  await nimbusWith(page, [], { signin: { callback: () => json({ error: 'This sign-in is no longer open.' }, 400) } });
  await page.goto('about:blank');
  await comeBack(page, 'state=S.dev_1&code=C');
  await expect(page.locator('#connret')).toHaveText('This sign-in is no longer open.');
});

test('a Virtual Nimbus reads the tools of every app before its next answer, and the card says so', async ({ page }) => {
  await nimbusWith(page, [signedIn({})]);
  await openCards(page);
  await expect(card(page, 'notion').locator('.connsays')).toHaveText('No tools known yet. This Virtual Nimbus reads them before it answers your next message. ' +
    'Open this tab again after that. If this stays, check the address and that the service is running.');
});

test('a device signs in with a link for the phone as before, without an address to paste', async ({ page }) => {
  const verifyUrl = 'https://login.service.example/allow?state=s';
  const it = await nimbusWith(page, [], { hosted: false, signin: { status: () => json({ active: true, phase: 'awaiting-consent', verifyUrl }) } });
  await openCards(page);
  await expect(card(page, 'notion').locator('select option:checked')).toHaveText('the device');
  const github = card(page, 'github');   // no sign-in there: the device calls it itself too, so it works with any key, also only Cumulo's
  await expect(github.locator('select')).toHaveValue('any');
  await expect(github.locator('#cc_github_url')).toHaveValue('https://git.service.example/mcp/');
  await expect(github).not.toContainText('key first');
  await signIn(page, 'notion').click();
  await expect(page.locator('#cc_notion_oauth a')).toHaveAttribute('href', verifyUrl);
  expect(it.stored[0]).toMatchObject({ name: 'notion', prov: 'any', dev: 1, url: 'https://notes.service.example/mcp' });
  await openCards(page);
  await expect(card(page, 'notion').getByRole('button', { name: 'Approve', exact: true })).toBeVisible();   // the device asks for the approval itself
});
