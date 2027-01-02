#pragma once
#include <Arduino.h>

// ui_agent - #pane-harness, the first host of the Assistant page. It carries the
// seven-subtab row (Models / Connectors / Tools / Skills / Routines / Usage /
// Safety, CUM-163) and the first four subpanes (Models / Connectors / Tools /
// Skills); Usage lives in #pane-usage and Routines + Safety in #pane-gov, all
// shown together by DEST.assistant so the .subtab/.subpane switcher in ui_js.h
// renders exactly one subpane at a time (owner subpage-exclusive amendment). Every
// element ID (and the data-sp keys, incl. the historical "llm") is unchanged so
// ui_js.h's applyOrch/loadOrch/loadConnectors/loadTools/loadSkills wiring works
// as-is. The Tool use group moved under Tools (it governs the tool surface, not
// provider keys); its #toolusesave and the Models #orchsave both persist the whole
// orch field set by id() regardless of which subpane holds each input. Copy
// follows the AGENTS.md copy style guide.

static const char UI_AGENT[] PROGMEM = R"=====(<div class=pane id=pane-harness style="display:none">
<div class=subtabs>
<button type=button class=subtab data-sp=tools>Abilities</button>
<button type=button class=subtab data-sp=llm>AI</button>
<button type=button class=subtab data-sp=connectors>Connected apps</button>
<button type=button class=subtab data-sp=skills>Skills</button>
<button type=button class=subtab data-sp=routines>Routines</button>
<button type=button class=subtab data-sp=usage>Spending</button>
<button type=button class=subtab data-sp=safety>Safety</button>
</div>

<div class=subpane id=subpane-connectors style="display:none">
<div class=sec id=conndiscsec style="display:none">
<h2>Found from your keys</h2>
<p class=hint id=conndiscst></p>
<div id=conndisc></div>
<div class=row><button type=button id=connRefresh onclick="connRefresh()">Refresh</button></div>
<div id=connshare></div>
<details class=abmore><summary>Where the answers are kept</summary>
<p class=hint id=connstore></p>
<p class=hint>OpenAI, Anthropic and Z.ai keys do not tell which connectors they reach: set those up by hand below.</p>
</details>
</div>
<div class=sec id=connSec>
<h2 class=tdup>Connected apps <button class=qh type=button aria-expanded=false aria-label="About connected apps">?</button></h2>
<p class="hint tip">Mail, calendars, files and other services the assistant can use for you. Each card says what to do; most need one sign-in and nothing to paste. <a href="https://docs.cumulo-nimbus.ai/guides/connectors" target=_blank>Setup guide &rarr;</a></p>
<p class=plede>Let the assistant use your own accounts. Tap one to connect it.</p>
<p class=hint id=connhost></p>
<p class=warnbox id=connwarn style="display:none"></p>
<p class=okbox id=connret role=status style="display:none"></p>
<div id=conncards></div>
<details id=connRaw style="margin-top:12px"><summary class=hint style="cursor:pointer">Advanced - edit raw JSON</summary>
<p class=hint>An entry with the name of an app you have changes that app: what you leave out of it stays, its token too, and every other app stays as it is. To remove an app, press Remove on its card. Example: <code>{"name": "home", "kind": "mcp", "url": "https://tools.example.com/mcp", "tok": "...", "dev": 1, "en": 1}</code></p>
<div class=row><textarea id=connBlob rows=5 style="width:100%;font-family:monospace" placeholder='{"name":"home","kind":"mcp","url":"https://...","dev":1,"en":1}'></textarea></div>
<div class=row><button type=button onclick="saveConnectors()">Save JSON</button><span class=hint id=connstat></span></div>
</details>
</div>

