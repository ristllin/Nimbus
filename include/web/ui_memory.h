#pragma once
#include <Arduino.h>

// ui_memory - the Chat, Memory, and Usage panes (CUM-25 five-destination IA).
// Every element ID is unchanged from the old Orchestrator sub-panes so ui_js.h's
// wiring (memory dashboard, files browser, #usageTiles) works as-is. Active
// sessions live on Home (pane-dash #dashJobs); the old standalone Sessions pane
// was folded there. #pane-usage hosts the Usage subpane of the Assistant page
// (CUM-163): usage tiles, spend, rates, and budgets. The Downloads policy and
// Guest moderation that used to sit here moved to the Safety subpane (ui_loops.h).
// Copy follows the AGENTS.md copy style guide.

static const char UI_MEMORY[] PROGMEM = R"=====(<div class=pane id=pane-chat style="display:none">
<div class=eyebrow>Conversation</div>
<div class=ptitle>Chat</div>
<p class=plede>Message the assistant and see its replies.</p>
<div class=sec id=chatDrop>
<div id=chatBox>
<div id=chatLog style="min-height:120px;max-height:52vh;overflow-y:auto;display:flex;flex-direction:column;gap:10px"></div>
<div class=hint id=chatUpMsg></div>
<p class=hint id=chatMsg>Replies appear here.</p>
<div class=row style="margin-top:10px;align-items:flex-end">
<textarea id=chatInput rows=2 placeholder="Message Nimbus&hellip;" style="flex:1"></textarea>
<input id=chatFile type=file multiple style="display:none">
<button id=chatAttach type=button title="Attach a file" aria-label="Attach a file" style="background:var(--raise3);color:var(--ink2)">Attach</button>
<button id=chatSend type=button>Send</button>
</div>
</div>
<p class=hint id=chatTypes>Drop a file here or use Attach. The assistant sees photos and images (png, jpg, gif, webp) and reads text files (txt, md, csv, log, json). Any other file is kept in Files; a helper can read a PDF.</p>
<p class="hint tip" id=chatTrace style="display:none"></p>
</div>
</div>

<div class=pane id=pane-mem style="display:none">
<div class=eyebrow>On-device storage</div>
<div class=ptitle>Library</div>
<p class=plede>What the device knows and the files it has made, stored on its SD card, not in a cloud.</p>

<details class=setgroup><summary>Memory<span class=chev>&rsaquo;</span></summary>
<div class=setbody>
<label>Standing instructions <button class=qh type=button aria-expanded=false aria-label="About standing instructions">?</button></label>
<p class="hint tip">What the assistant keeps in mind in every conversation: how it should behave for you. Only you can change it. Up to 1500 characters.</p>
<textarea id=directive rows=8></textarea>
<div class=row><button id=savedir type=button>Save</button><button id=revertdir type=button>Revert to default</button></div>
<p class=hint id=dirmsg></p>
<label>Standing rules <button class=qh type=button aria-expanded=false aria-label="About standing rules">?</button></label>
<p class="hint tip">Short always/never rules the assistant follows in every reply. It adds one when you ask in chat; you can add, approve or remove any here. The assistant never removes one on its own.</p>
<div id=prefslist class=hint>loading&hellip;</div>
<div class=row style="margin-top:6px"><input id=prefsnew class=fill placeholder="A rule, e.g. Never use em dashes"><button id=prefsadd type=button>Add</button></div>
<p class=hint id=prefsmsg></p>
<label>Assistant memory</label>
<p class=hint id=memAt>To delete what the assistant remembers, open <a href="#" onclick="_openGroup('Long-term memory');return false">Long-term memory</a> below.</p>
<div id=memNotes style="display:none"><label>Working notes <button class=qh type=button aria-expanded=false aria-label="About the working notes">?</button></label>
<p class="hint tip">Working notes the assistant keeps per conversation. Shown here: the most recently active conversation&rsquo;s notes. Clear erases every conversation&rsquo;s notes.</p>
<pre id=memview class=memv>(empty)</pre>
<div class=row><button id=clearmem type=button>Clear</button></div></div>
<label>This conversation <button class=qh type=button aria-expanded=false aria-label="About a new conversation">?</button></label>
<p class="hint tip">The assistant starts fresh. The earlier conversation stays in the history, where the assistant can still look it up. Long-term memory and files are kept.</p>
<div class=row><button id=clearconv type=button>New Conversation</button></div>
</div>
</details>

