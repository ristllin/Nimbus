// Lane E2-PAGE1: small things the page got wrong on the way. The fallback order's check boxes were in the page and not
// on the screen (a rule for labels in a row hid them); the screen behind "Device" was headed otherwise; the Updates
// table still said "installing" for the version that was already running (item 113); Home read the whole chat history
// at every page start (item 109).
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { STATES, VIEWS, useState, show } from './_states.mjs';

test.afterEach(async ({ page }) => { await page.unrouteAll({ behavior: 'ignoreErrors' }); });
const start = async (page, state = 'own') => { await useState(page, state); await seedToken(page); await openApp(page); };

for (const list of ['provPrio', 'subPrio']) {
  test(`the fallback order (${list}): each provider's box is on the screen, and a press takes it out and puts it back`, async ({ page }, info) => {
    await start(page);
    const sent = [], kept = { ...STATES.own.api['/api/orch'] };
    await page.route('**/api/orch', (r) => {     // it keeps what it is told, as a device does
      if (r.request().method() === 'POST') sent.push((kept[list] = new URLSearchParams(r.request().postData()).get(list)));
      return r.fulfill({ json: r.request().method() === 'POST' ? { ok: true } : kept });
    });
    await show(page, 'assistant-llm');
    const rows = page.locator(`#${list}List > .row`), boxes = rows.locator('input[type=checkbox]');
    await expect(boxes).toHaveCount(6);
    for (let i = 0; i < 6; i++) {
      await expect(boxes.nth(i)).toBeVisible();
      const b = await boxes.nth(i).boundingBox();
      expect(b.width >= 12 && b.height >= 12, JSON.stringify(b)).toBe(true);
    }
    const before = STATES.own.api['/api/orch'][list].split(','), name = { anthropic: 'Anthropic', mistral: 'Mistral' }[before[0]];
    const it = rows.filter({ hasText: name }), box = it.locator('input');
    const press = () => (info.project.name === 'phone' ? it.locator('label').tap() : box.click());   // a finger may land on the name
    await press();
    await expect(box).not.toBeChecked();
    await expect(it).toContainText('(off)');
    await expect.poll(() => sent).toEqual([before.slice(1).join(',')]);
    await page.waitForTimeout(700);              // the page has read back what the device keeps
    await press();
    await expect(box).toBeChecked();
    await expect.poll(() => sent.at(-1)).toBe([...before.slice(1), before[0]].join(','));   // it comes back as the last one
    expect(sent.length).toBe(2);
  });
}

test('the screen behind Device is headed Device', async ({ page }) => {
  await start(page);
  await show(page, 'device');
  await expect(page.locator('.tab[data-p=device]')).toHaveText('Device');
  await expect(page.locator('#pane-set .ptitle')).toHaveText('Device');
});

// An install over the cable names no version: until the restart its state says so, after it the new version runs (E2-FIX651).
for (const [last, fw, says, ota = 'idle'] of [
  ['installing v6.5.0', 'v6.5.0', 'Installed. The device checks it for about two minutes.'],
  ['installing 6.5.0', 'v6.5.0', 'Installed. The device checks it for about two minutes.'],
  ['installing v6.5.1', 'v6.5.0', 'installing v6.5.1'],
  ['installing v6.5.1', 'v6.5.0', 'installing v6.5.1', 'rebooting'],
  ['installing usb', 'v6.5.0', 'installing usb', 'verifying'],
  ['installing usb', 'v6.5.0', 'installing usb', 'rebooting'],
  ['installing usb', 'v6.5.0', 'Installed. The device checks it for about two minutes.'],
  ['installing usb', 'v6.5.0', 'Installed. The device checks it for about two minutes.', 'checking'],
  ['ok v6.5.0', 'v6.5.0', 'ok v6.5.0'],
  ['', 'v6.5.0', '-'],
]) {
  test(`last update result "${last}" while ${fw} runs (${ota})`, async ({ page }) => {
    await start(page);
    await page.route('**/api/state', (r) => r.fulfill({ json: { ...STATES.own.api['/api/state'], fw, ota, lastOta: last } }));
    await show(page, 'device');
    await expect(page.locator('#fwCur')).toContainText(fw);
    await expect(page.locator('#fwLast')).toHaveText(says);
  });
}

// A Virtual Nimbus whose approved chats hold no Admin: where the notices about limits go (E2-HST1). A device sends no such line.
test('the hint under the Telegram chats shows when there is one, and goes', async ({ page }) => {
  await start(page, 'hosted');
  let ownerNote = 'No chat here is yours yet. Until you make your own chat an Admin, the assistant on Telegram does not know your web conversation, memories or files, and notices about limits show here only.';
  await page.route('**/api/telegram', (r) => r.fulfill({ json: { ...STATES.own.api['/api/telegram'], ownerNote } }));
  await show(page, 'assistant-connectors');
  await page.evaluate(() => loadTelegram());
  await expect(page.locator('#tgChips + #tgOwnerNote')).toHaveText(ownerNote);
  await expect(page.locator('#tgOwnerNote')).toBeVisible();
  ownerNote = undefined;
  await page.evaluate(() => loadTelegram());
  await expect(page.locator('#tgOwnerNote')).toBeHidden();
});

// The board, 27 Dec 2026: lowest free internal memory 10,084 B with two reads of the history, 12,120 B with one and
// 16,188 B with none, so it is read for the screen that shows it and for nothing else.
test('the chat history is read once each time Chat is opened, and by no other screen', async ({ page }) => {
  test.setTimeout(90_000);
  const seen = { reads: 0, now: 0, most: 0 };
  await start(page);
  await page.route('**/api/mem/episodic?*', async (r) => {
    seen.reads++; seen.most = Math.max(seen.most, ++seen.now);
    await new Promise((ok) => setTimeout(ok, 700));
    seen.now--; await r.fallback();
  });
  const reads = async (step, n) => { await page.waitForTimeout(1500); expect(seen.reads, 'reads after: ' + step).toBe(n); };
  await page.reload();
  await expect(page.locator('#pane-dash')).toBeVisible();
  await page.waitForTimeout(3000);
  await reads('the page loads on Home', 0);
  for (const [view] of VIEWS) if (view !== 'chat' && (await show(page, view))) await reads(view, 0);
  await page.keyboard.press('Escape');               // the search is the last of them
  await show(page, 'chat');
  await expect(page.locator('#chatLog')).toContainText('It rains until four.');
  await expect(page.locator('#chatLog')).toContainText('Results arrived from a session');
  await reads('Chat opened', 1);
  await show(page, 'home');
  await reads('Chat left', 1);
  await show(page, 'chat');
  await reads('Chat opened again', 2);
  await page.reload();
  const phone = test.info().project.name === 'phone';   // there a reload stays on the screen it was on (E2-PHN1)
  await expect(page.locator(phone ? '#pane-chat' : '#pane-dash')).toBeVisible();
  await reads(phone ? 'a reload on Chat opens Chat' : 'a reload while Chat was open lands on Home', phone ? 3 : 2);
  if (!phone) await show(page, 'chat');
  await expect(page.locator('#chatLog')).toContainText('It rains until four.');
  await reads('Chat opened after the reload', 3);
  await page.evaluate(() => { loadChatHistory(); loadChatHistory(); loadChatHistory(); });   // three wishes at once
  await page.waitForTimeout(1500);
  await reads('three wishes: the first, and one more for the rest', 5);
  expect(seen.most).toBe(1);
});
