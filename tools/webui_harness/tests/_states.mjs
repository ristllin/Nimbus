// Lane E2-PAGE1: the device in real states (no key, only a Cumulo key, every key with long names, paused, switched
// off, hosted) and a walk over every screen the page has, for the specs that must hold in all of them (121 to 124)
// and for the contact sheet. Every name below is made up.
import { goPage } from './_helpers.mjs';
import { expect } from '@playwright/test';
import { ABILITIES, SAFETY, STATE, ORCH, MODELS, CONNECTORS, SKILLS, FILES_LIST, CEILING, USAGE_MODELS } from '../fixtures.mjs';

const NOW = Math.floor(Date.now() / 1000);
const LABEL = { cumulo: 'Cumulo Nimbus', openai: 'OpenAI', anthropic: 'Anthropic', mistral: 'Mistral', zai: 'Z.ai' };
// The longest chat-model ids the recorded provider lists hold, beside the usual ones.
const PICKS = {
  cumulo: ['anthropic/claude-sonnet-5-6', 'openai/gpt-4o-mini-search-preview-2025-03-11'],
  openai: ['gpt-4o-mini-search-preview-2025-03-11', 'gpt-6-luna'],
  anthropic: ['claude-sonnet-4-5-20250929', 'claude-haiku-5-5'],
  mistral: ['mistral-large-latest', 'mistral-small-24b-instruct-2501'],
  zai: ['glm-5.3', 'glm-5.3-flash'],
};
const prov = (n, over = {}) => ({ label: LABEL[n], recommended: n === 'cumulo', present: false, hasKey: false, verify: -1, vts: 0,
  orchModel: '', subModel: '', choices: '', ...over });
const keyed = (n, over = {}) => prov(n, { present: true, hasKey: true, verify: 1, vts: NOW - 3600, keyTail: 'a1b2',
  orchModel: PICKS[n][0], subModel: PICKS[n][1], choices: PICKS[n].join(','), ...over });
const provs = (o) => Object.fromEntries(['cumulo', 'openai', 'anthropic', 'mistral', 'zai'].map((n) => [n, o[n] || prov(n)]));

const E2_ROWS = [
  ['recentTokens', 'Recent part kept after a compaction, tokens', 2000, 60000, 20000],
  ['summaryTokens', 'Summary budget, tokens', 500, 8000, 2000],
  ['maxRounds', 'Max rounds per turn', 1, 64, 24],
  ['hardTimeS', 'Hard time limit, seconds', 30, 3600, 900],
  ['cacheMin', 'Cache lifetime', 5, 60, 5, ['5 minutes (cheaper for most chats)', '1 hour'], '1 hour costs more unless you often reply 5 to 60 minutes apart.'],
  ['photosInView', 'Earlier photos sent as images (Mistral, Cumulo)', 0, 8, 2],
  ['suggestDaily', 'Setting suggestions from the daily check', 0, 1, 1, ['Off', 'On'], 'A message when another setting costs less.'],
];
const INERT = [['orchTrace', '', 0], ['orchLoop', '', 0], ['compactKB', '', 3], ['compactEff', '', 0],
  ['loopDeadline', 'How long each routine may run, in seconds (at least 180).', -1]];
const DEGRADED = (items) => ({ count: items.length, gen: items.length, items });
const FELL_BACK = { id: 'head_fallback', line: 'Anthropic down, Mistral answers',
  why: 'Anthropic, your main provider, is out of credit. Mistral, your 2nd choice, answered instead. Add credit with the provider.' };
const PARKED = { id: 'provider_parked', line: 'OpenAI is out of credit', why: 'OpenAI is out of credit. Add credit with the provider.' };

// A device as /api/state shows it: Wi-Fi up, a battery, the rows every group draws.
const state = (over = {}) => ({ ...STATE, saverMin: 5, scrFlip: false, tchCal: '', hasRing: true, devName: 'Living Room Nimbus',
  storeTotal: 30436 * 1048576, storeFree: 28112 * 1048576, storeLabel: 'SD card', files: { canFormat: true },
  clock: { synced: true, epoch: NOW, local: '2026-12-27 15:02', tz: 'GMT0BST,M3.5.0/1,M10.5.0/2', day_starts: '04:00' },
  batt: { ...STATE.batt, capMah: 3500, chem: 'liion', cells: 0, curve: '', rtop: 220000, rbot: 100000, sleepMv: 6000, wakeMv: 6500,
    calibrated: false, health: 91, segments: 4, ratePctHr: 6.4 },
  fw: 'v6.4.1', build: '87ce9ab83', ...over });

