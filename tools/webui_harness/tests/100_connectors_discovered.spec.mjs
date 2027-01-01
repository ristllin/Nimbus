// Lane E2-C1: the connectors a Mistral key was found to reach (GET /api/connectors
// discovered.mistral), on the Connectors pane and as one line beside each provider's key on the
// Models tab, with the hand-entered cards marked "set up by hand". Every name, title and account
// below is made up. Screenshots land in screenshots/ (or EVIDENCE_DIR) at desktop and phone width.
import { test, expect } from './_test.mjs';
import { seedToken, openApp, goPage, appsOpen } from './_helpers.mjs';
import { STATE, ORCH, CONNECTORS } from '../fixtures.mjs';

test.beforeEach(({ page }) => appsOpen(page));

const DIR = process.env.EVIDENCE_DIR || 'screenshots';
const shot = (page, testInfo, name) =>
  page.screenshot({ path: `${DIR}/E2-C1-${name}-${testInfo.project.name}.png`, fullPage: true });

const acct = (cred, title, extra = {}) =>
  ({ cred, title, scope: 'user', default: false, state: 'not checked', handle: '', note: '', ...extra });
const conn = (name, title, accounts, extra = {}) =>
  ({ name, id: 'id-' + name, title, protocol: 'mcp', visibility: 'shared_global', checked: true,
     tools: -1, readOnly: -1, accounts, ...extra });

// A finished sweep: two connectors with accounts, two offered with none.
const DONE = {
  provider: 'mistral', phase: 'idle', checked: 4, total: 4, connected: 2, accounts: 3, refreshed: 1797000000,
  stopped: '', connectors: [
    conn('mail_made_up', 'Made-up Mail', [acct('mail_cred_1', 'home@example.test', { default: true })]),
    conn('cal_made_up', 'Made-up Calendar', [acct('cal_cred_1', 'Home calendar', { default: true }),
                                              acct('cal-work', 'Work calendar')], { tools: 7, readOnly: 3 }),
    conn('wiki_made_up', 'Made-up Wiki', []),
    conn('tracker_made_up', 'Made-up Tracker', []),
  ] };

function payload(discovered, extra = {}) {
  return {
    configured: [{ name: 'github', type: 'github', prov: 'openai', kind: 'mcp', en: 1, hasTok: true, auth: 1, ws: '', byHand: true }],
    known: CONNECTORS.known || [], keyed: { mistral: true, openai: true, anthropic: true }, host: 'anthropic',
    wsChecking: false, mistralTools: 0, mistralToolsAdvised: 2, discovered: { mistral: discovered }, ...extra };
}

async function setup(page, body, hosted = false) {
  if (hosted) await page.addInitScript(() => { window.NIMBUS_HOSTED = true; });
  const json = (b) => (r) => r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(b) });
  await page.route('**/api/state', json(STATE));
  await page.route('**/api/orch', json({ ...ORCH, providers: { ...ORCH.providers,
    mistral: { present: true, hasKey: true, verify: 'ok', model: 'mistral-large-4', models: ['mistral-large-4'] } } }));
  await page.route('**/api/connectors', json(body));
  await seedToken(page);
  await openApp(page);
  await goPage(page, 'assistant');
}

async function openConnectors(page) {
  await page.locator('.subtab[data-sp=connectors]').click();
  await expect(page.locator('#conndiscst')).not.toBeEmpty();
}

test('Connectors: every connector found, its accounts, state, tools and last refresh', async ({ page }, testInfo) => {
  await setup(page, payload(DONE));
  await openConnectors(page);
  const disc = page.locator('#conndisc');
  await expect(disc).toContainText('Made-up Mail');
  await expect(disc).toContainText('home@example.test');
  await expect(disc).toContainText('Work calendar');
  await expect(disc).toContainText('tools not read yet');
  await expect(disc).toContainText('7 tools, 3 read-only');
  await expect(disc.locator('.badge', { hasText: 'not checked' })).toHaveCount(3);
  await expect(disc).toContainText('Also offered, no account connected: Made-up Wiki, Made-up Tracker.');
  await expect(page.locator('#conndiscst')).toContainText('Last refreshed ');
  await expect(page.locator('#connstore')).toHaveText(
    "A connector's results are stored with the conversation on the SD card (without one, in the device's own storage, " +
    'where the oldest closed conversations leave first when it fills). Erase Storage deletes them. /clear starts a new ' +
    'conversation and keeps the earlier one, where the assistant can still look them up as the switch allows. They are ' +
    'not written to the device log.');   // lane E2-C6: what /clear keeps
  await expect(page.locator('#connRefresh')).toBeEnabled();
  await expect(page.locator('#conncards .badge', { hasText: 'set up by hand' })).toHaveCount(1);
  await shot(page, testInfo, 'connectors');
});

test('Connectors: "N of M checked" while a sweep runs, and the Refresh waits', async ({ page }, testInfo) => {
  await setup(page, payload({ ...DONE, phase: 'accounts', checked: 1, total: 4 }, { wsChecking: true }));
  await openConnectors(page);
  await expect(page.locator('#conndiscst')).toHaveText('1 of 4 checked');
  await expect(page.locator('#connRefresh')).toBeDisabled();
  await shot(page, testInfo, 'connectors-checking');
});

