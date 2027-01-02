// CUM-57: chat upgrades - file picker + drag-and-drop upload into chat, with a
// progress/result feedback state, reusing /api/files/upload.
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { useState } from './_states.mjs';

async function openChat(page) {
  await openApp(page);
  await page.locator('.tab[data-p=chat]').click();
  await expect(page.locator('#pane-chat')).toBeVisible();
}

test('chat pane offers attach + lists supported formats', async ({ page }) => {
  await seedToken(page);
  await openChat(page);
  await expect(page.locator('#chatAttach')).toBeVisible();
  await expect(page.locator('#chatTypes')).toContainText('The assistant sees photos and images');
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

// Lane E2-IN1: what Attach brings goes with the next message, on the device as on a hosted Nimbus, under the name it was
// stored under; the page says what happens to each kind.
for (const kind of ['own', 'hosted']) {
  test(`${kind}: every attached file goes with the next message, and the page says what happens to it`, async ({ page }) => {
    await useState(page, kind);
    await seedToken(page);
    const asked = [], posts = [];
    const stored = { 'Übersicht März.csv': 'Ubersicht-Marz.csv', 'report.pdf': 'report-2.pdf', 'song.mp3': 'song.mp3' };
    await page.route('**/api/files/upload**', (r) => {
      const name = new URL(r.request().url()).searchParams.get('name');
      asked.push(name);
      return r.fulfill({ json: { ok: true, name: stored[name] || name } });
    });
    await page.route('**/api/chat**', (r) => {
      if (r.request().method() === 'POST') { posts.push(new URLSearchParams(r.request().postData() || '')); return r.fulfill({ json: { pending: true, turn: 'w1' } }); }
      return r.fulfill({ json: { reply: 'Seen.', done: true, async: 0, busy: 0 } });
    });
    await openChat(page);
    const some = Buffer.from('x');
    await page.locator('#chatFile').setInputFiles([
      { name: 'plate.png', mimeType: 'image/png', buffer: Buffer.from('89504e470d0a1a0a', 'hex') },
      { name: 'Übersicht März.csv', mimeType: 'text/csv', buffer: some },
      { name: 'report.pdf', mimeType: 'application/pdf', buffer: some },
      { name: 'song.mp3', mimeType: 'audio/mpeg', buffer: some }]);
    const log = page.locator('#chatLog');
    await expect(log).toContainText('Attached song.mp3. It goes with your next message and stays in Files > chat.');
    await expect(log).toContainText('Attached plate.png. It goes with your next message.');
    await expect(log).toContainText('Attached Übersicht März.csv. It goes with your next message and stays in Files > chat as Ubersicht-Marz.csv.');
    // A Virtual Nimbus reads a PDF with "Code in a sandbox", which is on here: nothing more to say.
    await expect(log).toContainText("stays in Files > chat as report-2.pdf." + (kind === 'own' ? " The assistant can't read a PDF itself. A helper can, except on Mistral or your own endpoint: ask for one." : ''));
    if (kind === 'hosted') await expect(log).not.toContainText("can't read a PDF");
    expect(asked[0]).toMatch(/^att-/);
    await page.locator('#chatSend').click();   // no words: the files alone are a message
    await expect.poll(() => posts.length).toBe(1);
    expect(posts[0].get('att').split('\n')).toEqual(['chat/' + asked[0], 'chat/Ubersicht-Marz.csv', 'chat/report-2.pdf', 'chat/song.mp3']);
    await expect(log).toContainText('Seen.');
    await page.locator('#chatInput').fill('and now?');
    await page.locator('#chatSend').click();
    await expect.poll(() => posts.length).toBe(2);
    expect(posts[1].get('att')).toBeNull();   // each goes once
  });

  // The server takes a name that begins with "att-", after it has made the name valid, for a photo of this page: it tells
  // the assistant that it is no picture, and removes it (chat_attach.h; REV-650, gap-2).
  test(`${kind}: a file of the person's own whose name begins like a photo of the page keeps to itself`, async ({ page }) => {
    await useState(page, kind);
    await seedToken(page);
    const asked = [], posts = [];
    await page.route('**/api/files/upload**', (r) => { const name = new URL(r.request().url()).searchParams.get('name'); asked.push(name); return r.fulfill({ json: { ok: true, name: name.replace(/ /g, '-') } }); });
    await page.route('**/api/chat**', (r) => {
      if (r.request().method() === 'POST') { posts.push(new URLSearchParams(r.request().postData() || '')); return r.fulfill({ json: { pending: true, turn: 'w1' } }); }
      return r.fulfill({ json: { reply: 'It is 12.', done: true, async: 0, busy: 0 } });
    });
    await openChat(page);
    const names = ['att-bill.csv', 'att bill.csv', 'àtt-bill.csv', 'att–bill.csv', 'ATT-bill.csv', 'attic.csv', 'att.csv', 'my-att-bill.csv', 'att-logo.svg'];
    await page.locator('#chatFile').setInputFiles([...names.map((name) => ({ name, mimeType: name.endsWith('svg') ? 'image/svg+xml' : 'text/csv', buffer: Buffer.from('x') })),
      { name: 'att-plate.png', mimeType: 'image/png', buffer: Buffer.from('89504e470d0a1a0a', 'hex') }]);
    const log = page.locator('#chatLog');
    await expect(log).toContainText('Attached att-bill.csv. It goes with your next message and stays in Files > chat as file-att-bill.csv.');
    await expect(log).toContainText('Attached ATT-bill.csv. It goes with your next message and stays in Files > chat.');
    await expect(log).toContainText('Attached att-plate.png. It goes with your next message.');
    expect(asked.slice(0, 9)).toEqual(['file-att-bill.csv', 'file-att bill.csv', 'file-àtt-bill.csv', 'file-att–bill.csv', 'ATT-bill.csv', 'attic.csv', 'att.csv', 'my-att-bill.csv', 'file-att-logo.svg']);
    expect(asked[9], 'a photo keeps the prefix').toMatch(/^att-[a-z0-9]+-att-plate\.png$/);
    await page.locator('#chatSend').click();
    await expect.poll(() => posts.length).toBe(1);
    expect(posts[0].get('att').split('\n')[0]).toBe('chat/file-att-bill.csv');
  });

  test(`${kind}: a refused upload says why, in the server's own words, in the chat and under Files`, async ({ page }) => {
    await useState(page, kind);
    await seedToken(page);
    await page.route('**/api/files/upload**', (r) => r.fulfill({ status: 400, json: { error: 'file too large' } }));
    await openChat(page);
    await page.locator('#chatFile').setInputFiles({ name: 'big.csv', mimeType: 'text/csv', buffer: Buffer.from('x') });
    await expect(page.locator('#chatUpMsg')).toHaveText(/Couldn't attach big\.csv: file too large\./);
    await page.evaluate(() => { const d = new DataTransfer(); d.items.add(new File(['x'], 'big.csv')); document.getElementById('upFile').files = d.files; document.getElementById('upBtn').onclick(); });
    await expect(page.locator('#upMsg')).toHaveText(/Couldn't upload big\.csv: file too large\./);
  });

  test(`${kind}: a message that is too long is back in the box, with what it brought`, async ({ page }) => {
    await useState(page, kind);
    await seedToken(page);
    const posts = [];
    await page.route('**/api/files/upload**', (r) => r.fulfill({ json: { ok: true, name: 'a.txt' } }));
    await page.route('**/api/chat', (r) => { posts.push(new URLSearchParams(r.request().postData() || ''));
      return posts.length === 1 ? r.fulfill({ status: 413, json: { error: 'That message is too long for the chat: 40 KB, and it takes 32 KB. Shorten it, or attach it as a text file.' } })
        : r.fulfill({ json: { turn: 'w2' } }); });
    await page.route('**/api/chat?turn=w2', (r) => r.fulfill({ json: { reply: 'Got all of it.', done: true } }));
    await openChat(page);
    await page.locator('#chatFile').setInputFiles({ name: 'a.txt', mimeType: 'text/plain', buffer: Buffer.from('x') });
    await expect(page.locator('#chatLog')).toContainText('Attached a.txt.');
    const long = 'word '.repeat(8000).trim();
    await page.locator('#chatInput').fill(long);
    await page.locator('#chatSend').click();
    await expect(page.locator('#chatLog')).toContainText('it takes 32 KB');
    await expect(page.locator('#chatInput')).toHaveValue(long);
    await page.locator('#chatInput').fill('short');
    await page.locator('#chatSend').click();
    await expect(page.locator('#chatLog')).toContainText('Got all of it.');
    expect(posts.map((p) => p.get('att'))).toEqual(['chat/a.txt', 'chat/a.txt']);
  });
}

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