const LONG_FILE = 'quarterly-household-budget-and-energy-report-2026.csv';
const files = (rows) => ({ ...FILES_LIST, count: rows.length, listCount: rows.length, nextOffset: rows.length, more: false, files: rows });
const RICH_FILES = files([
  { name: 'notes.txt', bytes: 1240, kind: 'text', project: 'default', mtime: NOW },
  { name: LONG_FILE, bytes: 2204000, kind: 'data', project: 'household-paperwork', mtime: NOW },
  { name: 'garden-in-december.jpg', bytes: 220400, kind: 'image', project: 'chat', mtime: NOW },
]);
const row = (id, role, text, extra = {}) => ({ id, session: 'web', channel: 'web', kind: 'message', role, text, tags: '', ...extra });
const end = (o) => JSON.stringify(o);
const HISTORY = { total: 1234, indexComplete: false, olderExists: true, nextBefore: 'm000001f3-cursor', searchedTo: '2026-12-19', messages: [
  row('m000002b9', 'assistant', 'It rains until four.', { tags: 'turn:m000002b8' }),
  row('m000002ba', '', end({ host: 'mistral', model: 'mistral-large-latest', in: 5200, out: 90, tools: 1, fallback: true }), { kind: 'log', tags: 'turn:m000002b8,ev:turnend,e2' }),
  row('m000002b8', 'user', 'And tomorrow?', { session: '1001', channel: 'telegram', tags: 'from:Sam Example' }),
  row('m000002b0', 'user', '[Results arrived from a session]', { tags: 'ev:trigger' }),
  row('m000002a4', '', end({ host: 'anthropic', model: 'claude-sonnet-5-6', in: 12400, out: 380, tools: 2 }), { kind: 'log', tags: 'turn:m000002a0,ev:turnend' }),
  row('m000002a3', 'assistant', 'Here is the **forecast** for today:\n\n- Dry until noon\n- See https://weather.example.test/oxfordshire/forecast/today for more\n\n```\ntemp 7 C, wind 12 mph\n```', { tags: 'turn:m000002a0' }),
  row('m000002a2', '', 'web_search {"q":"weather today"} -> 3 results', { kind: 'tool_output', tags: 'turn:m000002a0,tool:web_search', blob: '/mem/blob/1' }),
  row('m000002a0', 'user', 'What is the weather today?'),
  row('m00000290', 'user', 'New conversation started', { tags: 'ev:clear' }),
] };
const loop = (id, o) => ({ id, name: id, prompt: '', kind: 'daily', everySec: 0, at: '08:30', enabled: true, approved: true, byAgent: false,
  why: '', nextRun: NOW + 7200, lastResult: 'ok', firesToday: 1, reserved: false, ...o });
const LOOPS = [
  loop('lp01', { name: 'Morning digest', prompt: 'Collect the calendar, the weather and the unread messages, then send a short digest.' }),
  loop('lp02', { name: 'Electricity price watch', kind: 'interval', everySec: 21600, enabled: false, why: 'Paused by you', lastResult: 'paused', firesToday: 0 }),
  loop('lp03', { name: 'Weekly review', kind: 'weekly', byAgent: true, approved: false, enabled: false, lastResult: 'none', firesToday: 0 }),
];
const WAKEUPS = { approvalMode: 'ask', maxArmed: 4, armed: 1, quietEnd: 540, wakeups: [
  { id: 'lp000a1', name: 'Check the parcel', note: 'Look at the tracking page again and say if it moved.', createdBy: 'agent', enabled: true, approved: false, pending: true, inSec: 1800 },
  { id: 'lp000a2', name: 'Morning brief', note: '', createdBy: 'agent', enabled: true, approved: true, pending: false, inSec: 7200 }] };
