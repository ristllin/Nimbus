// Lane E2-Z78: the whole files listing comes in bounded pages. The server sends one page of the Telegram archive's
// read-only rows with the first store page and hands a cursor; the page shows what it has, says truly when more
// exists, fetches more on demand (?arc=<cursor>), and never shows a listing it could not finish as empty.
import { test, expect } from '@playwright/test';
import { seedToken, openApp, openSearch } from './_helpers.mjs';

const BASE = { present: true, count: 1, bytes: 1240, freeBytes: 1 << 30, shown: 1, listCount: 1, nextOffset: 1, more: false };
const arcRow = (i) => ({ project: 'telegram-990078780', name: `2026-12-13/r${String(i).padStart(16, '0')}.jpg`,
  bytes: 200, kind: 'image', createdAt: 0, readOnly: true });

// A page entry is a body, a list of bodies served in turn (the last one repeats), a function of the route, or
// {status: 503} (busy, with Retry-After) / {abort: true} (the network fails).
async function routeList(page, pages, seen) {
  await page.route('**/api/files/list**', async (r) => {
    const u = new URL(r.request().url());
    seen.push(u.search);
    const arc = u.searchParams.get('arc');
    let v = arc === null ? pages.first : pages[arc];
    if (Array.isArray(v)) v = v.length > 1 ? v.shift() : v[0];
    if (typeof v === 'function') return v(r);
    if (v && v.abort) return r.abort();
    if (v && v.status === 503)
      return r.fulfill({ status: 503, headers: { 'Retry-After': '5' }, contentType: v.text ? 'text/plain' : 'application/json',
        body: v.text ? 'busy' : '{"error":"busy"}' });
    return r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(v) });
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
      archive: { state: 'more', cursor: '2026-12-13/990078780/16' } },
    '2026-12-13/990078780/16': { ...BASE, shown: 0, more: false, files: fifty,
      archive: { state: 'more', cursor: '2026-12-13/990078780/66' } },
    '2026-12-13/990078780/66': { ...BASE, shown: 0, more: false, files: [arcRow(3), arcRow(4)],
      archive: { state: 'error', cursor: '2026-12-13/990078780/68' } },
  }, seen);
  await openFiles(page);
  const rows = page.locator('#filesList tbody tr:not(#filesMoreRow)');
  await expect(rows).toHaveCount(53);   // 3 rows were short of a screenful: the page asked on by itself
  expect(seen.some((s) => s.includes('arc=2026-12-13%2F990078780%2F16'))).toBe(true);
  await expect(page.locator('#filesMore')).toHaveText('Show more');
  await page.locator('#filesMore').click();
  await expect(rows).toHaveCount(55);
  // The card failed a read on that page: the page says the list is not complete and offers to try again.
  await expect(page.locator('#filesMore')).toContainText('could not be read, so this list is not complete');
});

test('a first page with no rows yet follows the cursor and is never shown as empty', async ({ page }) => {
  await seedToken(page);
  const seen = [];
  await routeList(page, {
    first: { ...BASE, count: 0, shown: 0, listCount: 0, nextOffset: 0, files: [],
      archive: { state: 'more', cursor: '2026-12-13/990078780/16' } },
    '2026-12-13/990078780/16': { ...BASE, shown: 0, files: [], archive: { state: 'more', cursor: '2026-12-13/990078780/32' } },
    '2026-12-13/990078780/32': { ...BASE, shown: 0, files: [arcRow(9)], archive: { state: 'done' } },
  }, seen);
  await openFiles(page);
  await expect(page.locator('#filesList tbody tr')).toHaveCount(1);
  await expect(page.locator('#filesList')).not.toContainText('No files');
  await expect(page.locator('#filesMore')).toHaveCount(0);   // done: nothing more is offered
});