<details class=setgroup id=foldGroup><summary>Conversation summary <span class="badge" id=foldBadge></span><span class=chev>&rsaquo;</span></summary>
<div class=setbody>
<p class=hint>The assistant keeps a running summary of each conversation, so it still knows what you talked about once older messages leave its view. It updates by itself; Summarize Now catches up right away.</p>
<label for=foldChat>Conversation</label>
<select id=foldChat></select>
<div id=foldInfo class=hint>loading&hellip;</div>
<div class=row><button id=foldRun type=button>Summarize Now</button></div>
<p class=hint id=foldMsg></p>
</div>
</details>

<details class=setgroup><summary>Long-term memory <span class="badge" id=memstat></span><span class=chev>&rsaquo;</span></summary>
<div class=setbody>
<div id=tierbanner style="display:none;margin:6px 0;padding:8px;border-radius:8px;background:#3a2a15;color:#f0c890;font-size:13px;line-height:1.35"></div>
<p class=hint id=embstate></p>
<b style="display:block">Recall <button class=qh type=button aria-expanded=false aria-label="About recall">?</button></b>
<p class="hint tip">Memories the assistant searches by meaning. The list shows the top matches; search to find specific ones.</p>
<div class=row>
<input id=memq placeholder="Search memories">
<button id=memsearch type=button>Search</button>
</div>
<p class=hint id=memvmsg></p>
<div id=memlist></div>
<div class=row style="margin-top:8px">
<button id=memprev type=button>&lsaquo; Prev</button>
<span class=hint id=mempage></span>
<button id=memnext type=button>Next &rsaquo;</button>
</div>
<div class=row>
<button id=memdedupe type=button>Deduplicate</button>
<button id=memflushnp type=button>Delete Temporary</button>
<button id=memflushall type=button style="color:#f0687a">Delete All</button>
</div>
<b style="display:block;margin-top:14px">Usage by conversation <button class=qh type=button aria-expanded=false aria-label="About usage by conversation">?</button></b>
<p class="hint tip">Each conversation keeps its own memories, kept apart from the others. This shows how many each has stored, and how many are pinned, against its limit.</p>
<div id=nsUsage class=hint>loading&hellip;</div>
<b style="display:block;margin-top:14px">Scratchpad <button class=qh type=button aria-expanded=false aria-label="About the scratchpad">?</button></b>
<p class="hint tip">The assistant's working notes for its current goals.</p>
<pre id=scratchview class=memv>(empty)</pre>
<b style="display:block;margin-top:14px">Recall tuning</b>
<label>Memories per turn <span class=hint>(1&ndash;100)</span></label>
<input id=cfg_rc type=number min=1 max=100>
<label>Relevance threshold <span class=hint>(0&ndash;1; 0 keeps all)</span></label>
<input id=cfg_rt type=number step=0.05 min=0 max=1>
<label>Storage limit <span class=hint>(0 = unlimited)</span> <button class=qh type=button aria-expanded=false aria-label="About the storage limit">?</button></label>
<p class="hint tip">At the limit, the least valuable memory is dropped - lowest importance, closest to expiry. Recall boosts what you use, so it survives.</p>
<input id=cfg_mv type=number min=0 max=20000>
<div class=row><button id=cfgsave type=button>Save</button></div>
<b style="display:block;margin-top:14px">Embedding model <span class="badge" id=emblock style="display:none">locked</span> <button class=qh type=button aria-expanded=false aria-label="About the embedding model">?</button></b>
<p class="hint tip">How memories become vectors for semantic search. Saving runs a real embedding call to verify the model works before the choice is stored.</p>
<label for=emb_provider>Provider</label>
<select id=emb_provider><option value=cumulo>Cumulo Nimbus</option><option value=openai>OpenAI</option><option value=mistral>Mistral</option></select>
<label for=emb_model>Model</label>
<select id=emb_model aria-describedby=emb_full></select><div class="hint mnote" id=emb_full></div>
<label for=emb_dims>Dimensions <span class=hint>(0 = provider default)</span></label>
<input id=emb_dims type=number min=0 placeholder="0" style="max-width:130px">
<div id=embwarn class=info style="display:none;border-color:#e0b870;background:rgba(224,184,112,.10)"></div>
<div class=row><button id=embsave type=button>Save</button></div>
<p class=hint id=embmsg></p>
</div>
</details>