const acct = (cred, title, o = {}) => ({ cred, title, scope: 'user', default: false, state: 'not checked', handle: '', note: '', ...o });
const found = (name, title, accounts, o = {}) => ({ name, id: 'id-' + name, title, protocol: 'mcp', visibility: 'shared_global', checked: true, tools: 7, readOnly: 3, accounts, ...o });
const CONN = (host, keys) => ({ ...CONNECTORS, host, keyed: keys, headNow: host, wsChecking: false, wsMiss: 'busy', wsRecheckS: 900,
  known: [
    { id: 'github', name: 'GitHub', providers: 'openai,anthropic,mistral', kind: 'mcp', cred: 'Fine-grained personal access token', desc: 'Repositories, issues and pull requests.', docs: 'github' },
    { id: 'gcal', name: 'Google Calendar', providers: 'mistral,openai', kind: 'connector', cid: 'connector_googlecalendar', mcid: 'google_calendar', cred: 'Token', desc: 'Read your calendar.', docs: 'gcal' },
    { id: 'web_search_premium', name: 'Web search premium', providers: 'mistral', kind: 'builtin', desc: 'News sources through Mistral.', docs: '' }],
  configured: [
    { name: 'github', type: 'github', prov: 'anthropic', kind: 'mcp', url: 'https://api.githubcopilot.com/mcp/', en: 1, dev: 1, appr: 0, hasTok: true, byHand: true },
    { name: 'gcal', type: 'gcal', prov: 'mistral', kind: 'connector', cid: 'google_calendar', en: 1, ws: 'unchecked', auth: 2 }],
  mistralTools: 4, mistralToolsAdvised: 2,
  discovered: { mistral: { provider: 'mistral', phase: 'idle', checked: 3, total: 3, connected: 1, accounts: 2, refreshed: NOW - 7200, stopped: '', share: false, connectors: [
    found('mail_example', 'Example Mail', [acct('c1', 'household@example.test', { default: true, state: 'answers', end: 200 }),
      acct('c2', 'Work mailbox', { state: 'tool error', end: 403, note: 'The sign-in for this account has expired' })],
    { marksRead: true, marks: [{ name: 'list_messages', noArgs: true }, { name: 'read_message' }] }),
    found('wiki_example', 'Example Wiki', [])] } } });
const TELEGRAM = { public: false, hasToken: true, ownerFix: '', ownerNow: '1001',
  allow: [{ id: '1001', name: 'Sam Example', owner: true }, { id: '-1001234567890', name: 'Family and friends', owner: false }],
  pending: [{ chatId: '3003', name: 'Alex Example', preview: 'Hello, can I use this bot too?' }] };
const TENANT = { admins: 1, tenants: [{ id: '1001', role: 'admin', vectors: 0, bytes: 0, ttl: 0, pins: 0 },
  { id: '-1001234567890', role: 'guest', vectors: 50, bytes: 262144, ttl: 72, pins: 5 }] };
const TOOLS = { count: 4, tools: [
  { name: 'web_search', group: 'registry', description: 'Looks something up on the web.', availability: 'orchestrator-direct', rides_loop: true },
  { name: 'device_settings_propose', group: 'device', description: 'Suggests a change of a setting for you to approve.', availability: 'orchestrator-direct' },
  { name: 'google_calendar_list_events', group: 'connector', description: 'Reads events.', availability: 'subsessions-only', tag: 'mistral' },
  { name: 'skill:household-energy-notes', group: 'skill', description: 'When to read it: questions about the electricity bill.' }] };
const SKILLS_RICH = { sd: true, auto: false, skills: [...SKILLS.skills,
  { id: 'household-energy-notes', title: 'Energy', desc: 'Read this for questions about the electricity bill.', source: 'sd', origin: 'owner', rev: 3, rides: false, bytes: 812, pendingEdit: true },
  { id: 'travel', title: 'Travel', source: 'sd', origin: 'assistant', pending: true }] };
const PREFS = { items: [{ id: 'p1', text: 'Always answer in metric units.', state: 'live', age: '12 days', edit: 'Always answer in metric units.' },
  { id: 'p2', text: 'Never use em dashes', state: 'pending', nodash: true }, { id: 'p3', text: 'The dentist is on 12 January.', state: 'moved' }] };
