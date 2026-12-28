// The first setup's directive step fills its box when the device answers. Words typed before that answer stay (found by spec 132 under load, 28 Dec 2026).
import { test, expect } from './_test.mjs';
import { seedToken } from './_helpers.mjs';
import { STATE, ORCH } from '../fixtures.mjs';
for (const [name, def] of [['no default text', ''], ['a default text', 'Be kind and brief.']]) {
  test(`directive typed before the device has told its text (${name}) is not overwritten`, async ({ page }) => {
    const sent = [];
    await seedToken(page);
    await page.route('**/api/state', (r) => r.fulfill({ json: { ...STATE, needsOnboarding: true, provVerified: true, sta: true } }));
    await page.route('**/api/orch', async (r) => {
      if (r.request().method() === 'GET') { const shown = await page.locator('#onb_dir').count(); await new Promise((f) => setTimeout(f, shown ? 1500 : 0)); return r.fulfill({ json: { ...ORCH, directive: '', directiveDefault: def, directiveMax: 1500 } }); }
      sent.push(r.request().postData()); return r.fulfill({ json: { ok: true } }); });
    await page.goto('/?onboard=directive');
    await page.locator('#onb_dir').fill('Answer in German.');
    await page.waitForTimeout(2000);
    await expect(page.locator('#onb_dir')).toHaveValue('Answer in German.');
    await page.locator('#onbNext').click();
    await expect.poll(() => sent.length).toBe(1);
  });
}
