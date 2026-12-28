// Lane E2-UI1 item 3 (owner, 15 Dec 2026, Safety > Guest moderation: "when trying to tick
// these, after pressing the tick disappears"). The page refreshes /api/orch every 5 s and
// /api/state every 3 s; a refresh used to write every control back to the saved value, so
// a change not yet saved vanished. The class rule: no refresh overwrites a control the
// person changed and has not saved; a successful save lets the control follow the device
// again; a failed save keeps the edit and says so; an untouched control still follows the
// device. Driven on the harness's own clock (page.clock), so no test waits in real time.
import { test, expect } from './_test.mjs';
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
  await expect(page.locator('#modmsg')).toHaveText("Couldn't save. Your changes are kept; try again.");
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

// Lane E2-FIX651: the priority lists of the Models screen were drawn anew at every answer. A press that began before one
// and ended after it was lost, a box in keyboard focus lost it, and spec 123 once pressed a box that had just been taken
// away. An answer that says nothing new leaves them alone; one that says something else is still shown.
const answer = (page) => page.clock.runFor(6_000);     // one /api/orch read at least
const models = async (page, list) => {
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=llm]').click();
  await page.locator(`details:has(${list})`).evaluate((d) => { d.open = true; });
  await expect(page.locator(`${list} input`).last()).toBeVisible();
};
for (const [list, field] of [['#provPrioList', 'provPrio'], ['#subPrioList', 'subPrio']]) {
  test(`${field}: an answer of the device in the middle of a press does not swallow it, and the focus stays`, async ({ page }) => {
    const { dev, st } = await setup(page);
    await models(page, list);
    const box = page.locator(`${list} input`).last(), on = page.locator(`${list} input:checked`), was = await on.count();
    await box.scrollIntoViewIfNeeded();
    const at = await box.boundingBox();
    await page.mouse.move(at.x + at.width / 2, at.y + at.height / 2);
    await page.mouse.down();
    await answer(page);
    await page.mouse.up();
    await expect.poll(() => st.posts.length, 'the press is sent').toBe(1);
    expect(st.posts[0][field].split(',')).toHaveLength(ORCH[field].split(',').length + 1);
    await answer(page);                 // the device lists what is on first: the row has its new place
    await expect(on).toHaveCount(was + 1);
    await box.focus();
    await answer(page);
    await expect(box, 'the keyboard stays where it was').toBeFocused();
    dev[field] = 'zai,cumulo';           // changed elsewhere: shown at the next answer
    await answer(page);
    await expect(page.locator(`${list} .ord`).first()).toContainText('1. Z.ai');
    await expect(on).toHaveCount(2);
  });
  test(`${field}: a change the device refuses goes back to what it holds`, async ({ page }) => {
    const { st } = await setup(page);
    await models(page, list);
    const on = page.locator(`${list} input:checked`), before = await on.count();
    st.failNext = true;
    await page.locator(`${list} input`).last().click();
    await expect.poll(() => st.posts.length).toBe(1);
    await answer(page);
    await expect(on).toHaveCount(before);
  });
}
