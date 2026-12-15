// Lane E2-F1 (rulings 207, 208): after Format card the device restarts and the page reads what the format did from
// /api/state files.format, served on the first boot after it only, with the device's own words (formatNote, chosen
// by whether the card is mounted now) and formatCrit. The note shows even when the card no longer opens (Format Card
// hidden), in the danger color when it asks for a format; no line without a format; the event goes on the next boot.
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

// The device's words (nimbus/sys/card_format.h cardFormatNote), as /api/state serves them with formatCrit.
const ENDS = [
  { format: 'formatted', mounted: true, note: 'The SD card was formatted before this restart.', crit: false },
  { format: 'formatted', mounted: false, note: 'The SD card was formatted but does not open. Format it on a computer.', crit: true },
  { format: 'failed', mounted: true, note: 'The SD card format did not finish; the card may have changed. Check its files, or format it again here or on a computer.', crit: true },
  { format: 'failed', mounted: false, note: 'The SD card format did not finish and the card does not open. Format it on a computer.', crit: true },
  { format: 'not-started', mounted: true, note: "Couldn't format: the SD card stopped answering. Nothing was erased. Try again.", crit: false },
  { format: 'busy', mounted: true, note: "Couldn't format: the SD card was busy. Nothing was erased. Try again.", crit: false },
  { format: 'does-not-open', mounted: false, note: "Couldn't format: the SD card does not open. Format it on a computer.", crit: false },
];

for (const e of ENDS) {
  test(`after a format that ended ${e.format} with the card ${e.mounted ? 'mounted' : 'not mounted'} the page shows the device's words`, async ({ page }) => {
    await seedToken(page);
    await openDanger(page, { ...FILES, canFormat: e.mounted, format: e.format, formatTries: 3, formatMounted: e.mounted,
      formatNote: e.note, formatCrit: e.crit });
    const note = page.locator('#sdFormatNote');
    await expect(note).toBeVisible();
    await expect(note).toHaveText(e.note);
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
  const dev = { files: { ...FILES, format: 'failed', formatTries: 3, formatMounted: true, formatCrit: true,
    formatNote: 'The SD card format did not finish; the card may have changed. Check its files, or format it again here or on a computer.' } };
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
    [409, '{"error":"Couldn\'t format: no SD card opens. Insert one, or format it on a computer.","refused":"no-card"}',
      "Couldn't format: no SD card opens. Insert one, or format it on a computer."],
    [409, '{"error":"Couldn\'t format: the SD card does not open. Format it on a computer.","refused":"does-not-open"}',
      "Couldn't format: the SD card does not open. Format it on a computer."],
    [200, '{"ok":true,"rebooting":true}', 'Formatting the SD card'],
  ];
  for (const [status, body, says] of cases) {
    st.status = status;
    st.body = body;
    await page.locator('#sdFormat').click();
    await expect(page.locator('#modalBody')).toContainText('The device restarts. This can take a few minutes.');
    await page.locator('#modalInput').fill('FORMAT CARD');
    await page.locator('#modalOk').click();
    if (status === 200) {
      await expect(page.locator('#toast')).toHaveText(says);
    } else {
      // A short toast (five words or fewer); the device's sentence is the page note.
      await expect(page.locator('#toast')).toHaveText("Couldn't format the card");
      await expect(page.locator('#sdFormatNote')).toHaveText(says);
    }
  }
});
