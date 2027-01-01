// Smoke: the page loads clean, the shell renders, and switching every nav
// destination throws no JS errors. This is the floor every other spec builds on.
import { test, expect } from './_test.mjs';
import { seedToken, collectErrors, openApp } from './_helpers.mjs';

test('page loads with no console/page errors and shows the nav', async ({ page }) => {
  await seedToken(page);
  const { errors } = collectErrors(page);
  await openApp(page);
  // Let the initial polls (state/orch/health) settle.
  await page.waitForTimeout(800);
  const nav = page.locator('nav.tabs .tab');
  expect(await nav.count()).toBeGreaterThanOrEqual(5);
  expect(errors, `unexpected JS errors:\n${errors.join('\n')}`).toEqual([]);
});

// The page rides the image as gzip and is sent as it is stored (lane E2-SIZE1): the browser
// must get it marked so, and never the page from a cache after an update.
test('the page, its script and the logo arrive as gzip under the same cache rules', async ({ page }) => {
  const heads = {};
  page.on('response', (r) => { heads[new URL(r.url()).pathname] = r.headers(); });
  await seedToken(page);
  await openApp(page);
  for (const path of ['/', '/app.js', '/logo.svg']) {
    expect(heads[path]?.['content-encoding'], path).toBe('gzip');
  }
  expect(heads['/']['cache-control']).toBe('no-store');
  expect(heads['/app.js']['cache-control']).toBe('private, max-age=31536000, immutable');   // asked for by its version (spec 130)
  expect(heads['/']['content-type']).toBe('text/html');
  expect(await page.evaluate(() => document.characterSet)).toBe('UTF-8');
});

test('every nav destination switches its pane with no errors', async ({ page }) => {
  await seedToken(page);
  const { errors } = collectErrors(page);
  await openApp(page);
  const tabs = page.locator('nav.tabs .tab:visible'); // a phone has four tabs, the desktop five
  const n = await tabs.count();
  for (let i = 0; i < n; i++) {
    await tabs.nth(i).click();
    await page.waitForTimeout(150);
    const pane = tabs.nth(i);
    await expect(pane).toHaveClass(/on/);
  }
  expect(errors, `errors while switching panes:\n${errors.join('\n')}`).toEqual([]);
});
