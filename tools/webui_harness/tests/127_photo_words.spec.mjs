// Lane E2-PAGE1, list item 121: a photo in the person's own bubble. A device stores what the assistant read: the
// photo's tag, a sentence for the assistant ("attached: the photo itself is in this message") and "They wrote:" before
// the person's words, and an album as "Message k of n from ...:" blocks. The bubble shows "[photo]" and the words. The
// stored forms are put together from the device's own sources, so a sentence changed there fails here.
import { readFileSync } from 'node:fs';
import { test, expect } from './_test.mjs';
import { seedToken, openApp } from './_helpers.mjs';
import { useState, show } from './_states.mjs';

const src = (f) => readFileSync(new URL('../../../lib/core/' + f, import.meta.url), 'utf8');
const LABEL = src('src/orch_media_label.cpp'), BATCH = src('src/orch_msg_batch.cpp'), TEXT = src('include/nimbus/orch/tx/photo_text.h');
const lit = (s, re) => JSON.parse('"' + s.match(re)[1] + '"');
const ATTACHED = lit(LABEL, /kAttachedSuffix\[\] = "([^\n]*)";/), SEEN = lit(LABEL, /kSeenSuffix\[\] = "([^\n]*)";/),
  KEPT = lit(LABEL, /case MediaClass::Pending:\s*return "([^\n]*)";/), WROTE = lit(BATCH, /out \+= "(\\n\\nThey wrote: )";/),
  MORE = lit(BATCH, /out \+= "(\\n\\n\(More messages[^"]*)";/);
const KINDS = src('src/orch_tg_kinds.cpp');
const TOLD = lit(KINDS, /"\] (\(it came with this message and )"/).replace(/^/, ' ') + lit(KINDS, /: "(cannot be read here)"/) + lit(KINDS, /"(: nothing of it reached the assistant\))"/);
const word = (n) => lit(TEXT, new RegExp(n + '\\[\\] = "([^\\n]*?)";'));
const NOT_SHOWN = ` (${word('kNotShown').replace('%s', 'picture')}${word('kNotShownBytes').replace('%u', '6')}${word('kNotShownCan')}${word('kNotShownAlone')})`;
const tag = (k, n, sent = '') => `[image ${k}/${n} ref=00000000000000a${k}${sent}]`;
const album = (names, words, more = '') => names.map((who, i) => `Message ${i + 1} of ${names.length} from ${who}:\n${tag(i + 1, names.length)}${ATTACHED}${words[i] ? WROTE + words[i] : ''}`).join('\n\n') + more;

const ROWS = [
  ['one photo with words', tag(1, 1) + ATTACHED + WROTE + 'What is on\nthis plate?', '[photo] What is on\nthis plate?'],
  ['one photo without words', tag(1, 1) + ATTACHED, '[photo]'],
  ['a late photo', tag(1, 1, ', sent 09:58') + ATTACHED + WROTE + 'Lunch', '[photo] Lunch'],
  ['an album, the words with its first photo', album(['Sam', 'Sam', 'Sam'], ['My three jars.']), '[photo] My three jars.\n\n[photo]\n\n[photo]'],
  ['an album without words', album(['Sam', 'Sam'], []), '[photo]\n\n[photo]'],
  ['an album with more waiting', album(['Sam', 'Sam'], ['One', 'Two'], MORE), '[photo] One\n\n[photo] Two'],
  ['two people in a group', album(['Sam', 'Kim'], ['Mine', 'And mine']), 'Message 1 of 2 from Sam:\n[photo] Mine\n\nMessage 2 of 2 from Kim:\n[photo] And mine'],
  ['a photo that did not reach the assistant', tag(1, 1) + NOT_SHOWN + WROTE + 'And this?', '[photo] (not shown to the assistant: this picture is past the 6 MB one message can show. You can send it in a message of its own)\nAnd this?'],
  ['a photo of an earlier version, kept', tag(1, 1) + KEPT + WROTE + 'Old', '[photo] Old'],
  ['a photo of an earlier version, seen', tag(1, 1) + SEEN, '[photo]'],
  ['a photo of an earlier version, described', tag(1, 1) + ' a plate of pasta' + WROTE + 'Dinner', '[photo] a plate of pasta\nDinner'],
  ['a file with words', '[file 1/1 ref=00000000000000b1] menu.pdf' + WROTE + 'Pick one', '[file] menu.pdf\nPick one'],
  ['a file attached in the chat', '[file 1/1] chat/report.csv' + WROTE + 'Sum it up', '[file] chat/report.csv\nSum it up'],
  ['a photo and a file attached in the chat', `Message 1 of 2 from web:\n${tag(1, 2)}${ATTACHED}${WROTE}Both\n\nMessage 2 of 2 from web:\n[file 2/2] chat/report.csv`, '[photo] Both\n\n[file] chat/report.csv'],
  ['a video with words', '[video]' + TOLD + WROTE + 'Look', '[video] (not read)\nLook'],
  ['a video message sent late, in an album', '[video message 2/3, sent 09:58]' + TOLD, '[video message] (not read)'],
  ['a Virtual Nimbus row', tag(1, 1) + ' They wrote: What color?', '[photo] What color?'],
  ['words that only look like it', 'She said (attached: the photo itself is in this message)\n\nThey wrote: no', 'She said (attached: the photo itself is in this message)\n\nThey wrote: no'],
  ['two typed messages', 'Message 1 of 2 from Sam:\nHi\n\nMessage 2 of 2 from Sam:\nAre you there?', 'Hi\n\nAre you there?'],
];

for (const hosted of [false, true]) {
  test(`${hosted ? 'hosted' : 'device'}: the person's bubble holds the photo and their words, nothing for the assistant`, async ({ page }) => {
    await useState(page, hosted ? 'hosted' : 'own');
    await page.route('**/api/mem/episodic?*', (r) => r.fulfill({ json: { total: ROWS.length, indexComplete: true, olderExists: false,
      messages: ROWS.map(([, text], i) => ({ id: 'm' + i, session: '1001', channel: 'telegram', kind: 'message', role: 'user', text, tags: '' })).reverse() } }));
    await seedToken(page);
    await openApp(page);
    await show(page, 'chat');
    await expect(page.locator('#chatLog')).toContainText('Are you there?');
    const said = await page.evaluate((rows) => rows.map((t) => _chatSaid(t)), ROWS.map((r) => r[1]));
    expect(Object.fromEntries(ROWS.map((r, i) => [r[0], said[i]]))).toEqual(Object.fromEntries(ROWS.map((r) => [r[0], r[2]])));
    await expect(page.locator('#chatLog')).toContainText('[photo] What is on');
    await expect(page.locator('#chatLog')).toContainText('[photo] My three jars.');
  });
}