test('an archive page the card was too busy to read, asked again three times, is never shown as "No files"', async ({ page }) => {
  await seedToken(page);
  const seen = [];
  await routeList(page, {
    first: { ...BASE, count: 0, shown: 0, listCount: 0, nextOffset: 0, files: [],
      archive: { state: 'busy', cursor: '' } },
    '': { ...BASE, shown: 0, files: [], archive: { state: 'busy', cursor: '' } },
  }, seen);
  await openFiles(page);
  await expect(page.locator('#filesMore')).toContainText('The card was busy');
  await expect(page.locator('#filesList')).not.toContainText('No files');
  expect(seen.filter((q) => q.startsWith('?arc=')).length).toBe(3);   // asked again by itself, three times
});

test('a busy archive page asked again gets its rows', async ({ page }) => {
  await seedToken(page);
  const seen = [];
  await routeList(page, {
    first: { ...BASE, files: [], count: 0, shown: 0, listCount: 0, nextOffset: 0, archive: { state: 'busy', cursor: '2026-12-13/990078780/16' } },
    '2026-12-13/990078780/16': [{ ...BASE, shown: 0, files: [], archive: { state: 'busy', cursor: '2026-12-13/990078780/16' } },
      { ...BASE, shown: 0, files: [arcRow(1), arcRow(2)], archive: { state: 'done' } }],
  }, seen);
  await openFiles(page);
  await expect(page.locator('#filesList tbody tr')).toHaveCount(2);
  await expect(page.locator('#filesMore')).toHaveCount(0);
});

const twoPages = (hop) => ({
  first: { ...BASE, files: Array.from({ length: 50 }, (_, i) => arcRow(i)), archive: { state: 'more', cursor: '2026-12-13/990078780/50' } },
  '2026-12-13/990078780/50': hop,
});

test('a hop answered busy keeps the rows and offers the same cursor', async ({ page }) => {
  await seedToken(page);
  const seen = [];
  await routeList(page, twoPages([{ status: 503 }, { ...BASE, shown: 0, files: [arcRow(60)], archive: { state: 'done' } }]), seen);
  await openFiles(page);
  const rows = page.locator('#filesList tbody tr:not(#filesMoreRow)');
  await expect(rows).toHaveCount(50);
  await page.locator('#filesMore').click();
  await expect(page.locator('#filesMore')).toContainText('The card was busy');
  await expect(rows).toHaveCount(50);   // the rows stay
  await page.locator('#filesMore').click();
  await expect(rows).toHaveCount(51);
  expect(seen.filter((q) => q.includes('arc=2026-12-13%2F990078780%2F50')).length).toBe(2);   // the same cursor
});

test('a hop that fails on the network keeps the rows and offers the same cursor', async ({ page }) => {
  await seedToken(page);
  const seen = [];
  await routeList(page, twoPages([{ abort: true }, { ...BASE, shown: 0, files: [arcRow(60)], archive: { state: 'done' } }]), seen);
  await openFiles(page);
  const rows = page.locator('#filesList tbody tr:not(#filesMoreRow)');
  await expect(rows).toHaveCount(50);
  await page.locator('#filesMore').click();
  await expect(page.locator('#filesMore')).toContainText('The list stopped here');
  await expect(rows).toHaveCount(50);
  await expect(page.locator('#filesList')).not.toContainText('Files unavailable');
  await page.locator('#filesMore').click();
  await expect(rows).toHaveCount(51);
});

test('the busy re-ask keeps to the 5 s bound', async ({ page }) => {
  await seedToken(page);
  const seen = [];
  await routeList(page, {
    first: { ...BASE, files: [], count: 0, shown: 0, listCount: 0, nextOffset: 0, archive: { state: 'busy', cursor: '' } },
    '': async (r) => {   // each busy answer takes 2.2 s: the second one lands past 5 s
      await new Promise((res) => setTimeout(res, 2200));
      return r.fulfill({ status: 200, contentType: 'application/json',
        body: JSON.stringify({ ...BASE, shown: 0, files: [], archive: { state: 'busy', cursor: '' } }) });
    },
  }, seen);
  await openFiles(page);
  await expect(page.locator('#filesMore')).toContainText('The card was busy', { timeout: 10000 });
  expect(seen.filter((q) => q.startsWith('?arc=')).length).toBe(2);   // not three: 5 s had passed
});

