// Lane E2-C2: on the Connectors pane, the owner's switch for Mistral connector answers going to a model on another
// provider (off by default), each found account's Check button and the state it leaves (an account that answers, a
// tool error with the provider's words and what to do), each connector's tools with the ones that change data
// marked, a connector that cannot be checked; and the Mistral key's organization and workspace on the AI tab.
// Every name, title, label and text below is made up. Screenshots land in screenshots/ (or EVIDENCE_DIR).
import { test, expect } from './_test.mjs';
import { seedToken, openApp, goPage, appsOpen } from './_helpers.mjs';
import { STATE, ORCH, CONNECTORS } from '../fixtures.mjs';

test.beforeEach(({ page }) => appsOpen(page));

const DIR = process.env.EVIDENCE_DIR || 'screenshots';
const shot = (page, testInfo, name) =>
  page.screenshot({ path: `${DIR}/E2-C2-${name}-${testInfo.project.name}.png`, fullPage: true });

const acct = (cred, title, extra = {}) =>
  ({ cred, title, scope: 'user', default: false, state: 'not checked', handle: '', note: '', ...extra });
const conn = (name, title, accounts, extra = {}) =>
  ({ name, id: 'id-' + name, title, protocol: 'mcp', visibility: 'shared_global', checked: true, active: true,
     tools: -1, readOnly: -1, accounts, ...extra });
const mark = (name, noArgs) => ({ name, ro: true, noArgs });   // the registry keeps read-only tools only

function registry(share) {
  return {
    provider: 'mistral', phase: 'idle', checked: 3, total: 3, connected: 3, accounts: 4, refreshed: 1797000000,
    stopped: '', share, org: 'Made-up Org', workspace: 'Made-up Space', connectors: [
      conn('mail_made_up', 'Made-up Mail', [acct('mail_cred_1', 'home@example.test', { default: true, state: 'answers' })],
           { tools: 3, readOnly: 2, marksRead: true, marks: [mark('list_boxes', true), mark('find_threads', false)] }),
      conn('cal_made_up', 'Made-up Calendar', [
        acct('cal_cred_1', 'Home calendar', { default: true, state: 'answers' }),
        acct('cal-work', 'Work calendar', { state: 'tool error', end: 200, note: 'Made-up provider words: the sign-in has expired.' })],
           { tools: 2, readOnly: 1, marksRead: true, marks: [mark('list_cals', true)] }),
      conn('notes_made_up', 'Made-up Notes', [acct('notes_cred', 'Team notes')],
           { tools: 2, readOnly: 1, marksRead: true, marks: [mark('read_page', false)] }),
      conn('tasks_made_up', 'Made-up Tasks', [acct('tasks_cred', 'Work tasks', { checking: true })]),
    ] };
}

function payload(share, headNow = 'anthropic') {
  return {
    configured: [], known: CONNECTORS.known || [], keyed: { mistral: true, openai: true, anthropic: true },
    host: headNow, headNow, wsChecking: false, mistralTools: 0, mistralToolsAdvised: 2,
    discovered: { mistral: registry(share) } };
}

async function setup(page, body, hosted = false) {
  if (hosted) await page.addInitScript(() => { window.NIMBUS_HOSTED = true; });
  const json = (b) => (r) => r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(b) });
  await page.route('**/api/state', json(STATE));
  await page.route('**/api/orch', json({ ...ORCH, providers: { ...ORCH.providers,
    mistral: { present: true, hasKey: true, keyTail: 'AB12', keyOrg: 'Made-up Org', keyWs: 'Made-up Space',
               verify: 'ok', model: 'mistral-large-4', models: ['mistral-large-4'] } } }));
  await page.route('**/api/connectors', json(body));
  await seedToken(page);
  await openApp(page);
  await goPage(page, 'assistant');
  await page.locator('.subtab[data-sp=connectors]').click();
  await expect(page.locator('#conndiscst')).not.toBeEmpty();
}

const SWITCH = "Let answers from Mistral connectors go to the assistant's model when it runs on another provider";