<details class=setgroup id=tgGroup><summary>Telegram<span class=chev>&rsaquo;</span></summary>
<div class=setbody>
<label>Bot token <button class=qh type=button aria-expanded=false aria-label="About Telegram">?</button></label>
<p class="hint tip">Message the device from Telegram. Create a bot with @BotFather, paste its token here, then approve who may talk to it.</p>
<p id=tgReady class=hint></p>
<div class=row><input id=tgToken type=password placeholder="Bot token"><button id=tgTokSave type=button>Save</button><button type=button onclick="uiConfirm('Remove the bot token?\n\nThe assistant no longer answers on Telegram until you enter a token again.',{ok:'Remove Token',danger:true}).then(ok=>{if(ok)orchApply({clr_tgToken:1})})">Clear</button></div>
<label>Who can message this device <button class=qh type=button aria-expanded=false aria-label="About members">?</button></label>
<p class="hint tip">New senders appear here for one-tap approval. Access is enforced by chat ID - Telegram usernames can change hands.</p>
<div id=tgPending></div>
<div id=tgChips></div>
<p id=tgOwnerNote class=hint hidden></p>
<div class=row><input id=tgAddId placeholder="Chat ID"><input id=tgAddName placeholder="Name (optional)"><button id=tgAddBtn type=button>Add</button></div>
<label class=pr style="margin-top:8px;color:#e0b870"><input type=checkbox id=tgPublic> <b>Open access</b></label>
<span class=hint>Anyone who finds this bot on Telegram can use it - and your API credits.</span>
</div>
</details>
</div>

<div class="subpane ab" id=subpane-tools>
<p class=hint id=abmsg role=status></p>
<p class=hint id=abCredit hidden>Cumulo counts in credits: 1 credit is 0.01 USD.</p>
<div class=sec data-ab=search>
<h2 class=abh>Web search <label class=abx><input type=checkbox id=searchOn aria-label="Web search" disabled> On</label></h2>
<p class="hint abx">Looks things up on the web when a question needs it.</p>
<label for=searchBy class=abx>Who does it</label><select id=searchBy class=abx disabled></select>
<p class="hint abx" data-ab-price></p><p class="hint abx abst"></p>
<details class=abmore id=tavMore><summary>Tavily key</summary>
<p class=hint>A <a href="https://tavily.com" target=_blank>Tavily</a> API key lets the assistant search the web live.</p>
<div class=row>
<input id=tavKey type=password placeholder="Tavily API key">
<button type=button onclick="orchApply({tavKey:$('tavKey').value}).then(loadAbilities)">Save</button>
<button type=button onclick="uiConfirm('Remove the Tavily key?',{ok:'Remove Key',danger:true}).then(ok=>{if(ok)orchApply({clr_tavKey:1}).then(loadAbilities)})">Clear</button>
</div>
<p class=hint id=tavKeyInfo></p>
<p class=hint id=tavstat></p>
</details>
</div>

<div class="sec abx" data-ab=image>
<h2 class=abh>Pictures <label><input type=checkbox id=imageOn aria-label="Pictures" disabled> On</label></h2>
<p class=hint>Makes a picture when you ask for one.</p>
<label for=imageBy>Who does it</label><select id=imageBy disabled></select>
<p class=hint data-ab-price></p><p class="hint abst"></p>
</div>

<div class="sec abx" data-ab=code hidden>
<h2 class=abh>Code in a sandbox <label><input type=checkbox id=codeOn aria-label="Code in a sandbox" disabled> On</label></h2>
<p class=hint>Makes charts, Word, Excel, PowerPoint and PDF files, and reads PDFs you send.</p>
<p class=hint data-ab-price></p><p class="hint abst"></p>
</div>

<div class=sec data-ab=voice_in>
<h2 class=abh>Voice notes and hold to talk <label class=abx><input type=checkbox id=voiceInOn aria-label="Voice notes and hold to talk" disabled> On</label></h2>
<p class=hint>Turns voice notes and hold to talk into text.</p>
<label for=sttProv>Who does it</label>
<select id=sttProv><option value=mistral>Mistral</option><option value=openai>OpenAI</option><option value=cumulo>Cumulo Nimbus</option></select>
<p class="hint abx" data-ab-price></p><p class="hint abx abst"></p>
</div>

