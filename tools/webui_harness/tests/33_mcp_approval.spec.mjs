// CUM-33 (cross-lane contract, rendered in N1's Assistant > Connectors): a
// device-dialed MCP server pending owner approval shows a pending state with
// Approve/Deny that flip the connectors-blob "appr" bit via the owner-gated
// /api/connectors write. Enforcement/persistence live in N4; N1 renders + writes.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { CONNECTORS } from '../fixtures.mjs';

async function openConnectors(page) {
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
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
  const RISK = 'Once approved, the assistant can use its tools without asking you, also those that change something.';
  await expect(card).toContainText('pending approval');
  await expect(card).toContainText(RISK);
  await expect(card).not.toContainText('key missing');   // no provider calls it
  await expect(card.locator('select')).toBeHidden();   // ...so none is named, and none is asked for
  await expect(card.locator('.badge.ext')).toHaveCount(0);
  await button('Approve').click();
  await expect(page.locator('#toast')).toHaveText('Connector approved');
  await expect(card.locator('.badge.ok')).toHaveText(['called by the device', 'approved']);
  await expect(card).not.toContainText(RISK);
  await button('Revoke').click();
  await expect(page.locator('#toast')).toHaveText('Connector not approved');
  await expect(card).toContainText('not approved');
  await expect(card).not.toContainText('pending approval');
  await expect(button('Deny')).toHaveCount(0);
  await expect(card).toContainText(RISK);
  await button('Approve').click();
  await expect(card.locator('.badge.ok').last()).toHaveText('approved');
  await page.unroute('**/api/connectors');
  const waiting = await storedConnector(page, { appr: null });
  await waiting.getByRole('button', { name: 'Deny', exact: true }).click();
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

test('a pending MCP server shows pending approval with Approve/Deny', async ({ page }) => {
  await seedToken(page);
  await openConnectors(page);
  const card = page.locator('#conncards', { hasText: 'devtools' });
  await expect(card).toContainText('pending approval');
  await expect(card.getByRole('button', { name: 'Approve' })).toBeVisible();
  await expect(card.getByRole('button', { name: 'Deny' })).toBeVisible();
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

test('Deny sends appr:0', async ({ page }) => {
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
  await page.locator('#conncards').getByRole('button', { name: 'Deny' }).click();
  await expect.poll(() => patch).not.toBeNull();
  expect(JSON.parse(patch)).toMatchObject({ name: 'devtools', appr: 0 });
});
