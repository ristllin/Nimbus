// Lane E2-B4 (ruling 187): a card that does not answer. The device only learns "did not mount", so it cannot tell
// an empty slot from a fitted card that set up and then answered no read (the Light bench board, lanes E2-B2 and
// E2-B3). No page line claims that no card is fitted: each says no card is answering and gives both ways out in
// order (unplug the power and any battery for ten seconds; then take the card out and push it back in, or replace
// it: the copy pass of 15 Dec 2026). The Health rows show the
// device's own lines (the microSD row, and the audio rows named from the board) as the device sends them.
// Made-up states; both widths (the desktop and phone projects).
import { test, expect } from '@playwright/test';
import { seedToken, openApp, assertPane } from './_helpers.mjs';
import { MEM_STATS, FILES_LIST } from '../fixtures.mjs';

const SD_LINE =
  'no memory card is answering (memories are kept on the device). If a card is in it, unplug the power and any ' +
  "battery for ten seconds, then plug it back in; if that doesn't help, take the card out and push it back in, or " +
  'replace it';
const HEALTH = {
  ok: 7, degraded: 1, absent: 0,
  components: [
    { key: 'mic', label: 'Microphone (ES8311 codec)', state: 'unknown', detail: 'wired; run the loopback test to verify' },
    { key: 'speaker', label: 'Speaker (ES8311 codec)', state: 'unknown', detail: 'wired; run the loopback test to verify' },
    { key: 'sd_card', label: 'microSD card', state: 'degraded', detail: SD_LINE },
  ],
};
const FALSE_CLAIMS = ['No SD card', 'not detected', 'No memory card is fitted', 'insert a card'];

function json(body) {
  return (r) => r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(body) });
}

async function noCard(page, sdMissing) {
  await page.route('**/api/health', json(HEALTH));
  await page.route('**/api/mem/stats', json({ ...MEM_STATS, sdPresent: false, sdMissing, maxVectors: 400,
    vectors: 0, store: sdMissing ? 'card not answering (it holds memories)' : 'flash /data (no card answering)' }));
  await page.route('**/api/files/list**', json({ ...FILES_LIST, present: false, count: 0, bytes: 0, files: [] }));
}

function waysOutInOrder(text) {
  const t = text.toLowerCase();
  const unplug = t.indexOf('unplug the power and any battery for ten seconds');
  const reseat = t.indexOf('push it back in');
  expect(unplug, text).toBeGreaterThanOrEqual(0);
  expect(reseat, text).toBeGreaterThan(unplug);
}

async function openMemory(page) {
  await page.locator('.tab[data-p=memory]').click();
  await assertPane(page, 'memory');
  for (const g of ['Long-term memory', 'Files'])
    await page.locator('#pane-mem details.setgroup > summary', { hasText: g }).click();
}

test('no card answering: the Health rows, the memory banner and the Files page say so, with both ways out', async ({ page }, info) => {
  await seedToken(page);
  await noCard(page, false);
  await openApp(page);
  const list = page.locator('#healthlist');
  await expect(list).toContainText(SD_LINE);
  await expect(list).toContainText('Microphone (ES8311 codec)');
  await expect(list).toContainText('Speaker (ES8311 codec)');
  await expect(list).not.toContainText('MAX98357A');
  await openMemory(page);
  const banner = page.locator('#tierbanner');
  await expect(banner).toBeVisible();
  await expect(banner).toContainText('No memory card is answering');
  waysOutInOrder(await banner.innerText());
  const stat = page.locator('#filesStat');
  await expect(stat).toContainText('No memory card is answering');
  waysOutInOrder(await stat.innerText());
  for (const loc of [banner, stat, list]) for (const bad of FALSE_CLAIMS) await expect(loc).not.toContainText(bad);
  // Ruling 193 item 1: the memory status line (the store label the device sends) holds no "no SD" either.
  await expect(page.locator('#memstat')).toContainText('flash /data (no card answering)');
  await expect(page.locator('#memstat')).not.toContainText('no SD');
  await page.locator('#pane-mem').screenshot({ path: `screenshots/${info.project.name}-card-not-answering.png` });
});

test('a card that holds memories does not answer: the banner says it holds them and gives both ways out', async ({ page }, info) => {
  await seedToken(page);
  await noCard(page, true);
  await openApp(page);
  await openMemory(page);
  const banner = page.locator('#tierbanner');
  await expect(banner).toContainText('The memory card is not answering');
  await expect(banner).toContainText('safe on the card');
  waysOutInOrder(await banner.innerText());
  await expect(page.locator('#memstat')).toHaveText('Memory card not answering: memories are on the card');
  for (const bad of FALSE_CLAIMS) await expect(banner).not.toContainText(bad);
  await page.locator('#pane-mem').screenshot({ path: `screenshots/${info.project.name}-card-holds-memories.png` });
});