test('Connectors: the other states say what happened and the next step', async ({ page }) => {
  const cases = [
    [payload({ ...DONE, phase: 'list', checked: 0, total: 0, connectors: [] }, { wsChecking: true }), 'Reading the connector list.'],
    [payload({ ...DONE, phase: 'idle', checked: 2, stopped: 'key refused' }), 'Stopped at 2 of 4 checked: Mistral refused the key. Check or replace the Mistral key under AI.'],
    [payload({ ...DONE, phase: 'idle', checked: 2, stopped: 'rate limited' }), 'Stopped at 2 of 4 checked: Mistral asked the device to slow down. Press Refresh to check again.'],
    [payload({ ...DONE, phase: 'accounts', checked: 2 }), 'Paused at 2 of 4 checked. Press Refresh to go on.'],
    [payload(null), 'Not checked yet. Press Refresh to look.'],
    [payload(null, { keyed: { openai: true } }), 'Add a Mistral key under AI to find the apps it reaches.'],
  ];
  for (const [body, words] of cases) {
    await page.unrouteAll({ behavior: 'ignoreErrors' });
    await setup(page, body);
    await openConnectors(page);
    await expect(page.locator('#conndiscst')).toHaveText(words);
  }
});

test('Connectors: Refresh asks the device for a sweep', async ({ page }) => {
  await setup(page, payload(DONE));
  let asked = 0;
  await page.route('**/api/connectors/check', (r) => { asked++; r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true,"queued":true}' }); });
  await openConnectors(page);
  await page.locator('#connRefresh').click();
  await expect.poll(() => asked).toBe(1);
});

test('Models: one line beside each provider key', async ({ page }, testInfo) => {
  await setup(page, payload(DONE));
  await page.locator('.subtab[data-sp=connectors]').click();   // the pane loads /api/connectors
  await page.locator('.subtab[data-sp=llm]').click();
  await expect(page.locator('#conn_mistral')).toHaveText('Connectors: 2 connectors, 3 accounts');
  await expect(page.locator('#conn_openai')).toHaveText('Connectors: 1 connector set up by hand');
  await expect(page.locator('#conn_anthropic')).toHaveText('');
  await page.locator('#provs').evaluate((e) => { const g = e.closest('details'); if (g) g.open = true; });
  await page.locator('#prov_mistral').scrollIntoViewIfNeeded();
  await shot(page, testInfo, 'models');
});

test('Virtual Nimbus: the storage line names the instance', async ({ page }) => {
  await setup(page, payload(DONE), true);
  await openConnectors(page);
  await expect(page.locator('#connstore')).toHaveText(
    "A connector's results are stored with the conversation on this Virtual Nimbus. /clear starts a new conversation " +
    'and keeps the earlier one, where the assistant can still look them up as the switch allows. They are not written ' +
    'to the log.');
});

test('Connectors: a cut list says so, and the hosted page never says "device"', async ({ page }) => {
  await setup(page, payload({ ...DONE, cut: true }));
  await openConnectors(page);
  await expect(page.locator('#conndiscst')).toContainText('There were more connectors or accounts than the device keeps, so some are not shown.');
  await page.unrouteAll({ behavior: 'ignoreErrors' });
  await setup(page, payload({ ...DONE, phase: 'idle', checked: 2, stopped: 'rate limited' }), true);
  await openConnectors(page);
  await expect(page.locator('#conndiscst')).toHaveText('Stopped at 2 of 4 checked: Mistral asked this Virtual Nimbus to slow down. Press Refresh to check again.');
});

test('Connectors: an engine-1 device (no discovered field) shows no section and no Models line', async ({ page }) => {
  const body = payload(DONE);
  delete body.discovered;
  body.configured = body.configured.map(({ byHand, ...c }) => c);   // engine 1 sends neither
  await setup(page, body);
  await page.locator('.subtab[data-sp=connectors]').click();
  await expect(page.locator('#conncards')).not.toBeEmpty();
  await expect(page.locator('#conndiscsec')).toBeHidden();
  await expect(page.locator('#conn_mistral')).toHaveText('');
  await expect(page.locator('#conncards .badge', { hasText: 'set up by hand' })).toHaveCount(0);
});

test('Connectors: progress keeps the page polling past the old 100-poll cap', async ({ page }) => {
  let n = 0;
  await setup(page, payload({ ...DONE, phase: 'accounts', checked: 1, total: 4 }, { wsChecking: true }));
  await page.unroute('**/api/connectors');
  await page.route('**/api/connectors', (r) => { n++;
    r.fulfill({ status: 200, contentType: 'application/json',
      body: JSON.stringify(payload({ ...DONE, phase: 'accounts', checked: Math.min(n, 3), total: 4 }, { wsChecking: true })) }); });
  await openConnectors(page);
  await page.evaluate(() => { window._connPolls = 100; });
  await page.evaluate(() => loadConnectors(true));
  await expect.poll(() => page.evaluate(() => window._connPolls)).toBe(1);   // progress restarted the count
});

test('Connectors: past the poll cap the page says it stopped updating and Refresh works again', async ({ page }) => {
  await setup(page, payload({ ...DONE, phase: 'accounts', checked: 1, total: 4 }, { wsChecking: true }));
  await openConnectors(page);
  await expect(page.locator('#connRefresh')).toBeDisabled();
  await page.evaluate(() => { window._connPolls = 100; window._connLastChk = 1; });
  await page.evaluate(() => loadConnectors(true));
  await expect(page.locator('#conndiscst')).toHaveText('The check is still going, but this page stopped updating. Press Refresh to see the latest.');
  await expect(page.locator('#connRefresh')).toBeEnabled();
});
