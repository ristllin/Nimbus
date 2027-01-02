// CUM-33 (cross-lane contract, rendered in N1's Connected apps): a
// device-dialed MCP server pending owner approval shows a pending state with
// Approve/Decline that flip the connectors-blob "appr" bit via the owner-gated
// /api/connectors write. Enforcement/persistence live in N4; N1 renders + writes.
import { test, expect } from './_test.mjs';
import { seedToken, openApp, goPage, appsOpen, confirmModal } from './_helpers.mjs';
import { CONNECTORS } from '../fixtures.mjs';

test.beforeEach(({ page }) => appsOpen(page));

async function openConnectors(page) {
  await openApp(page);
  await goPage(page, 'assistant');
  // Connectors is one of the Assistant subtabs; #conncards lives in its subpane.
  await page.locator('.subtab[data-sp=connectors]').click();
  await expect(page.locator('#conncards')).toBeVisible();
}

// The page over a device that keeps what is written: a patch changes the stored connector, as webui.cpp does.
async function storedConnector(page, server) {
  const d = structuredClone(CONNECTORS), mine = d.configured.find((c) => c.name === 'devtools');
  Object.assign(mine, server);
  await page.route('**/api/connectors', (route) => {
    const req = route.request();
    if (req.method() === 'POST') Object.assign(mine, JSON.parse(new URLSearchParams(req.postData() || '').get('patch')));
    return route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(req.method() === 'POST' ? { ok: true } : d) });
  });
  await openConnectors(page);
  return page.locator('#cc_devtools_tile');
}

// Lane E2-ASK1: each answer shows on the card and in a line that stays long enough to be read.
test('what was answered shows: approved, taken back, approved again, and a waiting one denied', async ({ page }) => {
  await seedToken(page);
  const card = await storedConnector(page, { prov: 'any' }), button = (name) => card.getByRole('button', { name, exact: true });
  const RISK = 'Once approved, the assistant can use its tools. After it has read something from outside, a tool that changes something asks you first.';
  await expect(card).toContainText('pending approval');
  await expect(card).toContainText(RISK);
  await expect(card).toContainText('Only you, and people you gave the role Admin, can use it.');   // ruling 742 (4)
  await expect(card).not.toContainText('key missing');   // no provider calls it
  await expect(card.locator('select')).toBeHidden();   // ...so none is named, and none is asked for
  await expect(card.locator('.badge.ext')).toHaveCount(0);
  await button('Approve').click();
  await expect(page.locator('#toast')).toHaveText('Connector approved');
  await expect(card.locator('.badge.ok')).toHaveText(['approved', 'called by the device']);
  await expect(card).not.toContainText(RISK);
  await button('Revoke').click();
  await expect(page.locator('#toast')).toHaveText('Connector not approved');
  await expect(card).toContainText('not approved');
  await expect(card).not.toContainText('pending approval');
  await expect(button('Decline')).toHaveCount(0);
  await expect(card).toContainText(RISK);
  await button('Approve').click();
  await expect(card.locator('.badge.ok').first()).toHaveText('approved');
  await page.unroute('**/api/connectors');
  const waiting = await storedConnector(page, { appr: null });
  await waiting.getByRole('button', { name: 'Decline', exact: true }).click();
  await expect(waiting).toContainText('not approved');
  await expect(waiting).not.toContainText('pending approval');
});

test('an approval the device could not store says so and leaves the card as it was', async ({ page }) => {
  await seedToken(page);
  await page.route('**/api/connectors', (route) => (route.request().method() === 'POST'
    ? route.fulfill({ status: 507, contentType: 'application/json', body: '{"message":"The device storage is full. Remove a connector."}' })
    : route.continue()));
  await openConnectors(page);
  await page.locator('#cc_devtools_tile').getByRole('button', { name: 'Approve' }).click();
  await expect(page.locator('#toast')).toContainText('storage is full');
  await expect(page.locator('#cc_devtools_tile')).toContainText('pending approval');
});

