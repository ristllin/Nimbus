// Lane E2-Z78: the whole files listing comes in bounded pages. The server sends one page of the Telegram archive's
// read-only rows with the first store page and hands a cursor; the page shows what it has, says truly when more
// exists, fetches more on demand (?arc=<cursor>), and never shows a listing it could not finish as empty.
import { test, expect } from '@playwright/test';
import { seedToken, openApp, openSearch } from './_helpers.mjs';

const BASE = { present: true, count: 1, bytes: 1240, freeBytes: 1 << 30, shown: 1, listCount: 1, nextOffset: 1, more: false };
const arcRow = (i) => ({ project: 'telegram-990078780', name: `2026-12-13/r${String(i).padStart(16, '0')}.jpg`,
  bytes: 200, kind: 'image', createdAt: 0, readOnly: true });

async function routeList(page, pages, seen) {
  await page.route('**/api/files/list**', (r) => {
    const u = new URL(r.request().url());
    seen.push(u.search);
    const arc = u.searchParams.get('arc');
    const body = arc === null ? pages.first : pages[arc];
    return r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(body) });
  });
}

async function openFiles(page) {
  await openApp(page);
  await page.locator('.tab[data-p=memory]').click();
  await page.locator('summary', { hasText: 'Files' }).first().click();
}

test('the page follows the cursor to a screenful, fetches more on demand and says when the list is not complete', async ({ page }) => {
  await seedToken(page);
  const seen = [];
  const fifty = Array.from({ length: 50 }, (_, i) => arcRow(100 + i));
  await routeList(page, {
    first: { ...BASE, files: [{ project: 'plans', name: 'a.txt', bytes: 1240, kind: 'text', createdAt: 1 }, arcRow(1), arcRow(2)],
      archive: { state: 'more', cursor: '990078780/2026-12-13/16' } },
    '990078780/2026-12-13/16': { ...BASE, shown: 0, more: false, files: fifty,
      archive: { state: 'more', cursor: '990078780/2026-12-13/66' } },
    '990078780/2026-12-13/66': { ...BASE, shown: 0, more: false, files: [arcRow(3), arcRow(4)],
      archive: { state: 'error', cursor: '990078780/2026-12-13/68' } },
  }, seen);
  await openFiles(page);
  const rows = page.locator('#filesList tbody tr:not(#filesMoreRow)');
  await expect(rows).toHaveCount(53);   // 3 rows were short of a screenful: the page asked on by itself
  expect(seen.some((s) => s.includes('arc=990078780%2F2026-12-13%2F16'))).toBe(true);
  await expect(page.locator('#filesMore')).toHaveText('Show more saved Telegram files');
  await page.locator('#filesMore').click();
  await expect(rows).toHaveCount(55);
  // The card failed a read on that page: the page says the list is not complete and offers to try again.
  await expect(page.locator('#filesMore')).toContainText('could not be read from the card, so this list is not complete');
});

test('a first page with no rows yet follows the cursor and is never shown as empty', async ({ page }) => {
  await seedToken(page);
  const seen = [];
  await routeList(page, {
    first: { ...BASE, count: 0, shown: 0, listCount: 0, nextOffset: 0, files: [],
      archive: { state: 'more', cursor: '990078780/2026-12-13/16' } },
    '990078780/2026-12-13/16': { ...BASE, shown: 0, files: [], archive: { state: 'more', cursor: '990078780/2026-12-13/32' } },
    '990078780/2026-12-13/32': { ...BASE, shown: 0, files: [arcRow(9)], archive: { state: 'done' } },
  }, seen);
  await openFiles(page);
  await expect(page.locator('#filesList tbody tr')).toHaveCount(1);
  await expect(page.locator('#filesList')).not.toContainText('No files');
  await expect(page.locator('#filesMore')).toHaveCount(0);   // done: nothing more is offered
});

test('a store listing that is still busy is never shown as "No files"', async ({ page }) => {
  await seedToken(page);
  await routeList(page, {
    first: { ...BASE, count: 0, shown: 0, listCount: 0, nextOffset: 0, files: [],
      archive: { state: 'busy', cursor: '' } },
  }, []);
  await openFiles(page);
  await expect(page.locator('#filesMore')).toContainText('The card was busy');
  await expect(page.locator('#filesList')).not.toContainText('No files');
});

test('the search box says when not every file was searched', async ({ page }) => {
  await seedToken(page);
  await routeList(page, {
    first: { ...BASE, files: [{ project: 'plans', name: 'zebra.txt', bytes: 10, kind: 'text', createdAt: 1 }],
      archive: { state: 'more', cursor: '990078780/2026-12-13/16' } },
  }, []);
  await openApp(page);
  await openSearch(page);
  await page.locator('#searchInput').fill('zebra');
  await expect(page.locator('.sresult', { hasText: 'plans/zebra.txt' })).toBeVisible();
  await expect(page.locator('.sresult', { hasText: 'Not every file was searched' })).toBeVisible();
});