<details class=setgroup><summary>Files<span class=chev>&rsaquo;</span></summary>
<div class=setbody>
<p class=hint id=filesStat>-</p>
<p class=hint id=filesQuota></p>
<div class=row><input id=filesProj placeholder="Filter by project"><button id=filesRefresh type=button>Refresh</button><button id=filesRmProj type=button style="color:#f0687a">Delete folder</button></div>
<div id=filesList class=hint>loading&hellip;</div>
<div id=filePrev style="display:none;margin-top:12px;border:1px solid var(--line);border-radius:10px;padding:12px"></div>
<label style="margin-top:10px">Upload a file</label>
<div class=row><input id=upProj class=wide placeholder="Project (default: uploads)" style="max-width:210px"><input id=upFile class=wide type=file></div>
<div class=row><button id=upBtn type=button>Upload</button><button class=qh type=button aria-expanded=false aria-label="About files">?</button></div>
<p class="hint tip">Files persist across restarts and are never deleted automatically. The assistant saves reports here with <span class=badge>artifact.save</span>; you can download, delete, or add your own.</p>
<div class=hint id=upMsg></div>
</div>
</details>
</div>

<div class=pane id=pane-usage style="display:none">
<div class=subpane id=subpane-usage style="display:none">
<p class=plede>What the assistant used, and what it costs.</p>
<p id=spTop></p>
<p class=hint id=spCredit hidden>Cumulo counts in credits: 1 credit is 0.01 USD.</p>
<div class=sec>
<div id=usageTiles class=tiles></div>
<div id=usageSummary class=tiles></div>
<div id=usageByModel></div>
<p class=hint>Token counts are actual billed usage. Dollar figures are estimates from the prices below - a close guide, not an invoice.</p>
)====="
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-SML2: what the All time cost covers for usage from before the all-time cache totals (model_ledger.h totCr).
R"=====(<p class=hint>All time counts cached tokens at their own price from version 6.2.0 on. The cost of earlier usage is approximate.</p>
)====="
#endif
R"=====(</div>

)====="
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-SPD1: this month against the warnings and caps (ui_js.h renderSpend).
R"=====(<div class=sec id=spendSec hidden><h2>This month</h2><p id=spH></p>
<canvas id=spC role=img width=880 height=230 style="width:100%;margin-top:10px"></canvas><p id=spS style="position:absolute;left:-9999px"></p><p class=hint id=spM></p></div>
)====="
#endif
R"=====(<div class=sec>
<h2>Spend over time</h2>
<div class=row style="justify-content:space-between">
<div class=row>
<button type=button class=rangeBtn data-days=7>7d</button>
<button type=button class=rangeBtn data-days=30>30d</button>
<button type=button class=rangeBtn data-days=60>60d</button>
</div>
<div class=row>
<button type=button id=groupModel>By model</button>
<button type=button id=groupProv>By provider</button>
</div>
<div class=row>
<button type=button id=unitTok>tokens</button>
<button type=button id=unitUsd>$ est</button>
</div>
</div>
<canvas id=usageChart width=880 height=260 style="width:100%;height:auto;margin-top:10px"></canvas>
<div id=usageLegend class=row style="flex-wrap:wrap;margin-top:8px"></div>
<p class=hint id=usageChartMsg></p>
</div>