test('a pending MCP server shows pending approval with Approve/Decline', async ({ page }) => {
  await seedToken(page);
  await openConnectors(page);
  const card = page.locator('#conncards', { hasText: 'devtools' });
  await expect(card).toContainText('pending approval');
  await expect(card.getByRole('button', { name: 'Approve' })).toBeVisible();
  await expect(card.getByRole('button', { name: 'Decline' })).toBeVisible();
});

test('Approve flips the appr bit via the owner-gated connectors write', async ({ page }) => {
  await seedToken(page);
  let patch = null;
  await page.route('**/api/connectors', async (route) => {
    const req = route.request();
    if (req.method() === 'POST') {
      patch = new URLSearchParams(req.postData() || '').get('patch');
      return route.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' });
    }
    return route.continue();
  });
  await openConnectors(page);
  await page.locator('#conncards').getByRole('button', { name: 'Approve' }).click();
  await expect.poll(() => patch).not.toBeNull();
  expect(JSON.parse(patch)).toMatchObject({ name: 'devtools', appr: 1 });
});

test('Decline sends appr:0', async ({ page }) => {
  await seedToken(page);
  let patch = null;
  await page.route('**/api/connectors', async (route) => {
    const req = route.request();
    if (req.method() === 'POST') {
      patch = new URLSearchParams(req.postData() || '').get('patch');
      return route.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' });
    }
    return route.continue();
  });
  await openConnectors(page);
  await page.locator('#conncards').getByRole('button', { name: 'Decline' }).click();
  await expect.poll(() => patch).not.toBeNull();
  expect(JSON.parse(patch)).toMatchObject({ name: 'devtools', appr: 0 });
});

// Lane E2-ASK1 (item 231): Save on the card of a server the device calls itself sent the first provider the page knows for that name, which
// stood in a hidden field. The device then gave the server's address and token to that provider.
// The names and providers are the product's (lib/core orch_connectors_wire.cpp kKnown); "my tasks" is a name the page does not know.
const KNOWN = [
  { id: 'github', name: 'GitHub', providers: 'openai,anthropic,mistral', kind: 'mcp', cid: '', mcid: 'github' },
  { id: 'gmail', name: 'Gmail', providers: 'mistral,openai', kind: 'connector', cid: 'connector_gmail', mcid: 'gmail' },
  { id: 'notion', name: 'Notion', providers: 'mistral,openai,anthropic', kind: 'mcp', cid: '', mcid: 'notion' },
  { id: 'slack', name: 'Slack', providers: 'mistral', kind: 'connector', cid: '', mcid: 'slack' },
  { id: 'linear', name: 'Linear', providers: 'openai,anthropic,mistral', kind: 'mcp', cid: '', mcid: 'linear' },
];
// The entry docs/mcp.md tells a person to paste, once approved.
const own = (name, more) => ({ name, kind: 'mcp', url: `https://${name.replace(' ', '-')}.example.dev/mcp`, dev: 1, en: 1, appr: 1, ...more });

// A device that keeps its list as webui.cpp does: `patch` changes the entry of that name or adds one, a blank token leaves the stored
// one, `del` takes the entry of that name out (`nth`, from 0, of several), `blob` is the whole list; the answer to GET carries no token.
async function deviceWith(page, stored) {
  const device = { stored: structuredClone(stored), writes: 0 };
  await page.route('**/api/connectors', (route) => {
    const req = route.request();
    if (req.method() === 'POST') {
      const form = new URLSearchParams(req.postData() || ''), patch = JSON.parse(form.get('patch') || 'null');
      if (form.get('del')) device.stored.splice(device.stored.indexOf(device.stored.filter((c) => c.name === form.get('del'))[Number(form.get('nth') || 0)]), 1);
      else if (patch) for (const one of [patch].flat()) {   // one entry or several (ruling 747)
        if (!one.tok) delete one.tok;
        const mine = device.stored.find((c) => c.name === one.name);
        if (mine) Object.assign(mine, one); else device.stored.push(one);
      } else device.stored = JSON.parse(form.get('blob'));
      device.writes++;
    }
    const configured = device.stored.map(({ tok, ...c }) => ({ ...c, type: c.type || '', hasTok: !!tok, auth: -1, byHand: true }));
    return route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(req.method() === 'POST' ? { ok: true }
      : { host: 'anthropic', keyed: { anthropic: true, openai: true, mistral: true }, known: KNOWN, says: '', configured }) });
  });
  await openConnectors(page);
  return device;
}
const cardOf = (page, id) => page.locator(`[id="cc_${id}_tile"]`);
async function saveOn(page, device, id) {
  const before = device.writes;
  await cardOf(page, id).getByRole('button', { name: 'Save', exact: true }).click();
  await expect.poll(() => device.writes).toBe(before + 1);
}