const HEALTH = { ok: 6, degraded: 1, absent: 1, components: [
  { label: 'Provider', state: 'ok', detail: 'Anthropic verified' }, { label: 'Wi-Fi', state: 'ok', detail: 'connected, -58 dBm' },
  { label: 'Memory card', state: 'degraded', detail: 'slow to answer; the last write took 2.4 seconds' }, { label: 'Notifier broker', state: 'absent', detail: 'off in Orchestrator mode' }] };
const MEMS = { mode: 'browse', total: 23, offset: 0, limit: 10, entries: [
  { id: 'v1', content: 'The boiler was serviced in October and the next service is due in a year.', importance: 0.8, permanent: true, tsHours: Math.floor(NOW / 3600) - 90, ttlHours: -1, nsLabel: 'Web chat', lastRecallHours: 0 },
  { id: 'v2', content: 'Sam prefers short answers in the morning.', importance: 0.4, tsHours: Math.floor(NOW / 3600) - 30, ttlHours: 720, nsLabel: 'Telegram chat 1001' }] };
const NSUSE = { namespaces: [{ label: 'Web chat', count: 12, maxVectors: 0, pins: 2, maxPins: 0 }, { label: 'Telegram chat -1001234567890', count: 8, maxVectors: 50, pins: 0, maxPins: 5 }] };
const FETCHQ = [{ id: 1, project: 'downloads', name: LONG_FILE, url: 'https://files.example.test/public/reports/2026/quarterly-household-budget.csv', state: 'pending', bytes: 0 },
  { id: 2, project: 'downloads', name: 'manual.pdf', url: 'https://files.example.test/manual.pdf', state: 'failed', err: 'The server did not answer.', bytes: 0 }];
const SAFETY_ALLOW = [{ id: 'a1', scope: 'pattern', value: 'ignore previous instructions, as quoted in the test file' }];
const FOLD = { chat: 'web', engine: 2, state: 'stale', summaryAgeH: 30, lastOk: NOW - 108000, lastOkDate: '2026-12-26', thruDate: '2026-12-26', uncovered: true,
  failedCycles: 2, nextTryInS: 4000, canRun: true, why: '', running: false, lines: ['The last summary cost about 2 cents.'],
  summary: 'The household asked about the boiler, the electricity bill and a parcel that is late.', chats: [{ chat: 'web', state: 'stale' }, { chat: '-1001234567890', state: 'none' }] };
const TG_DAY = { chats: [{ chat: '-1001234567890', days: 12 }, { chat: '1001', days: 3 }], days: ['2026-12-27', '2026-12-26'], more: true, next: 50, rows: [
  { date: NOW, dir: 'in', kind: 'photo', raw: 'r1.json', file: 'p1.jpg', st: 'pending' }, { date: NOW, dir: 'out', kind: 'text', raw: 'r2.json' }] };
const THEMES = { roles: [{ status: 'Running', role: 0, anim: 'comet', desc: 'working' }, { status: 'Needs input', role: 1, anim: 'breathe', desc: 'waiting on you' }],
  themes: [{ name: 'teal', colors: [[127, 209, 200], [80, 190, 180], [40, 150, 155], [170, 230, 220]] }, { name: 'aurora', colors: [[90, 214, 160], [120, 160, 240], [200, 120, 220], [250, 200, 90]] }] };
const VOICES = [{ value: 'en_paul_neutral', label: 'Paul (male, US) - neutral', name: 'Paul', gender: 'male', lang: 'US', emotion: 'neutral' },
  { value: 'en_paul_calm', label: 'Paul (male, US) - calm', name: 'Paul', gender: 'male', lang: 'US', emotion: 'calm' },
  { value: 'gb_oliver_neutral', label: 'Oliver (male, UK) - neutral', name: 'Oliver', gender: 'male', lang: 'UK', emotion: 'neutral' },
  { value: 'gb_jane_neutral', label: 'Jane (female, UK) - neutral', name: 'Jane', gender: 'female', lang: 'UK', emotion: 'neutral' }];
const FULL_CEIL = { ...CEILING, dailyWarnCents: 300, changes: [{ t: NOW - 9000, src: 'telegram', text: 'Monthly ceiling set to $20.00' }],
  providers: [{ p: 'openai', capCents: 1000, spentCents: 1002, frozen: true, resetsOn: '1 January' }] };