<div class=sec id=budgetsSec>
<h2>Budgets <button class=qh type=button aria-expanded=false aria-label="About budgets">?</button></h2>
<p class="hint tip">Caps each provider's spend for the month - by tokens, by dollars, or both; 0 means unlimited. The dollar cap counts every model at its price under Prices, estimates included. At a token cap, that provider's turns and searches are refused until the reset day; at a dollar cap, every paid call to it pauses until the reset day or until you raise the cap. The assistant fails over to another in-budget provider when it can.</p>
<div class=provrow id=ceilSec style="border-top:0;margin-top:6px;padding-top:0">
<label for=ceil_usd>Monthly spend ceiling</label>
<div id=ceilMeter></div>
<label class=pr><input type=checkbox id=ceil_on checked> Pause paid AI calls at an overall monthly ceiling</label>
<div class=row>
<input id=ceil_usd type=number min=1 max=100000 step=0.01 placeholder="$ per month" aria-label="Monthly spend ceiling in dollars" style="flex:1 1 120px;max-width:200px">
<button id=ceilsave type=button>Save</button>
</div>
<p class=hint id=ceilmsg>All providers together, this calendar month. At the ceiling, paid AI calls pause until you raise it or the month ends.</p>
<div id=ceilProv></div>
<div id=budLog></div>
<div id=dailyRow>
<label for=daily_usd>Daily spend warning</label>
<div class=row>
<input id=daily_usd type=number min=0 max=100000 step=0.01 placeholder="$ per day" aria-label="Daily spend warning in dollars" style="flex:1 1 120px;max-width:200px">
<button id=dailysave type=button>Save</button>
</div>
<p class=hint id=dailymsg>One message a day once today's spend across all providers passes it. Leave it empty for the built-in warning per provider.</p>
</div>
)====="
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
R"=====(<div class=figrow hidden><label for=f_mw>Monthly spend warning</label><div class=row><input id=f_mw data-k=monthWarn data-c=monthWarnCents type=number min=0 step=0.01 style="max-width:200px"><button type=button>Save</button></div>
<p class=hint>One message a month once this month's spend passes it. Empty or 0: the built-in warning at 80% of the ceiling.</p></div>
<div class=figrow hidden><label for=f_dc>Daily spend cap</label><div class=row><input id=f_dc data-k=dailyCap data-c=dayCapCents type=number min=0 step=0.01 style="max-width:200px"><button type=button>Save</button></div>
<p class=hint>Paid AI calls pause until midnight once today's spend reaches it. Empty or 0: no cap.</p></div>
)====="
#endif
R"=====(</div>
<div id=budgetRows></div>
<div class=provrow style="border-top:0;margin-top:6px;padding-top:0">
<label>Set a budget</label>
<div class="row two" style="align-items:flex-end">
<select id=bud_prov class=wide aria-label="Provider" style="flex:1 1 120px"></select>
<label class=bf>Tokens per month<input id=bud_tok type=number min=0 placeholder="No limit"></label>
<label class=bf>$ per month<input id=bud_usd type=number min=0 step=0.01 placeholder="No limit"></label>
<label class=bf>Calls per month<input id=bud_call type=number min=0 placeholder="No limit"></label>
<label class=bf>Resets on day<input id=bud_reset type=number min=1 max=28 value=1 title="Day of month the budget resets"></label>
<button id=budsave type=button style="margin-bottom:4px">Save</button>
</div>
<p class=hint id=budmsg></p>
</div>
</div>

<div class=sec id=pricesSec>
<h2>Prices <button class=qh type=button aria-expanded=false aria-label="About prices">?</button></h2>
<p class="hint tip">Dollars per million input and output tokens, per model - used for the estimates and the dollar caps above. ~ marks a built-in estimate; enter your own to match your bill. The last row is the provider's default: it replaces ~ estimates and prices unpriced models.</p>
<div class=row>
<select id=price_prov aria-label="Provider" style="flex:1 1 160px;max-width:280px"></select>
</div>
<div id=priceRows class=ptab></div>
<p class=hint id=ratemsg></p>
</div>
</div>
</div>

)=====";
