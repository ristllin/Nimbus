// Lane E2-ASK2: a card that waits for the owner stands in the web chat with the same two buttons as on Telegram. Its row carries
// "ask:<number>.<kind>"; a button sends the words he could type, and is gone once it was pressed.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';

const now = Math.floor(Date.now() / 1000);
const row = (id, text, tags) => ({ id, session: 'web', channel: 'web', role: 'assistant', kind: 'message', text, tags });

test('a card in the web chat has its two buttons, which send /ok or /no with its number', async ({ page }) => {
  await seedToken(page);
  const said = [];
  await page.route('**/api/mem/episodic**', (r) => r.fulfill({
    status: 200, contentType: 'application/json',
    body: JSON.stringify({ messages: [   // the newest first, as the store pages them
      row('m9', 'Waiting for your OK: gmail: send_email', `ask:7.5,ntc,at:${now},e2`),
      row('m8', 'The skill "tea" waits.\n# not a heading\nhref: [a](https://b.example) **c**', `ask:6.0,ntc,at:${now - 60},e2`),
      row('m7', 'The skill "old" waits.', `ask:5.0,ntc,at:${now - 90000},e2`),
      row('m6', 'An answer.', 'turn:m0000a3f2'),
    ] }),
  }));
  await page.route('**/api/chat**', (route) => {
    const req = route.request();
    const json = (b) => route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(b) });
    if (req.method() === 'POST') {
      said.push(new URLSearchParams(req.postData()).get('text'));
      return json({ ok: true, turn: 'w00000001' });
    }
    return json({ turn: 'w00000001', reply: 'Done.', pending: false, done: true, gone: false, async: 3, busy: 0 });
  });
  await openApp(page);
  await page.locator('.tab[data-p=chat]').click();
  const cards = page.locator('#chatLog .askb');
  await expect(cards).toHaveCount(2);   // not the day-old one, not an answer
  await expect(cards.nth(0).locator('button')).toHaveText(['Approve', 'Decline']);
  await expect(cards.nth(1).locator('button')).toHaveText(['Approve', 'Decline']);
  // What he says yes to stands there character by character: no heading, no link, no bold.
  expect(await page.locator('#chatLog').evaluate((e) => e.textContent)).toContain('# not a heading\nhref: [a](https://b.example) **c**');
  await expect(page.locator('#chatLog a')).toHaveCount(0);
  await cards.nth(1).getByRole('button', { name: 'Decline' }).click();
  await expect.poll(() => said).toEqual(['/no 7']);
  await expect(cards).toHaveCount(1);
  await cards.nth(0).getByRole('button', { name: 'Approve' }).click();
  await expect.poll(() => said).toEqual(['/no 7', '/ok 6']);
  await expect(cards).toHaveCount(0);
});