<div class=sec data-ab=voice_out>
<h2 class=abh>Spoken replies <label><input type=checkbox id=ttsOn aria-label="Spoken replies"> On</label></h2>
<p class=hint>Sends a voice note or speaks aloud when that helps.</p>
<label for=ttsProv>Who does it</label>
<select id=ttsProv><option value=mistral>Mistral</option><option value=openai>OpenAI</option><option value=cumulo>Cumulo Nimbus</option></select>
<p class="hint abx" data-ab-price></p><p class="hint abx abst"></p>
<details class=abmore><summary>Choose the voice</summary>
<select id=ttsVoice aria-label="Voice"></select>
<div class=row id=vcascade>
<select id=vGender aria-label="Voice" style="display:none"></select>
<select id=vPersona aria-label="Name" style="display:none"></select>
<select id=vEmotion aria-label="Tone" style="display:none"></select>
</div>
<p class=hint id=voiceHint></p>
</details>
</div>

<div class="sec abx" data-ab=photos>
<h2>Photos you send</h2>
<p class=hint>Who looks at them: your main AI service. If its model can't see pictures, another service with a key describes them (Cumulo, OpenAI, Anthropic or Mistral).</p>
<p class="hint abst"></p>
</div>

<div class="sec abx" data-ab=memory>
<h2>Memory</h2>
<p class=hint>Finds older conversations and notes by meaning.</p>
<p class="hint abst"></p>
<div class=row style="margin-top:12px"><button type=button onclick="goDest('memory')">Open Library</button></div>
</div>

