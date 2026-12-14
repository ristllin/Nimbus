// Lane E2-F1 (ruling 207): after Format card the device restarts and the page reads how the format ended from
// /api/state files.format. Every end has its own true line in the Danger zone, shown even when the card no longer
// opens (Format Card hidden); none says the card is fine when it is not; no line without a format.
import { test, expect } from '@playwright/test';
import { seedToken, openApp } from './_helpers.mjs';
import { STATE } from '../fixtures.mjs';

const FILES = { present: true, unsupported: false, count: 0, bytes: 0, quota: 1, cardFree: 1, canFormat: true };

async function openDanger(page, files) {
  await page.route('**/api/state', (r) => r.fulfill({ json: { ...STATE, files } }));
  await openApp(page);
  await page.locator('.tab[data-p=device]').click();
  await page.locator('#pane-set details summary', { hasText: 'Danger zone' }).click();
}

const ENDS = [
  { format: 'formatted', canFormat: true, says: 'The SD card was formatted.', crit: false },
  { format: 'formatted-no-mount', canFormat: false, says: 'it did not open afterwards', crit: true },
  { format: 'failed', canFormat: true, says: 'The last format did not finish', crit: true },
  { format: 'failed', canFormat: false, says: 'format it again here, or on a computer', crit: true },
  { format: 'no-card', canFormat: false, says: 'Nothing was erased.', crit: false },
  { format: 'busy', canFormat: true, says: 'the SD card was busy. Nothing was erased.', crit: false },
];

for (const e of ENDS) {
  test(`after a format that ended ${e.format} (Format Card ${e.canFormat ? 'shown' : 'hidden'}) the page says so`, async ({ page }) => {
    await seedToken(page);
    await openDanger(page, { ...FILES, canFormat: e.canFormat, format: e.format, formatTries: 3 });
    const note = page.locator('#sdFormatNote');
    await expect(note).toBeVisible();
    await expect(note).toContainText(e.says);
    await expect(page.locator('#sdFormat')).toBeVisible({ visible: e.canFormat });
    const color = await note.evaluate((el) => el.style.color);
    expect(color === 'var(--crit)').toBe(e.crit);
    if (e.format !== 'formatted') await expect(note).not.toContainText('was formatted.');
  });
}

test('no format this power-on: no line', async ({ page }) => {
  await seedToken(page);
  await openDanger(page, FILES);
  await expect(page.locator('#sdFormatNote')).toBeHidden();
});

test('the line follows the device: a failed format, then a format that worked', async ({ page }) => {
  await seedToken(page);
  const dev = { files: { ...FILES, format: 'failed', formatTries: 3 } };
  await page.route('**/api/state', (r) => r.fulfill({ json: { ...STATE, files: dev.files } }));
  await openApp(page);
  await page.locator('.tab[data-p=device]').click();
  await page.locator('#pane-set details summary', { hasText: 'Danger zone' }).click();
  await expect(page.locator('#sdFormatNote')).toContainText('did not finish');
  dev.files = { ...FILES, format: 'formatted', formatTries: 1 };
  await expect(page.locator('#sdFormatNote')).toHaveText('The SD card was formatted.', { timeout: 15000 });
});

test('a refused request shows the device\'s answer, and a queued one says it is formatting', async ({ page }) => {
  await seedToken(page);
  const st = { status: 409 };
  await page.route('**/api/sdformat', (r) => r.fulfill({ status: st.status, contentType: 'application/json',
    body: st.status === 409 ? '{"error":"No SD card found. Insert one and try again."}' : '{"ok":true,"rebooting":true}' }));
  await openDanger(page, FILES);
  for (const [status, says] of [[409, 'No SD card found. Insert one and try again.'], [200, 'Formatting the SD card']]) {
    st.status = status;
    await page.locator('#sdFormat').click();
    await page.locator('#modalInput').fill('FORMAT CARD');
    await page.locator('#modalOk').click();
    await expect(page.locator('#toast')).toHaveText(says);
  }
});
