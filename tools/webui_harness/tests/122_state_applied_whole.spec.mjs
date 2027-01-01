// Lane E2-PAGE1: what the device says is applied to the end. applyState read a variable that a cleanup had removed
// (tc, 6.0.0 to 6.4.1); loadState catches every error, so nothing was seen, and everything after that line was dead:
// Save for the device name, the timezone and the day start, Sync now, the touch orientation and the rows of
// "Customize battery mode". So: no screen in no state a device can be in runs into a mistake of the script (_test.mjs
// fails the spec on one, also when the page catches it), one step that fails stops no other and is told in the console,
// and an empty catch hides a lost connection only.
import { goPage } from './_helpers.mjs';
import { test, expect } from './_test.mjs';
import { seedToken, openApp, confirmModal } from './_helpers.mjs';
import { STATES, VIEWS, useState, show } from './_states.mjs';

test.describe('each throw counts', () => {
  test.use({ everyThrow: true });
  for (const state of Object.keys(STATES)) test(`${state}: every screen draws without a mistake in the script`, async ({ page }) => {
    test.setTimeout(90000);
    await useState(page, state);
    await seedToken(page);
    await openApp(page);
    for (const [view] of VIEWS) { await show(page, view); await page.keyboard.press('Escape'); }
    // The two big answers once more, as the timers bring them, and on a board with a capacitive touch panel.
    await page.evaluate(async () => {
      for (const [path, fn] of [['/api/state', applyState], ['/api/orch', applyOrch]]) {
        const d = await (await fetch(path)).json();
        fn(d); fn({ ...d, touchCap: true, tchCal: '0,320,0,240,5' });
      }
    });
  });
});

test.describe('the rule of _test.mjs itself', () => {
  test.use({ faultsExpected: true });
  test('a mistake that a catch of the page hides is a fault, a lost connection is none', async ({ page, faults }) => {
    await seedToken(page);
    await openApp(page);
    await page.route('**/api/gone', (r) => r.abort());
    await page.evaluate(() => fetch('/api/gone').then((r) => r.json()).catch(() => {}));
    expect(faults).toEqual([]);
    await page.evaluate(() => Promise.resolve().then(() => null.x).catch(() => {}));
    await expect.poll(() => faults.join()).toContain('Page error: TypeError');
  });

  test.describe('everyThrow', () => {
    test.use({ everyThrow: true });
    test('a mistake nobody tells is a fault too', async ({ page, faults }) => {
      await seedToken(page);
      await openApp(page);
      await page.evaluate(() => { try { _abDraw(null); } catch (e) { /* what an empty catch did until 6.4.1 */ } });
      await expect.poll(() => faults.join()).toContain('in _abDraw');
    });
  });
});

// The debugger held the page at each throw, and a click that landed there was gone: specs 57 and 93 failed now and then.
test('no click is lost while the page meets one error after the other', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  await page.evaluate(() => { setInterval(() => { try { JSON.parse('{'); } catch (e) { /* the page meets many */ } }, 4); });
  for (let i = 0; i < 12; i++) {
    const d = i % 2 ? 'home' : 'device', tab = page.locator(`.tab[data-p=${d}]`);
    await goPage(page, d);
    await expect(tab).toHaveClass(/\bon\b/, { timeout: 1500 });
  }
});

test('Home and Device save the name, the timezone, the day start and a battery-mode value', async ({ page }) => {
  await useState(page, 'own');
  const sent = [];
  await page.route('**/api/config', async (r) => { sent.push(r.request().postData() || ''); await r.fulfill({ json: { ok: true } }); });
  await seedToken(page);
  await openApp(page);
  if (test.info().project.name === 'phone') await page.evaluate(() => openTopic('name'));
  await page.locator('#devName').fill('Kitchen Nimbus');
  await page.locator('#devNameSave').click();
  await show(page, 'device');
  await page.locator('#devTz').fill('CET-1CEST,M3.5.0,M10.5.0/3');
  await page.locator('#devTzSave').click();
  await page.locator('#day_starts').fill('05:30');
  await page.locator('#day_startsSave').click();
  await page.locator('#p_ringMax').fill('100');
  await page.locator('#p_ringMax').locator('xpath=..').getByRole('button', { name: 'Set', exact: true }).click();
  await expect.poll(() => sent.length).toBe(4);
  for (const [i, words] of [['devName', 'Kitchen Nimbus'], ['devTz', 'CET-1CEST,M3.5.0,M10.5.0/3'], ['day_starts', '05:30'], ['p_ringMax', '100']].entries())
    for (const w of words) expect([...new URLSearchParams(sent[i])].flat()).toContain(w);
});

