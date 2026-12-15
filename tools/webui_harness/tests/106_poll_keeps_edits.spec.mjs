// Lane E2-UI1 item 3 (owner, 15 Dec 2026, Safety > Guest moderation: "when trying to tick
// these, after pressing the tick disappears"). The page refreshes /api/orch every 5 s and
// /api/state every 3 s; a refresh used to write every control back to the saved value, so
// a change not yet saved vanished. The class rule: no refresh overwrites a control the
// person changed and has not saved; a successful save lets the control follow the device
// again; a failed save keeps the edit and says so; an untouched control still follows the
// device. Driven on the harness's own clock (page.clock), so no test waits in real time.
import { test, expect } from '@playwright/test';
import { seedToken, openApp } from './_helpers.mjs';
import { ORCH } from '../fixtures.mjs';

async function setup(page) {
  const dev = { ...ORCH, fetchPol: 1, modInbound: 0, modOutbound: 0, modInjection: 0, loopRounds: 8, loopDeadline: 600, compactKB: 64 };
  const st = { posts: [], failNext: false };
  await page.clock.install();
  await page.route('**/api/orch', (r) => {
    if (r.request().method() === 'POST') {
      const body = Object.fromEntries(new URLSearchParams(r.request().postData() || ''));
      st.posts.push(body);
      if (st.failNext) { st.failNext = false; return r.fulfill({ status: 507, contentType: 'application/json', body: '{"error":"storage_full","message":"Couldn\'t save: device storage is full. Remove an unused provider key or connector and try again."}' }); }
      for (const [k, v] of Object.entries(body)) dev[k] = /^\d+$/.test(v) ? +v : v;
      return r.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' });
    }
    return r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(dev) });
  });
  await seedToken(page);
  await openApp(page);
  return { dev, st };
}
const refresh = (page) => page.clock.runFor(16_000);   // three /api/orch refreshes at least

test('a tick not yet saved survives the refreshes; Save posts it; the device value keeps it', async ({ page }) => {
  const { dev, st } = await setup(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=safety]').click();
  await page.locator('#modInbound').check();
  await page.locator('#fetchpol').selectOption('2');
  await refresh(page);
  await expect(page.locator('#modInbound')).toBeChecked();
  await expect(page.locator('#fetchpol')).toHaveValue('2');
  // Untouched controls still follow the device.
  dev.modOutbound = 1;
  await refresh(page);
  await expect(page.locator('#modOutbound')).toBeChecked();
  await expect(page.locator('#modInbound')).toBeChecked();
  // Save posts the tick; a later refresh carrying the saved value keeps it.
  await page.locator('#modSave').click();
  await expect(page.locator('#modmsg')).toHaveText('Saved.');
  expect(st.posts.at(-1)).toMatchObject({ modInbound: '1', modOutbound: '1', modInjection: '0' });
  await refresh(page);
  await expect(page.locator('#modInbound')).toBeChecked();
  // Once saved the control follows the device again.
  dev.modInbound = 0;
  await refresh(page);
  await expect(page.locator('#modInbound')).not.toBeChecked();
  await page.locator('#fetchpolsave').click();
  await expect(page.locator('#fetchpolmsg')).toHaveText('Saved.');
  expect(dev.fetchPol).toBe(2);
});

test('a failed Save keeps the tick and says so', async ({ page }) => {
  const { dev, st } = await setup(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=safety]').click();
  await page.locator('#modInjection').check();
  st.failNext = true;
  await page.locator('#modSave').click();
  await expect(page.locator('#modmsg')).toHaveText("Couldn't save. Your choices are kept; try again.");
  await refresh(page);
  await expect(page.locator('#modInjection')).toBeChecked();
  expect(dev.modInjection).toBe(0);
});

test('typed numbers on the Tools page survive the refreshes after the field loses focus', async ({ page }) => {
  const { dev } = await setup(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=tools]').click();
  await page.locator('#subpane-tools details.setgroup', { hasText: 'Tool use' }).locator('summary').click();
  await expect(page.locator('#loopRounds')).toHaveValue('8');
  await page.locator('#loopRounds').fill('12');
  await page.locator('#loopDeadline').fill('900');
  await page.locator('#compactKB').focus();   // focus moves on: the old guard no longer held
  await refresh(page);
  await expect(page.locator('#loopRounds')).toHaveValue('12');
  await expect(page.locator('#loopDeadline')).toHaveValue('900');
  dev.compactKB = 96;                          // untouched (focused but not edited is untouched once it blurs)
  await page.locator('#loopRounds').focus();
  await refresh(page);
  await expect(page.locator('#compactKB')).toHaveValue('96');
});
