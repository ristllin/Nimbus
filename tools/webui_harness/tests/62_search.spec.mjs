// CUM-62: global search - one palette over settings/actions, files, memory,
// sessions, and the embedded docs pack; keyboard reachable; results grouped.
import { test, expect } from '@playwright/test';
import { seedToken, openApp, openSearch } from './_helpers.mjs';

test('the search index (static) is pure and keyword-matches', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  const res = await page.evaluate(() => ({
    all: searchIndexStatic('').length,
    update: searchIndexStatic('update').map((x) => x.label),
    cloud: searchIndexStatic('pairing').map((x) => x.label),
    none: searchIndexStatic('zzzznope').length,
  }));
  expect(res.all).toBeGreaterThanOrEqual(10);
  expect(res.update).toContain('Check for updates');
  expect(res.cloud).toContain('Pair with the cloud');
  expect(res.none).toBe(0);
});

test('Ctrl+K opens the palette, Esc closes it', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  await page.keyboard.press('Control+k');
  await expect(page.locator('#searchOverlay')).toBeVisible();
  await expect(page.locator('#searchInput')).toBeFocused();
  await page.keyboard.press('Escape');
  await expect(page.locator('#searchOverlay')).toHaveCount(0);
});

test('"/" opens the palette when not typing in a field', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  await page.keyboard.press('/');
  await expect(page.locator('#searchOverlay')).toBeVisible();
});

test('the sidebar Search button opens the palette', async ({ page }, testInfo) => {
  // The sidebar (and its search button) exists only on the wide layout; on phone the
  // bottom tab bar replaces it and .searchbtn is display:none by design. The keyboard
  // paths ("/" and Ctrl+K) cover phone above.
  test.skip(testInfo.project.name === 'phone', 'sidebar search button is desktop-only');
  await seedToken(page);
  await openApp(page);
  await page.locator('#globalSearchBtn').click();
  await expect(page.locator('#searchOverlay')).toBeVisible();
});

test('results are grouped across sources', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  await openSearch(page);
  await page.locator('#searchInput').fill('update');
  // Settings & actions is synchronous; docs arrives from /api/docs/search.
  await expect(page.locator('.sgroup', { hasText: 'Settings & actions' })).toBeVisible();
  await expect(page.locator('.sresult', { hasText: 'Check for updates' })).toBeVisible();
  await expect(page.locator('.sgroup', { hasText: 'Docs' })).toBeVisible();
  await expect(page.locator('.sresult', { hasText: 'battery gate' })).toBeVisible();
});

// E2-SIZE1 (review S1, S3): every search request costs the device work (it unpacks its docs, it embeds the words), and
// the box sent one per letter. The live sources are asked once per pause, for the words as they stand then.
test('typing a phrase asks each live source once, for the whole phrase', async ({ page }) => {
  const asked = [];
  page.on('request', (r) => { if (/\/api\/(docs\/search|mem\/vector\?.*query=)/.test(r.url())) asked.push(new URL(r.url())); });
  await seedToken(page);
  await openApp(page);
  await openSearch(page);
  // Letter by letter with no pause between them (in one task, so a loaded test machine adds none).
  const settings = await page.evaluate((phrase) => {
    const box = document.getElementById('searchInput');
    for (let n = 1; n <= phrase.length; n++) {
      box.value = phrase.slice(0, n);
      box.dispatchEvent(new Event('input'));
    }
    return document.getElementById('searchResults').textContent;
  }, 'ring theme');
  expect(settings).toContain('Ring theme and demo');   // the static group never waits for the pause
  await expect(page.locator('.sgroup', { hasText: 'Docs' })).toBeVisible();
  await page.waitForTimeout(600);
  expect(asked.map((u) => `${u.pathname} ${u.searchParams.get('q') || u.searchParams.get('query')}`).sort())
    .toEqual(['/api/docs/search ring theme', '/api/mem/vector ring theme']);
});

test('a search read for older words that still waits its turn is never sent, and a late answer is not shown', async ({ page }) => {
  const docs = [];
  await page.route('**/api/docs/search**', async (route) => {
    const q = new URL(route.request().url()).searchParams.get('q');
    docs.push(q);
    if (docs.length === 1) await new Promise((r) => setTimeout(r, 1500));   // a slow device: the first answer comes late
    await route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify({ results: [{ id: 'x#y', title: `Docs for ${q}`, snippet: q }] }) });
  });
  await seedToken(page);
  await openApp(page);
  await openSearch(page);
  const input = page.locator('#searchInput');
  await input.fill('ring');
  await expect.poll(() => docs.length).toBe(1);      // sent, and the device takes its time
  await input.fill('ring bright');
  await page.waitForTimeout(400);                    // asked, waiting behind the first
  await input.fill('ring brightness');
  await expect(page.locator('.sresult', { hasText: 'Docs for ring brightness' })).toBeVisible({ timeout: 8000 });
  expect(docs).toEqual(['ring', 'ring brightness']);
  await expect(page.locator('.sresult', { hasText: /^Docs for ring(?! brightness)/ })).toHaveCount(0);
});

test('closing the search box inside the pause asks the device nothing', async ({ page }) => {
  const asked = [];
  page.on('request', (r) => { if (r.url().includes('/api/docs/search')) asked.push(r.url()); });
  await seedToken(page);
  await openApp(page);
  await openSearch(page);
  await page.locator('#searchInput').fill('ring');
  await page.keyboard.press('Escape');
  await page.waitForTimeout(600);
  expect(asked).toEqual([]);
});

// The queue's rule for a read somebody else wants too: the search's own wish to drop it never takes it from them.
test('a dropped search read never takes the same address from another reader', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  const got = await page.evaluate(async () => {
    const block = fetch('/api/models').catch(() => null);                    // holds the queue
    let wanted = true;
    const search = fetch('/api/files/list', { live: () => wanted }).then(() => 'answered', (e) => String(e));
    const only = fetch('/api/docs/search?q=zz', { live: () => wanted }).then(() => 'answered', (e) => String(e));
    const pane = fetch('/api/files/list').then((r) => r.status, (e) => String(e));
    wanted = false;
    await block;
    return { search: await search, only: await only, pane: await pane };
  });
  expect(got).toEqual({ search: 'answered', only: 'dropped', pane: 200 });
});

test('memory results appear from the memory source', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  await openSearch(page);
  await page.locator('#searchInput').fill('ring');
  await expect(page.locator('.sgroup', { hasText: 'Memory' })).toBeVisible();
  await expect(page.locator('.sresult', { hasText: 'one arc per active session' })).toBeVisible();
});

test('a memory search result opens the Long-term memory section', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  await openSearch(page);
  await page.locator('#searchInput').fill('ring');
  await page.locator('.sresult', { hasText: 'one arc per active session' }).click();
  await expect(page.locator('.tab[data-p=memory]')).toHaveClass(/on/);
  // The Long-term memory <details> in #pane-mem must be expanded (its recall
  // search input becomes visible) - proves _openGroup reaches non-Device panes.
  await expect(page.locator('#memq')).toBeVisible();
});

test('Enter on a result navigates to its destination', async ({ page }) => {
  await seedToken(page);
  await openApp(page);
  await openSearch(page);
  await page.locator('#searchInput').fill('memory');
  // First result is the "Memory" destination; Enter activates it.
  await page.keyboard.press('Enter');
  await expect(page.locator('#searchOverlay')).toHaveCount(0);
  await expect(page.locator('.tab[data-p=memory]')).toHaveClass(/on/);
});