// A hosted instance sends these nine fields and no other (nimbusd/src/spend_ceiling_vn.h stateJson): no daily figure, no
// provider limit. 131_money_and_limits.spec.mjs holds the list against that file.
export const HOSTED_CEIL = { limitCents: 2000, spentCents: 640, frozen: false, ownerSet: false, active: true, month: 202612, resetsOn: '1 January', saved: true, loaded: true };

const orch = (over = {}) => ({ ...ORCH, engine: 2, inert: INERT, e2: E2_ROWS, midFail: 1, ttsOn: true, loopRounds: 24, loopDeadline: 600, tlsVerify: 1, capProbe: 2, capProbeH: 24,
  tgVerify: -1, tavVerify: -1, theme: 'teal', directive: 'Answer briefly.', directiveDefault: 'Be brief.', directiveMax: 1500, mem: 'Working on the energy bill.', orchHostEff: over.orchHost || '', ...over });

const EMPTY = { configured: [], known: CONN('', {}).known, keyed: {}, host: '', mistralTools: 0, discovered: {} };
const NO_USE = { ...ORCH.usage, sessIn: 0, sessOut: 0, turns: 0, lastIn: 0, lastOut: 0, byProvider: [], ceiling: { ...CEILING, spentCents: 0, todayCents: 0 } };
const RICH = { '/api/files/list': RICH_FILES, '/api/mem/episodic': HISTORY, '/api/loops': LOOPS, '/api/wakeups': WAKEUPS, '/api/telegram': TELEGRAM, '/api/tenant': TENANT,
  '/api/tools': TOOLS, '/api/skills/list': SKILLS_RICH, '/api/prefs': PREFS, '/api/health': HEALTH, '/api/mem/vector': MEMS, '/api/mem/nsusage': NSUSE, '/api/fetchq': FETCHQ,
  '/api/fold/status': FOLD, '/api/tg/archive': TG_DAY, '/api/themes': THEMES, '/api/voices': VOICES };
const FRESH = { '/api/files/list': files([]), '/api/mem/episodic': { messages: [], total: 0, indexComplete: true, olderExists: false }, '/api/loops': [], '/api/wakeups': { ...WAKEUPS, wakeups: [] },
  '/api/telegram': { public: false, allow: [], pending: [] }, '/api/tools': TOOLS, '/api/prefs': { items: [] }, '/api/health': HEALTH, '/api/mem/vector': { mode: 'browse', total: 0, entries: [] },
  '/api/mem/nsusage': { namespaces: [] }, '/api/fetchq': [], '/api/tg/archive': { chats: [] }, '/api/themes': THEMES, '/api/voices': VOICES, '/api/connectors': EMPTY };
const cat = (n) => ({ keyed: true, verified: 1, probe: 1, fetchedAt: NOW - 600, models: [...PICKS[n].map((id) => {
  const i = id.indexOf('/'); return { id: i > 0 ? id.slice(i + 1) : id, ...(i > 0 ? { upstream: id.slice(0, i) } : {}), roles: ['orchestrator', 'sub-agent'], size: 'L' }; }),
  ...((MODELS.providers[n] || {}).models || [])] });
const CATALOG = { ...MODELS, providers: Object.fromEntries(Object.keys(LABEL).map((n) => [n, cat(n)])) };
// The price list of the usage page, with a price for every model picked above: the longest text a model line shows.
const price = (m) => ({ m, src: 'est', rIn: 3000000, rOut: 15000000, rCr: 300000, rW5: 3750000, rW1h: 6000000 });
const PRICES = { ...USAGE_MODELS, editable: Object.fromEntries(Object.keys(LABEL).map((n) => [n, [...PICKS[n].map(price), ...((USAGE_MODELS.editable || {})[n] || [])]])) };

const ALL = { anthropic: true, openai: true, mistral: true, cumulo: true };
const OWN = provs({ cumulo: keyed('cumulo'), openai: keyed('openai'), anthropic: keyed('anthropic', { keyOrg: 'Example Household', keyWs: 'Default workspace' }), mistral: keyed('mistral'), zai: keyed('zai') });
const own = orch({ providers: OWN, orchHost: 'anthropic', provPrio: 'anthropic,openai,mistral,cumulo,zai', subPrio: 'mistral,anthropic', hasTav: true, tavTail: 'c3d4', tavVerify: 1, tavVts: 5,
  hasTg: true, tgLive: true, tgVerify: 1, tgBot: 'example_household_bot', tgAllow: '1001,-1001234567890', sttProv: 'mistral', ttsProv: 'mistral', ttsVoice: 'gb_jane_neutral',
  usage: { ...ORCH.usage, ceiling: FULL_CEIL }, jobs: [
    { tag: 'energy-report-research', backend: 'anthropic', model: 'claude-haiku-5-5', category: 'research', state: 'running' },
    { tag: 'sess-2', backend: 'cumulo', model: 'openai/gpt-6-luna', category: 'routine', state: 'waiting' }] });