<button type=button id=abTech class=quiet>Tool use</button>
<div class=sec id=advSec>
<h2>Advanced</h2>
<details class=setgroup><summary>All tools <span class="badge" id=toolstat></span><span class=chev>&rsaquo;</span></summary>
<div class=setbody>
<p class=hint>What the assistant can do right now - the live on-device tool surface. External MCP clients can call it too, over <code>POST /mcp</code>.</p>
<p class=hint style="margin:2px 0 8px">Each capability is tagged by where it runs: <span class="badge">Orchestrator</span> the assistant runs it directly, <span class="badge ext">Sub-agents</span> only a spawned helper can, <span class="badge un">Unavailable</span> not usable now.</p>
<div id=toollist></div>
</div>
</details>
<details class=setgroup><summary>Tool use<span class=chev>&rsaquo;</span></summary>
<div class=setbody>
<label class=pr><input type=checkbox id=orchLoop checked> Enabled <button class=qh type=button aria-expanded=false aria-label="About tool use">?</button></label>
<p class="hint tip">When on, the assistant uses its tools mid-turn - memory, sessions, web search, device control - and iterates before answering. When off, it answers in a single step.</p>
<label class=pr><input type=checkbox id=midFail checked> Switch providers mid-task if one fails</label>
<label class=pr id=codeSbxRow><input type=checkbox id=codeSbx> Code sandbox <button class=qh type=button aria-expanded=false aria-label="About the code sandbox">?</button></label>
<p class="hint tip">Lets the assistant run Python on OpenAI or Mistral to make files such as charts and PDFs, then send them to you. Finished files land under Files.</p>
<p class=hint id=codeSbxStat></p>
<label class=pr><input type=checkbox id=orchTrace checked> Record tool calls &amp; thinking <button class=qh type=button aria-expanded=false aria-label="About activity recording">?</button></label>
<p class="hint tip">Keeps a record of what the assistant did on each turn - each tool call, its result, and the reasoning between them - viewable in the chat. Stored on the SD card; the device keeps the most recent turns.</p>
<label>Tool rounds <span class=hint>(1&ndash;32)</span></label>
<input id=loopRounds type=number min=1 max=32>
<label>Time limit, seconds <span class=hint>(30&ndash;3600)</span></label>
<input id=loopDeadline type=number min=30 max=3600>
<label>Compact conversations after, KB <span class=hint>(8&ndash;512; 48 follows the model; 0 turns automatic compaction off)</span> <button class=qh type=button aria-expanded=false aria-label="About compaction">?</button></label>
<p class="hint tip">When a chat accumulates this much history, the assistant folds it into a compact summary and starts a fresh provider thread - conversations stay fast and inexpensive without losing continuity. The default, 48, follows the model in use. Send /compact, or use Summarize Now in the Library, to run it on demand.</p>
<input id=compactKB type=number min=0 max=512>
<p class=hint id=compactEff></p>
<label>Concurrent connections <button class=qh type=button aria-expanded=false aria-label="About concurrent connections">?</button></label>
<p class="hint tip">One is the default and the stable choice - the device does one secure connection at a time, which uses the least memory. Two lets voice transcription run alongside a provider turn, but needs memory headroom and can fail a heavy turn. Applies after restart.</p>
<select id=tlsSlots><option value=1>1 at a time (default)</option><option value=2>2 at a time (needs memory)</option></select>
<label class=pr style="margin-top:8px"><input type=checkbox id=tlsVerify checked> Validate provider TLS certificates <button class=qh type=button aria-expanded=false aria-label="About TLS validation">?</button></label>
<p class="hint tip">Checks each provider's certificate against a built-in bundle, so a hostile network can't impersonate a provider and capture your keys. Turn off only for a self-hosted server with a self-signed certificate.</p>
<label style="margin-top:8px">Capability validation <button class=qh type=button aria-expanded=false aria-label="About capability validation">?</button></label>
<p class="hint tip">How the device confirms a provider key actually works before it tells the assistant a connector is available - so it relies on tested capabilities, not guesses. Off trusts the key as-is. Passive marks a provider verified once a real call or a manual check succeeds. Active also re-checks on a schedule so the status stays current.</p>
<select id=capProbe onchange=capProbeUpd()><option value=1>Passive (default)</option><option value=0>Off</option><option value=2>Active - re-check on a schedule</option></select>
<div id=capProbeActive style="display:none;margin-top:6px">
<label>Re-check every, hours</label>
<input id=capProbeH type=number min=1 max=168 onchange=capProbeUpd()>
<p class="hint" id=capProbeCost></p>
</div>
<div class=row style="margin-top:10px"><button id=toolusesave type=button>Save Changes</button></div>
<p id=toolusemsg class=hint></p>
</div>
</details>
</div>
</div>

<div class=subpane id=subpane-llm style="display:none">
<div class=sec>
<h2><span class=tdup>AI </span><span class="badge ext" id=orchoff style="display:none">Notifier mode - these settings apply when you switch to Orchestrator</span></h2>
<p class=hint id=mdlFail role=status style="display:none"></p>
<p class=plede id=aiNow></p>

<details class=setgroup id=keyGroup><summary>Providers &amp; keys<span class=chev>&rsaquo;</span></summary>
<div class=setbody>
<p class=hint>Keys are write-only: a saved key shows only its last four characters and is never displayed whole again. Model choices unlock after the key verifies.</p>
<div id=provs></div>
</div>
</details>

<details class=setgroup id=custGroup><summary>Custom endpoint<span class=chev>&rsaquo;</span></summary>
<div class=setbody>
<label>Base URL <button class=qh type=button aria-expanded=false aria-label="About custom endpoints">?</button></label>
<p class="hint tip">Point the assistant at any OpenAI-, Anthropic-, or Mistral-compatible server. An <b>http://</b> base uses plain HTTP for a LAN server - e.g. a local Ollama at <code>http://192.168.1.50:11434/v1</code> with the openai wire, model <code>qwen2.5</code>, and a blank key. An https:// or bare host stays TLS.</p>
<input id=custBase placeholder="https://proxy.example/v1">
<div class=row><input id=custKey type=password placeholder="API key"><button type=button onclick="uiConfirm('Remove the key of the custom endpoint?',{ok:'Remove Key',danger:true}).then(ok=>{if(ok)orchApply({clr_custKey:1})})">Clear</button></div>
<p class=hint id=custKeyInfo></p>
<div class=row>
<select id=custConv><option value=openai>openai wire</option><option value=anthropic>anthropic wire</option><option value=mistral>mistral wire</option></select>
<input id=custModel placeholder="Model ID">
</div>
</div>
</details>