test('the switch is off by default, says the head now, and turns on through the device', async ({ page }, testInfo) => {
  await setup(page, payload(false));
  const box = page.locator('#connshare');
  await expect(box).toContainText(SWITCH);
  await expect(page.locator('#connShareBox')).not.toBeChecked();
  await expect(box).toContainText("The assistant's model runs on Anthropic now. It cannot read through Mistral connectors while this is off.");
  await expect(box).toContainText('What the assistant writes about these answers stays in the conversation, and any model it runs on later reads it.');
  // The storage line stays below the switch.
  const below = await page.evaluate(() => {
    const a = document.getElementById('connshare'), b = document.getElementById('connstore');
    return !!(a.compareDocumentPosition(b) & Node.DOCUMENT_POSITION_FOLLOWING);
  });
  expect(below).toBe(true);
  await shot(page, testInfo, 'switch-off');
  let sent = '';
  await page.route('**/api/connectors/share', (r) => { sent = r.request().postData(); r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true,"share":true}' }); });
  await page.locator('#connShareBox').check();
  await expect.poll(() => sent).toBe('on=1');
});

test('the switch on, and a Mistral head needs none', async ({ page }, testInfo) => {
  await setup(page, payload(true));
  await expect(page.locator('#connShareBox')).toBeChecked();
  await expect(page.locator('#connshare')).toContainText('Answers from Mistral connectors go to it.');
  await shot(page, testInfo, 'switch-on');
  await page.unrouteAll({ behavior: 'ignoreErrors' });
  await setup(page, payload(false, 'mistral'));
  await expect(page.locator('#connshare')).toContainText('runs on Mistral now. Mistral connectors need no switch while it does.');
});

// Lane E2-FBK1: until the device has the click, a list read meanwhile still says the old value: the switch and its line stay
// where the person put them, and the line follows at once. From its answer on, the device's lists say the new one.
test('the switch stays where it was put until the device has it', async ({ page }) => {
  let stored = false, reads = 0;
  const body = () => ({ ...payload(stored), wsChecking: true });
  await setup(page, body());
  await page.route('**/api/connectors', (r) => { reads++; r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(body()) }); });
  await page.route('**/api/connectors/share', (r) => {
    const on = r.request().postData() === 'on=1';
    setTimeout(() => { stored = on; r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' }); }, 6000);
  });
  const box = page.locator('#connShareBox'), says = page.locator('#connshare');
  const ON = 'Answers from Mistral connectors go to it.', OFF = 'It cannot read through Mistral connectors while this is off.';
  for (const on of [true, false]) {
    const before = reads;
    await box.click();
    for (let i = 0; i < 16; i++) {   // 8 s: the reads every 4 s, the answer at 6 s and the read 1.5 s after it
      expect(await box.isChecked()).toBe(on);
      await expect(says).toContainText(on ? ON : OFF, { timeout: 200 });
      await page.waitForTimeout(500);
    }
    expect(reads - before).toBeGreaterThanOrEqual(2);
    expect(stored).toBe(on);
  }
});

test('a request that failed puts the switch back and says so', async ({ page }) => {
  await setup(page, payload(false));
  await page.route('**/api/connectors/share', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{}' }));
  await page.locator('#connShareBox').click();
  await expect(page.locator('#toast')).toContainText("Couldn't save");
  await expect(page.locator('#connShareBox')).not.toBeChecked();
  await expect(page.locator('#connshare')).toContainText('It cannot read through Mistral connectors while this is off.');
});

// What the page shows after a click that went wrong is what the device says, read again, never the click before it.
const share = (page, answer) => page.route('**/api/connectors/share', answer);
const lists = (page, on) => page.route('**/api/connectors', (r) => on() === null ? r.abort()
  : r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(payload(on())) }));

test('a click whose answer was lost shows what the device has', async ({ page }) => {
  let stored = false;
  await setup(page, payload(false));
  await lists(page, () => stored);
  await share(page, (r) => { stored = true; r.abort(); });
  await page.locator('#connShareBox').click();
  await expect(page.locator('#toast')).toContainText("Couldn't save");
  await expect(page.locator('#connShareBox')).toBeChecked();
  await expect(page.locator('#connshare')).toContainText('Answers from Mistral connectors go to it.');
});

test('a list asked for before the click does not turn the switch back', async ({ page }) => {
  let held = null;
  await setup(page, payload(false));
  await page.route('**/api/connectors', (r) => { held = r; });
  await share(page, (r) => r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' }));
  await page.evaluate(() => { loadConnectors(); });   // as the poll does while a check runs
  await expect.poll(() => !!held).toBe(true);
  const old = held;
  await page.locator('#connShareBox').click();
  await expect(page.locator('#toast')).toContainText('Switch turned on');
  const drawn = page.waitForResponse('**/api/connectors');
  await old.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(payload(false)) });
  await drawn;
  await page.waitForTimeout(300);
  await expect(page.locator('#connShareBox')).toBeChecked();
  await expect(page.locator('#connshare')).toContainText('Answers from Mistral connectors go to it.');
  // The next one was asked for after the click: what it says counts.
  await expect.poll(() => held !== old).toBe(true);
  await held.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(payload(false)) });
  await expect(page.locator('#connShareBox')).not.toBeChecked();
});

