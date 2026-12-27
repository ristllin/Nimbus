// CUM-57: chat upgrades - file picker + drag-and-drop upload into chat, with a
// progress/result feedback state, reusing /api/files/upload.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';

async function openChat(page) {
  await openApp(page);
  await page.locator('.tab[data-p=chat]').click();
  await expect(page.locator('#pane-chat')).toBeVisible();
}

test('chat pane offers attach + lists supported formats', async ({ page }) => {
  await seedToken(page);
  await openChat(page);
  await expect(page.locator('#chatAttach')).toBeVisible();
  await expect(page.locator('#pane-chat')).toContainText('Supported');
});

test('attaching a file uploads it and announces it in the chat log', async ({ page }) => {
  await seedToken(page);
  await openChat(page);
  await page.locator('#chatFile').setInputFiles({ name: 'report.txt', mimeType: 'text/plain', buffer: Buffer.from('data') });
  await expect(page.locator('#chatUpMsg')).toHaveAttribute('data-fb', 'ok');
  await expect(page.locator('#chatUpMsg')).toContainText('Attached report.txt');
  await expect(page.locator('#chatLog')).toContainText('report.txt');
});

test('a failed upload names the next step and does not break chat', async ({ page }) => {
  await seedToken(page);
  await page.route('**/api/files/upload**', (route) => route.fulfill({ status: 500, body: 'x' }));
  await openChat(page);
  await page.locator('#chatFile').setInputFiles({ name: 'bad.bin', mimeType: 'application/octet-stream', buffer: Buffer.from('x') });
  await expect(page.locator('#chatUpMsg')).toHaveAttribute('data-fb', 'error');
  await expect(page.locator('#chatUpMsg')).toContainText('Try again');   // the copy pass: "Couldn't attach ... Try again ..."
  await expect(page.locator('#chatUpMsg')).toContainText('(ref W05-500)');
});

test('dragging a file over the chat highlights the drop zone', async ({ page }) => {
  await seedToken(page);
  await openChat(page);
  const dt = await page.evaluateHandle(() => new DataTransfer());
  await page.locator('#chatDrop').dispatchEvent('dragover', { dataTransfer: dt });
  await expect(page.locator('#chatDrop')).toHaveClass(/dropping/);
});

test('dropping a file uploads it', async ({ page }) => {
  await seedToken(page);
  await openChat(page);
  // Build a real drop with a DataTransfer carrying a file.
  const dt = await page.evaluateHandle(() => {
    const d = new DataTransfer();
    d.items.add(new File(['hi'], 'dropped.md', { type: 'text/markdown' }));
    return d;
  });
  await page.locator('#chatDrop').dispatchEvent('drop', { dataTransfer: dt });
  await expect(page.locator('#chatUpMsg')).toHaveAttribute('data-fb', 'ok');
  await expect(page.locator('#chatLog')).toContainText('dropped.md');
});

// Chat reads its history when it opens (item 109). On a slow device a person is faster than that answer, and its
// drawing took away what they had just sent; a reply then landed in a bubble that was no longer on the page.
test('what is sent before the history has come stays, under the history', async ({ page }) => {
  await seedToken(page);
  let go; const wait = new Promise((ok) => { go = ok; });
  const row = (id, role, text) => ({ id, role, kind: 'message', session: 'main', text, tags: '' });
  await page.route('**/api/mem/episodic**', async (r) => { await wait; await r.fulfill({ json: { messages: [row('2', 'assistant', 'An old answer'), row('1', 'user', 'An old question')] } }); });
  let done = false;
  await page.route('**/api/chat', (r) => r.fulfill({ json: { turn: 7 } }));
  await page.route('**/api/chat?turn=7', (r) => r.fulfill({ json: done ? { reply: 'The new answer', done: true } : { pending: true } }));
  await openChat(page);
  await page.locator('#chatFile').setInputFiles({ name: 'report.txt', mimeType: 'text/plain', buffer: Buffer.from('data') });
  await expect(page.locator('#chatLog')).toContainText('Attached report.txt');
  await page.locator('#chatInput').fill('A new question');
  await page.locator('#chatSend').click();
  await expect(page.locator('#chatLog')).toContainText('A new question');
  go();
  const log = page.locator('#chatLog');
  await expect(log).toContainText('An old answer');
  await expect(log).toHaveText(/An old question[^]*An old answer[^]*Attached report\.txt[^]*A new question[^]*…/);
  done = true;
  await expect(log).toContainText('The new answer');
});