test('a server the device calls itself stays its own when its card is saved, whatever its name', async ({ page }) => {
  await seedToken(page);
  const servers = [own('linear'), own('github', { prov: 'any', tok: 'kept' }), own('notion', { prov: 'any' }), own('slack'), own('gmail'),
    own('my tasks', { type: 'tasks' })];
  const device = await deviceWith(page, servers);
  for (const { name } of servers) {
    const card = cardOf(page, name), box = card.getByRole('checkbox');
    await box.uncheck();
    await saveOn(page, device, name);
    await expect(card.locator('[id$=_st] .badge.vfy')).toHaveText('off');
    expect(device.stored.find((c) => c.name === name)).toEqual({ ...servers.find((c) => c.name === name), en: 0 });
    await box.check();
    await saveOn(page, device, name);
    await expect(card.locator('[id$=_st] .badge.vfy')).toHaveText('called by the device');
    await expect(card.locator('.badge.ext')).toHaveCount(0);
  }
  expect(device.stored).toEqual(servers);
});

// The core gives a marked server to the provider `prov` names and to nobody when that is no provider's name (forwardsToProviderHead).
test('a marked server whose provider is no provider\'s name is the device\'s own too, and Save leaves it so', async ({ page }) => {
  await seedToken(page);
  for (const hosted of [false, true]) {
    if (hosted) await page.addInitScript(() => { window.NIMBUS_HOSTED = true; });
    for (const prov of ['device', 'none', 'Any', 'OpenAI', 'zai', '']) {
      const servers = [own('linear', { prov, tok: 'kept' }), own('github', { prov }), own('my tasks', { prov })];
      const device = await deviceWith(page, servers);
      for (const { name } of servers) {
        const card = cardOf(page, name), what = `${name}, ${JSON.stringify(prov)}, hosted ${hosted}`;
        await saveOn(page, device, name);
        expect(device.stored, what).toEqual(servers);
        await expect(card.locator('[id$=_st] .badge.vfy'), what).toHaveText(hosted ? 'called by this Virtual Nimbus' : 'called by the device');
        await expect(card.locator('select'), what).toHaveCount(0);
      }
      await page.unroute('**/api/connectors');
    }
  }
});

test('a new address and a new token on such a card are stored, and nothing else', async ({ page }) => {
  await seedToken(page);
  const was = own('work', { type: 'linear', tok: 'old' });   // shown on the card of its type, stored under its own name
  const device = await deviceWith(page, [was]);
  await cardOf(page, 'linear').getByLabel('MCP server URL').fill('https://new.example.dev/mcp');
  await cardOf(page, 'linear').locator('input[type=password]').fill('new');
  await saveOn(page, device, 'linear');
  expect(device.stored).toEqual([{ ...was, url: 'https://new.example.dev/mcp', tok: 'new' }]);
});

test('Approve, Revoke and Decline change the approval of such a server and nothing else', async ({ page }) => {
  await seedToken(page);
  for (const [was, name, appr] of [[own('linear', { appr: null }), 'Approve', 1], [own('linear'), 'Revoke', 0], [own('notion', { appr: null }), 'Decline', 0]]) {
    const device = await deviceWith(page, [was]);
    await cardOf(page, was.name).getByRole('button', { name, exact: true }).click();
    await expect.poll(() => device.stored).toEqual([{ ...was, appr }]);
    await page.unroute('**/api/connectors');
  }
});

