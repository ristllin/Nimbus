// Lane E2-PAGE1, what the orchestrator saw on the pictures (27 Dec 2026): the small grey text was too dark to read, the
// clock of a time field black on black, buttons touched the text above them, Delete looked like the main button.
// Every screen of the page, on a phone and on a desktop, with every fold open, against those four rules.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { STATES, VIEWS, useState, show } from './_states.mjs';
import { look, lines } from './_phone.mjs';

test.beforeEach(() => test.setTimeout(120_000));
test.afterEach(async ({ page }) => { await page.unrouteAll({ behavior: 'ignoreErrors' }); });
const start = async (page, state) => { await useState(page, state); await seedToken(page); await openApp(page); };

for (const state of Object.keys(STATES)) {
  test(`${state}: text stands out, buttons stand apart, and nothing that destroys looks like the main button`, async ({ page }) => {
    await start(page, state);
    const found = [];
    for (const [view] of VIEWS) if (await show(page, view)) found.push(...lines(view, await page.evaluate(look)));
    expect(found, found.length + ' findings').toEqual([]);
  });
}

test('the browser draws its own parts for a dark page, and a label stands above its explanation', async ({ page }) => {
  await start(page, 'own');
  await show(page, 'assistant-routines');
  const got = await page.evaluate(() => {
    const v = (n) => parseInt(getComputedStyle(document.documentElement).getPropertyValue(n).trim().slice(1, 3), 16);
    return { root: getComputedStyle(document.documentElement).colorScheme, clock: getComputedStyle(document.querySelector('#wkQuietEnd')).colorScheme, ink: [v('--ink3'), v('--ink2'), v('--ink')] };
  });
  expect([got.root, got.clock]).toEqual(['dark', 'dark']);
  expect(got.ink[1] - got.ink[0] >= 24 && got.ink[2] - got.ink[1] >= 24, String(got.ink)).toBe(true);
});

test('what says "under Models" or "under Usage" leads there', async ({ page }) => {
  await start(page, 'nokey');
  await show(page, 'assistant-tools', false);
  const go = page.locator('[data-ab=image] .abst a');
  await expect(page.locator('[data-ab=image] .abst')).toHaveText('Nothing can do this yet. Add a Cumulo key or an OpenAI key under Models.');
  await expect(go).toHaveText('Models');
  const el = await go.elementHandle();
  await page.waitForTimeout(5500);                 // the page reads its settings again and leaves the link where it is
  expect(await el.evaluate((e) => e.isConnected)).toBe(true);
  await go.click();
  await expect(page.locator('#subpane-llm')).toBeVisible();
  await expect(page.locator('.subtab[data-sp=llm]')).toHaveClass(/\bon\b/);
  expect(new URL(page.url()).hash).toBe('');
});

test('a limit that is reached leads to Usage', async ({ page }) => {
  await start(page, 'paused');
  await show(page, 'assistant-tools', false);
  const line = page.locator('[data-ab=image] .abst');
  await expect(line).toHaveText('Paused: the monthly limit you set is reached. Change it under Usage.');
  await line.locator('a').click();
  await expect(page.locator('#pane-usage')).toBeVisible();
});