test('two clicks with no connection leave the switch as the device last said it', async ({ page }) => {
  let gone = false;
  await setup(page, payload(true));
  await lists(page, () => (gone ? null : true));
  let failed = 0;
  await share(page, (r) => { setTimeout(() => { failed++; r.abort(); }, 800); });
  gone = true;
  await page.locator('#connShareBox').click();   // off, and on again before the first one failed
  await page.locator('#connShareBox').click();
  await expect.poll(() => failed).toBe(2);
  await page.waitForTimeout(500);
  await expect(page.locator('#connShareBox')).toBeChecked();
  await expect(page.locator('#connshare')).toContainText('Answers from Mistral connectors go to it.');
});

test('a click that is never answered ends after 25 s', async ({ page }) => {
  await page.clock.install();
  await setup(page, payload(true));
  await share(page, () => {});
  await page.locator('#connShareBox').click();
  await page.clock.runFor(24_000);
  await expect(page.locator('#connShareBox')).not.toBeChecked();
  await page.clock.runFor(2_000);
  await expect(page.locator('#toast')).not.toBeEmpty();
  await expect(page.locator('#connShareBox')).toBeChecked();
});

test('a change made on another page shows with the next read', async ({ page }) => {
  let stored = true;
  await setup(page, payload(true));
  await lists(page, () => stored);
  await share(page, (r) => { stored = true; r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' }); });   // the other page's, right behind it
  await page.locator('#connShareBox').click();
  await expect(page.locator('#connShareBox')).not.toBeChecked();
  await expect(page.locator('#connShareBox')).toBeChecked({ timeout: 4000 });
  await expect(page.locator('#connshare')).toContainText('Answers from Mistral connectors go to it.');
});

test('accounts: answers, a tool error with what to do, Check, tools, and a connector with no check', async ({ page }, testInfo) => {
  await setup(page, payload(false));
  const disc = page.locator('#conndisc');
  await expect(disc.locator('.badge', { hasText: 'answers' })).toHaveCount(2);
  // "checking" only where the device says that account's check is queued or running (tools not read yet: it reads
  // them first).
  await expect(disc.locator('.badge', { hasText: 'checking' })).toHaveCount(1);
  await expect(disc.locator('button[data-a="tasks_cred"]')).toBeDisabled();
  await expect(disc.locator('.badge', { hasText: 'tool error' })).toHaveCount(1);
  // Lane E2-Z79: what happened, then what to do, each on its own line.
  await expect(disc.locator('[data-end="cal-work"]').nth(0)).toHaveText('The tool answered with an error. Mistral said: "Made-up provider words: the sign-in has expired."');
  await expect(disc.locator('[data-end="cal-work"]').nth(1)).toHaveText('If it keeps happening, reconnect this account in Mistral Studio: Connectors, the connector, then Credentials.');
  await expect(disc).toContainText('Read-only tools: list_boxes, find_threads. 1 more changes data and is not used by the device yet.');
  await expect(disc).toContainText('None of its read-only tools works without input, so its accounts cannot be checked here.');
  // A Check button for each account of a checkable connector (mail 1, calendar 2, tasks 1), none for the notes.
  await expect(disc.locator('button', { hasText: 'Check' })).toHaveCount(4);
  await shot(page, testInfo, 'accounts');
  let sent = '';
  await page.route('**/api/connectors/account', (r) => { sent = r.request().postData(); r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true,"queued":true}' }); });
  await disc.locator('button[data-a="cal-work"]').click();
  await expect.poll(() => sent).toBe('connector=cal_made_up&cred=cal-work');
});

test('a label that looks like markup is shown as text', async ({ page }) => {
  const body = payload(false);
  body.discovered.mistral.connectors[0].accounts[0].title = '<img src=x onerror=alert(1)>';
  body.discovered.mistral.connectors[1].accounts[1].note = '<b>bold</b> words';
  await setup(page, body);
  await expect(page.locator('#conndisc img')).toHaveCount(0);
  await expect(page.locator('#conndisc')).toContainText('<img src=x onerror=alert(1)>');
  await expect(page.locator('#conndisc b', { hasText: 'bold' })).toHaveCount(0);
});

test('Models: the Mistral key names its organization and workspace', async ({ page }, testInfo) => {
  await setup(page, payload(false));
  await page.locator('.subtab[data-sp=llm]').click();
  await expect(page.locator('#kown_mistral')).toHaveText('Organization: Made-up Org, workspace: Made-up Space');
  await page.locator('#provs').evaluate((e) => { const g = e.closest('details'); if (g) g.open = true; });
  await page.locator('#prov_mistral').scrollIntoViewIfNeeded();
  await shot(page, testInfo, 'models-org');
});

test('Virtual Nimbus: the same switch and words, "this Virtual Nimbus" for the tools', async ({ page }) => {
  await setup(page, payload(false), true);
  await expect(page.locator('#connshare')).toContainText(SWITCH);
  await expect(page.locator('#conndisc')).toContainText('1 more changes data and is not used by this Virtual Nimbus yet.');
});