test('a hop refused by the device, not the card, says the device was busy', async ({ page }) => {
  await seedToken(page);
  const seen = [];
  await routeList(page, twoPages([{ status: 503, text: true }, { ...BASE, shown: 0, files: [arcRow(60)], archive: { state: 'done' } }]), seen);
  await openFiles(page);
  await expect(page.locator('#filesList tbody tr:not(#filesMoreRow)')).toHaveCount(50);
  await page.locator('#filesMore').click();
  await expect(page.locator('#filesMore')).toHaveText('The device was busy. Show more');
});

test('a page that passed an unreadable folder says the list is not complete', async ({ page }) => {
  await seedToken(page);
  await routeList(page, {
    first: { ...BASE, files: [arcRow(1)], archive: { state: 'done', unread: true } },
  }, []);
  await openFiles(page);
  await expect(page.locator('#filesMoreRow')).toHaveText('Some files could not be read, so this list is not complete.');
  await expect(page.locator('#filesMore')).toHaveCount(0);
});

test('a double click on "Show more" fetches the next page once', async ({ page }) => {
  await seedToken(page);
  const seen = [];
  let release;
  const gate = new Promise((r) => { release = r; });
  await routeList(page, twoPages(async (r) => {
    await gate;
    return r.fulfill({ status: 200, contentType: 'application/json',
      body: JSON.stringify({ ...BASE, shown: 0, files: [arcRow(60)], archive: { state: 'done' } }) });
  }), seen);
  await openFiles(page);
  await expect(page.locator('#filesList tbody tr:not(#filesMoreRow)')).toHaveCount(50);
  await page.locator('#filesMore').dblclick();
  release();
  await expect(page.locator('#filesList tbody tr:not(#filesMoreRow)')).toHaveCount(51);
  await page.waitForTimeout(300);
  expect(seen.filter((q) => q.startsWith('?arc=')).length).toBe(1);
  await expect(page.locator('#filesList tbody tr:not(#filesMoreRow)')).toHaveCount(51);
});

test('a refresh during a follow: the stale listing touches nothing', async ({ page }) => {
  await seedToken(page);
  const seen = [];
  let release;
  const gate = new Promise((r) => { release = r; });
  let firstHop = true;
  await routeList(page, {
    first: { ...BASE, files: [arcRow(1)], archive: { state: 'more', cursor: '2026-12-13/990078780/1' } },
    '2026-12-13/990078780/1': async (r) => {
      const held = firstHop;
      firstHop = false;
      if (held) await gate;   // the first listing's hop answers only after the refresh
      return r.fulfill({ status: 200, contentType: 'application/json',
        body: JSON.stringify({ ...BASE, shown: 0, files: [arcRow(2)], archive: { state: 'done' } }) });
    },
  }, seen);
  await openFiles(page);
  await expect.poll(() => seen.filter((q) => q.startsWith('?arc=')).length).toBe(1);
  await page.locator('#filesRefresh').click();
  // E2-OWN1 (review web-1): the page reads one answer at a time and a read holds its turn until its body arrives, so
  // the refresh waits behind the held hop: the hop answers (stale) first, then the refresh's listing.
  release();
  await expect(page.locator('#filesList tbody tr')).toHaveCount(2);   // the refreshed listing: its 2 archive rows
  await page.waitForTimeout(400);
  await expect(page.locator('#filesList tbody tr')).toHaveCount(2);   // the stale hop added nothing
});

test('the search box says when not every file was searched', async ({ page }) => {
  await seedToken(page);
  await routeList(page, {
    first: { ...BASE, files: [{ project: 'plans', name: 'zebra.txt', bytes: 10, kind: 'text', createdAt: 1 }],
      archive: { state: 'more', cursor: '2026-12-13/990078780/16' } },
  }, []);
  await openApp(page);
  await openSearch(page);
  await page.locator('#searchInput').fill('zebra');
  await expect(page.locator('.sresult', { hasText: 'plans/zebra.txt' })).toBeVisible();
  await expect(page.locator('.sresult', { hasText: 'Not every file was searched' })).toBeVisible();
});