// Lane E2-ASK1, round 4: the device calls a server on a stored 1 only, so nothing else is shown as an approval, whatever the answer holds.
test('only a 1 is shown as an approval', async ({ page }) => {
  await seedToken(page);
  for (const appr of [1, true, '1', 'yes', '', 0, false, null]) {
    await deviceWith(page, [own('linear', { appr })]);
    const card = cardOf(page, 'linear'), what = JSON.stringify(appr);
    await expect(card.locator('[id$=_st] .badge.vfy'), what).toHaveText(appr === 1 ? 'called by the device' : 'not in use');
    await expect(card.getByRole('button', { name: appr === 1 ? 'Revoke' : 'Approve', exact: true }), what).toBeVisible();
    await expect(card.getByRole('button', { name: appr === 1 ? 'Approve' : 'Revoke', exact: true }), what).toHaveCount(0);
    await page.unroute('**/api/connectors');
  }
});

// Lane E2-SIGN1: a Virtual Nimbus calls such a server itself, so its card asks for the approval as the device's does.
test('Virtual Nimbus: a server of his own is approved and taken back on its card, and Save gives it to no provider', async ({ page }) => {
  await page.addInitScript(() => { window.NIMBUS_HOSTED = true; });
  await seedToken(page);
  const servers = [own('linear'), own('github', { prov: 'any', appr: 0 }), own('my tasks', { appr: null })];
  const device = await deviceWith(page, servers);
  for (const { name, appr } of servers) {
    const card = cardOf(page, name);
    await expect(card.locator('[id$=_st] .badge.vfy')).toHaveText(appr === 1 ? 'called by this Virtual Nimbus' : 'not in use');
    // The line a closed card shows (E2-PHN1): asked for while nobody has answered.
    await expect(page.locator(`[id="cc_${name}_ps"]`)).toHaveText(appr === 1 ? 'On' : appr === null ? 'Waiting for your approval' : 'Not in use');
    await expect(card.getByRole('button', { name: appr === 1 ? 'Revoke' : 'Approve', exact: true })).toBeVisible();
    await expect(card.locator('select')).toHaveCount(0);
    await saveOn(page, device, name);
  }
  expect(device.stored).toEqual(servers);
  // One with a provider of its own is that provider's, as before.
  await page.unroute('**/api/connectors');
  await deviceWith(page, [own('linear', { type: 'linear', prov: 'openai' })]);
  await expect(page.locator('#cc_linear_prov')).toHaveValue('openai');
});

// A provider picked on the card and not saved, then the server added in the Advanced editor: the card is the device's own from there on.
// What stood on the card unsaved (no address, not enabled) stands there again, so both are set before Save.
test('a server added in the Advanced editor is not given to a provider picked on its card before', async ({ page }) => {
  await seedToken(page);
  const device = await deviceWith(page, []);
  await page.locator('#cc_linear_prov').selectOption('mistral');
  await page.locator('#connBlob').evaluate((e) => { e.closest('details').open = true; });
  await page.locator('#connBlob').fill(JSON.stringify([own('linear', { appr: null })]));
  await page.getByRole('button', { name: 'Save JSON' }).click();
  await expect.poll(() => device.stored).toEqual([own('linear', { appr: null })]);
  const card = cardOf(page, 'linear');
  await expect(card).toContainText('pending approval');
  await expect(card.locator('select')).toBeHidden();
  await card.getByLabel('MCP server URL').fill('https://linear.example.dev/mcp');
  await card.getByRole('checkbox').check();
  await saveOn(page, device, 'linear');
  expect(device.stored).toEqual([own('linear', { appr: null })]);
});

// Without the mark an entry with no provider goes to every provider (core forwardsToProviderHead).
test('a server removed on another page meanwhile comes back as the device\'s own, and waits for approval', async ({ page }) => {
  await seedToken(page);
  const device = await deviceWith(page, [own('linear', { tok: 'gone' })]);
  device.stored = [];
  await saveOn(page, device, 'linear');
  expect(device.stored).toEqual([{ name: 'linear', dev: 1, en: 1, url: 'https://linear.example.dev/mcp' }]);
  await expect(cardOf(page, 'linear')).toContainText('pending approval');
});