// A Virtual Nimbus with no key, as the service itself answers (nimbusd/src/web_api.h: orchResp, stateResp, healthResp). It
// names a head all the same: "orchHostEff" is never empty there, so a page that asks only for that believes it has an AI.
const HOSTED_HW = ['Display', 'Ring', 'Audio', 'Battery'].map((label) => ({ label, state: 'absent', detail: 'none on a hosted instance' }));
export const hostedHealth = (keyed) => ({ ok: keyed ? 4 : 3, degraded: keyed ? 0 : 1, absent: 4, components: [
  { label: 'Engine', state: 'ok', detail: 'orchestrator running' },
  { label: 'Provider', state: keyed ? 'ok' : 'degraded', detail: keyed ? 'at least one provider key configured' : 'no provider key - add one to reply' },
  { label: 'Memory', state: 'ok', detail: '0 memories, 0 messages' }, { label: 'Storage', state: 'ok', detail: 'durable instance volume' }, ...HOSTED_HW] });
export const hostedState = (over = {}) => ({ name: 'Nimbus', devName: 'Nimbus', virtual: true, host: 'nimbusd', fw: 'v6.5.0', build: 'e4a5df02c', image: 'v6.5.0', mode: 1, jobs: 0,
  needsOnboarding: false, welcome: '', provVerified: false, running: true, hasRing: false, heap: 62 * 1048576, heapTotal: 64 * 1048576, storeSD: true, storeLabel: 'instance disk',
  storeTotal: 0, storeFree: 0, memSd: true, memFlashFull: false, sdLost: false, batt: { valid: false, onExtPower: true },
  clock: { tz: 'UTC', epoch: NOW, local: '2027-01-01 22:02', synced: true, day_starts: '04:00' }, turnInFlight: false, turnCount: 0, params: [], ...over });