// A device at home is reached over plain http, where a browser gives a page no clipboard: the copy buttons did nothing.
for (const [how, clipboard] of [['no clipboard, as on plain http', 'undefined'], ['a clipboard that refuses', "{ writeText: () => Promise.reject(new DOMException('no', 'NotAllowedError')) }"]]) {
  test(`copy buttons with ${how}: copied all the same, or said`, async ({ page }) => {
    await page.addInitScript(`Object.defineProperty(navigator, 'clipboard', { value: ${clipboard} });
      window.__copied = []; document.execCommand = (c) => { window.__copied.push(c + ' ' + document.activeElement.value); return !window.__refuse; };`);
    await useState(page, 'cumulo');     // pairing: the Cloud link code is on the screen
    await seedToken(page);
    await openApp(page);
    await show(page, 'device');
    const code = await page.locator('#idToken').innerText();
    for (const [id, text, said] of [['#idToken', code, 'Sign-in code copied'], ['#cxLanCopy', 'nimbus.local', 'Address copied'], ['#cloudCopy', 'CN-4821-QK', 'Cloud link code copied']]) {
      await page.locator(id).click();
      await expect(page.locator('#toast')).toHaveText(said);
      expect(await page.evaluate(() => window.__copied.pop())).toBe('copy ' + text);
    }
    await page.evaluate(() => { window.__refuse = true; });
    await page.locator('#idToken').click();
    await expect(page.locator('#toast')).toHaveText("Couldn't copy. Select it instead.");
  });
}

// Restart and Power Off cover the page; an answer that was on its way when they did finds its elements.
for (const [button, words] of [['#homeRestart', 'Restarting'], ['#homePowerOff', 'The device is off']]) {
  test(`${button.slice(5)}: the page says so, stops asking, and a late answer breaks nothing`, async ({ page }) => {
    await useState(page, 'own');
    await seedToken(page);
    await openApp(page);
    await page.route('**/api/{restart,poweroff}', (r) => r.fulfill({ json: { ok: true } }));
    let asked = 0;
    await page.route('**/api/{state,orch,health}', async (r) => { asked++; await new Promise((ok) => setTimeout(ok, 700)); await r.fallback(); });
    await page.evaluate(() => { loadState(); loadOrch(); loadHealth(); });
    await page.locator(button).click();
    await confirmModal(page);
    await expect(page.getByRole('heading', { name: words, exact: true })).toBeVisible();
    await page.waitForTimeout(2500);       // the answers land; the timers would ask every 3 to 5 s
    const then = asked;
    await page.waitForTimeout(2000);
    expect(asked).toBe(then);
    await expect(page.getByRole('heading', { name: words, exact: true })).toBeVisible();
    expect(await page.evaluate(() => { document.querySelector('#devNameSave').focus(); return document.activeElement.id; })).not.toBe('devNameSave');   // what is under it is out of reach
  });
}

test.describe('with a step broken on purpose', () => {
  test.use({ faultsExpected: true });
  test('the other steps still run, and the console says what broke', async ({ page }) => {
    const told = [];
    page.on('console', (m) => m.type() === 'error' && told.push(m.text()));
    await useState(page, 'own');
    await seedToken(page);
    await openApp(page);
    await page.evaluate(() => { window.renderDevTiles = () => missingName; window._sbxStatus = () => null.x; });
    await page.evaluate(async () => {
      document.querySelector('#params').innerHTML = ''; delete document.querySelector('#params').dataset.sig;
      loadState(); loadOrch(); });
    await expect(page.locator('#params')).toContainText('Ring brightness limit');
    await expect.poll(() => told.filter((t) => t.includes('Page error')).join('\n')).toMatch(/missingName is not defined[^]*reading 'x'/);
  });

  test('an empty catch tells a mistake and stays quiet about a lost connection', async ({ page }) => {
    const told = [];
    page.on('console', (m) => m.type() === 'error' && m.text().includes('Page error') && told.push(m.text()));
    await seedToken(page);
    await openApp(page);
    await page.route('**/api/gone**', (r) => r.abort());
    const got = await page.evaluate(async () => {
      const out = [];
      await fetch('/api/gone').then((r) => r.json()).catch((e) => { out.push(e instanceof TypeError); });
      await fetch('/api/gone', { method: 'POST' }).catch((e) => { out.push(e instanceof TypeError); });
      await Promise.reject(401).catch(() => {});
      await Promise.resolve('{').then(JSON.parse).catch(() => {});
      await Promise.resolve().then(() => null.x).catch(() => {});
      return out;
    });
    expect(got).toEqual([true, true]);
    expect(told).toHaveLength(1);
    expect(told[0]).toContain("reading 'x'");
  });
});
