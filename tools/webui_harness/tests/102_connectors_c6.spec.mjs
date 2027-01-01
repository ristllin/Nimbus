// Lane E2-C6: on the Connectors pane, a found connector's heading is the provider's title (its raw name only when it
// has none); "Also offered, no account connected" names each title once, without regard to case, and never one that
// a connector with an account already shows; a hand-entered card for a connector the key already reaches says so;
// a Check that got no whole answer says so; the storage line says what /clear keeps.
// Every name, title, label and text below is made up. Screenshots land in screenshots/ (or EVIDENCE_DIR).
import { test, expect } from './_test.mjs';
import { seedToken, openApp, goPage, appsOpen } from './_helpers.mjs';
import { STATE, ORCH, CONNECTORS } from '../fixtures.mjs';

test.beforeEach(({ page }) => appsOpen(page));

const DIR = process.env.EVIDENCE_DIR || 'screenshots';
const shot = (page, testInfo, name) =>
  page.screenshot({ path: `${DIR}/E2-C6-${name}-${testInfo.project.name}.png`, fullPage: true });

const acct = (cred, title, extra = {}) =>
  ({ cred, title, scope: 'user', default: false, state: 'not checked', handle: '', note: '', ...extra });
const conn = (name, title, accounts, extra = {}) =>
  ({ name, id: 'id-' + name, title, protocol: 'mcp', visibility: 'shared_global', checked: true, active: true,
     tools: 3, readOnly: 2, marksRead: true, marks: [{ name: 'list_all', ro: true, noArgs: true }], accounts, ...extra });

function registry() {
  return {
    provider: 'mistral', phase: 'idle', checked: 7, total: 7, connected: 3, accounts: 4, refreshed: 1797000000,
    stopped: '', share: false, org: 'Made-up Org', workspace: 'Made-up Space', connectors: [
      conn('mail_made_up', 'Made-up Mail', [acct('mail_cred_1', 'home@example.test', { default: true, state: 'answers' })]),
      conn('cal_made_up', 'Made-up Calendar', [
        acct('cal_cred_1', 'Home calendar', { default: true, end: 1 }),
        acct('cal-work', 'Work calendar', { state: 'tool error', note: 'Made-up words: the sign-in has expired.' })]),
      conn('code_host_made_up', 'Made-Up Code Host', [acct('code_cred', 'my-handle', { end: 404 })]),
      // Round 2: listed as inactive by the provider while it holds an account: never "reached", no Check.
      conn('drive_made_up', 'Made-up Drive', [acct('drive_cred', 'Shared drive')], { active: false }),
      conn('chat_made_up', 'made-up chat', []),
      conn('chat_made_up_2', 'Made-up Chat', []),
      conn('code_host_2', 'MADE-UP CODE HOST', []),
      conn('raw_name_only', '', []),
    ] };
}

function payload() {
  return {
    configured: [{ name: 'mail_made_up', type: 'mail_made_up', prov: 'mistral', kind: 'connector', en: 1 },
                 { name: 'other_made_up', type: 'other_made_up', prov: 'mistral', kind: 'connector', en: 1 }],
    // A catalog card not set up (the board's Gmail card read "not set"): Mistral's own name for it is mcid.
    known: [...(CONNECTORS.known || []), { id: 'mailx', name: 'Made-up Mail card', providers: 'mistral,openai', kind: 'connector',
             mcid: 'mail_made_up', cid: '', cred: '', desc: 'Made-up.', docs: '' },
            { id: 'drivex', name: 'Made-up Drive card', providers: 'mistral,openai', kind: 'connector',
              mcid: 'drive_made_up', cid: '', cred: '', desc: 'Made-up.', docs: '' }],
    keyed: { mistral: true, anthropic: true },
    host: 'mistral', headNow: 'mistral', wsChecking: false, mistralTools: 0, mistralToolsAdvised: 2,
    discovered: { mistral: registry() } };
}

async function setup(page, hosted = false) {
  if (hosted) await page.addInitScript(() => { window.NIMBUS_HOSTED = true; });
  const json = (b) => (r) => r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(b) });
  await page.route('**/api/state', json(STATE));
  await page.route('**/api/orch', json(ORCH));
  await page.route('**/api/connectors', json(payload()));
  await seedToken(page);
  await openApp(page);
  await goPage(page, 'assistant');
  await page.locator('.subtab[data-sp=connectors]').click();
  await expect(page.locator('#conndiscst')).not.toBeEmpty();
}

test('titles first, each offered title once, a reached card says so, an unfinished check says so', async ({ page }, testInfo) => {
  await setup(page);
  const disc = page.locator('#conndisc');
  await expect(disc.locator('b', { hasText: 'Made-up Mail' })).toHaveCount(1);
  await expect(disc.locator('b', { hasText: 'Made-Up Code Host' })).toHaveCount(1);
  // One "made-up chat" (the first spelling), no code host (one with an account shows it), the raw name when no title.
  await expect(disc).toContainText('Also offered, no account connected: made-up chat, raw_name_only.');
  await expect(disc).toContainText('No whole answer came within 30 s.');   // lane E2-Z79's wording
  await expect(disc.locator('.hint', { hasText: 'No whole answer came' })).toHaveCount(1);
  // Round 2: an HTTP error says its status; the inactive connector says so and offers no Check.
  await expect(disc.locator('.hint', { hasText: 'Mistral did not find this connector, its tool or this account (HTTP 404).' })).toHaveCount(1);
  await expect(disc).toContainText('Mistral lists it as inactive');
  await expect(disc.locator('button[data-a="drive_cred"]')).toHaveCount(0);
  await expect(page.locator('#cc_drivex_ws ~ p.hint', { hasText: 'Already reached' })).toHaveCount(0);
  const cards = page.locator('#conncards');
  await expect(cards.locator('p', { hasText: 'Already reached through your Mistral key above.' })).toHaveCount(2);
  await expect(page.locator('#cc_mailx_ws ~ p.hint', { hasText: 'Already reached' })).toHaveCount(1);
  await expect(page.locator('#cc_mail_made_up_ws ~ p.hint', { hasText: 'Already reached' })).toHaveCount(1);
  await expect(page.locator('#cc_other_made_up_ws ~ p.hint', { hasText: 'Already reached' })).toHaveCount(0);
  await expect(page.locator('#connstore')).toHaveText(
    "A connector's results are stored with the conversation on the SD card (without one, in the device's own storage, " +
    'where the oldest closed conversations leave first when it fills). Erase Storage deletes them. /clear starts a new ' +
    'conversation and keeps the earlier one, where the assistant can still look them up as the switch allows. They are ' +
    'not written to the device log.');
  await shot(page, testInfo, 'connectors');
  await page.locator('#conncards').scrollIntoViewIfNeeded();
  await shot(page, testInfo, 'cards');
});

test('Virtual Nimbus: the storage line names it', async ({ page }) => {
  await setup(page, true);
  await expect(page.locator('#connstore')).toHaveText(
    "A connector's results are stored with the conversation on this Virtual Nimbus. /clear starts a new conversation " +
    'and keeps the earlier one, where the assistant can still look them up as the switch allows. They are not written ' +
    'to the log.');
});
