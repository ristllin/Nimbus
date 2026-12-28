// Lane E2-UI1 item 4 (owner, 15 Dec 2026: "unclear what guests are to begin with... like
// unknown people over telegram? other channels?"). The Safety page's moderation section
// says who is screened (people approved on Telegram who are not admins), that unknown
// people get no answer, that the owner, the web page and voice are never screened, that
// with no one else approved the two checks cost nothing, and that the third switch is
// about downloaded files in anyone's chat, not about guests. Screenshot for a person.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';

const SHOT_DIR = process.env.SHOT_DIR || 'screenshots';

test('the moderation section says who is screened and what the third switch covers', async ({ page }, ti) => {
  await seedToken(page);
  await openApp(page);
  await page.locator('.tab[data-p=assistant]').click();
  await page.locator('.subtab[data-sp=safety]').click();
  const sec = page.locator('#subpane-safety .sec', { has: page.locator('#modInbound') });
  await expect(sec.locator('h2')).toHaveText(/^Moderation/);
  // Who is screened is in view without opening anything; the cost sits behind the "?".
  const who = sec.locator('p.hint', { hasText: 'people you approved on Telegram who are not admins: guests and users' });
  await expect(who).toBeVisible();
  await expect(who).toContainText('People you have not approved get no answer at all.');
  await expect(who).toContainText('You, the web page, and voice are never screened.');
  await sec.locator('h2 button.qh').click();
  await expect(sec.locator('p.tip')).toBeVisible();
  await expect(sec.locator('p.tip')).toContainText('With no one else approved, the first two checks do nothing and cost nothing. Each of them costs one moderation call per item checked, at Mistral. Both need a Mistral key; a Cumulo key alone cannot run them.');
  await expect(sec).toContainText('the sender gets a short notice');
  await expect(sec.locator('label', { has: page.locator('#modInbound') })).toHaveText(/Check messages from guests and users before answering/);
  await expect(sec.locator('label', { has: page.locator('#modOutbound') })).toHaveText(/Check replies sent to guests and users/);
  await expect(sec.locator('label', { has: page.locator('#modInjection') })).toHaveText(/Flag suspicious downloaded files/);
  await expect(sec).toContainText("Files downloaded under Scan, then keep, in any chat, yours too: one that looks like a hidden instruction is marked untrusted and treated as data. It never blocks and costs nothing.");
  await sec.evaluate((el) => el.scrollIntoView({ block: 'start' }));
  await page.screenshot({ path: `${SHOT_DIR}/ui1-moderation-${ti.project.name}.png` });
});
