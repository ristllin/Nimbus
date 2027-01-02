// Lane E2-PAGE1: no control of the page does nothing. From 6.0.0 to 6.4.1 five Save buttons, Sync now and every value
// of "Customize battery mode" were on the screen and dead. So every control of every screen is pressed, in every state
// a device can be in, and each must send exactly one write to the device. The ones that do something else are listed
// below with what they do; a new control that is not listed and sends nothing (or sends twice) fails.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { STATES, VIEWS, useState, show, openAll } from './_states.mjs';
import { list, press, record } from './_press.mjs';

test.describe.configure({ mode: 'parallel' });      // each presses for itself
test.beforeEach(({}, info) => { test.skip(info.project.name !== 'desktop', 'the same script; the phone spec (121) covers what a finger can hit'); });

const SHOWS = [       // no write: it opens, reads or shows something
  /\[\?\](\/\d+)?$/,                                             // the ? of a heading opens its line
  /^#pane-dash \[(Open Chat|Add a file|Help)\]$/, /^#welSteps \[(Choose the AI|Connect an app|Connected apps > Telegram)\]$/, /^#healthlist \[Choose the AI ›\]$/, /^#memAt \[Long-term memory\]$/, /^#searchResults /, /^#globalSearchBtn$/,
  /^#cc_\w+_tile \[Add a key\]$/, /^#soundGroup \[Abilities\]$/, /^#chat(Older|Attach)$/, /^#chatLog \[(Show full result|Turn anatomy)\]/,
  /^#(homeAi|homeAsksGo|homeAsksTg|hpSd|foldChat|memsearch|memprev|memnext|filesRefresh)$/, /^#filesList \[(view|get)\]/, /^#tgArc(Chat|Day|Export|More)$/, /^#tgArcRows \[Open\]/,
  /^#subpane-tools \[(Open Library|AI|Spending)\](\/\d+)?$/, /^#skList \[(summarize|household-energy-notes|travel)\]$/, /^#sk(Load|New)$/, /^#skillspanel /,
  /^#subpane-usage \[\d+d\]$/, /^#(group|unit)(Model|Prov|Tok|Usd)$/, /^#usageLegend /, /^#budgetRows \[Got it\]$/,
  /^#ringsim(Status|Posture) /, /^#(idToken|cxLanCopy|cloudCopy)$/,
];
const FIELDS = {      // a choice a button beside it sends: the choice, then the button
  '#lpKind': '#lpCreate', '#ceil_on': '#ceilsave', '#bud_prov': '#budsave', '#factoryEraseSd': '#factoryReset', '#sfxSlug': '#sfxPlay',
};
const FIELD_OF = [    // the same, for rows the page builds
  [/^#asc_/, /\[(Approve|Report)/], [/^#cc_(\w+)_(prov|en)$/, /tile \[Save\]/], [/^#p_\w+$/, /\[Set\]/], [/^#price_prov$/, /^#priceRows \[Save\]/],
];
const TWO = {         // both on purpose: the key or the model is stored, then tried
  '#vfy_': ['POST /api/orch', 'POST /api/verify'], '#embsave': ['POST /api/mem/embedverify', 'POST /api/mem/embedcfg'],
};
const ALREADY = /^#(ringsimStatus \[Running\]|ringsimPosture \[Full\])/;   // what the ring preview shows when the screen opens
const KEYS_TOO = /^POST \/api\/orch(,POST \/api\/orch,POST \/api\/verify)*(,POST \/api\/orch)?$/;   // Save Changes: its own fields, then each key that was typed, stored and tried
const METER = '#micBtn';     // the live level meter: it asks again until it is pressed once more

function verdict(k, r, keys, early) {
  if (k.key === METER) return r.writes.length && r.writes.every((w) => w === 'POST /api/audio/mic') ? '' : `sent ${r.writes.join(', ') || 'nothing'}`;
  if (k.key === '#orchsave') return KEYS_TOO.test(r.writes.join()) ? '' : `sent ${r.writes.join(', ') || 'nothing'}`;
  const two = Object.keys(TWO).find((t) => k.key.startsWith(t));
  if (two) return r.writes.join() === TWO[two].join() ? '' : `sent ${r.writes.join(', ') || 'nothing'}, not ${TWO[two].join(' and ')}`;
  const button = FIELDS[k.key] || (k.save && '#' + k.save), row = FIELD_OF.find(([f]) => f.test(k.key));
  if (button || row) {
    if (r.writes.length) return `is a field of ${button || 'its row'} and sent ${r.writes.join(', ')}`;
    return (button ? keys.includes(button) : early || keys.some((x) => row[1].test(x))) ? '' : `is a field, and its button ${button || row[1]} is not on the screen`;
  }
  if (SHOWS.some((s) => s.test(k.key))) return r.writes.length ? `only shows something and sent ${r.writes.join(', ')}` : r.changed || r.reads || ALREADY.test(k.key) ? '' : 'did nothing';
  return r.writes.length === 1 ? '' : r.writes.length ? `sent ${r.writes.length} writes: ${r.writes.join(', ')}` : 'sent nothing';
}

const open = async (page, view) => { await openApp(page); if ((await show(page, view)) === false) return false; await expect.poll(() => page.evaluate(() => _readQueueLength())).toBe(0); await openAll(page); return true; };
const has = async (page, key) => { for (let i = 0; i < 20; i++) { if ((await list(page)).some((x) => x.key === key)) return true; await page.waitForTimeout(100); } return false; };

for (const state of ['own', ...Object.keys(STATES).filter((s) => s !== 'own')]) for (const [view] of VIEWS) {
  test(`${state}: every control on ${view} does what it says, once`, async ({ page, context }) => {
    test.setTimeout(300_000);
    let known = [];
    if (state !== 'own') {      // what "own" shows is pressed there; here only what this state adds
      const other = await context.newPage();
      await useState(other, 'own'); await seedToken(other);
      if (await open(other, view)) known = (await list(other)).map((k) => k.key);
      await other.close();
    }
    await page.addInitScript(() => localStorage.clear());
    await useState(page, state);
    const sent = await record(page);
    await seedToken(page);
    if (!(await open(page, view))) return;      // hosted has no Safety
    const all = await list(page), keys = all.map((k) => k.key), bad = [];
    if (state === 'own') expect(all.length).toBeGreaterThan(1);
    for (const k of all.filter((x) => !known.includes(x.key))) {
      if (!(await list(page)).some((x) => x.key === k.key)) { await open(page, view); if (!(await has(page, k.key))) { bad.push(`${k.key}: gone after a reload`); continue; } }
      const quiet = k.save || FIELDS[k.key] || FIELD_OF.some(([f]) => f.test(k.key)) || SHOWS.some((s) => s.test(k.key));
      const r = await press(page, k.key, sent, !quiet), why = verdict(k, r, keys);
      if (why) bad.push(`${k.key}: ${why}`);
      if (r.dialog || k.key === METER) await open(page, view);
    }
    expect(bad, 'controls that do not do what they say').toEqual([]);
  });
}

// Before the device has answered, a control that needs the answer is off: a switch flipped then sent nothing, and the
// answer flipped it back. Every other control acts at once.
for (const [view] of VIEWS.filter(([v]) => v !== 'search')) {
  test(`before the first answer: no control on ${view} is silent`, async ({ page }) => {
    test.setTimeout(120_000);
    const sent = await record(page);
    await page.route('**/api/**', (r) => (r.request().method() === 'GET' ? undefined : r.fallback()));     // never answered
    await seedToken(page);
    await openApp(page); await show(page, view);
    const all = await list(page), keys = all.map((k) => k.key), bad = [];
    for (const k of all) {
      if (/^#sk(Save|Del|Load)$|^#(memprev|memnext|filesRefresh)$/.test(k.key)) continue;     // a read of its own that waits its turn; no skill is open yet
      if (!(await list(page)).some((x) => x.key === k.key)) { await openApp(page); await show(page, view); await list(page); }
      const r = await press(page, k.key, sent), why = verdict(k, r, keys, true);
      if (why) bad.push(`${k.key}: ${why}`);
      if (r.dialog || k.key === METER) { await openApp(page); await show(page, view); }
    }
    expect(bad, 'controls that are on and silent').toEqual([]);
  });
}
