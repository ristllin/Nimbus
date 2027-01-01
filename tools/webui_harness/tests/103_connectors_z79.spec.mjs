// Lane E2-Z79: on the Connectors pane, each end of an account's check reads as two plain parts on their own lines
// (what happened, then what the owner can do), decided by the stored end (a status) only; a card for a connector the
// key lists says "Already reached" only when every account answered its last check, and says otherwise when one
// failed or none was checked; the Models page says "key accepted, models not checked" for a key the provider
// accepted before any Verify result. Every name, title, label and text below is made up.
import { test, expect } from './_test.mjs';
import { seedToken, openApp, goPage, appsOpen } from './_helpers.mjs';
import { STATE, ORCH, CONNECTORS } from '../fixtures.mjs';

test.beforeEach(({ page }) => appsOpen(page));

const DIR = process.env.EVIDENCE_DIR || 'screenshots';
const shot = (page, testInfo, name) =>
  page.screenshot({ path: `${DIR}/E2-Z79-${name}-${testInfo.project.name}.png`, fullPage: true });

const acct = (cred, title, extra = {}) =>
  ({ cred, title, scope: 'user', default: false, state: 'not checked', handle: '', note: '', ...extra });
const conn = (name, title, accounts, extra = {}) =>
  ({ name, id: 'id-' + name, title, protocol: 'mcp', visibility: 'shared_global', checked: true, active: true,
     tools: 3, readOnly: 2, marksRead: true, marks: [{ name: 'list_all', ro: true, noArgs: true }], accounts, ...extra });

const ENDS = [
  // [cred, account fields, what happened, what to do]
  ['a_ok', { state: 'answers', end: 200 }, null, null],
  ['a_tool', { state: 'tool error', end: 200, note: 'Made-up words from the tool.' },
   'The tool answered with an error. Mistral said: "Made-up words from the tool."',
   'If it keeps happening, reconnect this account in Mistral Studio: Connectors, the connector, then Credentials.'],
  ['a_401', { state: 'tool error', end: 401, note: 'Made-up sign-in words.' },
   'Mistral refused this account\'s sign-in (HTTP 401). Mistral said: "Made-up sign-in words."',
   'Reconnect this account in Mistral Studio: Connectors, the connector, then Credentials. Then press Check.'],
  ['a_403', { state: 'tool error', end: 403, note: '' },
   'Mistral refused this account\'s sign-in (HTTP 403).',
   'Reconnect this account in Mistral Studio: Connectors, the connector, then Credentials. Then press Check.'],
  // Closing round E: a 404 on the call names all it may mean. Ruling 178: a 401 on the tools read is that
  // connector's sign-in (the owner's valid key got one on 12 Dec), read as 403 there is.
  ['a_t401', { end: 1401 },
   'Mistral refused to list this connector\'s tools (HTTP 401).',
   'Reconnect the connector in Mistral Studio: Connectors, the connector, then Credentials. Then press Check.'],
  ['a_t403', { end: 1403 },
   'Mistral refused to list this connector\'s tools (HTTP 403).',
   'Reconnect the connector in Mistral Studio: Connectors, the connector, then Credentials. Then press Check.'],
  ['a_404', { end: 404 }, 'Mistral did not find this connector, its tool or this account (HTTP 404).',
   'Press Refresh above, then Check again.'],
  ['a_t404', { end: 1404 }, 'Mistral did not find this connector (HTTP 404).', 'Press Refresh above, then Check again.'],
  // Closing round C: a tool-error state with no stored end (a file from before, a restart during a Check).
  ['a_t0', { state: 'tool error', end: 0, note: 'Made-up.' }, 'The last check failed. Mistral said: "Made-up."',
   'If it keeps happening, reconnect this account in Mistral Studio: Connectors, the connector, then Credentials.'],
  // Closing round D: a whole 200 with no result in it.
  ['a_none', { end: 200 }, 'Mistral answered, but with no result in it.', 'Try again later.'],
  // Ruling 179: the tools listing's whole 200 with no usable list.
  ['a_t200', { end: 1200 }, 'Mistral answered this connector\'s tools listing, but with no result in it.', 'Try again later.'],
  // Closing round A: the head's own call answered after a Check that failed: answers, end 200, no lines.
  ['a_after', { state: 'answers', end: 200 }, null, null],
  ['a_429', { end: 429 }, 'Mistral asked the device to slow down (HTTP 429).', 'Try again in a minute.'],
  ['a_503', { end: 503 }, 'Mistral could not answer (HTTP 503).', 'Try again later.'],
  ['a_time', { end: 1 }, 'No whole answer came within 30 s.', 'Try again later.'],
];

function registry() {
  return {
    provider: 'mistral', phase: 'idle', checked: 5, total: 5, connected: 4, accounts: 13, refreshed: 1797000000,
    stopped: '', share: false, org: 'Made-up Org', workspace: 'Made-up Space', connectors: [
      conn('ends_made_up', 'Made-up Ends', ENDS.map(([cred, f]) => acct(cred, 'Label ' + cred, f))),
      conn('ok_made_up', 'Made-up Answered', [acct('ok1', 'One', { state: 'answers', end: 200 }),
                                               acct('ok2', 'Two', { state: 'answers', end: 200 })]),
      conn('fail_made_up', 'Made-up Refused', [acct('f1', 'Only', { state: 'tool error', end: 401, note: 'Made-up.' })]),
      conn('new_made_up', 'Made-up Unchecked', [acct('n1', 'Fresh')]),
      conn('mixed_made_up', 'Made-up Mixed', [acct('m1', 'One', { state: 'answers', end: 200 }), acct('m2', 'Two')]),
      conn('empty_made_up', 'Made-up Empty Answer', [acct('e1', 'Only', { end: 200 })]),   // closing round D
      conn('tlist_made_up', 'Made-up Empty Listing', [acct('l1', 'Only', { end: 1200 })]),   // ruling 179
      conn('again_made_up', 'Made-up Checking Again', [acct('g1', 'Only', { state: 'tool error', end: 503, checking: true })]),
    ] };
}

