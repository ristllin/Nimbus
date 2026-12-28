// Lane E2-PAGE2: a refused press is never told as a success, never silent, and never costs what was typed.
// Fresh readers found it control by control: Revoke said "Revoked" on a busy card, a routine "Created" that was refused,
// Pause that did nothing and said nothing, a chat message gone with its photo. So every control that writes is pressed
// on every screen, on a device and on a Virtual Nimbus, and answered as a busy device (503), a full one (507), a refusal
// (400) and no connection. Each must show a word of refusal on the part of the screen a phone shows, none of success,
// and leave every typed text where it was. A new button is covered without being listed here.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { VIEWS, useState, show, openAll } from './_states.mjs';
import { list, press } from './_press.mjs';

test.describe.configure({ mode: 'parallel' });
test.beforeEach(({}, info) => { test.skip(info.project.name !== 'phone', 'the small screen is the strict one: a word has to be where the finger was'); });

const WHY = "That value can't be used for this setting. Check it and try again.";
const ANSWERS = {
  busy: (hosted) => hosted ? { status: 503, json: { error: 'instance busy - try again' } } : { status: 503, headers: { 'Retry-After': '2' }, json: { error: 'busy', message: 'Device is busy. Try again.' } },
  full: () => ({ status: 507, json: { error: 'storage_full', message: "Couldn't save: device storage is full. Remove an unused provider key or connector and try again." } }),
  refused: () => ({ status: 400, json: { error: WHY } }),
  lost: () => null,
};
// "still answering": a file for a Virtual Nimbus that answers just now waits, and its line says so (ruling 719).
const NO = /still answering|couldn't|can't|could not|did not|didn't|not (saved|sent|started|changed|set)|\bbusy\b|try again|failed|storage is full|no answer|lost (contact|the device)/i;
const YES = /\b(saved|created|revoked|dismissed|approved|denied|removed|deleted|cleared|added|erased|uploaded|attached|connected|forgotten|applied|set to|is now|are now|done)\b/i;
// Said by the page for a reason of its own before anything is sent, or answered by a line of its own. Each with why.
const APART = {
  '#mode lost': 'the device restarts into the other mode: a connection that drops is how that looks',
  '#scan lost': 'the setup network goes quiet while the radio scans: the page goes on reading the result',
};

// The words on the screen now: visible, inside the window and above the bottom bar, and how often each stands anywhere.
const words = (page) => page.evaluate(() => {
  const bar = document.querySelector('.side').getBoundingClientRect(), low = bar.width > innerWidth / 2 ? bar.top : innerHeight, out = [], all = {};
  const w = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT);
  for (let n = w.nextNode(); n; n = w.nextNode()) {
    const e = n.parentElement, t = n.textContent.trim();
    if (t) all[t] = (all[t] || 0) + 1;
    if (!t || !e.checkVisibility({ opacityProperty: true, visibilityProperty: true }) || /^(SCRIPT|STYLE|OPTION)$/.test(e.tagName)) continue;
    const g = document.createRange(); g.selectNodeContents(n); const b = g.getBoundingClientRect();
    if (b.width && b.bottom > 0 && b.top < innerHeight && (e.id === 'toast' || b.bottom <= low + 1)) out.push(t);
  }
  return { out, all };
});
const typed = (page) => page.evaluate(() => Object.fromEntries([...new Set([...(window.__typed || [])].map((e) => e.id))].map((i) => [i, (i && document.getElementById(i) || {}).value]).filter(([, v]) => v)));   // by id: a list that is drawn again holds a new field

for (const state of ['own', 'hosted']) for (const [view] of VIEWS.filter(([v]) => v !== 'search')) for (const kind of Object.keys(ANSWERS)) {
  test(`${state}, ${kind}: every control that writes on ${view} says that it did not work`, async ({ page }) => {
    test.setTimeout(400_000);
    await page.addInitScript(() => { try { localStorage.clear(); } catch (e) { /* a frame without storage */ } });
    await useState(page, state);
    const sent = [];
    await page.route('**/api/**', (r) => {
      const q = r.request();
      if (q.method() === 'GET') return r.fallback();
      sent.push(`${q.method()} ${new URL(q.url()).pathname}`);
      const a = ANSWERS[kind](state === 'hosted');
      return a ? r.fulfill(a) : r.abort();
    });
    await seedToken(page);
    const open = async () => { await openApp(page); if ((await show(page, view)) === false) return false; await expect.poll(() => page.evaluate(() => _readQueueLength())).toBe(0); await openAll(page); return true; };
    if (!(await open())) return;
    const bad = [], keys = (await list(page)).map((k) => k.key);
    for (const key of keys) {
      if (APART[`${key} ${kind}`]) continue;
      if (!(await list(page)).some((k) => k.key === key)) { await open(); if (!(await list(page)).some((k) => k.key === key)) continue; }
      await page.evaluate((k) => { window.__ctl[k].scrollIntoView({ block: 'center' }); document.getElementById('toast').classList.remove('show');
        document.querySelectorAll('#toast,[id*=msg],[id*=Msg],[id$=_oauth]').forEach((e) => { e.textContent = ''; }); }, key);   // what the press before said
      let had = {}, was = {};
      const r = await press(page, key, sent, false, async () => {
        await page.evaluate((k) => { const e = window.__ctl[k], b = e.getBoundingClientRect(); if (b.bottom < 60 || b.bottom > innerHeight - 160) e.scrollIntoView({ block: 'center' }); }, key);
        had = await typed(page); was = (await words(page)).all; });
      if (!r.writes.length) continue;
      let now = [];
      for (let i = 0; i < 24; i++) { const w = await words(page); now = w.out.filter((t) => t !== '' && (w.all[t] > (was[t] || 0))).concat(r.told); if (now.some((t) => NO.test(t))) break; await page.waitForTimeout(100); }
      const no = now.filter((t) => NO.test(t)), yes = now.filter((t) => YES.test(t) && !NO.test(t)), has = await typed(page);
      const lost = Object.keys(had).filter((i) => has[i] !== had[i]);
      if (!no.length) bad.push(`${key} (${r.writes.join(', ')}): silent${now.length ? ', only: ' + now.slice(0, 4).join(' | ') : ''}`);
      if (yes.length) bad.push(`${key}: says ${yes.join(' | ')}`);
      if (lost.length) bad.push(`${key}: ${lost.map((i) => `${i} was "${had[i]}", now "${has[i] || ''}"`).join(', ')}`);
      if (r.dialog) await open();
    }
    expect(bad, 'controls that lose, hide or misreport a refusal').toEqual([]);
  });
}
