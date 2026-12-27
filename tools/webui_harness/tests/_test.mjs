// The `test` every spec of this suite uses: Playwright's own, with one rule more (lane E2-PAGE1). A mistake in the
// page's own script fails the test that ran into it, also when a catch of the page hides it: from 6.0.0 to 6.4.1
// applyState stopped at a missing name on every state read, no spec saw it, and every control wired after that line
// did nothing. The browser's debugger reports each throw at the moment it happens, caught or not, so the page needs
// no cooperation for it. What counts: a ReferenceError, a TypeError or a RangeError thrown in the page's script, and
// anything uncaught. What does not: a refusal, a body that is no JSON, a lost connection (the page's fetch wrapper
// marks that one, .net). A spec that breaks the page on purpose sets test.use({ faultsExpected: true }).
import { test as base, expect } from '@playwright/test';

const OWN = /\/(app\.js)?([?#].*)?$/;      // the page and its script, not what Playwright runs in the page
const KINDS = ['ReferenceError', 'TypeError', 'RangeError'];

async function watch(page, faults) {
  page.on('pageerror', (e) => faults.push(`uncaught: ${(e && e.message) || e}`));
  const cdp = await page.context().newCDPSession(page);
  cdp.on('Debugger.paused', async ({ callFrames, data }) => {
    try {
      const at = callFrames.find((f) => f.url);
      if (data && KINDS.includes(data.className) && at && OWN.test(at.url)) {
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
  faults: async ({}, use) => { await use([]); },
  context: async ({ context, faults, faultsExpected }, use) => {
    const watched = new Map();
    context.__watch = (p) => { if (!watched.has(p)) watched.set(p, watch(p, faults).catch(() => {})); return watched.get(p); };
    context.on('page', context.__watch);
    await use(context);
    if (!faultsExpected) expect([...new Set(faults)], "mistakes in the page's own script").toEqual([]);
  },
  page: async ({ page, context }, use) => { await context.__watch(page); await use(page); },
});
export { expect };
