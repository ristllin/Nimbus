// Lane E2-F1 (rulings 207, 208): after Format card the device restarts and the page reads what the format did from
// /api/state files.format, served on the first boot after it only, with files.formatMounted (is the card mounted now).
// Every end has its own true line in the Danger zone, shown even when the card no longer opens (Format Card hidden);
// "here" only for a card that is mounted; no line claims the card's data is gone; no line without a format.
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
  { format: 'formatted', mounted: true, says: 'The SD card was formatted before this restart.', crit: false },
  { format: 'formatted', mounted: false, says: 'does not open now. Format it on a computer.', crit: true },
  { format: 'formatted-no-mount', mounted: false, says: 'but it does not open. Format it on a computer.', crit: true },
  { format: 'failed', mounted: true, says: 'did not finish, so the card may have changed. Format it again here', crit: true },
  { format: 'failed', mounted: false, says: 'did not finish, and the card does not open. Format it on a computer.', crit: true },
  { format: 'busy', mounted: true, says: 'the SD card was busy. Nothing was erased.', crit: false },
  { format: 'no-card', mounted: false, says: 'no SD card was found. Nothing was erased.', crit: false },
  { format: 'not-answering', mounted: true, says: 'the SD card is not answering. Nothing was erased.', crit: false },
  { format: 'does-not-open', mounted: false, says: 'the SD card does not open. Format it on a computer.', crit: false },
];

for (const e of ENDS) {
  test(`after a format that ended ${e.format} with the card ${e.mounted ? 'mounted' : 'not mounted'} the page says so`, async ({ page }) => {
    await seedToken(page);
    await openDanger(page, { ...FILES, canFormat: e.mounted, format: e.format, formatTries: 3, formatMounted: e.mounted });
    const note = page.locator('#sdFormatNote');
    await expect(note).toBeVisible();
    await expect(note).toContainText(e.says);
    await expect(note).not.toContainText('gone');
    if (!e.mounted) await expect(note).not.toContainText('here');
    await expect(page.locator('#sdFormat')).toBeVisible({ visible: e.mounted });
    const color = await note.evaluate((el) => el.style.color);
    expect(color === 'var(--crit)').toBe(e.crit);
  });
}

test('no format on this boot: no line', async ({ page }) => {
  await seedToken(page);
  await openDanger(page, FILES);
  await expect(page.locator('#sdFormatNote')).toBeHidden();
});

test('the line follows the device: a failed format, then the boot after it (no event)', async ({ page }) => {
  await seedToken(page);
  const dev = { files: { ...FILES, format: 'failed', formatTries: 3, formatMounted: true } };
  await page.route('**/api/state', (r) => r.fulfill({ json: { ...STATE, files: dev.files } }));
  await openApp(page);
  await page.locator('.tab[data-p=device]').click();
  await page.locator('#pane-set details summary', { hasText: 'Danger zone' }).click();
  await expect(page.locator('#sdFormatNote')).toContainText('did not finish');
  dev.files = { ...FILES };
  await expect(page.locator('#sdFormatNote')).toBeHidden({ timeout: 15000 });
});

test("a refused request shows the device's reason, and a queued one says it is formatting", async ({ page }) => {
  await seedToken(page);
  const st = { status: 409, body: '' };
  await page.route('**/api/sdformat', (r) => r.fulfill({ status: st.status, contentType: 'application/json', body: st.body }));
  await openDanger(page, FILES);
  const cases = [
    [409, '{"error":"No SD card found. Insert one and try again.","refused":"no-card"}', 'No SD card found. Insert one and try again.'],
    [409, '{"error":"The SD card does not open, so it can\'t be formatted here. Format it on a computer.","refused":"does-not-open"}',
      "The SD card does not open, so it can't be formatted here. Format it on a computer."],
    [200, '{"ok":true,"rebooting":true}', 'Formatting the SD card'],
  ];
  for (const [status, body, says] of cases) {
    st.status = status;
    st.body = body;
    await page.locator('#sdFormat').click();
    await page.locator('#modalInput').fill('FORMAT CARD');
    await page.locator('#modalOk').click();
    await expect(page.locator('#toast')).toHaveText(says);
  }
});
