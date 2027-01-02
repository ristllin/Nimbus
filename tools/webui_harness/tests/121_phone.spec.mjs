// Lane E2-PAGE1 (the owner on a phone, 26 Dec 2026: "lots of chopped or cut midline labels on buttons"): on a phone
// every screen can be read and hit. Every destination and sub-tab, with every fold and ? line open, in the states a
// device is really in, at 360 and 390 px: no word broken inside, no label, pill, select value or placeholder cut,
// fields 16 px or more (iOS zooms in below), text 12 px or more, touch targets 44 px or more, no sideways scroll.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { STATES, ALL_VIEWS, useState, show } from './_states.mjs';
import { probe, lines } from './_phone.mjs';

const phone = (page, width) => page.setViewportSize({ width, height: 844 });
test.beforeEach(({}, info) => { test.skip(info.project.name !== 'phone', 'a phone screen'); test.setTimeout(120_000); });
test.afterEach(async ({ page }) => { await page.unrouteAll({ behavior: 'ignoreErrors' }); });

for (const width of [360, 390]) {
  for (const state of Object.keys(STATES)) {
    test(`${state} at ${width} px: every screen can be read and hit`, async ({ page }) => {
      await phone(page, width);
      await useState(page, state);
      await seedToken(page);
      await openApp(page);
      const found = [];
      for (const [view] of ALL_VIEWS) if (await show(page, view)) found.push(...lines(view, await page.evaluate(probe)));
      expect(found, found.length + ' findings').toEqual([]);
    });
  }

  test(`the sign-in page and a dialog at ${width} px`, async ({ page }) => {
    await phone(page, width);
    await page.goto('/');
    await expect(page.locator('#authgate')).toBeVisible();
    const found = lines('sign-in', await page.evaluate(probe));
    await page.evaluate(() => localStorage.setItem('nimbusTok', 'HARNESSTOKEN123456'));
    await openApp(page);
    await page.evaluate(() => { _openModal({ kind: 'prompt', title: 'New skill', body: 'Letters, digits, - and _, up to 23 characters.', value: 'household-energy-notes', ok: 'Start Empty', alt: 'Start From Editor' });
      toast('Couldn\'t save: device storage is full. Remove an unused provider key or connector and try again.', 60000); });
    found.push(...lines('dialog', await page.evaluate(probe)));
    expect(found).toEqual([]);
    const t = await page.locator('#toast').boundingBox();   // a long line uses the width a phone has
    expect(t.x >= 0 && t.x + t.width <= width && t.width > width * 0.7, JSON.stringify(t)).toBe(true);
  });

  test(`the setup wizard at ${width} px`, async ({ page }) => {
    await phone(page, width);
    await useState(page, 'cumulo');
    await page.route('**/api/state', (r) => r.fulfill({ json: { ...STATES.cumulo.api['/api/state'], needsOnboarding: true, provVerified: true } }));
    await seedToken(page);
    await page.goto('/');
    await expect(page.locator('#onbov')).toBeVisible();
    const found = [], steps = await page.locator('#onbDots span').count();
    for (let i = 0; i < steps; i++) {
      await page.waitForTimeout(200);
      found.push(...lines('wizard ' + (await page.locator('#onbTitle').innerText()), await page.evaluate(probe)));
      const next = page.locator((await page.locator('#onbSkip').isVisible()) ? '#onbSkip' : '#onbNext');
      if (i < steps - 1 && (await next.isEnabled())) await next.click();
    }
    expect(found).toEqual([]);
  });
}
