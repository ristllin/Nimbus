// Lane E2-PAGE1, read-backs: a device takes a change at once and applies it later. A change of a routine or a wake-up
// waits for the end of the running answer (GET /api/wakeups "queued", GET /api/loops the header X-Nimbus-Queued), a
// change of Cloud access for the relay, and a battery that does not read as full is not calibrated at all. The page
// read back once, too early, and showed the old state beside "Approved.", "Unpaired." or "Calibrated".
import { test, expect } from './_test.mjs';
import { seedToken, openApp, confirmModal } from './_helpers.mjs';
import { STATES, useState, show } from './_states.mjs';

const LATER = 'Applies when the current answer is done.';
test.afterEach(async ({ page }) => { await page.unrouteAll({ behavior: 'ignoreErrors' }); });

// A device whose answer is running: it takes changes, and applies them when done() is called.
async function busyDevice(page, state = 'own') {
  const own = STATES[state].api, dev = { reads: 0, waiting: [], loops: structuredClone(own['/api/loops']), wake: structuredClone(own['/api/wakeups']) };
  dev.done = () => { for (const f of dev.waiting.splice(0)) f(); };
  await useState(page, state);
  await page.route('**/api/loops', (r) => {
    if (r.request().method() === 'GET') {
      dev.reads++;
      return r.fulfill({ json: dev.loops, headers: dev.waiting.length ? { 'X-Nimbus-Queued': '1' } : {} });
    }
    const f = r.request().postData(), id = (/lp0\d/.exec(f) || [''])[0], at = dev.loops.findIndex((l) => l.id === id);
    dev.waiting.push(() => {
      if (/create/.test(f)) dev.loops.push({ ...dev.loops[0], id: 'lp09', name: 'Water the plants' });
      else if (/approve/.test(f)) Object.assign(dev.loops[at], { approved: true, enabled: true });
      else if (/pause/.test(f)) dev.loops[at].enabled = false;
      else if (/delete/.test(f)) dev.loops.splice(at, 1);
    });
    return r.fulfill({ json: { ok: true } });
  });
  await page.route('**/api/wakeups', (r) => {
    if (r.request().method() === 'GET') return r.fulfill({ json: { ...dev.wake, ...(dev.waiting.length ? { queued: true } : {}) } });
    const p = new URLSearchParams(r.request().postData());
    dev.waiting.push(() => {
      if (p.get('action') === 'mode') dev.wake.approvalMode = p.get('value');
      else if (p.get('action') === 'quiet_end') dev.wake.quietEnd = 420;
      else dev.wake.wakeups = dev.wake.wakeups.filter((w) => w.id !== p.get('id'));
    });
    return r.fulfill({ json: { ok: true } });
  });
  await seedToken(page);
  await openApp(page);
  await show(page, 'assistant-routines');
  return dev;
}

for (const [act, name, row] of [['approve', 'Approve', 'Weekly review'], ['pause', 'Pause', 'Morning digest'], ['delete', 'Delete', 'Electricity price watch']]) {
  test(`${act} a routine while an answer runs: it says when it applies, and shows the new state by itself`, async ({ page }) => {
    const dev = await busyDevice(page), it = page.locator('#loopList tr', { hasText: row });
    await it.getByRole('button', { name, exact: true }).click();
    if (await page.locator('#modalOv').isVisible()) await confirmModal(page);
    await expect(page.locator('#loopMsg')).toHaveText(LATER);
    const before = dev.reads;
    await expect.poll(() => dev.reads, { timeout: 9000 }).toBeGreaterThan(before + 1);   // it asks again by itself
    await expect(page.locator('#loopMsg')).toHaveText(LATER);
    dev.done();
    if (act === 'delete') await expect(it).toHaveCount(0, { timeout: 5000 });
    else await expect(it.getByRole('button', { name: act === 'pause' ? 'Resume' : 'Pause' })).toBeVisible({ timeout: 5000 });
    await expect(page.locator('#loopMsg')).not.toContainText('Applies');
    const after = dev.reads;
    await page.waitForTimeout(4000);
    expect(dev.reads, 'nothing waits, nothing is asked').toBe(after);
  });
}

test('a new routine while an answer runs: "Created" stands only when it is in the list', async ({ page }) => {
  const dev = await busyDevice(page);
  await page.locator('#lpName').fill('Water the plants');
  await page.locator('#lpPrompt').fill('Remind me to water the plants.');
  await page.locator('#lpCreate').click();
  await expect(page.locator('#lpMsg')).toHaveText(LATER);
  await expect(page.locator('#loopList')).not.toContainText('Water the plants');
  dev.done();
  await expect(page.locator('#loopList')).toContainText('Water the plants', { timeout: 5000 });
  await expect(page.locator('#lpMsg')).toHaveText('Created');
});