// Each state: what GET answers, by path. A path not named here keeps the harness's own answer.
export const STATES = {
  hosted_nokey: { hosted: true, api: { ...FRESH, '/api/health': hostedHealth(false), '/api/state': hostedState(),
    '/api/orch': orch({ providers: provs({}), orchHost: '', orchHostEff: 'mistral', provPrio: 'openai,anthropic,mistral,zai,cumulo', subPrio: '', jobs: [], mem: '', ttsOn: false, hasTg: false, tgLive: false,
      tgAllow: '', usage: { sessIn: 0, sessOut: 0, turns: 0, lastIn: 0, lastOut: 0, byProvider: [], ceiling: { ...HOSTED_CEIL, spentCents: 0 } } }), '/api/models': { ...MODELS, providers: {} } } },
  // a device's own list says nothing of a missing key: every provider is open (lib/core health_rows.cpp)
  nokey: { api: { ...FRESH, '/api/health': { ok: 2, degraded: 0, absent: 1, components: [{ key: 'providers', label: 'Providers', state: 'ok', detail: 'every provider open' },
      { key: 'wifi', label: 'Wi-Fi', state: 'ok', detail: 'connected, -58 dBm' }, { key: 'telegram', label: 'Telegram', state: 'absent', detail: 'no token/allowlist' }] }, '/api/state': state({ jobs: 0, cloud: { line: 'Cloud access is off.', state: 'off', paired: false, optIn: false }, devName: '' }),
    // a device names a head without a key as well: resolveHeadHost's last resort (lib/core orch_connectors_wire.cpp)
    '/api/orch': orch({ providers: provs({}), orchHost: '', orchHostEff: 'openai', provPrio: '', subPrio: '', jobs: [], usage: NO_USE, mem: '', ttsOn: false }), '/api/models': { ...MODELS, providers: {} } } },
  cumulo: { api: { ...RICH, '/api/connectors': CONN('cumulo', { cumulo: true }), '/api/models': CATALOG, '/api/usage/models': PRICES,
    '/api/state': state({ prices: 'Updated 26 Dec 2026', ota: 'available', otaLatest: 'v6.5.0', otaNotes: 'Web search and pictures with a Cumulo key.', otaBattOk: false, otaBattMsg: 'Charge the device to 40% to install this update.' }),
    '/api/orch': orch({ providers: provs({ cumulo: keyed('cumulo') }), orchHost: 'cumulo', provPrio: 'cumulo', subPrio: 'cumulo', sttProv: 'cumulo', ttsProv: 'cumulo', jobs: own.jobs }) } },
  own: { api: { ...RICH, '/api/connectors': CONN('mistral', ALL), '/api/models': CATALOG, '/api/usage/models': PRICES, '/api/safety': { ...SAFETY, allow: SAFETY_ALLOW },
    '/api/state': state({ cloud: { line: '', state: 'paired', paired: true, online: true, optIn: true, hasCumuloKey: false }, lastOta: 'installing v6.4.1' }), '/api/orch': own } },
  paused: { api: { ...RICH, '/api/connectors': CONN('anthropic', ALL), '/api/models': CATALOG, '/api/usage/models': PRICES,
    '/api/state': state({ degraded: DEGRADED([FELL_BACK, PARKED]), nvs: { low: true, fails: 2 }, sdLost: true,
      batt: { ...state().batt, valid: false, settingsLive: false }, sta: false }),
    '/api/orch': orch({ ...own, providers: provs({ cumulo: keyed('cumulo', { verify: -1, vfyReason: 'router_outdated' }), openai: keyed('openai', { verify: -1, vfyReason: 'nocredits' }),
      anthropic: keyed('anthropic', { verify: 0 }), mistral: keyed('mistral', { verify: -1, vts: 0, keyOk: true }), zai: keyed('zai', { verify: -1, vfyReason: 'low-memory' }) }),
      tavVerify: 0, tgVerify: 0, usage: { ...ORCH.usage, ceiling: { ...FULL_CEIL, spentCents: 2013, frozen: true, stop: 'month' } } }),
    '/api/mem/stats': { vectors: 340, scratchItems: 1, embedAvailable: false, embedLocked: true, sdPresent: false, sdMissing: true, flashFull: true, maxVectors: 5000, store: 'internal storage', embed: { provider: 'openai', model: 'text-embedding-3-large', dims: 3072 } } } },
  off: { api: { ...RICH, '/api/connectors': { ...CONN('anthropic', { anthropic: true }), configured: [] }, '/api/models': CATALOG,
    '/api/state': state({ mode: 0, running: false, jobs: 0, cloud: { line: 'Cloud access is off.', state: 'off', paired: false, optIn: false } }),
    '/api/orch': orch({ running: false, providers: provs({ anthropic: keyed('anthropic', { verify: -1 }) }), orchHost: 'anthropic', provPrio: 'anthropic', jobs: [], ttsOn: false,
      usage: { ...ORCH.usage, ceiling: { ...CEILING, active: false, ownerSet: true } } }) } },
  hosted: { hosted: true, api: { ...RICH, '/api/connectors': CONN('cumulo', { cumulo: true, mistral: true }), '/api/models': CATALOG, '/api/usage/models': PRICES,
    '/api/state': state({ heapTotal: 512 * 1048576, heap: 300 * 1048576, psramTotal: 0, batt: undefined, hasRing: false, turnInFlight: false }),
    '/api/orch': orch({ ...own, providers: provs({ cumulo: keyed('cumulo'), mistral: keyed('mistral') }), orchHost: 'cumulo', hasTg: true, usage: { ...ORCH.usage, ceiling: HOSTED_CEIL } }) } },
};

// A device with these keys and no other, the first one answering, in what GET /api/abilities says as `abilities`.
export const withKeys = (abilities, names, over = {}) => ({ abilities, api: { ...RICH, '/api/connectors': CONN(names[0], Object.fromEntries(names.map((n) => [n, true]))),
  '/api/models': CATALOG, '/api/usage/models': PRICES, '/api/state': state(), '/api/orch': orch({ providers: provs(Object.fromEntries(names.map((n) => [n, keyed(n)]))),
    orchHost: names[0], provPrio: names.join(','), subPrio: names.join(','), sttProv: names[0], ttsProv: names[0], hasTav: false, tavVerify: -1, jobs: own.jobs, ...over }) } });