<details class=setgroup id=routeGroup><summary>Routing<span class=chev>&rsaquo;</span></summary>
<div class=setbody>
<label>Primary provider <button class=qh type=button aria-expanded=false aria-label="About the primary provider">?</button></label>
<p class="hint tip">The provider that runs the assistant. A new key never changes it. If its key is removed or refused, the next provider with a key answers.</p>
<select id=orchHost>
<option value="">Automatic</option>
<option value=openai>OpenAI</option><option value=anthropic>Anthropic</option>
<option value=mistral>Mistral</option><option value=custom>Custom</option>
</select>
<label>Fallback order <button class=qh type=button aria-expanded=false aria-label="About the fallback order">?</button></label>
<p class="hint tip">Check a provider to enable it; use the arrows to set the order tried when the primary fails.</p>
<div id=provPrioList></div>
<label>Session fallback order <button class=qh type=button aria-expanded=false aria-label="About the session order">?</button></label>
<p class="hint tip">The provider order for the sessions the assistant spawns.</p>
<div id=subPrioList></div>
</div>
</details>

<div class=row style="margin-top:10px"><button id=orchsave type=button>Save Changes</button></div>
<p id=orchmsg class=hint></p>
<button id=aiKeys type=button class=quiet></button>
</div>
</div>

<div class=subpane id=subpane-skills style="display:none">
<div class=sec>
<h2>Skills <button class=qh type=button aria-expanded=false aria-label="About skills">?</button></h2>
<p class="hint tip">Saved playbooks the assistant reads before a matching task and can propose edits to.</p>
<p class=hint id=skStat>-</p>
<div id=skList class=hint>loading&hellip;</div>
<div class=row style="margin-top:10px"><label><input type=checkbox id=skAuto> The assistant may approve its own skill changes</label></div>
<label for=skId style="margin-top:10px">Skill <span class=hint>(search your skills, or type an ID and press Load)</span></label>
<div class=row><div class=skbox><input id=skId placeholder="Search skills" autocomplete=off role=combobox aria-autocomplete=list aria-expanded=false aria-controls=skDrop><div id=skDrop role=listbox aria-label=Skills hidden></div></div><button id=skLoad type=button>Load</button><button id=skNew type=button>New</button></div>
<textarea id=skMd rows=8 spellcheck=false placeholder="---&#10;title: My skill&#10;desc: WHEN to read this skill&#10;inject: spawn&#10;---&#10;Instructions the assistant follows when it reads this skill."></textarea>
<div id=skNextWrap style="display:none;margin-top:6px">
<label>Proposed edit <span class=hint>(the approved version above keeps running until you approve it)</span></label>
<textarea id=skNext rows=6 spellcheck=false readonly></textarea>
</div>
<div class=row><button id=skSave type=button>Save</button><button id=skDel type=button style="background:#333;color:#cde">Delete</button><button class=qh type=button aria-expanded=false aria-label="About skill storage">?</button><span class=hint id=skTo></span></div>
<p class="hint tip">Skills live at <span class=badge>/mem/skills/&lt;id&gt;/SKILL.md</span> (internal flash at <span class=badge>/data/skills</span> with no card). Front matter you write: <span class=badge>title</span>, <span class=badge>desc</span> (one line saying WHEN to read it), <span class=badge>version</span>, <span class=badge>inject: spawn|context|both</span>. The assistant's saves wait for your approval; your saves are live at once.</p>
<p class=hint id=skMsg></p>
</div>
<div class=sec>
<div id=skillspanel></div>
</div>
</div>

</div>

)=====";