test('a wake-up approved while an answer runs, and the two settings: the choice stays, and applies later', async ({ page }) => {
  const dev = await busyDevice(page);
  await page.locator('#wkApprove').click();
  await expect(page.locator('#wkPendMsg')).toHaveText(LATER);
  dev.done();
  await expect(page.locator('#wkPending')).toBeHidden({ timeout: 5000 });
  await page.locator('#wkPolicy').selectOption('auto');
  await page.locator('#wkQuietEnd').fill('07:00');
  await page.locator('#wkQuietEnd').blur();
  await expect(page.locator('#wkMsg')).toHaveText(LATER);
  await page.waitForTimeout(3500);
  await expect(page.locator('#wkPolicy')).toHaveValue('auto');      // not flipped back by a read of what still stands
  await expect(page.locator('#wkQuietEnd')).toHaveValue('07:00');
  dev.done();
  await expect(page.locator('#wkMsg')).toHaveText('Quiet hours now end at 07:00.', { timeout: 5000 });
  await expect(page.locator('#wkPolicy')).toHaveValue('auto');
});

// Cloud access: the relay takes the change some seconds later, or never.
async function cloudDevice(page, cloud, after, applies) {
  const dev = { cloud, posts: 0 };
  await useState(page, 'own');
  await page.route('**/api/state', (r) => r.fulfill({ json: { ...STATES.own.api['/api/state'], cloud: dev.cloud } }));
  await page.route('**/api/cloud', (r) => { dev.posts++; if (applies) setTimeout(() => { dev.cloud = after; }, applies); return r.fulfill({ json: { ok: true } }); });
  await seedToken(page);
  await openApp(page);
  await show(page, 'device');
  return dev;
}
const PAIRED = { line: '', state: 'paired', paired: true, online: true, optIn: true }, OFF = { line: 'Cloud access is off.', state: 'off', paired: false, optIn: false };
const CODE = { line: 'Waiting for the code.', state: 'pairing', paired: false, optIn: true, code: 'CN-4821-QK' };
for (const [button, from, to, words] of [['#cloudUnpair', PAIRED, OFF, 'Unpaired.'], ['#cloudOff', { ...CODE, state: 'connecting', code: '' }, OFF, 'Cloud access off.'],
  ['#cloudPair', OFF, CODE, 'Pairing started - scan the QR or enter the code.']]) {
  test(`${button.slice(1)}: "${words}" only after the device says so`, async ({ page }) => {
    const dev = await cloudDevice(page, from, to, 5000);
    await page.locator(button).click();
    if (button === '#cloudUnpair') await confirmModal(page);
    await page.waitForTimeout(3000);
    await expect(page.locator('#cloudMsg')).toHaveAttribute('data-fb', 'pending');
    await expect(page.locator('#cloudMsg')).not.toContainText(words);
    await expect(page.locator('#cloudMsg')).toContainText(words, { timeout: 7000 });
    await expect(page.locator('#cloudMsg')).toHaveAttribute('data-fb', 'ok');
    await expect(page.locator('#cloudPair')).toBeVisible({ visible: to === OFF });     // the page shows that same state
    expect(dev.posts).toBe(1);
  });
}
test('cloudUnpair that never takes: the page stops waiting after 25 s and says so', async ({ page }, info) => {
  test.skip(info.project.name !== 'desktop', 'one long wait is enough');
  test.setTimeout(90_000);
  await cloudDevice(page, PAIRED, OFF, 0);
  await page.locator('#cloudUnpair').click();
  await confirmModal(page);
  await expect(page.locator('#cloudMsg')).toHaveText("The device hasn't done it yet. Check this page again in a minute.", { timeout: 45_000 });
  await expect(page.locator('#cloudMsg')).toHaveAttribute('data-fb', 'error');
  await expect(page.locator('#cloudUnpair')).toBeEnabled();
});

for (const [full, words, fb] of [[true, 'Calibrated - this reading is now the 100% anchor.', 'ok'], [false, "The battery doesn't read as full. Charge it fully, then try again.", 'error']]) {
  test(`Set To 100% with a battery that is ${full ? '' : 'not '}full`, async ({ page }) => {
    await useState(page, 'own');
    const st = STATES.own.api['/api/state']; let calibrated = false;
    await page.route('**/api/state', (r) => r.fulfill({ json: { ...st, batt: { ...st.batt, calibrated } } }));
    await page.route('**/api/battcal', (r) => { calibrated = full; return r.fulfill({ json: { ok: true } }); });
    await seedToken(page);
    await openApp(page);
    await show(page, 'device');
    await page.locator('#battcalBtn').click();
    await confirmModal(page);
    await expect(page.locator('#battcalMsg')).toHaveText(words, { timeout: 12_000 });
    await expect(page.locator('#battcalMsg')).toHaveAttribute('data-fb', fb);
  });
}