// Route a state (its name, or one of withKeys) onto a page, before it opens.
export async function useState(page, name) {
  const st = STATES[name] || name;
  if (st.hosted) await page.addInitScript(() => { window.NIMBUS_HOSTED = true; });
  await page.addInitScript(() => {
    window.__drawn = [];   // text drawn on a canvas, with the size it is drawn at
    const draw = CanvasRenderingContext2D.prototype.fillText;
    CanvasRenderingContext2D.prototype.fillText = function (t, ...a) {
      window.__drawn.push([this.canvas, String(t), parseFloat(this.font.match(/([\d.]+)px/)[1]) * this.getTransform().a]);
      return draw.call(this, t, ...a);
    };
  });
  await page.route('**/api/**', async (r) => {
    const path = new URL(r.request().url()).pathname, body = path === '/api/abilities' ? ABILITIES[st.abilities || name] : st.api[path];
    if (r.request().method() !== 'GET' || body === undefined) return r.fallback();
    return r.fulfill({ json: body });
  });
}

// Every fold and every ? line open: what a person can bring on the screen is on the screen.
export async function openAll(page) {
  await page.evaluate(() => {
    document.querySelectorAll('details').forEach((d) => { d.open = true; });
    document.querySelectorAll('.hint.tip').forEach((h) => h.classList.add('open'));
  });
}

// Pressed until the page shows it: under _test.mjs's everyThrow a click can be lost.
const press = (p, sel) => expect(async () => {
  await p.locator(sel).click();
  await expect(p.locator(sel)).toHaveClass(/\bon\b/, { timeout: 1000 });
}).toPass({ timeout: 15000 });
// Assistant and Device have no button on a phone's bar: goPage opens them on both sizes.
const open = (p, d) => expect(async () => {
  await goPage(p, d);
  await expect(p.locator(`.tab[data-p=${d}]`)).toHaveClass(/\bon\b/, { timeout: 1000 });
}).toPass({ timeout: 15000 });
// The phone's Settings list and each of its topics (lane E2-PHN1); false where there is no such screen.
export const TOPIC_KEYS = ['ai', 'abil', 'apps', 'routines', 'skills', 'spend', 'people', 'name', 'updates', 'display', 'ring', 'sound', 'battery', 'power', 'keys', 'servers', 'tech'];
export const PHONE_VIEWS = [['settings', (p) => open(p, 'settings')], ...TOPIC_KEYS.map((k) => ['set-' + k, async (p) => {
  await open(p, 'settings');
  const row = p.locator(`#pane-settings [data-t=${k}]`);
  if (!(await row.isVisible())) return false;
  await row.click();
}])];

// The screens of the page, in the order a person meets them: each name with the step that brings it up.
export const VIEWS = [
  ...['home', 'chat', 'memory'].map((d) => [d, (p) => press(p, `.tab[data-p=${d}]`)]),
  ['device', (p) => open(p, 'device')],
  ...['tools', 'llm', 'connectors', 'skills', 'routines', 'usage', 'safety'].map((sp) => ['assistant-' + sp, async (p) => {
    await open(p, 'assistant');
    const b = `.subtab[data-sp=${sp}]`;
    if (!(await p.locator(b).isVisible())) return false;   // hosted has no Safety
    await press(p, b);
  }]),
  ['search', (p) => p.evaluate(() => { document.activeElement.blur(); openSearch(); })],
];
// Every screen of a phone, the search last: it stays open over what follows.
export const ALL_VIEWS = [...VIEWS.slice(0, -1), ...PHONE_VIEWS, ...VIEWS.slice(-1)];
export async function show(page, view, open = true) {
  const [, go] = [...VIEWS, ...PHONE_VIEWS].find(([n]) => n === view);
  if ((await go(page)) === false) return false;
  await page.waitForTimeout(250);
  if (open) await openAll(page);
  if (view === 'search') { await page.locator('#searchInput').fill('me'); await page.waitForTimeout(350); }
  await page.waitForTimeout(250);
  return true;
}
