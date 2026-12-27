// The `test` every spec of this suite uses: Playwright's own, with one rule more (lane E2-PAGE1). A mistake in the
// page's own script fails the test that ran into it, also when a catch of the page hides it: from 6.0.0 to 6.4.1
// applyState stopped at a missing name on every state read, no spec saw it, and every control wired after that line
// did nothing. The page tells each mistake it catches in the console (_tell; tools/release_gate/check_page_script.py
// lets no catch clause pass without it), and an uncaught one the browser tells. What counts: a ReferenceError, a
// TypeError or a RangeError, and anything uncaught. What does not: a refusal, a body that is no JSON, a lost connection
// (the page's fetch wrapper marks that one, .net). A spec that breaks the page on purpose sets
// test.use({ faultsExpected: true }).
// everyThrow: the browser's debugger reports each throw at the moment it happens, so the page needs no cooperation. It
// holds the page for a few ms at each, and a click or a drop that lands in one of them is lost: spec 122 alone.
import { test as base, expect } from '@playwright/test';

const OWN = /\/(app\.js)?([?#].*)?$/;      // the page and its script, not what Playwright runs in the page
const KINDS = ['ReferenceError', 'TypeError', 'RangeError'];
const TOLD = new RegExp('^Page error: (' + KINDS.join('|') + ')\\b');

function listen(page, faults) {
  page.on('pageerror', (e) => faults.push(`uncaught: ${(e && e.message) || e}`));
  page.on('console', (m) => { if (m.type() === 'error' && TOLD.test(m.text())) faults.push(m.text().split('\n')[0]); });
}
async function hold(page, faults) {
  const cdp = await page.context().newCDPSession(page), from = {};   // script id > its address; a frame's own url is empty
  cdp.on('Debugger.scriptParsed', (s) => { from[s.scriptId] = s.url; });
  cdp.on('Debugger.paused', async ({ callFrames, data }) => {
    try {
      const at = callFrames.find((f) => from[f.location.scriptId]);
      if (data && KINDS.includes(data.className) && at && OWN.test(from[at.location.scriptId])) {
        const net = await cdp.send('Runtime.callFunctionOn', { objectId: data.objectId, functionDeclaration: 'function(){return !!this.net}', returnByValue: true });
        if (!net.result.value) faults.push(`${String(data.description).split('\n')[0]} in ${at.functionName || 'the script'} (app.js:${at.location.lineNumber + 1})`);
      }
    } catch (e) { /* the page went away while it was paused */ } finally { cdp.send('Debugger.resume').catch(() => {}); }
  });
  await cdp.send('Debugger.enable');
  await cdp.send('Debugger.setPauseOnExceptions', { state: 'all' });
}

export const test = base.extend({
  faultsExpected: [false, { option: true }],
  everyThrow: [false, { option: true }],
  faults: async ({}, use) => { await use([]); },
  context: async ({ context, faults, faultsExpected, everyThrow }, use) => {
    const held = new Map();
    context.__hold = async (p) => { if (everyThrow && !held.has(p)) held.set(p, hold(p, faults).catch(() => {})); await held.get(p); };
    context.on('page', (p) => { listen(p, faults); context.__hold(p); });
    await use(context);
    if (!faultsExpected) expect([...new Set(faults)], "mistakes in the page's own script").toEqual([]);
  },
  page: async ({ page, context }, use) => { await context.__hold(page); await use(page); },
});
export { expect };