const card = (id, mcid) => ({ id, name: 'Card ' + id, providers: 'mistral,openai', kind: 'connector', mcid, cid: '',
                              cred: '', desc: 'Made-up.', docs: '' });
function payload() {
  return {
    configured: [], keyed: { mistral: true, anthropic: true },
    known: [...(CONNECTORS.known || []), card('okx', 'ok_made_up'), card('failx', 'fail_made_up'),
            card('newx', 'new_made_up'), card('mixedx', 'mixed_made_up'), card('emptyx', 'empty_made_up'),
            card('tlistx', 'tlist_made_up'), card('againx', 'again_made_up')],
    host: 'mistral', headNow: 'mistral', wsChecking: false, mistralTools: 0, mistralToolsAdvised: 2,
    discovered: { mistral: registry() } };
}

async function setup(page, orch = ORCH) {
  const json = (b) => (r) => r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(b) });
  await page.route('**/api/state', json(STATE));
  await page.route('**/api/orch', json(orch));
  await page.route('**/api/connectors', json(payload()));
  await seedToken(page);
  await openApp(page);
  await goPage(page, 'assistant');
}

test('each end of a check: what happened, then what to do, each on its own line', async ({ page }, testInfo) => {
  await setup(page);
  await page.locator('.subtab[data-sp=connectors]').click();
  await expect(page.locator('#conndiscst')).not.toBeEmpty();
  const disc = page.locator('#conndisc');
  for (const [cred, , what, todo] of ENDS) {
    const row = disc.locator(`.row:has(button[data-a="${cred}"])`);
    await expect(row).toHaveCount(1);
    const lines = disc.locator(`[data-end="${cred}"]`);
    if (!what) {
      await expect(lines).toHaveCount(0);
      continue;
    }
    await expect(lines).toHaveCount(2);
    await expect(lines.nth(0)).toHaveText(what);
    await expect(lines.nth(1)).toHaveText(todo);
  }
  await shot(page, testInfo, 'connectors');
});

test('a card says "Already reached" only when every account answered its last check', async ({ page }, testInfo) => {
  await setup(page);
  await page.locator('.subtab[data-sp=connectors]').click();
  await expect(page.locator('#conndiscst')).not.toBeEmpty();
  const line = (id) => page.locator(`#cc_${id}_ws ~ p.hint`).first();
  await expect(line('okx')).toHaveText('Already reached through your Mistral key above.');
  await expect(line('failx')).toHaveText(
    'Found through your Mistral key above, but 1 of 1 account failed the last check (see above).');
  await expect(line('newx')).toHaveText('Found through your Mistral key above; its account is not checked yet.');
  await expect(line('emptyx')).toHaveText(   // a whole 200 with no result counts as failed, not as not checked
    'Found through your Mistral key above, but 1 of 1 account failed the last check (see above).');
  await expect(line('tlistx')).toHaveText(   // ruling 179: the empty tools listing counts as failed
    'Found through your Mistral key above, but 1 of 1 account failed the last check (see above).');
  // A failed account being checked again: its row hides its lines, so the card does not point at them.
  await expect(line('againx')).toHaveText(
    'Found through your Mistral key above, but 1 of 1 account failed the last check; checking again.');
  await expect(page.locator('[data-end="g1"]')).toHaveCount(0);
  await expect(line('mixedx')).toHaveText(
    'Reached through your Mistral key above for 1 of 2 accounts; the rest are not checked yet.');
  await page.locator('#conncards').scrollIntoViewIfNeeded();
  await shot(page, testInfo, 'cards');
});

test('Models: "key accepted, models not checked" until a Verify result', async ({ page }, testInfo) => {
  const mistral = (extra) => ({ present: true, hasKey: true, label: 'Mistral', model: 'mistral-large-4',
                                models: ['mistral-large-4'], verify: -1, vts: 0, ...extra });
  const orch = (m) => ({ ...ORCH, providers: { ...ORCH.providers, mistral: m } });
  await setup(page, orch(mistral({ keyOk: true })));
  await page.locator('.subtab[data-sp=llm]').click();
  await page.locator('#provs').evaluate((e) => { const g = e.closest('details'); if (g) g.open = true; });
  const head = page.locator('#prov_mistral .provhead');
  await expect(head.locator('.badge.vfy')).toHaveText('key accepted, models not checked');
  await page.locator('#prov_mistral').scrollIntoViewIfNeeded();
  await shot(page, testInfo, 'models');
  await page.unrouteAll({ behavior: 'ignoreErrors' });
  await setup(page, orch(mistral({ keyOk: true, verify: 1, vts: 1797000000 })));
  await page.locator('.subtab[data-sp=llm]').click();
  await expect(page.locator('#prov_mistral .provhead .badge.vfy')).toHaveText('verified');
  await page.unrouteAll({ behavior: 'ignoreErrors' });
  await setup(page, orch(mistral({})));
  await page.locator('.subtab[data-sp=llm]').click();
  await expect(page.locator('#prov_mistral .provhead .badge.vfy')).toHaveText('unverified');
});