test('a connector a provider runs keeps its provider field, and Save sends what it says', async ({ page }) => {
  await seedToken(page);
  const device = await deviceWith(page, [{ name: 'linear', type: 'linear', prov: 'anthropic', kind: 'mcp', url: 'https://mcp.example.dev/', en: 1 }]);
  await expect(page.locator('#cc_linear_prov')).toHaveValue('anthropic');
  await page.locator('#cc_linear_prov').selectOption('openai');
  await saveOn(page, device, 'linear');
  expect(device.stored).toEqual([{ name: 'linear', type: 'linear', prov: 'openai', kind: 'mcp', url: 'https://mcp.example.dev/', en: 1 }]);
});

// The card of a service shows the entry of that type, whatever its name. Save wrote to the entry named like the service: a second one
// without the token, or the device's own server of that name, which then went to the provider with its token.
test('Save on a card writes to the connector the card shows, not to the one named like the service', async ({ page }) => {
  await seedToken(page);
  const work = { name: 'work', type: 'linear', prov: 'openai', kind: 'mcp', url: 'https://work.example.dev/mcp', tok: 'W', en: 1 };
  for (const others of [[own('linear', { tok: 'T' })], []]) {
    const device = await deviceWith(page, [...others, work]);
    await expect(page.locator('#cc_linear_url')).toHaveValue(work.url);
    await page.locator('#cc_linear_prov').selectOption('anthropic');
    await saveOn(page, device, 'linear');
    expect(device.stored).toEqual([...others, { ...work, prov: 'anthropic' }]);
    await page.unroute('**/api/connectors');
  }
});

// List 243: entries typed by hand in the Advanced editor, or stored by an older version. The card offered only the providers the page
// knows for the service, so Save on it, for example to switch it off, gave the address and the token to the first of those.
test('Save keeps the provider an entry is stored with, also one the page does not offer for that service', async ({ page }) => {
  await seedToken(page);
  const typed = (name, prov) => ({ name, type: name, prov, kind: 'mcp', url: `https://${name}.example.dev/mcp`, tok: 'kept', en: 1 });
  for (const entry of [typed('gmail', 'anthropic'), typed('slack', 'openai'), typed('linear', 'device'), typed('notion', 'any'), typed('github', 'zai')]) {
    const device = await deviceWith(page, [entry]), card = cardOf(page, entry.name), what = `${entry.name} at ${entry.prov}`;
    await expect(page.locator(`#cc_${entry.name}_prov`), what).toHaveValue(entry.prov);
    await card.getByRole('checkbox').uncheck();
    await saveOn(page, device, entry.name);
    expect(device.stored, what).toEqual([{ ...entry, en: 0 }]);
    await expect(card, what).not.toContainText('Add a device key');
    await page.unroute('**/api/connectors');
  }
});

test('Remove takes out the entry the card shows, also of two with one name', async ({ page }) => {
  await seedToken(page);
  const first = { name: 'work', type: 'linear', prov: 'openai', kind: 'mcp', url: 'https://a.example.dev/mcp', tok: 'A', en: 1 };
  const second = { ...first, prov: 'anthropic', url: 'https://b.example.dev/mcp', tok: 'B' };
  const device = await deviceWith(page, [first, second]);
  await expect(page.locator('#cc_linear_url')).toHaveValue('https://b.example.dev/mcp');
  await cardOf(page, 'linear').getByRole('button', { name: 'Remove', exact: true }).click();
  await confirmModal(page);
  await expect.poll(() => device.stored).toEqual([first]);
  await expect(page.locator('#cc_linear_url')).toHaveValue('https://a.example.dev/mcp');
});

test('an entry of a known service without a name can be saved on its card', async ({ page }) => {
  await seedToken(page);
  const device = await deviceWith(page, [{ type: 'linear', prov: 'openai', kind: 'mcp', url: 'https://a.example.dev/mcp', tok: 'A', en: 1 }]);
  await cardOf(page, 'linear').getByRole('checkbox').uncheck();
  await saveOn(page, device, 'linear');
  expect(device.stored.find((c) => c.name === 'linear')).toMatchObject({ name: 'linear', type: 'linear', prov: 'openai', en: 0 });
});
