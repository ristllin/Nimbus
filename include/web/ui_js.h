#pragma once
#include <Arduino.h>

// ui_js - one fragment of the Nimbus config page (the page script: auth/token, tabs, state/orch polling, all control wiring).
// Split MECHANICALLY from the original single-blob web_pages.h (P4 commit 1):
// the fragments concatenate BYTE-IDENTICALLY to the original CONFIG_HTML -
// tools/webui_concat_check.py asserts it. web_pages.h lists the order, and
// tools/gen_web_page.py packs it into the bytes the device serves (page_gz.h).
//
// Comments stay OUT of the served script (CUM-997): UI_JS is a run of adjacent raw-string
// literals that the compiler joins, and every comment sits between two of them as a C++
// comment, so app.js does not carry ~90 KB of prose through the cloud relay's
// kLoopbackMaxRespBody buffer. To comment new code, close the literal on its own line,
// write // lines, and reopen the next literal on its own line, as everywhere below (the
// reopened literal starts with that newline, so the code lines stay byte-identical).

static const char UI_JS[] PROGMEM = R"=====(<script>
document.documentElement.classList.remove('authlock');document.getElementById('boot').remove();
)====="
// The line above: the shell hides the app and says "Loading..." until this script runs (lane E2-PAGE1), first here, so a
// mistake further down cannot leave it hidden.
//
// An error never vanishes (lane E2-PAGE1). From 6.0.0 to 6.4.1 applyState read a variable a cleanup had removed; the
// loader's empty catch hid it, and every control wired after that line did nothing. So:
//  - _tell shows an error in the browser's console, once.
//  - _quiet is what a catch calls first: it tells a mistake in this script (a missing name, null.x), and leaves the
//    failures a page lives with (no network, a refusal, a body that is no JSON, no storage) to the catch. The fetch
//    wrapper marks its own network failures (.net), because the browser reports those as a TypeError too.
//  - _try runs one step of a longer drawing: a step that fails is told, and the next one still runs.
//  - Every .catch() of the page goes through _quiet, so an empty one hides a lost connection and never a mistake.
// tools/release_gate/check_page_script.py fails a catch clause that ignores its error, and a name declared nowhere.
R"=====(
const _told=new WeakSet();
function _tell(e){if(!(e instanceof Error))e=new Error(e);if(!_told.has(e)){_told.add(e);console.error('Page error:',e);}}
function _quiet(e){if((e instanceof ReferenceError||e instanceof TypeError||e instanceof RangeError)&&!e.net)_tell(e);}
function _try(f){try{return f();}catch(e){_tell(e);}}
const _net=e=>{if(e instanceof Error)e.net=1;throw e;};
const _catch=Promise.prototype.catch;
Promise.prototype.catch=function(f){return _catch.call(this,e=>{_quiet(e);if(f)return f(e);throw e;});};
const $=id=>document.getElementById(id);
)====="
// A refresh never shows a value the device does not have, and never wipes an edit
// waiting for its Save (owner, 15 Dec 2026: a guest-moderation tick vanished within 5 s;
// review of f0d78cabb). One mechanism:
//  - SAVES lists every control a poller writes that has a Save button: its Save, the
//    line that reports it, its fields. A person's edit of one marks it (data-dirty) and
//    clears that Save's line; a refresh leaves it alone. A Save snapshots what it posts
//    (_snap) and, once it succeeds, clears the mark of each posted field that still holds
//    what was posted, so the next refresh shows what the device stored; a failed Save
//    keeps them and its line says so.
//  - Every other control applies on change and is never marked: while its write is in
//    flight no refresh lands, and once it answers the next refresh shows the device.
//  - Ordering: a settings POST (with or without the cloud's /d/<id> base) bumps _wg; a
//    refresh that started before a write, or answers while one is in flight, is dropped
//    (_fresh). A counted write is aborted after 25 s, so refreshes always resume.
// _put leaves a focused text field alone too (typing in progress; not a slider).
R"=====(
const SAVES={fetchpolsave:'fetchpolmsg fetchpol',modSave:'modmsg modInbound modOutbound modInjection',
  toolusesave:'toolusemsg loopRounds loopDeadline compactKB tlsSlots tlsVerify capProbe capProbeH',
  orchsave:'orchmsg custBase custConv custModel',savedir:'dirmsg directive',tchCalSave:'- tchCal',
  protSave:'- sleepMv wakeMv sleepOvr brightOvr battCapMah battRtop battRbot battChem battCells battCurve',
  embsave:'embmsg emb_provider emb_model emb_dims',budsave:'budmsg bud_tok bud_usd bud_call bud_reset'},_SOF={};
for(const k in SAVES)SAVES[k].split(' ').slice(1).forEach(i=>_SOF[i]=k);
function _e2Row(r){return '<label for='+r[0]+'>'+r[1]+' <span class=hint>'+(r[5]?r[6]:'('+r[2]+'&ndash;'+r[3]+')')+'</span></label>'+(r[5]?'<select id='+r[0]+' data-e2=1>'+_opt(r[2],r[5][0])+_opt(r[3],r[5][1])+'</select><div class="hint mnote"></div>':
  '<input id='+r[0]+' data-e2=1 type=number min='+r[2]+' max='+r[3]+'>');}
function _opt(v,t){const s=t.replace(/ \(.*\)$/,'');return '<option value="'+v+'"'+(s===t?'':' data-s="'+s+'" data-full="'+t+'"')+'>'+t+'</option>';}
function _saveOf(e){return e.dataset&&e.dataset.e2?'toolusesave':_SOF[e.id];}
function _mark(e){const t=e.target,k=_saveOf(t);if(!k)return;t.dataset.dirty=1;const m=$(SAVES[k].split(' ')[0]);if(m)m.textContent='';}
document.addEventListener('input',_mark,true);document.addEventListener('change',_mark,true);
function _val(e){return _isChk(e)?e.checked:e.value;}
function _snap(k,keys){const s=[];SAVES[k].split(' ').slice(1).forEach(i=>{const e=$(i);if(e&&(!keys||keys.includes(i)))s.push([e,_val(e)]);});
  if(k==='toolusesave')document.querySelectorAll('[data-e2]').forEach(e=>s.push([e,_val(e)]));
  return ()=>s.forEach(([e,v])=>{if(_val(e)===v)delete e.dataset.dirty;});}
const _NS=()=>_lastFail==='timeout'||_lastFail===400&&_refuseErr?saveFailText(_lastFail):"Couldn't save. Your changes are kept; try again.";
function _isChk(e){return e.type==='checkbox'||e.type==='radio';}
function _kept(e,v){if(!e)return true;if(String(_isChk(e)?e.checked:e.value)===String(_isChk(e)?!!v:v)){delete e.dataset.dirty;return false;}
  return !!e.dataset.dirty||(e===document.activeElement&&!_isChk(e)&&e.tagName!=='SELECT'&&e.type!=='range');}
function _put(e,v){if(v!=null&&v===v&&!_kept(e,v))e[_isChk(e)?'checked':'value']=_isChk(e)?!!v:v;if(e&&e.tagName==='SELECT')_full(e);}
var _wg=0,_wn=0;
{const f=window.fetch.bind(window);window.fetch=(u,o)=>{if(!(o&&o.method==='POST'&&/^(\/d\/[^/]+)?\/api\/(config|orch|telegram|connectors\/share|mem\/embedcfg)([/?]|$)/.test(u)))return f(u,o);
  const c=new AbortController(),t=setTimeout(()=>c.abort(),/embedcfg/.test(u)?120000:25000);_wg++;_wn++;const d=()=>{clearTimeout(t);_wn--;_wg++;};
  return f(u,Object.assign({signal:c.signal},o)).then(r=>{d();return r;},e=>{d();throw c.signal.aborted?'timeout':e;});};}
function _fresh(g){return !_wn&&g===_wg;}
)====="
// Hosted (Virtual Nimbus) honest-UI flag (CUM-279): nimbusd's bootstrap sets
// window.NIMBUS_HOSTED before this runs; hides device-only chrome that is faked or
// dead on a hosted instance (no ring, screen, mic, AP, or ESP OTA).
R"=====(
let HOSTED=false;try{HOSTED=(window.NIMBUS_HOSTED===true);}catch(e){_quiet(e);}
)====="
// Lane E2-PAGE1: the width under which the page is a phone's (ui_shell.h has the same). A closed list
// cannot wrap, so a long choice would be cut in it: there the chosen one shows its name alone (data-s), and _full puts
// what else it says (size, price, a note) on a line under the list. The open list says everything, on both.
R"=====(
const PHONE=matchMedia('(max-width:860px),(pointer:coarse) and (max-width:1080px)');
function _full(s){
  [...s?s.options:[]].forEach(o=>{if(!o.dataset.s)return;if(!o._l)o._l=o.text;const t=PHONE.matches&&o.selected?o.dataset.s:o._l;if(o.text!==t)o.text=t;});
  const n=s&&s.nextElementSibling,o=s&&s.selectedOptions[0];if(n&&n.classList.contains('mnote')){const t=(o&&o.dataset.full)||'',h=o?o.text+' · ':'';n.textContent=h.length<32&&t.startsWith(h)?t.slice(h.length):t;}
}
document.addEventListener('change',e=>{if(e.target.tagName==='SELECT')_full(e.target);},true);
)====="
// --- Per-device auth (owner R2: identify ONCE per browser, then forever) ---
// The token persists in localStorage, never per-tab sessionStorage (a QR link opened in
// a phone's ephemeral webview lost it). Every request carries it; with no token the page
// renders only the identify gate. Storage access can throw (Safari private browsing,
// blocked site data): every touch is guarded, with an in-memory token as the fallback.
R"=====(
let _memTok='';
function nimbusTok(){try{return localStorage.getItem('nimbusTok')||_memTok;}catch(e){_quiet(e);return _memTok;}}
)====="
// Store the token. Returns true only when it is DURABLY stored (survives a reload).
R"=====(
function setTok(t){_memTok=t;try{localStorage.setItem('nimbusTok',t);return localStorage.getItem('nimbusTok')===t;}catch(e){_quiet(e);return false;}}
)====="
// True when this load accepted a deprecated ?t= sign-in link, so a one-time
// migration hint can be shown once the page is up (CUM-45).
R"=====(
let _signinMigrated=false;
(function(){
  try{const legacy=sessionStorage.getItem('nimbusTok');   // migrate pre-R2 tabs
      if(legacy&&!nimbusTok())setTok(legacy);}catch(e){_quiet(e);}
  const u=new URLSearchParams(location.search).get('t');
)====="
  // Legacy ?t= sign-in link (deprecated, CUM-45). A durable token must never stay in a
  // URL (browser history syncs across machines). Accept it ONCE for old QR codes and
  // bookmarks: store it for the X-Nimbus-Token header, strip it from the address bar
  // (keeping non-secret state such as ?onboard=provider) and flag the migration hint.
  // New sign-ins use the one-time ?c= exchange below.
R"=====(
  if(u&&setTok(u)){
    _signinMigrated=true;
    const q=new URLSearchParams(location.search);q.delete('t');
    history.replaceState(null,'',location.pathname+(q.toString()?'?'+q.toString():''));
  }
)====="
  // Base path of the served app. On the LAN this is "" (page at "/"); through the
  // cloud tunnel the page is served under "/d/<deviceId>/", so absolute API paths
  // ("/api/state") must be prefixed to stay inside the tunnel subtree. Computed once
  // from the current location: the directory of the current path, minus a trailing
  // slash. "/" -> "", "/d/<id>/" -> "/d/<id>".
R"=====(
  const _base=location.pathname.replace(/\/[^/]*$/,'');
  const _f=window.fetch;
)====="
  // E2-OWN1 (B4, review web-1): the page reads the device one answer at a time. Every GET of /api/ waits its turn and
  // holds it until its whole body has arrived or the read failed; a read still running after 18 s is aborted before
  // the next one starts, so two large bodies are never in flight together. A read of an address already waiting or
  // running gets that same answer (each caller its own copy), so the queue never holds more than one read per
  // address however slow the link (the timers keep asking). Bench 15 Dec: two copies of the page at once made the
  // device refuse its network buffers and send a body with a window twice. Writes (any method but GET) go at once
  // and never wait behind a read (lane E2-UI1's 25 s write cut-off and its write counter sit under this wrapper and
  // see every write at once); so do the chat's own reads, its replies and its history (ordered with its sends), the
  // skill editor's load and its New check (/api/skills/get: a person's own action), and any read that carries its own
  // abort signal (the skill editor's save and delete are writes, and carry one).
  // E2-SIZE1: a read may say when it is no longer wanted (opt.live, a function): the search box's reads for words that
  // changed since. One still waiting when its turn comes is then dropped, never sent; a later reader of the same
  // address takes the wait over with its own answer to that question, or with none.
R"=====(
  const _gq=[],_gwait=new Map();let _gbusy=false;
  window._readQueueLength=k=>k?_gq.filter(j=>j.key===k).length:_gq.length;   // for the page's own specs (k: one address)
)====="
// the upload's XHR and the Health panel's audio tests end merging too
R"=====(
  window._readsStale=()=>_gwait.clear();
  function _gnext(){
    if(_gbusy||!_gq.length)return;
    const j=_gq.shift();
    if(j.live&&!j.live()){if(_gwait.get(j.key)===j.p)_gwait.delete(j.key);j.no('dropped');return _gnext();}
    _gbusy=true;
    const ac=typeof AbortController==='function'?new AbortController():null;
    const t=setTimeout(()=>{if(ac)ac.abort();},18000);
    const end=()=>{clearTimeout(t);if(_gwait.get(j.key)===j.p)_gwait.delete(j.key);_gbusy=false;_gnext();};
    j.run(ac?ac.signal:undefined).then(r=>r.blob().then(b=>new Response(b,{status:r.status,statusText:r.statusText,headers:r.headers}),_net))
      .then(r=>{end();j.ok(r);},e=>{end();j.no(e);});
  }
  window.fetch=function(url,opt){
    opt=opt||{};
    opt.headers=Object.assign({},opt.headers||{},{'X-Nimbus-Token':nimbusTok()});
)====="
    // Rewrite same-origin absolute paths under the app base (no-op on LAN). Leave
    // protocol-relative ("//host") and full URLs untouched.
R"=====(
    const chat=typeof url==='string'&&['/api/chat','/api/mem/episodic','/api/skills/get'].some(a=>url.indexOf(a)===0);
    const api=typeof url==='string'&&url.indexOf('/api/')===0&&!chat&&!(opt.method&&opt.method!=='GET')&&!opt.signal;
)====="
// Taken from the address as the page wrote it, before the base rewrite below (through the tunnel it gains /d/<id>).
R"=====(
    const measure=typeof url==='string'&&url.indexOf('/api/audio/')===0;
    if(_base&&typeof url==='string'&&url.charAt(0)==='/'&&url.charAt(1)!=='/')url=_base+url;
    const go=sig=>_f(url,sig?Object.assign({},opt,{signal:sig}):opt).then(r=>{if(r.status===401)showAuth();return r;},_net);
)====="
// A write makes every read after it a new request (second read 2): an answer issued before the write is never
// handed to a loader called after it (lane E2-UI1's refresh ordering stays whole). The map is cleared when the
// write starts and again when it settles, so a read sent while the write ran is not joined by a loader after it.
// The audio diagnostics (/api/audio/: the mic meter's capture every 250 ms, the tone, the loopback) do not clear
// it here: clearing on the meter's every post would stop all merging while it runs. They do record the mic and
// speaker verdicts that /api/health reports, so the Health panel's Mic Test, Speaker Tone and Loopback Test call
// _readsStale() themselves before they reload health; the meter shows its own answer and reloads nothing.
R"=====(
    const write=!!(opt.method&&opt.method!=='GET');
    const stale=write&&!measure;
    if(stale)_gwait.clear();
    if(!api)return stale?go().then(r=>{_gwait.clear();return r;},e=>{_gwait.clear();throw e;}):go();
    let p=_gwait.get(url);
    if(p)p.j.live=p.j.live&&opt.live;
    else{const j={key:url,run:go,live:opt.live};p=new Promise((ok,no)=>{j.ok=ok;j.no=no;});j.p=p;p.j=j;_gwait.set(url,p);_gq.push(j);_gnext();}
    return p.then(r=>r.clone());
  };
})();
)====="
// An unauthenticated tab must STOP polling. Every token-gated GET (state/orch/
// health/telegram/mem) 401s without a valid token, and the device treats a burst
// of 401s as "someone wants to configure" and parks the panel on the Config QR -
// which permanently blocked the idle screensaver from arming (owner: "a full
// night, no logo"). canPoll() gates every background poll; a successful identify
// reloads the page so polling resumes clean. Set on no-token or the first 401.
R"=====(
let _authPaused=false;
function canPoll(){return !!nimbusTok() && !_authPaused;}
)====="
// Full-screen identify gate: shown before ANY data when no token is stored, or on
// a 401 (wrong/rotated token). One successful identification is permanent for
// this browser. Mirrors the guidance printed on the device's Connectivity screen.
R"=====(
function showAuth(){
)====="
// stop the background pollers from re-flooding the device with 401s
R"=====(
  _authPaused=true;
  if($('authgate'))return;
)====="
  // CUM-454: nothing of the app may show through the gate. On a phone the overlay alone
  // was not enough: the page under it still scrolled, and iOS overscroll or the
  // collapsing URL bar exposed the shell at the bottom edge. authlock (ui_shell.h)
  // stops the page scrolling and hides the sidebar/bottom bar and every pane; the gate
  // is sized to the dynamic viewport and scrolls within itself. Removed on sign-in.
R"=====(
  document.documentElement.classList.add('authlock');
  const b=document.createElement('div');b.id='authgate';
  b.style.cssText='position:fixed;inset:0;height:100vh;height:100dvh;overflow-y:auto;overscroll-behavior:none;background:#14181c;color:#dde;z-index:9999;display:flex;text-align:center;padding:24px';
)====="
  // Scan-first, with an explicit text fallback (CUM-208): a QR-only flow strands
  // anyone who can't scan (no second device, camera trouble, or they ARE the phone).
  // "Enter the code instead" reveals the code field + how to read the code as text on
  // the device, so the manual path is discoverable rather than buried.
R"=====(
  b.innerHTML='<div style="max-width:420px;margin:auto">'+
    '<img src=/logo.svg alt="" style="width:96px;height:96px;display:block;margin:0 auto 14px;background:#fff;border-radius:50%;padding:6px">'+
    '<h2 style="margin:0 0 8px">Sign in to Nimbus</h2>'+
    '<p style="color:#9ab">Scan the Sign-in QR on the device screen to sign in with no typing.</p>'+
)====="
    // Can't scan (this same phone, no camera, an ephemeral webview)? The code path is
    // a first-class control right here, not a menu safari (CUM-384): a real button
    // reveals the field, and the reveal says exactly where to read the code on the
    // device - the Show code affordance on its own Sign-in QR screen.
R"=====(
    '<button id=authshow type=button style="background:none;border:1px solid #2ea394;color:#7fd1c8;cursor:pointer;font-size:14px;padding:8px 16px;border-radius:9px;margin-top:4px">Enter the code instead</button>'+
    '<div id=authcode style="display:none;margin-top:12px">'+
    '<p style="color:#9ab;font-size:13px">Type the device sign-in code from the device screen. When the device shows its Setup screen, the code is on it; otherwise open the Sign-in QR (Settings &gt; Connectivity) and tap Show code. It lasts about 10 minutes.</p>'+
)====="
    // Codes are lowercase hex (CUM-453): no autocapitalize or autocorrect, or a phone
    // keyboard capitalizes the first letter of a case-sensitive code.
R"=====(
    '<input id=authtok placeholder="device sign-in code" aria-label="Device sign-in code" autocapitalize=off autocorrect=off spellcheck=false autocomplete=off style="width:240px;padding:8px;font-size:16px"> '+
    '<button id=authuse style="padding:8px 16px;font-size:15px">Continue</button>'+
    '<p id=autherr role=alert style="color:#e88;font-size:13px;margin-top:8px"></p></div>'+
    '<p style="color:#9ab;font-size:12px;margin-top:14px">New device? Open 192.168.4.1 on its setup hotspot. First-time setup signs you in automatically.</p></div>';
  document.body.appendChild(b);
  $('authshow').onclick=()=>{$('authcode').style.display='block';$('authshow').style.display='none';$('authtok').focus();};
)====="
  // Hand-entry fallback (CUM-208, CUM-295): the typed value is a SINGLE-USE,
  // short-lived sign-in code, exchanged for the durable token exactly like the ?c=
  // link - never stored as the token itself (a single-use code is not the token).
  // Normalized to the minted form (lowercase hex) so a stray capital or space still redeems.
  // Enter (the phone keyboard's Go key) submits, like every other single-field form here.
R"=====(
  $('authtok').onkeydown=e=>{if(e.key==='Enter'){e.preventDefault();$('authuse').click();}};
  $('authuse').onclick=()=>{const c=$('authtok').value.trim().toLowerCase();if(!c)return;
    const btn=$('authuse');btn.disabled=true;
    signinExchange(c,()=>{btn.disabled=false;
      $('autherr').textContent='That code is invalid or has expired. Type the code the device screen shows now.';});};
}
)====="
// One-time sign-in code exchange (CUM-45): a short-lived, single-use code is
// exchanged for the durable token, stored client-side, and the page reloads clean.
// Nothing durable ever appears in a URL, so a synced-history copy of a ?c= link is
// inert once used. Shared by the ?c= link handler and the hand-entry fallback.
// onFail runs on a bad/expired code (the gate then handles sign-in).
R"=====(
function signinExchange(code,onFail){
  const fd=new FormData();fd.append('code',code);
  fetch('/api/signin/exchange',{method:'POST',body:fd}).then(r=>r.ok?r.json():Promise.reject(r.status))
    .then(o=>{if(!o||!o.token){if(onFail)onFail();return;}
      if(setTok(o.token)){location.reload();return;}
)====="
      // Storage blocked (private browsing): the token lives in memory only, so a
      // reload would drop it and the single-use code is already spent. Instead
      // dismiss any sign-in gate and resume with the in-memory token.
R"=====(
      _authPaused=false;const g=$('authgate');if(g)g.remove();
      document.documentElement.classList.remove('authlock');   // CUM-454: app back
      if(typeof loadState==='function')loadState();})
    .catch(()=>{if(onFail)onFail();});
}
(function(){
  const c=new URLSearchParams(location.search).get('c'); if(!c)return;
  const q=new URLSearchParams(location.search);q.delete('c');
)====="
  // Strip the code from the address bar immediately (single-use, keep it out of history).
R"=====(
  history.replaceState(null,'',location.pathname+(q.toString()?'?'+q.toString():''));
  signinExchange(c);   // bad/expired -> the gate handles sign-in
})();
)====="
// One-time migration hint for a deprecated ?t= sign-in link (CUM-45): the person
// is already signed in on this browser; nudge them to the Sign-in QR next time.
R"=====(
function renderMigrationHint(){
  if($('migHint'))return;
  const b=document.createElement('div');b.id='migHint';b.className='warnbox';
)====="
  // Own OPAQUE background + lift (CUM-233): the shared .warnbox tint is translucent,
  // fine for in-flow banners but as a fixed overlay it let the page text bleed through
  // into an unreadable overlap. A solid raised card sits cleanly over the content.
R"=====(
  b.style.cssText='position:fixed;left:50%;top:12px;transform:translateX(-50%);width:calc(100vw - 24px);max-width:520px;box-sizing:border-box;z-index:200;display:flex;gap:12px;align-items:flex-start;background:var(--raise2);box-shadow:0 6px 24px rgba(0,0,0,.45)';
  const s=document.createElement('span');
  s.textContent='You are signed in on this browser. That sign-in link is being retired for security; next time scan the Sign-in QR on the device.';
  const x=document.createElement('button');x.textContent='Got it';
  x.style.cssText='background:var(--raise3);color:var(--ink2);white-space:nowrap;flex:none';
  x.onclick=()=>b.remove();
  b.appendChild(s);b.appendChild(x);document.body.appendChild(b);
}
function showMigrationHint(){
  if(!_signinMigrated||$('migHint')||location.hostname==='192.168.4.1')return;   // there the device made the link itself
)====="
  // Suppress during first-run onboarding (CUM-233): a stale pre-reset browser token
  // can set _signinMigrated on a factory-reset device, where this notice is the wrong
  // audience and collides with the setup wizard. Only show it on a configured device.
R"=====(
  fetch('/api/state').then(r=>r.json()).then(st=>{if(!st.needsOnboarding)renderMigrationHint();}).catch(()=>renderMigrationHint());
}
document.addEventListener('DOMContentLoaded',showMigrationHint);
)====="
// No stored token -> gate immediately, before any load/poll renders data.
R"=====(
if(!nimbusTok())document.addEventListener('DOMContentLoaded',showAuth);
)====="
// Navigation (CUM-25): five destinations, each backed by one or more existing
// pane divs shown together. This preserves every inner element id (the JS builds
// against ids, not pane structure) while presenting the approved IA:
//   Home (status tiles + active sessions + quick actions + alerts),
//   Chat, Memory (files + long-term memory + scratchpad),
//   Assistant (providers/models, tools + sandbox, connectors + MCP, skills,
//              routines + wake-ups, usage + budgets, safety),
//   Device (display, sound, battery, network, updates, cloud, advanced, danger).
R"=====(
const DEST={home:['dash'],chat:['chat'],memory:['mem'],assistant:['harness','usage','gov'],device:['set'],settings:['settings']};
)====="
// Per-pane lazy loaders, run when a destination containing that pane opens. Each is a
// step of its own (_try): one that throws stops neither the next nor the switch (CUM-279).
// Safety's fetchpol and moderation load with pane-usage's loadOrch and loadFetchQ (same
// DEST.assistant group); its Activity list and allowlist with loadSafety.
R"=====(
function loadPane(p){
  const L={dash:[loadOrch,loadHealth],gov:[loadLoops,loadWakeups,loadSafety],mem:[loadMemDash,loadFiles],
    harness:[loadOrch,()=>{if($('subpane-llm').offsetParent!==null)loadModels();if($('subpane-tools').offsetParent!==null)loadAbilities();},loadConnectors,loadTools,loadSkills],
    usage:[loadOrch,loadFetchQ,loadUsageHistory],chat:[loadChatHistory],set:[loadThemes,loadConnect,loadWifi],settings:[loadAbilities,()=>{if(window._apps===undefined)loadConnectors();if(!_lpIds.length)loadLoops();if(!SKALL.length)loadSkills();},setRows]}[p]||[];
  L.forEach(f=>_try(()=>f()));
}
)====="
// Switch to a destination: show its pane group, hide the rest, mark the tab, run
// the group's loaders. Guarded so a tab click always completes (never strands on
// Home) even if a loader or a stray field would throw. Exposed for quick actions.
R"=====(
)====="
// the screen that shows; _nav: a screen comes back (or the page starts), which is no step of its own
R"=====(
let _dest,_nav=1;
function goDest(dest){
  const panes=DEST[dest]; if(!panes)return;
  topicOff();_dest=dest;_step(dest);
  const h=new Date().getHours();$('homeHi').textContent=PHONE.matches?'Good '+(h<5||h>17?'evening':h<12?'morning':'afternoon'):'Home';
  document.querySelectorAll('.pane').forEach(p=>p.style.display='none');
  document.querySelectorAll('.tab').forEach(t=>{const on=t.dataset.p===dest||t.dataset.p==='settings'&&(dest==='assistant'||dest==='device');t.classList.toggle('on',on);on?t.setAttribute('aria-current','page'):t.removeAttribute('aria-current');});
  panes.forEach(id=>{const el=$('pane-'+id); if(el)el.style.display='';loadPane(id);});
  _try(()=>window.scrollTo(0,0));
}
document.querySelectorAll('.tab').forEach(b=>b.onclick=()=>goDest(b.dataset.p));
)====="
// Quick actions (Home) and any in-page link that jumps to a destination.
R"=====(
document.querySelectorAll('[data-go]').forEach(b=>b.onclick=()=>{const d=b.dataset;
  if(d.sub)return _goSub(d.sub);
  if(PHONE.matches&&d.go==='device'&&d.fold){_openGroup(d.fold);if(d.press)$(d.press).click();return;}
  goDest(d.go);if(d.fold)_openGroup(d.fold);if(d.press)$(d.press).click();});
goDest('home');   // default destination
)====="
// Honest hosted chrome (CUM-279): hide the ESP OTA "Software update" card (a VN
// updates by image roll, not firmware OTA) and the Home action that jumps to it.
R"=====(
function applyHostedChrome(){
  if(!HOSTED)return;
  try{
)====="
    // Software update: a VN updates by image roll, not ESP OTA. Keep the titled
    // "Software update" group in its normal place (no floating orphan between Sound
    // and Connectivity, CUM-218) and replace its body with the honest platform line.
R"=====(
    const f=$('fwsec'), body=f&&f.querySelector('.setbody');
    if(body){body.innerHTML='';
      const v=document.createElement('p'); v.style.margin='6px 0';
      v.innerHTML='Software version <span id=hostedFwVer></span>';
      body.appendChild(v);
      const n=document.createElement('p'); n.className='hint'; n.style.margin='6px 0';
      n.textContent='Updates are managed by the platform: Cumulo updates this instance for you.';
      body.appendChild(n);}
    document.querySelectorAll('[data-go=device]').forEach(b=>{
      if((b.textContent||'').indexOf('Check for updates')===0)b.style.display='none';});
)====="
    // A hosted instance has no restart, power, screen, ring, sound or card to erase, and
    // only one mode: those controls go, never a button that answers an error.
R"=====(
    ['homeRestart','homePowerOff','modehdr'].forEach(id=>{const el=$(id); if(el)el.style.display='none';});
    document.querySelectorAll('.mobmode').forEach(el=>{el.style.display='none';});
    document.querySelectorAll('details.setgroup').forEach(g=>{const s=g.querySelector('summary'),t=s?s.textContent:'';
      if(['Display','Ring','Sound','Power','Danger zone'].some(x=>t.indexOf(x)===0))g.style.display='none';});
)====="
// the Mode row in Mode & identity: its select, its hint and its label
R"=====(
    const ms=$('mode');
    if(ms){const tip=ms.previousElementSibling,lb=tip&&tip.previousElementSibling;
      [ms,tip,lb].forEach(el=>{if(el)el.style.display='none';});}
    const lede=document.querySelector('#pane-set .plede');
    if(lede)lede.textContent='Identity, software version and connectivity, all in one place.';
)====="
    // What this instance does not have: never a control that answers a refusal or does
    // nothing. A custom endpoint, the settings it keeps fixed, the Safety sub-page
    // (no scanner, downloads or guest moderation here), standing rules and self-approval.
R"=====(
    document.querySelectorAll('details.setgroup').forEach(g=>{const s=g.querySelector('summary'),t=s?s.textContent:'';
      if(t.indexOf('Custom endpoint')===0)g.style.display='none';});
    document.querySelectorAll('[data-ab^=voice]').forEach(c=>c.classList.add('abx'));   // an instance without /api/abilities has no voice
    $('voiceInOn').setAttribute('aria-label','Voice notes');
    const off=el=>{if(el)el.style.display='none';};
    const row=id=>{const e=$(id); if(!e)return;      // a field, its help line and its label
      const lb=e.closest('label'); if(lb){off(lb); const n=lb.nextElementSibling; if(n&&n.classList.contains('tip'))off(n); return;}
      off(e); let p=e.previousElementSibling;
      while(p&&(p.tagName==='P'||p.tagName==='LABEL')){off(p); if(p.tagName==='LABEL')break; p=p.previousElementSibling;}};
    ['midFail','loopRounds','loopDeadline','compactKB','tlsSlots','tlsVerify','capProbe','skAuto'].forEach(row);
    off($('capProbeActive'));
    off($('clockSyncBtn'));      // the platform keeps this clock
)====="
// it saves the custom endpoint, which is not here; every other setting beside it saves itself
R"=====(
    off($('orchsave'));
    const tt=$('tgToken');      // hosted: the bot token lives in the portal
    if(tt){const r=tt.parentElement; off(r); const q=r.previousElementSibling; const t=q&&q.previousElementSibling; if(t&&t.classList.contains('tip'))off(t);
      r.insertAdjacentHTML('afterend','<p class=hint style="margin:6px 0">Set the bot token in the <a href="https://app.cumulo-nimbus.ai/virtual-nimbus" target="_blank" rel="noopener">portal</a>, when you create the instance or later.</p>');}
    off(document.querySelector('.subtab[data-sp=safety]'));
)====="
    // No usage by day is kept here, so the tiles and the chart that need it never fill; open access is for a device's own bot.
R"=====(
    off($('usageSummary'));off($('usageChart').closest('.sec'));
    const oa=$('tgPublic').closest('label');off(oa);off(oa.nextElementSibling);
    $('chatTypes').textContent='Drop a file here or use Attach. The assistant sees photos and images (png, jpg, gif, webp) and reads text files, Word, Excel, PowerPoint (docx, xlsx, pptx) and, while Code in a sandbox is on, the text of a PDF.';
    const ph=[],po=el=>{if(el){ph.push(el);off(el);}},pl=$('prefslist'),pn=$('prefsnew');   // shown again on engine 2 (applyOrch)
    if(pl){po(pl);let p=pl.previousElementSibling;while(p&&(p.tagName==='P'||p.tagName==='LABEL')){po(p);if(p.tagName==='LABEL')break;p=p.previousElementSibling;}}
    po(pn&&pn.parentElement);po($('prefsmsg'));window.__prefsHid=ph;
    const oh=$('orchHost'); if(oh)[].slice.call(oh.options).forEach(o=>{if(o.value==='custom')o.remove();});
)====="
    // Recording is real here, and is about this instance rather than a card.
R"=====(
    const tr=$('orchTrace'), trLb=tr&&tr.closest('label');
    if(trLb)[].forEach.call(trLb.childNodes,n=>{if(n.nodeType===3&&/thinking/.test(n.textContent))n.textContent=' Record tool calls ';});
    const trTip=trLb&&trLb.nextElementSibling;
    if(trTip&&trTip.classList.contains('tip'))trTip.textContent='Keeps a record of what the assistant did on each turn - each tool call and its result - viewable in the chat. Stored on this instance. Turning it off stops new records.';
)====="
    // The lines that would be untrue on a hosted instance, in its own words.
R"=====(
    const HOSTED_WORDS=[
      ['On-device storage','Instance storage'],
      ['What the device knows and the files it has made, stored on its SD card, not in a cloud.','What this instance knows and the files it has made, stored on its own volume.'],
      ['estimates from the prices below','estimates from built-in prices'],
      ['Message the device from Telegram.','Message this instance from Telegram.'],
      ['Who can message this device ','Who can message this instance '],
      ['the live on-device tool surface','the live tool surface'],
      ['Voice notes and hold to talk','Voice notes'],
      ['Turns voice notes and hold to talk into text.','Turns voice notes into text.'],
      ['Sends a voice note or speaks aloud when that helps.','Sends a voice note when that helps.'],
      ['Device clock','Clock'],
      ['Device name','Name'],
      ['Mode & identity','Time and day'],
      ['Set automatically from the internet once Wi-Fi connects: there is no manual clock. Until it syncs, daily and weekly routines wait.','Set by the platform: there is no manual clock.'],
    ];
    const tw=document.createTreeWalker(document.body,NodeFilter.SHOW_TEXT);
    for(let n=tw.nextNode();n;n=tw.nextNode())HOSTED_WORDS.forEach(w=>{if(n.nodeValue.indexOf(w[0])>=0)n.nodeValue=n.nodeValue.replace(w[0],w[1]);});
  }catch(e){_quiet(e);}
}
applyHostedChrome();
)====="
// Honest hosted cloud + sign-in (CUM-218). A hosted instance is DEFINED by its
// cloud link, so the device-firmware pairing UI ("Cloud access is off. Pair with
// the cloud") is a lie there. State the one true fact - this instance is reached
// through its cloud link - and drop the pairing controls. The device sign-in code
// is a LAN recovery aid (recover a browser that cannot scan the device's QR); a
// hosted instance has no screen and no LAN, so hide it rather than show a bare "-".
R"=====(
function applyHostedCloudChrome(){
  if(!HOSTED)return;
  try{
    const tip=$('cloudTip'); if(tip)tip.style.display='none';
    ['cloudPair','cloudUnpair','cloudOff','cloudPairCard','cloudMsg','cloudMintCard'].forEach(id=>{
      const el=$(id); if(el)el.style.display='none';});
    const line=$('cloudLine');
    if(line){line.textContent='This instance is reached through its cloud link.';
      const u=document.createElement('div');
      u.style.cssText='font-family:var(--mono);word-break:break-all;margin-top:6px;color:var(--ink2)';
      u.textContent=location.origin+location.pathname.replace(/\/[^/]*$/,'');   // the tunnel URL
      line.appendChild(u);}
)====="
    // Device sign-in code (identity group + Connectivity row + regen button).
R"=====(
    ['idTokenRow','cxTokenRow'].forEach(id=>{const el=$(id); if(el)el.style.display='none';});
    const rg=$('regenTok'); if(rg&&rg.parentNode)rg.parentNode.style.display='none';
  }catch(e){_quiet(e);}
}
applyHostedCloudChrome();
)====="
// Honest hosted networking (CUM-207/CUM-279): a hosted instance has no radio, so the
// whole Wi-Fi group ("Trying saved networks", the saved list, Scan, Add a hidden
// network, Recovery) and the Bluetooth group are false there - the same "ap undefined"
// honesty class the memory tile and network line already fixed. Collapse both to one
// platform line and drop the LAN "On your network" row (a hosted instance has no LAN
// address); Cloud access stays as the real way in.
R"=====(
function applyHostedConnectivity(){
  if(!HOSTED)return;
  try{
    const wg=$('wifiGroup'), bg=$('btGroup'), row=$('cxLanRow');
    if(wg)wg.style.display='none';
    if(bg)bg.style.display='none';
    if(row)row.style.display='none';
    if(wg&&wg.parentNode&&!$('hostedNetLine')){
      const n=document.createElement('div'); n.id='hostedNetLine'; n.className='hint';
      n.style.margin='14px 0';
      n.textContent='Networking is managed by the platform; this instance is reachable through its cloud link.';
      wg.parentNode.insertBefore(n,wg);
    }
  }catch(e){_tell(e);}
}
applyHostedConnectivity();
)====="
// Honest hosted battery/power (CUM-214 ruling): a hosted instance has no pack, no LED
// ring, and no sense hardware, so the whole unified Battery area is moot there - the one
// #battsec section now carries the battery mode preset, the customization (nested
// #custProfGroup), the monitor toggle, the readout, protection, and hardware (CUM-395).
// On a VN the profile is a no-op (nimbusd omits it from /api/state and /api/config ignores
// hardware keys), the ring is absent, and no telemetry is valid. Collapse it to one honest
// platform line.
R"=====(
function applyHostedBattery(){
  if(!HOSTED)return;
  try{
    const bs=$('battsec');
    if(bs)bs.style.display='none';
    const anchor=bs;
    if(anchor&&anchor.parentNode&&!$('hostedBattLine')){
      const n=document.createElement('div'); n.id='hostedBattLine'; n.className='hint';
      n.style.margin='14px 0';
      n.textContent='Battery and power are managed by the platform; this instance runs on external power.';
      anchor.parentNode.insertBefore(n,anchor);
    }
  }catch(e){_tell(e);}
}
applyHostedBattery();
)====="
// "What next" card on Home, shown once right after onboarding finishes (CUM-66).
R"=====(
(function(){try{if(localStorage.getItem('nimbusJustOnboarded')==='1'){
  localStorage.removeItem('nimbusJustOnboarded');
  const w=$('whatNext'); if(w)w.style.display='';
}}catch(e){_quiet(e);}
const dz=$('whatNextDismiss'); if(dz)dz.onclick=()=>{const w=$('whatNext'); if(w)w.style.display='none';};})();

)====="
// ---- Phone Settings (lane E2-PHN1). A topic is a part of a page shown alone: the pane and sub-tab as they always
// were, the rest of them hidden by the class tcut (only the phone's rules hide it). g: the groups of the Device page
// shown, open; sp: the sub-tab; only: what stays of that sub-pane; cut: what goes; open: what is opened.
R"=====(
const TOPICS={ai:{t:'AI',sp:'llm',cut:'#custGroup,#routeGroup',open:['keyGroup']},abil:{t:'Abilities',sp:'tools',cut:'#advSec'},apps:{t:'Connected apps',sp:'connectors'},
  routines:{t:'Routines',sp:'routines'},skills:{t:'Skills',sp:'skills'},spend:{t:'Spending',sp:'usage'},
  people:{t:'People and safety',sp:'connectors',only:'#tgGroup',also:'safety',open:['tgGroup']},
  name:{t:'Name and connection',g:['idGroup','connGroup','cloudGroup'],name:1},updates:{t:'Updates',g:['fwsec']},
  display:{t:'Display',g:['dispGroup']},ring:{t:'Ring',g:['ringGroup']},sound:{t:'Sound',g:['soundGroup']},
  battery:{t:'Battery',g:['battsec']},power:{t:'Power and erase',g:['powerGroup','dangerGroup']},
  keys:{t:'Use my own keys',sp:'llm',cut:'#aiNow,#aiKeys',open:['keyGroup']},servers:{t:'Tool servers',sp:'connectors',only:'#connSec',cut:'#connSec>:not(#connRaw)',open:['connRaw']},
  tech:{t:'Technical',sp:'tools',only:'#advSec'}};
function topicOff(){delete document.body.dataset.topic;document.querySelectorAll('.tcut').forEach(e=>e.classList.remove('tcut'));}
function _only(box,sel){[].forEach.call($(box).children,c=>c.classList.toggle('tcut',!c.matches(sel)));}
function openTopic(k){const T=TOPICS[k],n=_nav;
  _nav=1;goDest(T.sp?'assistant':'device');_nav=n;
  if(T.sp){const b=document.querySelector('.subtab[data-sp='+T.sp+']');b.click();if(T.only)_only('subpane-'+T.sp,T.only);
    if(T.also&&!HOSTED){$('subpane-'+T.also).style.display='';loadSafety();}
    if(T.cut)document.querySelectorAll(T.cut).forEach(e=>e.classList.add('tcut'));}
  else{_only('pane-set',T.g.map(i=>'#'+i).concat(T.name?'#hostedNetLine':[]).join(','));
    if(T.name){$('pane-dash').style.display='';_only('pane-dash','#nameSec');}}
  (T.name?[]:T.g||[]).concat(T.open||[]).forEach(i=>{const e=$(i);if(e)e.open=true;});
  document.body.dataset.topic=k;$('topicTitle').textContent=T.t;
  _try(()=>window.scrollTo(0,0));
)====="
// a screen reader says where it is, and Tab goes on from there
R"=====(
  _step(_dest,k);if(PHONE.matches)$('topicTitle').focus({preventScroll:true});
}
)====="
// The phone's back gesture goes from a topic to the list and from a screen to the one before, and a reload opens the
// same screen: each screen is a step of the browser's history, its state {d: page, t: topic}, the address unchanged.
// A tablet turned to the wide page keeps its place, and back.
R"=====(
function _step(d,t){if(_nav||!PHONE.matches)return;const h=history.state||{};if(h.d===d&&h.t===t)return;
  history[h.d?'pushState':'replaceState']({d:d,t:t,up:!!t&&h.d==='settings'&&!h.t},'');}
function _show(s){_nav=1;_try(()=>{if(s.t&&TOPICS[s.t])openTopic(s.t);else goDest(DEST[s.d]?s.d:'home');});_nav=0;}
window.addEventListener('popstate',e=>{const was=document.body.dataset.topic;if(!e.state||!PHONE.matches)return;if($('searchOverlay'))closeSearch();_show(e.state);
  if(was&&!e.state.t)_rowOf(was);});
function _rowOf(k){const r=document.querySelector('#pane-settings [data-t='+k+']');if(_dest==='settings'&&r)r.focus();}
PHONE.addEventListener('change',()=>{const k=document.body.dataset.topic,T=TOPICS[k],sp=(document.querySelector('.subtab.on')||{dataset:{}}).dataset.sp;
  if(!PHONE.matches){if(T&&T.sp)_goSub(T.sp);else if(T)goDest('device');else if(_dest==='settings')goDest('assistant');}
  else if(_dest==='assistant')_goSub(sp);else if(_dest==='device')goDest('settings');});
)====="
// What was spent, in the words of the meter: on Home, in the row and at the top of Spending. '' while it is not known.
// headNow: who answers. The service names a head without a key too (resolveHeadHost), so the key itself is asked for.
R"=====(
function spendLine(){const c=_usageCeil;if(!c||!c.loaded)return '';
  return _usd(c.spentCents||0,!!c.spentCents)+(c.active&&c.limitCents?' of '+_usd0(c.limitCents):'')+' this month'+(c.todayCents?' \u00b7 today '+_usd(c.todayCents,true):'');}
let _otaSays='';
function headNow(d){const o=d||(typeof ORCH!=='undefined'&&ORCH)||{},p=o.providers||{},h=o.orchHostEff||o.orchHost,k=n=>(p[n]||{}).hasKey;
  return h==='custom'&&(o.cust||{}).base||k(h)?h:Object.keys(p).find(k)||'';}
function hasAi(){return !!headNow();}
const ONE_BALANCE='Cumulo Nimbus, paid from one balance';
)====="
// A row's short true state, from what the page already has; a row the instance does not have is not shown.
R"=====(
function setRows(){
  const o=(typeof ORCH!=='undefined'&&ORCH)||{},h=headNow(),c=(o.usage&&o.usage.ceiling)||{};
  const n=(v,w)=>v===undefined?'':v+' '+w+(v===1?'':'s');
  const S={ai:h==='cumulo'?ONE_BALANCE:h?PROVLBL[h]||h:o.providers?'No key yet':'',
    abil:ABL?Object.values(ABL).filter(a=>a.on&&/^(ok|not_told)$/.test(a.state)).length+' on':'',
    apps:n(window._apps,'app'),
    routines:_lpIds.length?n(_lpIds.length,'routine'):'',skills:SKALL.length?n(SKALL.length,'skill'):'',
    spend:spendLine()||(c.limitCents?_usd0(c.limitCents)+' a month':''),people:o.hasTg?'Telegram connected':'',
    name:$('devName').defaultValue,updates:HOSTED?'Cumulo updates it for you':_otaSays||$('fwver').textContent,keys:'OpenAI, Claude, Mistral, Z.ai'};
  $('homeSpent').textContent=$('spTop').textContent=S.spend;
  document.querySelectorAll('#pane-settings [data-t]').forEach(b=>{const k=b.dataset.t,g=b.dataset.hw&&$(TOPICS[k].g[0]);
    b.querySelector('small').textContent=S[k]||'';
    if(b.dataset.hw)b.style.display=HOSTED||!g||g.style.display==='none'?'none':'';});
}
document.querySelectorAll('#pane-settings [data-t]').forEach(b=>b.onclick=()=>openTopic(b.dataset.t));
$('topicBack').onclick=()=>{const k=document.body.dataset.topic;if((history.state||{}).up)return history.back();goDest('settings');_rowOf(k);};
$('setSearch').onclick=()=>openSearch();
$('homeSys').onclick=()=>$('homeSys').setAttribute('aria-expanded',$('pane-dash').classList.toggle('sys'));
setTimeout(()=>{const h=history.state;if(PHONE.matches&&h&&h.d)_show(h);_nav=0;_step(_dest,document.body.dataset.topic);},0);   // once the whole script has run
$('aiKeys').onclick=()=>openTopic('keys');$('abTech').onclick=()=>openTopic('tech');
)====="
// ---- The first minutes on a Virtual Nimbus (lane E2-PHN1): what works already, three examples that start a chat,
// Telegram and a connected app. The examples sent and "closed" (x) are kept by the instance (/api/config welcome);
// the other two steps tick from what the instance says.
R"=====(
const WEL=[['s','search','Search the web: what is in the news today? Three short points.'],
  ['p','image','Make a picture of a lighthouse at sunset.'],
  ['d','pdf','Make a PDF that explains how to brew good coffee at home.']];
let _wel,_welAsked=0,_welPdf=0,_welTry=0,_welT;
function _welOk(id){let a=ABL&&ABL[id];return hasAi()&&(id==='pdf'&&_welPdf||!!((a=id==='pdf'?(ABL||{}).code:a)&&a.on&&a.state==='ok'));}   // code: the ability of lane E2-HAB1, which writes files
function _welSave(ch){if((_wel||'').indexOf(ch)>=0)return;_wel=(_wel||'')+ch;_welPost(_wel);drawWelcome();}
function _welPost(v){fetch('/api/config',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams({welcome:v}).toString()}).then(jok).catch(e=>_quiet(e));}
function drawWelcome(){
  if(!HOSTED||_wel===undefined)return;
  const card=$('welcome'),o=(typeof ORCH!=='undefined'&&ORCH)||{};
  if(_wel.indexOf('x')>=0){card.style.display='none';return;}
  if(!_welAsked){_welAsked=1;loadAbilities();loadConnectors();
    fetch('/api/tools').then(jok).then(d=>{_welPdf=(d.tools||[]).some(t=>/^(pdf_write|files\.pdf)$/.test(t.name));drawWelcome();}).catch(e=>_quiet(e));}
  const ex=WEL.filter(w=>_welOk(w[1])),tg=!!(o.hasTg&&o.tgAllow),app=!!window._appOk,none=!!o.providers&&!hasAi(),done=ok=>ok?'✓ ':'';
)====="
// a new instance is told its abilities in its first minute: asked again until then
R"=====(
  const soon=!none&&_welTry<24&&ABL&&['search','image'].some(i=>(ABL[i]||{}).on&&ABL[i].state==='not_told');
  if(soon&&!_welT)_welT=setTimeout(()=>{_welT=0;_welTry++;if(_dest==='home'&&canPoll())loadAbilities();else drawWelcome();},5000);
  if(ex.every(w=>_wel.indexOf(w[0])>=0)&&ex.length&&tg&&app){card.style.display='none';return;}
  card.style.display='';
  $('welWorks').textContent=(none?'Your assistant needs an AI service before it can answer.':ex.length?'These work already. Tap one to try it.':'')+(soon?' Your assistant is getting ready: more examples come in a moment.':'');
  const box=$('welSteps'),open=box.querySelector('details');
  const was=open&&open.open;box.innerHTML='';
  if(none){const k=_tx('button','','Choose the AI');k.type='button';k.onclick=()=>PHONE.matches?openTopic('ai'):_goSub('llm');box.appendChild(k);}
  ex.forEach(w=>{const b=_tx('button','quiet',done(_wel.indexOf(w[0])>=0)+w[2]);b.type='button';
    b.onclick=()=>{goDest('chat');_chatPush(w[2],[],()=>_welSave(w[0]));};   // beside what stands in the box, never over it
   box.appendChild(b);});
  const t=document.createElement('details');t.open=was;
  t.innerHTML='<summary>'+done(tg)+'Talk on Telegram</summary><ol class=hint><li>In Telegram, open @BotFather and send /newbot.</li><li>Copy the token it gives you.</li><li>Paste it in the <a href="https://app.cumulo-nimbus.ai/virtual-nimbus" target=_blank rel=noopener>portal</a> for this instance.</li><li>Send your bot a message, then approve yourself under <a href="#">'+(PHONE.matches?'People and safety':'Connected apps > Telegram')+'</a>.</li></ol><p class=hint><a class=act href="https://docs.cumulo-nimbus.ai/cloud/virtual-nimbus-telegram" target=_blank rel=noopener>Telegram, step by step</a></p>';
  t.querySelector('a[href="#"]').onclick=()=>{if(PHONE.matches)openTopic('people');else{_goSub('connectors');$('tgGroup').open=true;$('tgGroup').scrollIntoView();}return false;};
  box.appendChild(t);
  const a=_tx('button','quiet',done(app)+'Connect an app');a.type='button';a.onclick=()=>_goSub('connectors');box.appendChild(a);
}
$('welClose').onclick=()=>_welSave('x');
)====="
// ---- Global search / command palette (CUM-62) ------------------------------
// One search over destinations + actions (a static index), files, memory,
// sessions, and the embedded docs pack. Keyboard: Ctrl/Cmd+K or "/" opens, Esc
// closes, Up/Down move, Enter activates. Results are grouped by source.
R"=====(
const SEARCH_INDEX=[
  {group:'Go to',label:'Home',kw:'dashboard status tiles sessions alerts health device name rename identity',act:()=>goDest('home')},
  {group:'Go to',label:'Chat',kw:'message assistant talk conversation',act:()=>goDest('chat')},
  {group:'Go to',label:'Library',kw:'memory files long-term scratchpad directive standing instructions storage',act:()=>goDest('memory')},
  {group:'Go to',label:'Settings',kw:'assistant device abilities ai providers models tools connected apps connectors mcp skills usage spending budget routines wake-ups safety moderation downloads display sound battery network updates cloud danger',act:()=>goDest(PHONE.matches?'settings':'assistant')},
  {group:'Go to',label:'Abilities',kw:'assistant abilities tools web search tavily pictures images voice notes dictation spoken replies voice photos memory tool use rounds sandbox tls capability',act:()=>_goSub('tools')},
  {group:'Go to',label:'AI',kw:'assistant models brain providers api keys anthropic openai mistral custom endpoint routing fallback',act:()=>_goSub('llm')},
  {group:'Go to',label:'Connected apps',kw:'assistant connect accounts connectors mcp telegram bot integrations',act:()=>_goSub('connectors')},
  {group:'Go to',label:'Skills',kw:'assistant skills instructions session',act:()=>_goSub('skills')},
  {group:'Go to',label:'Routines',kw:'assistant routines loops schedule wake-ups automation digest',act:()=>_goSub('routines')},
  {group:'Go to',label:'Spending',kw:'assistant usage tokens spend cost rates budget limits',act:()=>_goSub('usage')},
  {group:'Go to',label:'Safety',kw:'assistant safety moderation guest screening downloads injection trust',act:()=>_goSub('safety')},
  {group:'Go to',label:'Device',kw:'settings display sound battery network updates cloud danger',act:()=>goDest(PHONE.matches?'settings':'device')},
  {group:'Action',label:'Attach a file to chat',kw:'upload drag drop file',act:()=>{goDest('chat');var b=$('chatAttach');b&&b.focus();}},
  {group:'Action',label:'Check for updates',kw:'ota firmware software update install',act:()=>{goDest('device');_openGroup('Software update');var b=$('fwCheck');b&&b.focus();}},
  {group:'Action',label:'Pair with the cloud',kw:'cloud link code pairing qr',act:()=>{goDest('device');_openGroup('Cloud access');var b=$('cloudPair');b&&b.focus();}},
  {group:'Action',label:'Add a provider key',kw:'api key anthropic openai model verify provider',act:()=>_goSub('llm')},
  {group:'Action',label:'Rename the device',kw:'device name rename identity id ssid mdns bluetooth',act:()=>{if(PHONE.matches)openTopic('name');else goDest('home');var b=$('devName');b&&b.focus();}},
  {group:'Action',label:'Display and touch',kw:'screen display flip touch calibration orientation rotate backlight',act:()=>{goDest('device');_openGroup('Display');}},
  {group:'Action',label:'Ring theme and demo',kw:'ring led theme color colour demo preview effects brightness legend status light',act:()=>{goDest('device');_openGroup('Ring');}},
  {group:'Action',label:'Battery and battery mode',kw:'battery mode dark balanced full monitor charge readout calibrate protection capacity chemistry pack profile',act:()=>{goDest('device');_openGroup('Battery');}},
  {group:'Action',label:'Sign-in code and connectivity',kw:'device sign-in token qr wifi network recovery',act:()=>{goDest('device');_openGroup('Connectivity');}},
  {group:'Action',label:'Erase / factory reset',kw:'erase reset wipe factory sd danger',act:()=>{goDest('device');_openGroup('Danger zone');}}
];
)====="
// Open a Device <details> group by its summary text, so an action can jump to it.
R"=====(
function _openGroup(name){document.querySelectorAll('details.setgroup').forEach(d=>{var s=d.querySelector('summary');if(s&&s.textContent.indexOf(name)===0){
  if(PHONE.matches){const k=Object.keys(TOPICS).find(k=>(TOPICS[k].g||[]).includes(d.id));if(k&&document.body.dataset.topic!==k)openTopic(k);}
  d.open=true;d.scrollIntoView({block:'start'});}});}
)====="
// Jump to the Assistant page and activate one of its seven exclusive subtabs.
R"=====(
function _goSub(sp){if(PHONE.matches){const k=Object.keys(TOPICS).find(k=>TOPICS[k].sp===sp||TOPICS[k].also===sp);if(k)return openTopic(k);}goDest('assistant');var b=document.querySelector('.subtab[data-sp='+sp+']');if(b)b.click();}
function _sEsc(s){return (s||'').replace(/[<>&]/g,c=>({'<':'&lt;','>':'&gt;','&':'&amp;'}[c]));}
let _sSel=0,_sItems=[];
function openSearch(){
  if($('searchOverlay'))return;
  const ov=document.createElement('div');ov.id='searchOverlay';
  ov.innerHTML='<div id=searchBox><input id=searchInput placeholder="'+(PHONE.matches?'Search':'Search settings, files, memory, sessions, docs&hellip;')+'" aria-label="Search settings, files, memory, sessions, docs" autocomplete=off spellcheck=false><div id=searchResults></div></div>';
  document.body.appendChild(ov);
  ov.addEventListener('mousedown',e=>{if(e.target===ov)closeSearch();});
  const inp=$('searchInput');
  inp.addEventListener('input',()=>runSearch(inp.value));
  inp.addEventListener('keydown',onSearchKey);
  inp.focus(); runSearch('');
}
function closeSearch(){_sSeq++;clearTimeout(_sWait);const ov=$('searchOverlay');if(ov)ov.remove();}
function onSearchKey(e){
  if(e.key==='Escape'){e.preventDefault();closeSearch();}
  else if(e.key==='ArrowDown'){e.preventDefault();_sMove(1);}
  else if(e.key==='ArrowUp'){e.preventDefault();_sMove(-1);}
  else if(e.key==='Enter'){e.preventDefault();const it=_sItems[_sSel];if(it)_sActivate(it);}
}
function _sMove(d){if(!_sItems.length)return;_sSel=(_sSel+d+_sItems.length)%_sItems.length;_sPaint();}
function _sPaint(){document.querySelectorAll('.sresult').forEach((el,i)=>{el.classList.toggle('sel',i===_sSel);if(i===_sSel)el.scrollIntoView({block:'nearest'});});}
function _sActivate(it){closeSearch();if(it&&it.act)it.act();}
function renderSearch(groups){
  const box=$('searchResults');if(!box)return;
  _sItems=[];let html='';
  groups.forEach(g=>{if(!g.items.length)return;html+='<div class=sgroup>'+_sEsc(g.name)+'</div>';
    g.items.forEach(it=>{const idx=_sItems.length;_sItems.push(it);
      html+='<button class=sresult data-i="'+idx+'"><span>'+_sEsc(it.label)+'</span>'+(it.cx?'<span class=scx>'+_sEsc(it.cx)+'</span>':'')+'</button>';});});
  box.innerHTML=html||'<div class=sempty>No matches. Try a different word.</div>';
  box.querySelectorAll('.sresult').forEach(el=>{el.onmouseenter=()=>{_sSel=+el.dataset.i;_sPaint();};el.onclick=()=>_sActivate(_sItems[+el.dataset.i]);});
  _sSel=0;_sPaint();
}
)====="
// The search "index": a static settings/actions index plus live source fetchers.
// Static hits are synchronous; each source fills its group as it resolves, so the
// palette stays responsive. searchIndexStatic() is pure and unit-testable.
// A hosted instance drops the actions whose group it does not have.
// The live sources are asked 200 ms after the last key, once per pause and not once per letter: each request costs
// the device work (it unpacks its docs, it embeds the words for the memory search). A read for older words that is
// still waiting its turn is dropped (opt.live), and an answer that comes late is ignored.
R"=====(
const SEARCH_NOT_HOSTED=['Safety','Check for updates','Pair with the cloud','Display and touch','Ring theme and demo','Battery and battery mode','Sign-in code and connectivity','Erase / factory reset'];
function searchIndexStatic(q){
  const ql=(q||'').trim().toLowerCase();
  const all=HOSTED?SEARCH_INDEX.filter(x=>SEARCH_NOT_HOSTED.indexOf(x.label)<0):SEARCH_INDEX;
  return ql?all.filter(x=>(x.label+' '+x.kw).toLowerCase().indexOf(ql)>=0):all.slice();
}
let _sSeq=0,_sWait=0;
function runSearch(q){
  q=(q||'').trim();const ql=q.toLowerCase();const seq=++_sSeq,want={live:()=>seq===_sSeq};
  const groups=[{name:'Settings & actions',items:searchIndexStatic(q).map(x=>({label:x.label,cx:x.group,act:x.act}))},
    {name:'Files',items:[]},{name:'Memory',items:[]},{name:'Sessions',items:[]},{name:'Docs',items:[]}];
  clearTimeout(_sWait);renderSearch(groups);
  if(q.length<2)return;
  const upd=(name,items)=>{if(seq!==_sSeq)return;const g=groups.find(x=>x.name===name);if(g){g.items=items;renderSearch(groups);}};
  const jobs=(typeof ORCH!=='undefined'&&ORCH&&ORCH.jobs)||[];
  upd('Sessions',jobs.filter(j=>((j.tag+' '+j.model+' '+j.category)||'').toLowerCase().indexOf(ql)>=0).slice(0,6)
    .map(j=>({label:j.tag+' - '+j.model,cx:(j.category||'')+' · '+(j.state||''),act:()=>goDest('home')})));
  _sWait=setTimeout(()=>{
  fetch('/api/files/list',want).then(cardJson).then(d=>{   // busy: the group stays as it was
    const toFiles=()=>{goDest('memory');_openGroup('Files');},hits=(d.files||[]).filter(f=>((f.project+'/'+f.name)||'').toLowerCase().indexOf(ql)>=0).slice(0,6)
      .map(f=>({label:f.project+'/'+f.name,cx:_fbytes(f.bytes),act:toFiles}));
    if(d.more||(d.archive&&d.archive.state!=='done'))hits.push({label:'Not every file was searched',cx:'Files lists the rest',act:toFiles});
    upd('Files',hits);}).catch(()=>{});
  fetch('/api/mem/vector?limit=6&query='+encodeURIComponent(q),want).then(cardJson).then(d=>{
    const rows=(d.items||d.results||d.rows||[]);
    upd('Memory',rows.slice(0,6).map(m=>({label:((m.text||m.content||m.summary||'memory')+'').slice(0,80),cx:'memory',act:()=>{goDest('memory');_openGroup('Long-term memory');}})));}).catch(()=>{});
  fetch('/api/docs/search?q='+encodeURIComponent(q),want).then(r=>r.json()).then(d=>{
    upd('Docs',(d.results||[]).slice(0,6).map(x=>({label:x.title||x.id,cx:(x.snippet||'').slice(0,80),
      act:()=>window.open('https://docs.cumulo-nimbus.ai/','_blank','noopener')})));}).catch(()=>{});
  },200);
}
$('globalSearchBtn')&&($('globalSearchBtn').onclick=openSearch);
document.addEventListener('keydown',e=>{
  if((e.key==='k'||e.key==='K')&&(e.metaKey||e.ctrlKey)){e.preventDefault();openSearch();}
  else if(e.key==='/'&&!$('searchOverlay')&&!/^(INPUT|TEXTAREA|SELECT)$/.test((e.target&&e.target.tagName)||'')){e.preventDefault();openSearch();}
});
)====="
// Sub-tab switching (Assistant page): the seven subtabs render EXCLUSIVELY - one
// subpane at a time (owner amendment, CUM-163). Scoped to .subtab/data-sp and
// #subpane-<x>; .subpane is a different class from .pane, so the top destination
// switcher never touches these. The subpanes live across pane-harness (Models,
// Connectors, Abilities, Skills), pane-usage (Usage), and pane-gov (Routines, Safety),
// all shown together by DEST.assistant, so hiding every .subpane and showing one
// gives a single visible pane. Default = the first sub-tab (Abilities).
R"=====(
document.querySelectorAll('.subtab').forEach(b=>b.onclick=()=>{
  document.querySelectorAll('.subpane').forEach(p=>p.style.display='none');
  document.querySelectorAll('.subtab').forEach(t=>{t.classList.toggle('on',t===b);t.setAttribute('aria-pressed',t===b);});
  $('subpane-'+b.dataset.sp).style.display='';
)====="
  // Refresh the area we just revealed (all also load once at page init).
R"=====(
  const sp=b.dataset.sp;
  if(sp==='connectors'){if(typeof loadConnectors==='function')loadConnectors();if(typeof loadOrch==='function')loadOrch();}
  else if(sp==='tools'){loadTools();loadAbilities();}
  else if(sp==='llm'){if(typeof loadOrch==='function')loadOrch();if(typeof loadModels==='function')loadModels();}   // E2-OWN1: the model lists only where they show
  else if(sp==='skills'&&typeof loadSkills==='function')loadSkills();
  else if(sp==='routines'){if(typeof loadLoops==='function')loadLoops();if(typeof loadWakeups==='function')loadWakeups();}
  else if(sp==='usage'){if(typeof loadUsageHistory==='function')loadUsageHistory();if(typeof loadFetchQ==='function')loadFetchQ();}
  else if(sp==='safety'){if(typeof loadOrch==='function')loadOrch();if(typeof loadFetchQ==='function')loadFetchQ();}
});
{const st=document.querySelector('.subtab'); if(st){st.classList.add('on');st.setAttribute('aria-pressed',true);}}
)====="
// Tap-? help: every button.qh toggles the first .hint.tip among its own or its
// parent's following siblings. Delegated, so dynamically built rows (paramRow,
// connector cards) work with no extra wiring. Placement invariant: the tip must
// FOLLOW the ? button or the button's immediate parent (label/heading/cell).
R"=====(
document.addEventListener('click',e=>{
  const b=e.target.closest&&e.target.closest('button.qh'); if(!b)return;
)====="
// a ? inside a <label>/<summary> must not activate its control
R"=====(
  e.preventDefault();
  let n=b,h=null;
  for(let up=0;up<2&&!h;up++){
    for(let s=n.nextElementSibling;s;s=s.nextElementSibling)
      if(s.classList&&s.classList.contains('tip')){h=s;break}
    n=n.parentElement; if(!n)break;
  }
  if(!h)return;
  const open=h.classList.toggle('open');
  b.setAttribute('aria-expanded',open?'true':'false');
});
)====="
// TTS voices, fetched LIVE from the device (Mistral: its /v1/audio/voices catalog with
// gender/accent, cached device-side; OpenAI: the verified gpt-4o-mini-tts set) so the
// picker can't drift from the provider. Minimal bundled fallback if the fetch fails.
// OpenAI stays a single flat #ttsVoice select. Mistral now returns STRUCTURED
// entries ({value,label,name,gender,lang,emotion}) that drive a cascading
// gender -> persona -> emotion picker (#vGender/#vPersona/#vEmotion); the three
// picks resolve to one entry's slug and save it exactly like the flat select did.
R"=====(
)====="
// Abilities (GET /api/abilities, orch_ability_route.cpp): what the assistant can do, who does it and what it costs. Read
// when the sub-tab opens and after a change, never at page start or on a timer. Each control posts its own field alone:
// a change is also the owner's "I saw the price" for that ability.
R"=====(
)====="
// undefined: not answered yet; null: a version without it
R"=====(
let ABL,_abRead=0;
)====="
// again: something was changed, so an answer already on its way is too old
R"=====(
function loadAbilities(again){
  if(_abRead){if(again)_abRead=2;return;}
  _abRead=1;const g=_wg;
  fetch('/api/abilities').then(r=>r.status===404?null:jok(r)).then(d=>{
    if(!_fresh(g)){_abRead=2;return;}      // something was saved since: read again
    $('subpane-tools').classList.toggle('ab',!!d);$('tavMore').open=$('tavMore').open||!d;
    ABL=d&&Object.fromEntries((d.abilities||[]).map(a=>[a.id,a]));
    cardBusyNote('abmsg',false);$('abmsg').textContent='';
    if(ABL)_waiting('ab',false);
    Object.values(ABL||{}).forEach(a=>_try(()=>_abDraw(a)));
    _try(drawWelcome);_try(setRows);
)====="
// the lines that name an ability: Telegram, the Tavily key, the voices
R"=====(
    loadOrch();
  }).catch(e=>{if(!onCardBusy(e,'abilities',loadAbilities,'abmsg'))$('abmsg').textContent='Couldn\'t load what the assistant can do. Trying again.';})
    .then(()=>{const again=_abRead>1;_abRead=0;if(again)setTimeout(loadAbilities,_wn?600:0);});
}
const _abWho=w=>BUDLBL[w]||w;
function _abDraw(a){
  const card=document.querySelector('[data-ab='+a.id+']');if(!card)return;card.hidden=false;      // one that only an instance has
  const sw=$(a.onField),by=$(a.byField),price=card.querySelector('[data-ab-price]'),line=card.querySelector('.abst');
  const set=b=>orchApply(b).then(()=>loadAbilities(true));      // refused or not: the page shows what stands
  if(sw){sw.disabled=false;sw.checked=a.on;sw.onchange=()=>set({[a.onField]:sw.checked?1:0});}
  if(by){
    const own=(a.choices||[]).find(c=>c.id===a.by&&c.ok),auto=/By$/.test(a.byField),val=own?a.by:auto?'auto':a.now||a.by;
    by.innerHTML='';by.disabled=false;
    const add=(v,t,off)=>{const o=new Option(t,v,false,v===val);o.disabled=!!off;by.add(o);};
    if(auto)add('auto','Automatic'+(val==='auto'&&a.now?' (now: '+_abWho(a.now)+')':''));
    (a.choices||[]).forEach(c=>add(c.id,_abWho(c.id)+(c.ok?'':_abKey(c.id)?' - not available':' - needs a key'),!c.ok));
    by.onchange=()=>set(Object.assign({[a.byField]:by.value},a.id==='voice_out'?{ttsVoice:''}:{}));   // a voice belongs to its service
  }
  if(price)price.textContent=a.price||'';
  line.classList.toggle('warn',a.state==='paused');_abLines();
}
function _abLines(){Object.values(ABL||{}).forEach(a=>{
  const l=document.querySelector('[data-ab='+a.id+'] .abst'),t=_abLine(a);if(!l||l.textContent===t)return;
  const m=t.match(/^(.* under )(AI|Spending|Library)\b(.*)$/);l.textContent=m?m[1]:t;if(!m)return;
  const go=document.createElement('a');go.href='#';go.textContent=m[2];l.append(go,m[3]);
  go.onclick=()=>{if(m[2]==='Library'){goDest('memory');_openGroup('Long-term memory');}else _goSub(m[2]==='AI'?'llm':'usage');return false;};});}
function _abKey(w){const p=ORCH&&ORCH.providers&&ORCH.providers[w];return w==='tavily'?!!(ORCH&&ORCH.hasTav):!!(p&&p.hasKey);}
function _abLine(a){
  if(a.why)return a.why;
  if(a.state==='no_key'&&a.id==='memory'&&((_embState||{}).embedLocked||_abKey('cumulo')||_abKey('openai')))return 'The stored memories need the kind of key they were made with. They are under Library.';
  if(a.state==='no_key')return a.id==='voice_out'?'Nothing can speak right now. Replies come as text.':'Nothing can do this yet. Add a Cumulo key or an OpenAI key under AI.';
  if(a.state==='not_told')return 'Your assistant tells you the price first, then starts to use it.';
  if(a.state==='paused')return 'Paused: '+_abWhy(a.now);
  if(a.state==='not_offered')return 'Cumulo doesn\'t offer this for your key yet.'+(a.byField?' An OpenAI key under AI can do it.':'');
  if(a.state==='off'&&a.id==='search')return ['openai','anthropic','mistral'].some(_abKey)?'Sub-agents can still search the web.':'';   // on another key a sub-agent has no tools
  if(!/^(ok|off)$/.test(a.state))return 'Can\'t do this right now.';
  return !a.byField&&a.now?'Now: '+_abWho(a.now)+'.':'';
}
)====="
// Why the service of an ability is held off, in the words the page has for it elsewhere.
R"=====(
function _abWhy(w){
  const u=(ORCH&&ORCH.usage)||{},c=u.ceiling||{},own=(c.providers||[]).some(p=>p.p===w&&p.frozen)||(u.byProvider||[]).some(p=>p.prov===w&&p.over),pv=ORCH&&ORCH.providers&&ORCH.providers[w];
  if(c.frozen)return 'the '+(c.stop==='day'?'daily':'monthly')+' limit is reached. Change it under Spending.';
  if(own)return _abWho(w)+' is at the limit you set. Change it under Spending.';
  if(pv&&(pv.verify===0||pv.vfyReason))return vfyOutcome(w,pv).txt;
  return _abWho(w)+' can\'t do this right now.';
}
function capProbeUpd(){
  var m=$('capProbe'),box=$('capProbeActive'),cost=$('capProbeCost');
  if(!m)return;
  var active=(m.value==2||m.value===2);
  if(box)box.style.display=active?'block':'none';
  if(cost){
    var h=parseInt(($('capProbeH')||{}).value||24)||24;
    cost.textContent=active
      ?'Checks each key about every '+h+' h. At OpenAI, Anthropic and Mistral a check costs a few tokens.'
      :'';
  }
}
function fillVoices(prov, sel, ck, whose){
  const FB={mistral:[{value:'en_paul_neutral',label:'Paul (male, US) - neutral',name:'Paul',gender:'male',lang:'US',emotion:'neutral'},
                     {value:'gb_oliver_neutral',label:'Oliver (male, UK) - neutral',name:'Oliver',gender:'male',lang:'UK',emotion:'neutral'},
                     {value:'gb_jane_neutral',label:'Jane (female, UK) - neutral',name:'Jane',gender:'female',lang:'UK',emotion:'neutral'},
                     {value:'fr_marie_neutral',label:'Marie (female, FR) - neutral',name:'Marie',gender:'female',lang:'FR',emotion:'neutral'}],
            openai:[{value:'alloy',label:'Alloy - neutral'},{value:'nova',label:'Nova - female'},{value:'onyx',label:'Onyx - deep male'}]};
)====="
  // Cumulo Nimbus speaks with OpenAI's voices or with Mistral's: the voice_out card says whose they are (ruling 712).
  // A version that does not say it speaks OpenAI's.
R"=====(
  const catProv=whose||(prov==='cumulo'?'openai':prov),cu=prov==='cumulo';
  const tv=$('ttsVoice'), g=$('vGender'), pp=$('vPersona'), em=$('vEmotion'), h=$('voiceHint');
  const keep=v=>orchApply({ttsVoice:v}).then(ok=>{if(ok)sel=v;else{[pp,em].forEach(e=>{if(e)e.innerHTML='';});fillVoices(prov,sel,ck,whose);}});   // refused: the lists show the voice in use again
  const showCascade=on=>{[g,pp,em].forEach(e=>{if(e)e.style.display=on?'':'none';}); if(tv)tv.style.display=on?'none':'';};
  const renderFlat=list=>{if(!tv)return; tv.innerHTML='';
    list.forEach(v=>{const o=document.createElement('option');o.value=v.value;o.textContent=v.label;if(v.value===sel)o.selected=true;tv.appendChild(o);});
    tv.onchange=()=>keep(tv.value);
    showCascade(false);
    if(h)h.textContent=cu?(ck?'Cumulo Nimbus voices (male / female / neutral).':'Needs a Cumulo key to use this.')
      :(prov==='openai')?'OpenAI voices (male / female / neutral).':'Mistral voices, live from the provider.';};
  const buildCascade=list=>{if(!g||!pp||!em){renderFlat(list);return;} showCascade(true);
    const uniq=a=>a.filter((v,i)=>a.indexOf(v)===i);
    const gOf=v=>v.gender||'', nOf=v=>v.name||v.value, eOf=v=>v.emotion||'';
    const cur=list.find(v=>v.value===sel)||list[0]||{};
    const fill=(selEl,vals,chosen)=>{selEl.innerHTML='';
      vals.forEach(v=>{const o=document.createElement('option');o.value=v;o.textContent=v||'neutral';if(v===chosen)o.selected=true;selEl.appendChild(o);});};
    const drawPersona=()=>{const names=uniq(list.filter(v=>gOf(v)===g.value).map(nOf));
      const chosen=names.indexOf(pp.value)>=0?pp.value:(gOf(cur)===g.value&&names.indexOf(nOf(cur))>=0?nOf(cur):names[0]);
      fill(pp,names,chosen);};
    const drawEmotion=()=>{const emos=uniq(list.filter(v=>gOf(v)===g.value&&nOf(v)===pp.value).map(eOf));
      const chosen=emos.indexOf(em.value)>=0?em.value:(emos.indexOf(eOf(cur))>=0?eOf(cur):emos[0]);
      fill(em,emos,chosen);};
    const resolve=()=>{const ent=list.find(v=>gOf(v)===g.value&&nOf(v)===pp.value&&eOf(v)===em.value)
        ||list.find(v=>gOf(v)===g.value&&nOf(v)===pp.value)||{};
      if(ent.value)keep(ent.value);};
    fill(g,uniq(list.map(gOf)),gOf(cur)); drawPersona(); drawEmotion();
    g.onchange=()=>{drawPersona();drawEmotion();resolve();};
    pp.onchange=()=>{drawEmotion();resolve();};
    em.onchange=resolve;
    if(h)h.textContent=cu&&!ck?'Needs a Cumulo key to use this.':(cu?'Cumulo Nimbus voices':'Mistral voices'+(HOSTED?'':', live from the provider'))+': pick gender, then persona, then emotion.';};
  const render=list=>{
)====="
    // OpenAI's are always flat; only Mistral's catalog carries the gender/persona/emotion structure.
R"=====(
    const structured=catProv!=='openai'&&list.some(v=>v.gender||v.name);
    structured?buildCascade(list):renderFlat(list);};
)====="
  // A sequence token: only the newest request may draw. A slow list for the
  // previous provider (a Mistral catalog) must never overwrite the one just picked.
R"=====(
  const seq=(window._voiceSeq=(window._voiceSeq||0)+1);
  const mine=()=>seq===window._voiceSeq;
  fetch('/api/voices?provider='+encodeURIComponent(catProv)).then(r=>r.json())
    .then(l=>{if(mine())render(Array.isArray(l)&&l.length?l:(FB[catProv]||FB.mistral));})
    .catch(()=>{if(mine())render(FB[catProv]||FB.mistral);});
}
)====="
// Provider priority as an ordered, checkable list -> a comma string (no free-text).
R"=====(
function renderPrio(hostId, field, csv){
)====="
  // cumulo/zai are reorderable rows beside the BYOK heads (both are runnable heads,
  // CUM-242). A stored priority is NEVER reordered: the saved order is kept and any
  // provider it omits is appended (off) in ALL's order. orchHost still lists only the
  // BYOK heads: the router is the fallback source, not the head.
  // host._rows: what is drawn. An answer with the same rows draws nothing: a list drawn anew under a finger or in
  // keyboard focus swallows the press (E2-FIX651).
R"=====(
  const ALL=['openai','anthropic','mistral','cumulo','zai'].concat(HOSTED?[]:['custom']), host=$(hostId); if(!host)return;
  let order=csv.split(',').map(s=>s.trim()).filter(x=>ALL.includes(x));
  let rows=order.map(p=>({p,on:true})).concat(ALL.filter(x=>!order.includes(x)).map(p=>({p,on:false})));
  const save=()=>orchApply({[field]:rows.filter(r=>r.on).map(r=>r.p).join(',')});
  const is=()=>rows.map(r=>r.p+r.on).join();
  if(host._rows===is())return;
  const draw=()=>{
    host.innerHTML='';host._rows=is();
    rows.forEach((r,i)=>{
      const row=document.createElement('div'); row.className='row'; row.style.margin='8px 0';
      const cb=document.createElement('input'); cb.type='checkbox'; cb.checked=r.on;
      cb.onchange=()=>{r.on=cb.checked; save(); draw();};
      const nm=document.createElement('label'); nm.className='ord'; nm.append(cb,(i+1)+'. '+(BUDLBL[r.p]||r.p)+(r.on?'':' (off)'));
      const up=document.createElement('button'); up.textContent='↑'; up.ariaLabel='Move up'; up.disabled=i===0;
      up.onclick=()=>{const t=rows[i-1];rows[i-1]=rows[i];rows[i]=t; save(); draw();};
      const dn=document.createElement('button'); dn.textContent='↓'; dn.ariaLabel='Move down'; dn.disabled=i===rows.length-1;
      dn.onclick=()=>{const t=rows[i+1];rows[i+1]=rows[i];rows[i]=t; save(); draw();};
      row.append(nm,up,dn); host.appendChild(row);
    });
  };
  draw();
}
)====="
// curated override params: key must match nimbus::Param enum ordinal.
// type: 'num' | 'bool' | 'select'(with opts). label/def/value come from /api/state.
R"=====(
let META={};   // key -> {name,value,def,overridden}
function fmt(k,v){return (META[k]&&META[k].kind=='bool')?(v?'On':'Off'):v;}

function paramRow(p){
  const wrap=document.createElement('div'); wrap.style.marginBottom='10px';
  const lab=document.createElement('label'); lab.textContent=p.label||p.name;
  if(p.desc){const q=document.createElement('button'); q.type='button'; q.className='qh';
    q.setAttribute('aria-expanded','false'); q.setAttribute('aria-label','About '+(p.label||p.name));
    q.textContent='?'; lab.appendChild(q);}
  wrap.appendChild(lab);
  if(p.desc){const h=document.createElement('div'); h.className='hint tip'; h.textContent=p.desc; wrap.appendChild(h);}
  const row=document.createElement('div'); row.className='row';
  let inp;
  if(p.kind=='bool'){inp=document.createElement('select');
    inp.innerHTML='<option value=0>Off</option><option value=1>On</option>';}
  else if(p.kind=='posture'){inp=document.createElement('select');inp.className='wide';
    inp.innerHTML='<option value=0>Dark - off; one LED for alerts</option>'+
      '<option value=1>Calm - '+(PHONE.matches?'soft':'a soft activity')+' glow (recommended)</option>'+
      '<option value=2>Full - every session a color arc</option>';}
  else {inp=document.createElement('input'); inp.type='number';
    if(p.min!==undefined){inp.min=p.min;inp.max=p.max;inp.step=p.step||1;}}
  inp.value=p.value; inp.id='p_'+p.key; row.appendChild(inp);
)====="
  // Dirty-mark on edit so the 3s poll's in-place sync (applyState) never stomps an
  // unsaved change; cleared only on a SUCCESSFUL Set (audit P1.1).
R"=====(
  inp.oninput=inp.onchange=()=>{inp.dataset.dirty=1;};
  const setb=document.createElement('button'); setb.textContent='Set';
  setb.onclick=()=>apply({['p_'+p.key]:inp.value}).then(ok=>{if(ok)delete inp.dataset.dirty;});
  const rst=document.createElement('button'); rst.textContent='Reset';
  rst.onclick=()=>apply({['clr_'+p.key]:'1'}).then(ok=>{if(ok)delete inp.dataset.dirty;});
  row.appendChild(setb); row.appendChild(rst);
  if(p.kind=='num'&&p.min!==undefined){const rg=document.createElement('span');
    rg.className='hint'; rg.style.marginLeft='6px'; rg.textContent='allowed '+p.min+'–'+p.max;
    row.appendChild(rg);}
  wrap.appendChild(row);
  const eff=document.createElement('div'); eff.className='eff'; eff.id='eff_'+p.key;
  eff.innerHTML=effHtml(p);
  wrap.appendChild(eff);
  return wrap;
}
function effHtml(p){return p.overridden
  ? '<span class=ovr>custom '+fmt(p.key,p.value)+'</span> (default '+fmt(p.key,p.def)+')'
  : 'default '+fmt(p.key,p.def);}

)====="
// drawAsks: what waits for the owner's yes or no (the count is the desk's own, /api/state asks), and people who wrote first on
// Telegram. Context-rich device tiles (Home Overview): a bare number is meaningless, so each
// tile shows the value WITH its scale (free/total), a threshold marker, and colour.
R"=====(
function _tile(k,v,cx,pct,col,mark){
  const g=(pct>0||col)?('<div class=g><i style="width:'+Math.max(0,Math.min(100,pct))+'%;background:'+(col||'#555')+'"></i>'+
    (mark!==undefined?'<span class=mk style="left:'+Math.min(100,mark)+'%"></span>':'')+'</div>'):'';
  return '<div class=tile><div class=k>'+k+'</div><div class=v>'+v+'</div><div class=cx>'+cx+'</div>'+g+'</div>';
}
function drawAsks(d){
  const n=d.asks|0,p=window._tgWaits|0,box=$('homeAsks');box.style.display=n||p?'':'none';
  $('homeAsksN').textContent=[n?connN(n,'thing')+(n===1?' waits':' wait')+' for your answer. The cards are in Chat.':'',p?(p===1?'1 person wants':p+' people want')+' to write on Telegram.':''].join(' ').trim();
  $('homeAsksGo').style.display=n?'':'none';$('homeAsksTg').style.display=p?'':'none';
}
$('homeAsksGo').onclick=()=>goDest('chat');
$('homeAsksTg').onclick=()=>{if(PHONE.matches)return openTopic('people');_goSub('connectors');$('tgGroup').open=true;$('tgGroup').scrollIntoView();};
function renderDevTiles(d){
  const box=$('devtiles'); if(!box)return;
  const kb=x=>Math.round((x||0)/1024), mb=x=>((x||0)/1048576).toFixed(1);
  let t;
  if(HOSTED){
)====="
    // Hosted (CUM-279): what is in use of the container's memory, so an idle instance has a short bar; amber when little is left.
R"=====(
    const use=(d.heapTotal||0)-d.heap,pct=use/d.heapTotal*100;
    t=d.heapTotal?_tile('Memory',mb(use)+'<small>/'+mb(d.heapTotal)+' MB</small>','in use',Math.max(pct,1),pct>90?'#e0b870':'#7fd1c8'):'';
  }else{
    const heapK=kb(d.heap), heapTotK=kb(d.heapTotal)||300;
    const heapCol=heapK<26?'#c55':(heapK<34?'#e0b870':'#5c5');
    t=_tile('Free RAM',heapK+'<small>K</small>','of '+heapTotK+'K · floor 34K'+(d.heapMin!==undefined?' · low '+kb(d.heapMin)+'K':''),
            heapK/heapTotK*100,heapCol,34/heapTotK*100);
  }
  if(d.psramTotal)t+=_tile('PSRAM',mb(d.psramFree)+'<small>/'+mb(d.psramTotal)+' MB</small>','for large tasks',
              d.psramFree/d.psramTotal*100,'#7fd1c8');
  const bt=d.batt;
  if(bt&&bt.valid){const m=bt.minsToEmpty;
)====="
    // Trend wording only (owner 2026-07-16): charging/onExtPower are voltage-trend
    // INFERENCES - no charge-detect hardware exists, so never present them as fact.
R"=====(
    const tl=(m===undefined||m<0)?(bt.onExtPower?'V stable':'estimating'):(m>=60?Math.floor(m/60)+'h '+(m%60)+'m':m+'m left');
)====="
    // mvTrue = the ADC's top-band under-read corrected by the BATTCAL anchor - the
    // SAME correction behind the percent next to it, so a full pack reads 8.40V/100%
    // instead of the old 7.91V/100% (owner: "we know for a fact it's 8.4").
R"=====(
    const bmv=bt.mvTrue||bt.millivolts;
    t+=_tile('Battery',bt.percent+'<small>%</small>',(bmv?(bmv/1000).toFixed(2)+'V · ':'')+tl+(bt.charging?' · V rising':''),
              Math.max(0,bt.percent),bt.percent<20?'#c55':'#7fd1c8');
  } else if(!HOSTED)t+=_tile('Power','Cable','runs on external power',0,'');
  if(bt&&bt.dieTempC!==undefined&&bt.dieTempC>0)
    t+=_tile('Die temp',bt.dieTempC+'<small>°C</small>','guard trip 70°',bt.dieTempC/90*100,bt.dieTempC>60?'#e0b870':'#5c5',70/90*100);
  const jobs=HOSTED?(ORCH&&ORCH.jobs||[]).length:d.jobs||0;
  t+=_tile('Mode',d.mode==1?'Assistant':'Notifier',jobs?connN(jobs,'helper')+' at work':'',0,'');
  box.innerHTML=t;
}
)====="
// Last LAN address seen, so a changed one can refresh the sign-in links (below).
// null = nothing seen yet, which must NOT count as a change.
R"=====(
let _lastStaIp=null;
)====="
// Last station up/down seen, so a join/drop transition re-renders the saved-network
// list (signal + connection line). null = nothing seen yet, not a change.
R"=====(
let _lastSta=null;
)====="
// Ruling 743: when the device looks for the home Wi-Fi again; '' while it is connected or joining is paused. This open
// page is what holds the search back, so Home and the Wi-Fi settings say it.
R"=====(
let _wifiLooks='';
const _wifiAway=ap=>'Not connected. '+(_wifiLooks||(ap?'The setup hotspot is up for recovery.':'Trying saved networks.'));
)====="
// Glass-box availability, cached off the polls the UI already runs (no extra
// requests). Turn details are SD-gated AND gated on the Activity recording knob,
// so the chat says which one is missing instead of just showing nothing.
R"=====(
let GB={trace:true,sd:true};
function _chatTraceHint(){
  const el=$('chatTrace'); if(!el)return;
  let m='';
  if(!GB.trace)m='Activity recording is off, so turn details aren’t captured. Turn it on under Abilities > Tool use.';
  else if(!GB.sd)m='No memory card is answering, so turn details can’t be stored.';
  el.textContent=m; el.style.display=m?'':'none';
}
)====="
// CUM-397: the mint affordance. Save posts the capacity, then we poll for the
// honest outcome (the device message is the single source of truth) and refresh.
R"=====(
function setMintMsg(t,err){var m=$('cloudMintMsg');if(m){m.textContent=t||'';m.style.color=t?(err?'#e0b870':'#7fd1c8'):'';}}
function doMint(){
  var capEl=$('cloudMintCap'),cap=capEl?capEl.valueAsNumber:NaN;
  if(!(Number.isInteger(cap)&&cap>=1)){setMintMsg('Enter a capacity of at least 1 credit.',true);return;}
  var btn=$('cloudMintSave');if(btn)btn.disabled=true;
  setMintMsg('Minting a key…',false);
  var f=new FormData();f.append('capacity',String(cap));
  fetch('/api/cloud/mintkey',{method:'POST',body:f}).then(r=>r.json().catch(()=>({})).then(j=>({s:r.status,j:j}))).then(x=>{
    if(x.s>=400){setMintMsg((x.j&&x.j.message)||'Couldn\'t mint a key. Try again.',true);if(btn)btn.disabled=false;return;}
    pollMint(btn,40);
  }).catch(()=>{setMintMsg('Couldn\'t reach the device. Try again.',true);if(btn)btn.disabled=false;});
}
function pollMint(btn,left){
  if(left<=0){setMintMsg('Still working. Check the Providers section in a moment.',true);if(btn)btn.disabled=false;return;}
  fetch('/api/cloud/mintkey').then(r=>r.json()).then(m=>{
    if(m.state==='pending'){setTimeout(()=>pollMint(btn,left-1),1500);return;}
    if(m.ok){setMintMsg('',false);fbState('cloudMsg','ok',m.message||'Key minted.');if(btn)btn.disabled=false;loadState();}
    else{setMintMsg(m.message||'Couldn\'t mint a key. Try again.',true);if(btn)btn.disabled=false;}
  }).catch(()=>setTimeout(()=>pollMint(btn,left-1),1500));
}
)====="
// The settings-store banner on Home: the device is short of room for settings, so
// some changes may not save (the full-store class behind the October replay loop).
R"=====(
function _nvsBanner(n,r){let b=$('nvsBanner');
  const show=!!n&&(!!n.low||n.fails>0||!!(r&&r.starved));
  if(!b){if(!show)return;const tiles=$('devtiles');if(!tiles||!tiles.parentNode)return;
    b=document.createElement('div');b.id='nvsBanner';b.className='warnbox';b.style.margin='8px 0';
    tiles.parentNode.insertBefore(b,tiles);}
  if(!show){b.style.display='none';return;}
  b.style.display='block';
  b.textContent='Device storage is almost full, so some changes may not save. Remove connectors you don\'t use.'+
    (n.fails>0?(' '+n.fails+(n.fails==1?' change':' changes')+' did not save since the last restart.'):'');}
)====="
// The degraded banner on Home (lane DEGRADE): one line per condition the device runs
// degraded on, the same set its screen shows (/api/state degraded). The reason opens under
// its line (a native details row: keyboard reachable, no script state). Calm on purpose: no
// motion, no toast, no sound. A row is updated in place and only where something changed, so a
// reason the page is reading stays open, a focused line keeps focus and a selection survives
// the 3 s poll.
R"=====(
function _degradedBanner(g){
  let b=$('degradedBar');
  const items=(g&&g.items)||[];
  if(!b){if(!items.length)return;const tiles=$('devtiles');if(!tiles||!tiles.parentNode)return;
    b=document.createElement('div');b.id='degradedBar';b.className='warnbox';b.setAttribute('role','status');
    b.style.margin='8px 0';tiles.parentNode.insertBefore(b,tiles);}
  const rows={};
  [].slice.call(b.children).forEach(ch=>{rows[ch.getAttribute('data-dg')]=ch;});
  const keep={};
  let at=0;
  items.forEach(it=>{
    keep[it.id]=1;
    let row=rows[it.id];
    if(!row){row=document.createElement('details');row.setAttribute('data-dg',it.id);
      const sm=document.createElement('summary');sm.style.cursor='pointer';
      const p=document.createElement('p');p.style.margin='4px 0 4px 16px';p.style.opacity='.85';
      row.appendChild(sm);row.appendChild(p);}
)====="
    // Write only what changed: assigning textContent replaces the text node even with the same
    // text, which clears a selection in it and makes a live region announce again.
R"=====(
    if(row.firstChild.textContent!==it.line)row.firstChild.textContent=it.line;
    if(row.lastChild.textContent!==it.why)row.lastChild.textContent=it.why;
)====="
    // In the device's order, and a row already in place is left alone: appendChild MOVES a node
    // (remove, then insert), which drops the focus of a keyboard user on its line every 3 s.
R"=====(
    if(b.children[at]!==row)b.insertBefore(row,b.children[at]||null);
    at++;
  });
  Object.keys(rows).forEach(id=>{if(!keep[id])b.removeChild(rows[id]);});
  const show=items.length?'block':'none';
  if(b.style.display!==show)b.style.display=show;
}
)====="
// What the device has not told yet, the page does not show (lane E2-PAGE1): until the answer named here has come, its
// controls are off, a field and a list are empty and a box is not there. An empty box read as "off", a list as a choice
// made (the owner, 24 Dec: "the UI showed off, then after a refresh on"). The name of a Save button stands for its fields.
R"=====(
const _WAIT={state:'mode devName devNameSave devTz devTzSave devTzDetect day_starts day_startsSave clockSyncBtn scrFlip saverMin dashUpd fwCheck autoUpd usbCfm cloudPair tchCalSave',
  orch:'orchHost orchLoop midFail codeSbx orchTrace sfxLvlO sfxLvlN sfxTheme sfxVol toolusesave modSave fetchpolsave orchsave savedir bud_prov budsave',
  ab:'searchOn searchBy imageOn imageBy codeOn voiceInOn sttProv ttsProv ttsOn ttsVoice',ceil:'ceil_on ceil_usd ceilsave daily_usd dailysave',tg:'tgPublic',sk:'skAuto',wk:'wkPolicy wkQuietEnd',cfg:'cfg_rc cfg_rt cfg_mv cfgsave',mem:'embsave'};
function _waiting(k,off){
  if(!_WAIT[k])return;
  const l=_WAIT[k].split(' ').flatMap(i=>[i].concat(SAVES[i]?SAVES[i].split(' ').slice(1):[])).map($);
  if(k==='state')l.push(...$('modehdr').children);
  l.forEach(e=>{if(!e)return;e.disabled=off;
    if(e.tagName==='BUTTON')return;
    e.classList.toggle('wait',off);if(_isChk(e))return;
    if(off){e._v=e.value;e.value='';}else if(!e.value)e.value=e._v;});
  if(!off)_WAIT[k]='';
}
for(const k in _WAIT)_waiting(k,true);
function applyState(d){
_try(()=>{
  _waiting('state',false);
  if(HOSTED&&d.welcome!==undefined&&_wel===undefined){_wel=d.welcome;drawWelcome();}
  if(d.storeSD!==undefined){GB.sd=!!d.storeSD&&!d.sdLost;_chatTraceHint();}
  if(d.nvs)_nvsBanner(d.nvs,d.nvsReserve);
  _degradedBanner(d.degraded);
)====="
  // CUM-15: reveal the full-card Format control only when the driver supports it.
R"=====(
  if($('sdFormatRow'))$('sdFormatRow').style.display=(d.files&&d.files.canFormat)?'block':'none';
  _sdFormatNote(d.files);
)====="
  // CUM-187: hide the ring simulator on a board with no physical LED ring (the
  // ring-only params are already omitted from d.params server-side). CUM-394: the
  // whole dedicated Ring section (theme + demo + preview) is meaningless without a
  // ring, so collapse it too rather than show an empty section.
R"=====(
});
_try(()=>{
  if(d.hasRing!==undefined&&$('ringsimwrap'))$('ringsimwrap').style.display=d.hasRing?'flex':'none';
  if(d.hasRing===false&&$('ringGroup'))$('ringGroup').style.display='none';
  else if(d.hasRing===true&&$('ringGroup'))$('ringGroup').style.display='';
)====="
  // ---- Cloud access (cumulo-nimbus tunnel) ----
R"=====(
});
_try(()=>{
  if(d.cloud&&$('cloudLine')){
    var c=d.cloud;
)====="
    // Live tunnel reachability (proposal §4): once paired, state the one fact the tab never
    // did - reachable vs paired-but-not-connecting. Otherwise the server's own status line.
R"=====(
    $('cloudLine').textContent=c.paired
     ?(c.online?'Cloud access is on and reachable.':'Paired, but the tunnel is not connecting.')
     :(c.line||'');
    var pairing=(c.state==='pairing'&&!!c.code);
    var card=$('cloudPairCard'); if(card)card.style.display=pairing?'block':'none';
    if(pairing){
)====="
      // Large, high-contrast code (CUM-51: no more grayed-out code). The value is
      // from the untrusted pairing server, so textContent - never innerHTML.
R"=====(
      $('cloudCode').textContent=c.code;
)====="
      // QR encodes the app deep link carrying the code, so a phone can scan instead
      // of typing. Rendered by our own /api/qr (trusted SVG); re-fetched only when
      // the code changes.
R"=====(
      var qbox=$('cloudQr');
      if(qbox&&qbox.dataset.code!==c.code){qbox.dataset.code=c.code;
        var link='https://app.cumulo-nimbus.ai/link?code='+encodeURIComponent(c.code);
        fetch('/api/qr?data='+encodeURIComponent(link)).then(r=>r.ok?r.text():Promise.reject(r.status))
          .then(svg=>{qbox.innerHTML=svg;}).catch(()=>{qbox.textContent='';});}
      var cp=$('cloudCopy');
      if(cp)cp.onclick=()=>_copy(c.code,'Cloud link code copied');
    }
    $('cloudPair').style.display=(c.paired||pairing)?'none':'inline-block';
    $('cloudUnpair').style.display=c.paired?'inline-block':'none';
    $('cloudOff').style.display=(c.optIn&&!c.paired&&!pairing)?'inline-block':'none';
    var cpost=function(a,btn,pending,is,okmsg){
      run({status:'cloudMsg',btn:btn,pending:pending,
        work:()=>{var f=new FormData();f.append('action',a);return fetch('/api/cloud',{method:'POST',body:f}).then(jok).then(()=>_until(d=>d.cloud&&is(d.cloud),25000));},
        ok:()=>okmsg,
        error:e=>e===LATE?'The device hasn\'t done it yet. Check this page again in a minute.':saveFailText(e,'Couldn\'t update cloud access. Try again.')});};
    $('cloudPair').onclick=()=>cpost('pair',$('cloudPair'),'Starting pairing…',n=>n.paired||n.optIn,'Pairing started - scan the QR or enter the code.');
    $('cloudUnpair').onclick=()=>uiConfirm('Unpair this device from the cloud?\n\nThe cloud link stops working at once, also for a person who is using it now. To use it again, pair the device again.',{ok:'Unpair',danger:true})
      .then(ok=>{if(ok)cpost('unpair',$('cloudUnpair'),'Unpairing…',n=>!n.paired,'Unpaired.');});
    $('cloudOff').onclick=()=>cpost('optout',$('cloudOff'),'Turning off…',n=>!n.optIn,'Cloud access off.');
)====="
    // CUM-397: inline mint affordance, same screen. Shown only when paired AND no
    // cumulo key yet (a hardware device, never a hosted instance). Nothing mints on
    // its own: only the Save button calls /api/cloud/mintkey.
R"=====(
    var mc=$('cloudMintCard');
    if(mc){
      var hasCk=!!c.hasCumuloKey,show=!!(c.paired&&!hasCk&&!HOSTED);
      if(show&&mc.style.display==='none'){setMintMsg('',false);var mb0=$('cloudMintSave');if(mb0)mb0.disabled=false;}
      mc.style.display=show?'block':'none';
      var mbtn=$('cloudMintSave');
      if(mbtn&&!mbtn._wired){mbtn._wired=1;mbtn.onclick=doMint;}
    }
  }
)====="
  // ---- Firmware update (OTA) ----
R"=====(
});
_try(()=>{
  if(d.ota!==undefined&&$('fwState')){
    $('fwCur').textContent=(d.fw||'')+' ('+(d.build||'')+')';
    $('fwLatest').textContent=d.otaLatest||'not checked yet';
    if($('fwPrices')){$('fwPricesRow').hidden=!d.prices;$('fwPrices').textContent=(d.prices||'').replace('Prices: ','');}
)====="
    // The release's one-line notes from the release manifest (QW5, owner decision D5):
    // what the available update brings, or what the installed version brought.
R"=====(
    const fnr=$('fwNotesRow'),fn=$('fwNotes');
    if(fnr&&fn){fnr.style.display=d.otaNotes?'':'none';fn.textContent=otaNotesText(d);}
)====="
// A failure reads as the device's screen does (U04 a check, U07 an install); the cause is the log's.
R"=====(
    var st=d.ota==='error'?(d.otaErrInstall?'The update didn\'t install. (ref U07)':'Check failed. It tries again later. (ref U04)'):d.ota;
    var busy=(d.ota==='downloading'||d.ota==='verifying'||d.ota==='rebooting'||d.ota==='checking');
    if(busy&&d.ota!=='checking')_leaves();
    $('fwState').textContent=st+(d.ota==='downloading'&&d.otaPct>=0?(' '+d.otaPct+'%'):'');
)====="
    // The version that runs now was just installed: the device still watches it before it keeps it (item 113). An install
    // over the cable names no version: once its restart is over, the new one runs (a failed one leaves another result).
R"=====(
    const now=(d.fw||'').replace(/^v/,'');
    const runs=(d.lastOta||'').replace(/^installing v?/,'')===now||d.lastOta==='installing usb'&&(!busy||d.ota==='checking');
    $('fwLast').textContent=now&&runs?'Installed. The device checks it for about two minutes.':d.lastOta||'-';
    $('fwBarWrap').style.display=(d.ota==='downloading'||d.ota==='verifying')?'block':'none';
    if(d.otaPct>=0)$('fwBar').style.width=d.otaPct+'%';
    var fi=$('fwInstall');
)====="
    // Battery gate (CUM-68, N5 payload): an update needs enough charge. When it is
    // available but the battery is too low, name the threshold and block install
    // rather than letting it fail mid-flash.
R"=====(
    var battOk=(d.otaBattOk===undefined)?true:!!d.otaBattOk;
    var fb=$('fwBatt');
    if(fb){var gated=(d.ota==='available')&&!battOk;
      fb.style.display=gated?'block':'none';
      fb.textContent=gated?(d.otaBattMsg||'Charge the device to install this update.'):'';}
    fi.style.display=(d.ota==='available')?'inline-block':'none';
    $('fwCheck').disabled=busy;fi.disabled=busy||((d.ota==='available')&&!battOk);
)====="
    // Single-source the verdict line from the SAME state read as the status field
    // (d.ota), re-derived on every 3s render, so a stale "latest"/"available" line
    // can never sit next to a contradicting status (CUM-249/CUM-264). Only the
    // terminal verdict states are owned here; a live action's own feedback (the
    // spinner mid-check, or an error the owner just triggered) is left alone - it
    // is transient and already reflects the state it came from.
R"=====(
    var fm=$('fwMsg'), fmb=fm&&fm.getAttribute('data-fb');
    _otaSays=d.ota==='available'?'Update available':d.ota==='up-to-date'&&!d.otaNoImage?'Up to date':'';
    if(fm&&fmb!=='pending'&&fmb!=='error'){
      if(d.ota==='available')fbState(fm,'ok','Update available: '+(d.otaLatest||'a new version')+'.');
      else if(d.ota==='up-to-date'&&d.otaNoImage)fbState(fm,'none',otaNoImageMsg(d.otaType));
      else if(d.ota==='up-to-date')fbState(fm,'none','You are on the latest version.');
      else if(d.ota==='downloading'||d.ota==='verifying'||d.ota==='rebooting')fbState(fm,'ok','Updating. Keep the device powered on; it restarts when done.');
      else if(d.ota==='unsupported')fbState(fm,'none','This device updates only by USB cable: connect it to a computer and open docs.cumulo-nimbus.ai/flash in Chrome or Edge. That install starts the device\'s settings over.');
      else if(d.ota==='idle')fbState(fm,'idle');
)====="
      // 'checking'/'error' are left to the action's own pending/error feedback
      // (which this block never writes, so it can never deadlock itself).
R"=====(
    }
    if(d.autoUpd!==undefined){const au=$('autoUpd');
      if(au){_put(au,d.autoUpd);
        au.onchange=()=>{const f=new FormData();f.append('autoUpd',au.checked?'1':'0');
          fetch('/api/config',{method:'POST',body:f}).then(jok).then(()=>toast(au.checked?'Auto-update on':'Auto-update off')).catch(failToast);};}}
    if(d.usbCfm!==undefined){const uc=$('usbCfm');
      if(uc){_put(uc,d.usbCfm);
        uc.onchange=()=>{const f=new FormData();f.append('usbCfm',uc.checked?'1':'0');
          fetch('/api/config',{method:'POST',body:f}).then(jok).then(()=>toast(uc.checked?'USB confirm on':'USB confirm off')).catch(failToast);};}}
)====="
    // Check-for-updates: the POST only STARTS the check on the device (202
    // {ok:true}); the verdict is not in that accept body - the check runs async.
    // So poll /api/state until the definitive otaResult settles and read the
    // verdict from THAT one field - the same source the panel above shows - so
    // the copy can never say "latest" while the engine reports available (CUM-249).
R"=====(
    $('fwCheck').onclick=()=>run({status:'fwMsg',btn:$('fwCheck'),pending:'Checking for updates…',
)====="
      // A 409 is a LOCAL refusal (no Wi-Fi / low memory / already running), not a
      // network fault: surface the server's honest message rather than "check the
      // network" (CUM-197).
R"=====(
      work:()=>fetch('/api/ota/check',{method:'POST'}).then(r=>r.json().then(j=>{
        if(!r.ok)throw ((j&&j.msg)||'Couldn\'t check for updates. Try again in a few minutes. (ref U04)');
        return pollOtaResult();})),
      ok:o=>{loadState();
        if(o.result==='new-version')return 'Update available: '+(o.latest||'a new version')+'.';
        if(o.result==='unreachable')throw 'Couldn\'t reach the release server. Check the connection and try again.';
        if(o.result==='failed')throw 'Couldn\'t check for updates. Try again in a few minutes. (ref U04)';   // -> error state
        if(o.result==='pending')return {none:true,msg:'Still checking. Give it a moment, then check again.'};
        if(o.noImage)return {none:true,msg:otaNoImageMsg(o.type)};   // E2-Z65: no image for this release type
        return {none:true,msg:'You are on the latest version.'};},   // up-to-date
)====="
      // A string here is the settled failure reason; anything else is a real
      // transport failure (fetch rejected) - only THEN is the connection the
      // thing to check (CUM-197).
R"=====(
      error:e=>(typeof e==='string'&&e)||'Couldn\'t reach the device. Check the connection and try again.'});
    fi.onclick=()=>{
      if((d.ota==='available')&&!battOk){fbState('fwMsg','error',d.otaBattMsg||'Charge the device before installing.');return;}
      uiConfirm('Install firmware '+(d.otaLatest||'')+'?\n\nThe device will download, verify the signature, and restart - about two minutes. Keep it powered on.',{ok:'Install Update'}).then(go=>{
       if(!go)return;
)====="
       // CUM-58 battery gate expressed THROUGH the run() feedback helper (N1): doApply
       // POSTs (with force on a retry); a {ok:false} gate answer either confirms and
       // retries with force (need-power = "install anyway, I'm charging") or throws so
       // run() renders the error state; success resolves to the run() ok copy, plus the
       // device's plain note when the battery health estimate reads low (never a stop).
R"=====(
       var doApply=function(force){var f=new FormData();if(force)f.append('force','1');
        return fetch('/api/ota/apply',{method:'POST',body:f}).then(r=>r.json()).then(j=>{
          if(j&&j.ok===false){
            if(j.err==='need-power'){
              return uiConfirm('Battery is low. Connect power and try again, or install anyway (I am charging)?',{ok:'Install Anyway'}).then(ok=>{if(ok)return doApply(true);throw {msg:j.msg||''};});}
            throw {msg:j.msg||''};}
          return j;});};
       run({status:'fwMsg',btn:fi,pending:'Starting the update…',
        work:()=>doApply(false),
        ok:j=>{setTimeout(loadState,2000);return 'Updating. Keep the device powered on; it restarts when done.'+(j&&j.note?(' '+j.note):'');},
        error:e=>(e&&e.msg)||'Couldn\'t start the update. Try again in a few minutes. (ref U03)'});   // the device's line, by its code
      });};
  }
});
_try(()=>{
  renderDevTiles(d);_try(()=>drawAsks(d));
  if(d.fw){const fv=$('fwver'); if(fv)fv.textContent=d.fw+(d.build&&d.build!==d.fw?(' ('+d.build+')'):''); fv&&(fv.title='firmware version (build id)'); const hv=$('hostedFwVer'); if(hv)hv.textContent=d.fw+(d.build&&d.build!==d.fw?(' ('+d.build+')'):'');}
)====="
  // Low-battery preferences + the battery-mode monitor toggle. Wired whenever a
  // batt object is present (CUM-395 folded these in with the pack), so a board with
  // no pack fitted can still see and change them before one is read (CUM-386).
R"=====(
});
_try(()=>{
  if(d.batt){
)====="
    // CUM-15 class (lying-knob): batt.settingsLive is the SERVER's verdict on
    // whether these two preferences can act right now (rationale: power_policy.h
    // battSettingsLive). When they cannot, the section says so once and the
    // toasts tell the deferred truth, naming the actual blocker; the toggles
    // stay interactive on purpose (pre-configuration is legitimate).
R"=====(
    const bLive=!!d.batt.settingsLive;
    const np=$('battNoRead'); if(np)np.style.display=(d.batt.battMon&&!bLive)?'':'none';
    const bMsg=(on,y,n)=>bLive?(on?y:n):(d.batt.battMon?'Saved, waiting for a battery':'Applies when monitoring is on');
    const lr=$('lbRing');
    if(lr){_put(lr,d.batt.lbRing);
      lr.onchange=()=>{const f=new FormData();f.append('lbRing',lr.checked?'1':'0');
        fetch('/api/config',{method:'POST',body:f}).then(jok)
          .then(()=>toast(bMsg(lr.checked,'Low-battery light on','Low-battery light off'))).catch(failToast);};}
    const ls=$('lbSaver');
    if(ls){_put(ls,d.batt.lbSaver);
      ls.onchange=()=>{const f=new FormData();f.append('lbSaver',ls.checked?'1':'0');
        fetch('/api/config',{method:'POST',body:f}).then(jok)
          .then(()=>toast(bMsg(ls.checked,'Power saving on','Power saving off'))).catch(failToast);};}
)====="
    // Battery monitoring opt-in (populated even when telemetry is invalid, so an
    // all-in-one owner can turn it on before a pack is ever read). Boot-applied.
R"=====(
    const bm=$('battMon');
    if(bm){_put(bm,d.batt.battMon);
      bm.onchange=()=>{const f=new FormData();f.append('battMon',bm.checked?'1':'0');
        fetch('/api/config',{method:'POST',body:f}).then(jok)
          .then(()=>{toast('Restart to apply');            // CUM-270: offer the control directly
            var br=$('battRestartRow'); if(br)br.style.display='';}).catch(failToast);};}
  }
)====="
  // Battery hardware section (Device tab). The pack config (thresholds, capacity,
  // chemistry, dividers) is reachable whenever a battery object is present, even
  // before a valid reading, so a freenove / all-in-one can be set up before a pack
  // is fitted (CUM-386). Only the LIVE readout below waits for bt.valid; the config
  // and its Save button are always populated and wired.
R"=====(
});
_try(()=>{
  var bt=d.batt;
)====="
  // HOSTED (Virtual Nimbus) has no pack/sense hardware, so applyHostedBattery()
  // collapses #battsec to one honest platform line - never re-show it here.
R"=====(
  if(bt&&!HOSTED){
    $('battsec').style.display='';
)====="
    // --- pack config: populated + wired in both the valid and no-reading states
    // (webui.cpp always emits these fields regardless of bt.valid) ---
R"=====(
    const bv=(k,v)=>_put($(k),v);
    bv('sleepMv',bt.sleepMv!==undefined?bt.sleepMv:6000);bv('wakeMv',bt.wakeMv!==undefined?bt.wakeMv:6500);
    bv('sleepOvr',bt.sleepOvr);bv('brightOvr',bt.brightOvr);bv('battCapMah',bt.capMah!==undefined?bt.capMah:3500);
    bv('battRtop',bt.rtop!==undefined?bt.rtop:220000);bv('battRbot',bt.rbot!==undefined?bt.rbot:100000);
    bv('battChem',bt.chem||'liion');bv('battCells',bt.cells!==undefined?bt.cells:0);bv('battCurve',bt.curve||'');
    window._battState={rtop:bt.rtop,rbot:bt.rbot};   // for the divider-change confirm
)====="
    // A fixed-divider board (all-in-one) uses its onboard divider, so the sense-
    // resistor inputs do nothing - hide them rather than show a dead knob (CUM-370).
R"=====(
    window._battDivFixed=!!bt.divFixed;
    var _rtr=$('battRtopRow'),_rbr=$('battRbotRow');
    if(_rtr)_rtr.style.display=bt.divFixed?'none':'';
    if(_rbr)_rbr.style.display=bt.divFixed?'none':'';
)====="
    // Save the pack config. Wired UNCONDITIONALLY (a prior refactor nested this
    // inside the Calibrate handler, so Save did nothing until Calibrate was pressed
    // first, and the whole block only ran on a valid reading - CUM-386).
R"=====(
    var pb=$('protSave'); if(pb)pb.onclick=function(){
      var f=new FormData();
      f.append('sleepMv',$('sleepMv').value||'6000');
      f.append('wakeMv',$('wakeMv').value||'6500');
      f.append('sleepOvr',$('sleepOvr').checked?'1':'0');
      f.append('brightOvr',$('brightOvr').checked?'1':'0');
)====="
      // battery hardware (divider resistors + capacity) - send only if present + changed
R"=====(
      if($('battCapMah'))f.append('battCapMah',$('battCapMah').value||'3500');
      if($('battChem'))f.append('battChem',$('battChem').value||'liion');
      if($('battCells'))f.append('battCells',$('battCells').value||'0');
      if($('battCurve'))f.append('battCurve',$('battCurve').value||'');
)====="
      // On a fixed-divider board the sense resistors are a dead knob (hidden), so
      // don't send them - the ADC uses the board's onboard divider regardless.
R"=====(
      if($('battRtop')&&!window._battDivFixed)f.append('battRtop',$('battRtop').value||'220000');
      if($('battRbot')&&!window._battDivFixed)f.append('battRbot',$('battRbot').value||'100000');
      var dividerChanged=!window._battDivFixed&&$('battRtop')&&$('battRbot')&&window._battState&&(+$('battRtop').value!==window._battState.rtop||+$('battRbot').value!==window._battState.rbot);
      uiConfirmAll([
        {cond:$('brightOvr').checked, msg:'Allow full LED brightness?\n\nSustained full brightness can overheat the device and damage it permanently. The thermal guard stays active. This resets at restart.', opts:{ok:'Allow Full Brightness',danger:true}},
        {cond:$('sleepOvr').checked, msg:'Skip low-battery protection?\n\nThe battery can discharge to a point where it no longer recharges and must be replaced. This applies to measurement runs only and resets at restart.', opts:{ok:'Skip Protection',danger:true}},
        {cond:dividerChanged, msg:'Changed the sense resistors?\n\nThis re-scales every voltage reading, so the full-charge calibration is now stale. Re-run Calibrate on a fully charged pack afterward.', opts:{ok:'Save Changes'}}
      ]).then(function(ok){ if(!ok)return;
        var pbtn=$('protSave');
        var sv=_snap('protSave');fetch('/api/config',{method:'POST',body:f}).then(jok).then(function(j){sv();if(pbtn){pbtn.textContent='Saved';setTimeout(function(){pbtn.textContent='Save';},1200);}toast((j&&j.warn)?j.warn:'Battery settings saved');loadState();}).catch(function(e){failToast(e);if(pbtn){pbtn.textContent='Not saved';setTimeout(function(){pbtn.textContent='Save';},2500);}});
      });
    };
)====="
    // --- live readout: real values when a reading is valid, honest 'waiting' copy
    // otherwise (never hide the whole section behind the reading - CUM-386) ---
R"=====(
    var bcb=$('battcalBtn'),bw=$('battWait');
    if(bt.valid){
      if(bw)bw.style.display='none';
      $('battbar').style.width=Math.max(0,Math.min(100,bt.percent))+'%';
      $('battpct').textContent=bt.percent+'%';
      var _bmv=bt.mvTrue||bt.millivolts;
      $('battmv').textContent=(_bmv?_bmv+' mV':'-');
)====="
      // never hide the measurement behind the correction: raw stays one hover away
R"=====(
      $('battmv').title=(bt.mvTrue&&bt.mvTrue!==bt.millivolts)
        ?('ADC-corrected (BATTCAL anchor). Raw reading: '+bt.millivolts+' mV - the S3 ADC under-reads a full 2S pack.')
        :'raw ADC reading (uncalibrated - run BATTCAL on a full pack to correct the top band)';
      var m=bt.minsToEmpty;
      $('batttime').textContent=(m===undefined||m<0)?(bt.onExtPower?'voltage stable - no drain':'estimating…')
        :(m>=60?(Math.floor(m/60)+'h '+(m%60)+'m'):(m+'m'));
      $('battrate').textContent=(bt.ratePctHr!==undefined&&bt.ratePctHr>0)?(bt.ratePctHr.toFixed(1)+' %/hr'):'-';
      $('batthealth').textContent=(bt.health!==undefined)?(bt.health+'%'+(bt.segments?(' ('+bt.segments+' cycles learned)'):' (baseline pending)')):'-';
)====="
      // Voltage-trend wording only: charging/onExtPower are inferences from the ADC
      // trend - there is no charge-detect hardware, so never state them as fact.
R"=====(
      $('battsrc').textContent=bt.charging?'voltage rising (inferred)':bt.onExtPower?'voltage stable (inferred)':'draining';
      $('battcal').textContent=bt.calibrated?'calibrated ✓':'not calibrated (reads low near full)';
      if(bcb){bcb.disabled=false;bcb.title='';bcb.onclick=()=>{
        uiConfirm('Set the battery to 100%?\n\nOnly do this with the pack fully charged - the reading becomes this device\'s 100% anchor.',{ok:'Set To 100%'}).then(function(ok){ if(!ok)return;
          run({status:'battcalMsg',btn:bcb,pending:'Calibrating…',
            work:()=>fetch('/api/battcal',{method:'POST'}).then(jok).then(()=>_until(d=>d.batt&&d.batt.calibrated,4000)),
            ok:()=>'Calibrated - this reading is now the 100% anchor.',
            error:e=>e===LATE?'The battery doesn\'t read as full. Charge it fully, then try again.':'Couldn\'t calibrate'+(e?(' ('+e+')'):'')+' - try again.'});});};}
    } else {
)====="
      // No valid reading yet (freenove with no pack fitted, or monitoring off). The
      // pack config above stays usable; keep the live rows honest.
R"=====(
      var waiting=!!bt.battMon;
      if(bw){bw.style.display='';
        bw.textContent=waiting
          ?'Monitoring is on, waiting for a reading. Set the pack details below; calibrate once it reads.'
          :'Turn on Monitor the battery above to read the pack. You can set the pack details below now.';}
      $('battbar').style.width='0%';
      $('battpct').textContent='-';
      $('battmv').textContent=waiting?'waiting':'-';$('battmv').title='';
      $('batttime').textContent='-';
      $('battrate').textContent='-';
      $('batthealth').textContent='-';
      $('battsrc').textContent=waiting?'no reading yet':'monitoring off';
      $('battcal').textContent='-';
      if(bcb){bcb.disabled=true;bcb.title='Calibration needs a battery reading.';bcb.onclick=null;}
    }
  } else { $('battsec').style.display='none'; }
)====="
  // Device identity readouts (P2): live SSID/mDNS; the input is only synced when
  // the user isn't mid-edit (3 s poll would stomp their typing otherwise).
R"=====(
});
_try(()=>{
  if(d.apSsid!==undefined){const e=$('idApSsid');if(e)e.textContent=d.apSsid;
    const c=$('cxApSsid');if(c)c.textContent=d.apSsid;}
)====="
  // #cxLan is owned by loadConnect(), which has the per-origin sign-in links. Writing
  // plain text here too meant the 3 s state poll wiped those links a moment after the
  // Connectivity tab drew them. Re-fetch instead when the address actually changes
  // (new DHCP lease / different network), so the links can't go stale while the tab
  // sits open.
R"=====(
});
_try(()=>{
  if(d.mdns!==undefined){const e=$('idMdns');if(e)e.textContent=d.mdns;}
  if(d.staIp!==undefined&&d.staIp!==_lastStaIp){
    if(_lastStaIp!==null&&typeof loadConnect==='function')loadConnect();
    _lastStaIp=d.staIp;
  }
  if(d.devName!==undefined){const i=$('devName');
    if(i){i.defaultValue=d.devName;if(document.activeElement!==i&&!i.dataset.dirty)i.value=d.devName;}
    const c=$('cxName');if(c)c.textContent=d.devName||'Nimbus';
)====="
    // Header brand shows the CONFIGURED name so multiple boards are distinguishable.
R"=====(
    const bn=$('brandName');if(bn)bn.textContent=d.devName||'Nimbus';
    if(d.devName)document.title=d.devName;}
});
_try(()=>{
  if(d.clock){
    const wasSynced=window.CLOCK&&window.CLOCK.synced; window.CLOCK=d.clock;
    const tzi=$('devTz');
    if(tzi&&document.activeElement!==tzi&&!tzi.dataset.dirty)tzi.value=d.clock.tz||'';
    const dsi=$('day_starts');if(d.clock.day_starts&&document.activeElement!==dsi&&!dsi.dataset.dirty)dsi.value=d.clock.day_starts;
    const ck=$('devClock');
    if(ck){
)====="
      // Timezone hint: the device's local time at its epoch vs this computer's local
      // time at the same instant (QW5; comparing epochs could never differ once synced).
R"=====(
      ck.textContent=d.clock.local+(d.clock.synced&&!tzMatchesBrowser(d.clock)?' (not this computer\'s local time: check the timezone)':'');
    }
    const bd=$('clockBadge');
    if(bd)bd.textContent=d.clock.synced?'synced':'waiting for internet time';
    const sb=$('clockSyncBtn');
    if(sb)sb.disabled=!d.sta;
    const gc=$('govClock');
    if(gc){
      if(!d.clock.synced){
)====="
        // Build ONCE, then just toggle visibility - rewriting innerHTML every
        // 3 s poll would destroy the Sync-now button mid-click (review).
R"=====(
        if(!gc.firstChild){
          gc.innerHTML='<p class="hint tip">The device clock hasn\'t synced, so daily and weekly routines '+
            '- including nightly memory upkeep - can\'t run yet. It sets itself from the '+
            'internet once Wi-Fi connects. <button id=govSync type=button>Sync now</button></p>';
          const b=$('govSync'); if(b)b.onclick=()=>apply({clockSync:1});
        }
        gc.style.display='';
      } else gc.style.display='none';
    }
)====="
    // The instant the clock lands, re-render the routine rows ("waiting for
    // clock sync" -> real next-run deltas) if the Routines pane is on screen.
R"=====(
    if(!wasSynced&&d.clock.synced&&typeof loadLoops==='function')loadLoops();
  }
});
_try(()=>{
  const kb=x=>Math.round((x||0)/1024)+' KB', mb=x=>((x||0)/1048576).toFixed(1)+' MB';
)====="
  // Adaptive size: KB < 1 MB, MB < 1 GB, else GB.
R"=====(
  const sz=x=>{x=x||0; return x<1048576?kb(x):(x<1073741824?mb(x):(x/1073741824).toFixed(1)+' GB');};
)====="
  // Free RAM, PSRAM, and battery each already have their own tile above; the info
  // line carries only what the tiles do not show (data store and network), so
  // nothing is repeated on the Home page (CUM-214).
  // Network line (sta/ap/mDNS) is a device LAN concept; on a hosted instance it
  // rendered "ap undefined - undefined" (CUM-279), so hide it there.
R"=====(
  const netLine=HOSTED?'':(
    (d.sta?('sta <b>'+d.staIp+'</b> ('+d.rssi+' dBm) &middot; '):'')+
    'ap <b>'+d.apIp+'</b> &middot; <b>'+d.mdns+'</b>');
  $('info').innerHTML=
    'mode <b>'+(d.mode==1?'Assistant':'Notifier')+'</b>'+(d.jobs?' &middot; helpers at work <b>'+d.jobs+'</b>':'')+'<br>'+
    (d.storeTotal?('Data store ('+(d.storeLabel||'flash')+'): <b>'+sz(d.storeFree)+'</b> free of '+sz(d.storeTotal)+
      '<span class=hint> - memories and history'+(d.storeSD?'':' (insert an SD card for more space)')+'</span><br>'):'')+
    netLine;
)====="
  // profile radios; keep the Customize group heading naming the selected battery
  // mode (CUM-269) so "Customize battery mode: Balanced" is never ambiguous.
R"=====(
});
_try(()=>{
  var _profNm=['Dark','Balanced','Full'];
  var _pn=p=>_profNm[p]||'Balanced';
  var _setCustProf=p=>{var e=$('custProfName'); if(e)e.textContent=_pn(p);};
  document.querySelectorAll('input[name=profile]').forEach(r=>{
    _put(r,+r.value===d.profile);
    r.onchange=()=>{_setCustProf(+r.value);apply({profile:r.value});};
  });
  _setCustProf(d.profile);
)====="
  // Effective-mode line: rendered ONLY while an automatic adjustment holds a
  // different mode than the picked one, in the user vocabulary via _pn - the
  // machine slug in d.effectiveProfileName reads as a different mode next to
  // the radios (CUM-15 class: the panel must not lie; that wire field stays for
  // API consumers). The undefined guards keep a partial state rendering blank.
R"=====(
  $('effprof').textContent=(d.effectiveProfile!==undefined&&d.profile!==undefined&&d.effectiveProfile!==d.profile)
    ?('Effective battery mode: '+_pn(d.effectiveProfile)+' (adjusted automatically for power)')
    :'';
)====="
  // mode
R"=====(
});
_try(()=>{
  _put($('mode'),d.mode);
  $('mode').onchange=()=>{ const want=+$('mode').value; switchMode(want).then(ok=>{ if(!ok)$('mode').value=d.mode; }); };
)====="
  // Prominent header mode switch (same effect as the Device-tab selector) - the owner
  // couldn't find how to switch modes; it now lives at the top of every tab.
R"=====(
});
_try(()=>{
  const mh=$('modehdr'); if(mh){[...mh.children].forEach(b=>{
    const mv=+b.dataset.m; b.classList.toggle('on',mv===d.mode); b.classList.toggle('nf',mv===0);
    b.onclick=()=>{ if(mv!==d.mode) switchMode(mv); };
  });}
)====="
  // Connectivity → Bluetooth adapts to the mode (proposal §2): a dead three-row table in
  // Orchestrator (radio off, no bonds) collapses to one honest line; the table shows only
  // in Notifier, where the BLE link is the whole point.
R"=====(
});
_try(()=>{
  if(d.mode!==undefined){
    const notifier=(d.mode===0);
    const bl=$('btOrchLine'); if(bl)bl.style.display=notifier?'none':'';
    const bt=$('btTable'); if(bt)bt.style.display=notifier?'':'none';
  }
)====="
  // Wi-Fi live signal + connection line (proposal §3). rssi is a station fact from
  // /api/state; cache it so loadWifi() can badge the in-use row, and refresh the live
  // figure each poll without a full list reload. A sta transition re-renders the list.
R"=====(
});
_try(()=>{
  if(d.rssi!==undefined)window._rssi=d.rssi;
  const look=!HOSTED&&d.sta===false&&d.wifiLooks?'The device looks for your Wi-Fi again about 3 minutes after you close this page.':'';
  if(look!==_wifiLooks){
    _wifiLooks=look;
    $('homeWifi').style.display=look?'':'none';$('homeWifi').textContent=look&&'Not connected to Wi-Fi. '+look;
    if(!d.sta)$('wifiConnState').textContent=_wifiAway(1);
  }
  if(d.sta&&d.rssi!==undefined&&$('wifiRssi'))$('wifiRssi').textContent=d.rssi+' dBm';
  if(d.sta!==undefined){
    if(_lastSta!==null&&d.sta!==_lastSta&&typeof loadWifi==='function')loadWifi();
    _lastSta=d.sta;
  }
)====="
  // The display is a color touch panel; the panel selector was retired, so only
  // the 180-degree flip remains a runtime choice.
R"=====(
});
_try(()=>{
  const sf=$('scrFlip');
  if(sf){_put(sf,d.scrFlip);
    sf.onchange=()=>{const f=new FormData();f.append('scrFlip',sf.checked?'1':'0');
      fetch('/api/config',{method:'POST',body:f}).then(jok)
        .then(()=>toast(sf.checked?'Display flipped':'Display normal')).catch(failToast);};}
)====="
  // Screen rest (idle minutes before the screen rests; 0 = always on). The remote
  // setter for an owner whose touch panel is dead. Clamp 0..1440 client-side too.
R"=====(
});
_try(()=>{
  const sm=$('saverMin');
  if(sm&&d.saverMin!==undefined){_put(sm,d.saverMin);
    sm.onchange=()=>{let v=parseInt(sm.value,10);if(isNaN(v))v=5;if(v<0)v=0;if(v>1440)v=1440;sm.value=v;
      const f=new FormData();f.append('saverMin',String(v));
      fetch('/api/config',{method:'POST',body:f}).then(jok)
        .then(()=>toast(v===0?'Screen stays on':'Screen rest saved')).catch(failToast);};}
  if(d.tchCal!==undefined)_put($('tchCal'),d.tchCal||'');
)====="
  // Capacitive touch self-calibrates (pixel coordinates), so the resistive
  // min/max field does nothing - hide it and its label, and show the 3-flag
  // orientation control instead (swap/flipX/flipY, applied live). Toggle the
  // WRAPPER div (label + hint + row together) - toggling just the .row via
  // .closest() left the label/hint above it visible, an empty-looking section.
R"=====(
});
_try(()=>{
  if(d.touchCap){const w=$('tchCalWrap'); if(w)w.style.display='none';
    const or=$('tOrient');
    if(or){or.style.display='';
)====="
      // Current flags: last field of tchCal, else the capacitive default (swap+flipY=5).
R"=====(
      let f=5;const parts=(d.tchCal||'').split(',');if(parts.length>=5){const n=parseInt(parts[parts.length-1],10);if(!isNaN(n))f=n;}
      _put($('tSwap'),f&1);_put($('tFlipX'),f&2);_put($('tFlipY'),f&4);
      const applyOrient=()=>{const nf=($('tSwap').checked?1:0)|($('tFlipX').checked?2:0)|($('tFlipY').checked?4:0);
        orchApply({tchCal:'0,320,0,240,'+nf}).then(ok=>{if(ok)toast('Touch updated');});};
      $('tSwap').onchange=applyOrient;$('tFlipX').onchange=applyOrient;$('tFlipY').onchange=applyOrient;}}
)====="
  // device identity: mark dirty while editing; Save persists (reboot-to-apply)
R"=====(
});
_try(()=>{
  $('devName').oninput=()=>{$('devName').dataset.dirty=1;};
  $('devNameSave').onclick=()=>apply({devName:$('devName').value})
    .then(ok=>{if(ok)delete $('devName').dataset.dirty;});
});
_try(()=>{
  const tz=$('devTz');
  if(tz){tz.oninput=()=>{tz.dataset.dirty=1;};
    $('devTzSave').onclick=()=>apply({devTz:tz.value})
      .then(ok=>{if(ok)delete tz.dataset.dirty;});
)====="
    // QW5: the same browser detection the setup wizard offers.
R"=====(
    const tzd=$('devTzDetect'),bt=tzFromBrowser();
    if(tzd&&bt){tzd.textContent='Use this '+(PHONE.matches?'phone':'computer')+'\'s timezone ('+(bt.iana||bt.posix)+')';
      tzd.onclick=()=>{tz.value=bt.posix;apply({devTz:bt.posix}).then(ok=>{if(ok){delete tz.dataset.dirty;toast('Timezone set');}});};}
    else if(tzd)tzd.style.display='none';}
});
_try(()=>{
  const ds=$('day_starts');ds.oninput=()=>ds.dataset.dirty=1;
  $('day_startsSave').onclick=()=>apply({day_starts:ds.value}).then(ok=>ok&&delete ds.dataset.dirty);
  const csb=$('clockSyncBtn');
  if(csb)csb.onclick=()=>apply({clockSync:1});
)====="
  // params - rebuild the DOM ONLY on first load or when the param SET changes;
  // otherwise value-sync each row in place. The old unconditional innerHTML=''
  // rebuild every 3s poll destroyed the very input the user was typing into
  // (focus + in-progress value lost) - the field-QA "everything I type gets
  // deleted" bug (audit P1.1). Focused or dirty fields are never overwritten.
R"=====(
});
_try(()=>{
  if(!d.params)return;
  META={}; d.params.forEach(p=>META[p.key]=p);
  const host=$('params');
  const psig=d.params.map(p=>p.key).join();
  if(host.dataset.sig!==psig){
    host.dataset.sig=psig; host.innerHTML='';
    d.params.forEach(p=>host.appendChild(paramRow(p)));
  } else d.params.forEach(p=>{
    const i=$('p_'+p.key);
    if(i&&document.activeElement!==i&&!i.dataset.dirty&&String(i.value)!==String(p.value))i.value=p.value;
    const e=$('eff_'+p.key); if(e)e.innerHTML=effHtml(p);
  });
});
}

)====="
// Copy buttons. A browser gives a page the clipboard only over https or on localhost; a device at home is reached
// over plain http, where these buttons did nothing at all. There the older way still copies; if neither does, say so.
R"=====(
function _copy(t,said){
  const old=()=>{const a=document.createElement('textarea');a.value=t;a.style.cssText='position:fixed;top:0;opacity:0';
    document.body.appendChild(a);a.select();const ok=document.execCommand('copy');a.remove();if(!ok)throw 'refused';};
  return (navigator.clipboard?navigator.clipboard.writeText(t).catch(old):Promise.resolve().then(old))
    .then(()=>toast(said)).catch(()=>toast("Couldn't copy. Select it instead.",6000));
}
let _toastT;
function toast(msg,ms){const t=$('toast'); if(!t)return; t.textContent=msg||'Saved';
  t.classList.add('show'); clearTimeout(_toastT); _toastT=setTimeout(()=>t.classList.remove('show'),ms||1400);}

)====="
// ---- Shared confirm/prompt modal (CUM-266) ---------------------------------
// The app's own styled dialog, replacing the native browser popups. A styled
// modal cannot block the thread the way the native calls do, so this is async:
// callers chain .then(). uiConfirm/uiAlert resolve to true/false; uiPrompt
// resolves to the typed string, or null when dismissed. One modal element is
// reused. If the modal DOM is somehow absent, it fails closed (the destructive
// path is cancelled) rather than silently proceeding.
R"=====(
var _mSettle=null;
function _openModal(o){
  var ov=$('modalOv');
  if(!ov)return Promise.resolve(o.kind==='alert'?true:(o.kind==='prompt'?null:false));
  if(_mSettle)_mSettle();   // a dialog still open is settled as cancelled first
  return new Promise(function(res){
    $('modalTitle').textContent=o.title||'';
    var body=$('modalBody'); body.innerHTML='';
    String(o.body||'').split('\n\n').forEach(function(para){
      var p=document.createElement('p');
      para.split('\n').forEach(function(ln,i){ if(i)p.appendChild(document.createElement('br')); p.appendChild(document.createTextNode(ln)); });
      body.appendChild(p);
    });
    (o.pick||[]).forEach(function(x){ var b=document.createElement('button'), s=document.createElement('span');
      b.type='button'; b.className='mpick'; b.textContent=x[1]; s.textContent=x[2]; b.appendChild(s);
      b.disabled=x[0]===o.value; b.onclick=function(){ finish(x[0]); }; body.appendChild(b); });
    var isPrompt=(o.kind==='prompt'), isAlert=(o.kind==='alert');
    var inp=$('modalInput'); inp.style.display=isPrompt?'':'none'; inp.value=o.value||'';
    if(isPrompt&&o.placeholder)inp.placeholder=o.placeholder; else inp.removeAttribute('placeholder');
    var ok=$('modalOk'), cancel=$('modalCancel');
    ok.textContent=o.ok||'Confirm'; ok.className=o.danger?'danger':''; ok.style.display=o.pick?'none':'';
    cancel.textContent=o.cancel||'Cancel'; cancel.style.display=isAlert?'none':'';
)====="
    // Type-to-confirm: OK stays disabled until the input matches the word,
    // case-insensitively (the caller re-checks the same way), so a lowercase
    // entry is accepted just as the native prompt used to accept it.
R"=====(
    var alt=$('modalAlt'); alt.hidden=!o.alt; alt.textContent=o.alt||''; alt.disabled=false;
    var gate=function(){ if(o.confirmWord)ok.disabled=(inp.value.trim().toUpperCase()!==o.confirmWord.toUpperCase());
      else if(o.valid)ok.disabled=alt.disabled=!o.valid.test(inp.value.trim()); };
    var done=false;
    var finish=function(val){ if(done)return; done=true;
      ov.classList.remove('show'); document.removeEventListener('keydown',onKey,true);
      ok.onclick=cancel.onclick=alt.onclick=inp.oninput=_mSettle=null; res(val); };
    _mSettle=function(){ finish(o.esc!==undefined?o.esc:cancelVal()); };
    var okVal=function(){ return isPrompt?inp.value:true; };
    var cancelVal=function(){ return isPrompt?null:false; };
    function onKey(e){
      if(e.key==='Escape'){ e.preventDefault(); finish(o.esc!==undefined?o.esc:cancelVal()); }
      else if(e.key==='Enter'){ var a=document.activeElement; if(a!==cancel&&a!==alt&&!ok.disabled){ e.preventDefault(); finish(okVal()); } }
      else if(e.key==='Tab'){
)====="
        // Keep focus inside the dialog (native confirm/prompt did), so Tab can't
        // reach the controls behind the dimmed overlay.
R"=====(
        var f=[].slice.call(body.querySelectorAll('button')).concat(inp,alt,cancel,ok).filter(function(el){return el&&el.offsetParent!==null&&!el.disabled;});
        if(!f.length)return;
        var first=f[0], last=f[f.length-1], a=document.activeElement;
        if(e.shiftKey&&a===first){ e.preventDefault(); last.focus(); }
        else if(!e.shiftKey&&a===last){ e.preventDefault(); first.focus(); }
      }
    }
    ok.onclick=function(){ if(!ok.disabled)finish(okVal()); };
    cancel.onclick=function(){ finish(cancelVal()); };
    alt.onclick=function(){ if(!alt.disabled)finish({alt:inp.value}); };
    inp.oninput=gate; ok.disabled=!!(o.confirmWord||o.pick); gate();
    document.addEventListener('keydown',onKey,true);
    ov.classList.add('show');
    (o.pick?cancel:isPrompt?inp:ok).focus();
  });
}
)====="
// body first, then an options object: {title, ok, cancel, danger, confirmWord,
// value, placeholder}. uiConfirm/uiAlert -> Promise<bool>; uiPrompt -> Promise<string|null>.
R"=====(
function uiConfirm(body,o){o=o||{};return _openModal({kind:'confirm',body:body,title:o.title,ok:o.ok||'Confirm',cancel:o.cancel,danger:o.danger,esc:o.esc});}
function uiAlert(body,o){o=o||{};return _openModal({kind:'alert',body:body,title:o.title,ok:o.ok||'OK'});}
function uiPrompt(body,o){o=o||{};return _openModal({kind:'prompt',body:body,title:o.title,ok:o.ok||'Confirm',cancel:o.cancel,danger:o.danger,value:o.value,placeholder:o.placeholder,confirmWord:o.confirmWord});}
)====="
// Sequential gate: run each step's confirm only when its cond is true, aborting
// on the first decline. Resolves true only if every needed confirm was accepted.
R"=====(
function uiConfirmAll(steps){
  return steps.reduce(function(p,s){ return p.then(function(ok){
    if(!ok)return false; if(!s.cond)return true; return uiConfirm(s.msg,s.opts||{}); }); },
    Promise.resolve(true));
}
)====="
// The Software update panel's What's new line: the notes of the release the device
// last saw, said as this version's or the update's.
R"=====(
function otaNotesText(d){
  if(!d.otaNotes)return '';
  const whose=(d.otaLatest&&d.otaLatest===d.fw)?'In this version: ':'In '+(d.otaLatest||'the update')+': ';
  return whose+d.otaNotes;
}
)====="
// ---- Timezone from this browser (QW5) ------------------------------------------
// Routines, reminders and each day's records follow the device's POSIX TZ (devTz),
// and a new device runs on UTC. The browser knows this computer's zone (Intl), so
// derive the POSIX rule from the browser's own clock: the standard and daylight
// offsets, and each change as month.week.weekday/time in the local time in force
// just before it. A change can be written several ways (the last Friday, the 4th
// Friday, the 4th Thursday at 26:00); the one kept is the first that matches the
// browser's real changes for this year and the next six, so a rule like "the Friday
// before the last Sunday" or "Saturday at 24:00" stays right in later years. Names
// come from Intl when it has a plain one (GMT, BST, PST), else the quoted numeric
// form (<+09>).
R"=====(
function _tzPad(n){return (n<10?'0':'')+n;}
)====="
// POSIX offset text from minutes WEST of UTC: 480 -> "8", -330 -> "-5:30".
R"=====(
function _tzOffStr(minWest){const a=Math.abs(minWest),h=Math.floor(a/60),m=a%60;
  return (minWest<0?'-':'')+h+(m?':'+_tzPad(m):'');}
function _tzOffAt(t){return -new Date(t).getTimezoneOffset();}   // minutes EAST of UTC at instant t
function _tzName(iana,t,offEast){
  for(const loc of ['en-US','en-GB']){
    try{const part=new Intl.DateTimeFormat(loc,{timeZone:iana||undefined,timeZoneName:'short'}).formatToParts(new Date(t))
        .find(x=>x.type==='timeZoneName');const n=part?part.value:'';
      if(/^[A-Za-z]{3,6}$/.test(n)&&(offEast===0||!/^(GMT|UTC)$/i.test(n)))return n;}catch(e){_quiet(e);}
  }
  const a=Math.abs(offEast);
  return '<'+(offEast<0?'-':'+')+_tzPad(Math.floor(a/60))+(a%60?_tzPad(a%60):'')+'>';
}
)====="
// The first whole minute in (a, b] whose offset differs from a's (a, b minute-aligned).
R"=====(
function _tzEdge(a,b){const o=_tzOffAt(a);
  while(b-a>60000){const m=a+Math.floor((b-a)/120000)*60000;if(_tzOffAt(m)===o)a=m;else b=m;}
  return b;}
)====="
// Every offset change in year y: [{t, from, to}] (minutes east).
R"=====(
function _tzChanges(y){
  const out=[],day=86400000;
  for(let t=Date.UTC(y,0,1);t<Date.UTC(y+1,0,1);t+=day){
    const a=_tzOffAt(t),b=_tzOffAt(t+day);
    if(a!==b)out.push({t:_tzEdge(t,t+day),from:a,to:b});
  }
  return out;
}
)====="
// When rule r ({m, w, d, mins}; w 5 = the last) fires in year y, at offset oldEast.
R"=====(
function _tzRuleAt(r,y,oldEast){
  const first=new Date(Date.UTC(y,r.m-1,1)).getUTCDay(), dim=new Date(Date.UTC(y,r.m,0)).getUTCDate();
  let dom=1+((r.d-first+7)%7)+7*(r.w-1);
  if(r.w===5)while(dom>dim)dom-=7;
  return Date.UTC(y,r.m-1,dom)+r.mins*60000-oldEast*60000;
}
)====="
// The ways to write a change at instant t (offset oldEast before it): that day, or the
// day before at 24:00 and later; "last" before "Nth" where both describe the day.
R"=====(
function _tzCandidates(t,oldEast){
  const l=new Date(t+oldEast*60000), y=l.getUTCFullYear(), mo=l.getUTCMonth();
  const dom=l.getUTCDate(), mins=l.getUTCHours()*60+l.getUTCMinutes(), wd=l.getUTCDay();
  const dim=new Date(Date.UTC(y,mo+1,0)).getUTCDate(), out=[];
  for(const [dd,mm,dw] of [[dom,mins,wd],[dom-1,mins+1440,(wd+6)%7]]){
    if(dd<1)continue;
    if(dd+7>dim)out.push({m:mo+1,w:5,d:dw,mins:mm});
    out.push({m:mo+1,w:Math.ceil(dd/7),d:dw,mins:mm});
  }
  return out;
}
)====="
// The POSIX rule part for the change in year y into offset `to`, checked against the
// same change in the next six years (stopping at a year that has none).
R"=====(
function _tzRuleFor(y,to){
  const c=_tzChanges(y).find(x=>x.to===to);
  if(!c)return '';
  const later=[];
  for(let k=1;k<=6;k++){const x=_tzChanges(y+k).find(z=>z.to===to);if(!x)break;later.push([y+k,x]);}
  const cands=_tzCandidates(c.t,c.from);
  const r=cands.find(r=>later.every(([yy,x])=>_tzRuleAt(r,yy,x.from)===x.t))||cands[0];
  return 'M'+r.m+'.'+r.w+'.'+r.d+(r.mins===120?'':'/'+Math.floor(r.mins/60)+(r.mins%60?':'+_tzPad(r.mins%60):''));
}
)====="
// {iana, posix} for this browser's zone, or null when the browser has no Intl.
R"=====(
function tzFromBrowser(now){
  let iana='';
  try{iana=Intl.DateTimeFormat().resolvedOptions().timeZone||'';}catch(e){_quiet(e);return null;}
  const y=(now||new Date()).getFullYear(), t0=Date.UTC(y,0,1), t6=Date.UTC(y,6,1);
  const jan=_tzOffAt(t0), jul=_tzOffAt(t6), std=Math.min(jan,jul), dst=Math.max(jan,jul);
  const tStd=std===jan?t0:t6, tDst=std===jan?t6:t0;
  const base=_tzName(iana,tStd,std)+_tzOffStr(-std);
  if(std===dst)return {iana,posix:base};
  const start=_tzRuleFor(y,dst), end=_tzRuleFor(y,std);
  if(!start||!end)return {iana,posix:base};   // no clean yearly change: standard time only
  return {iana,posix:base+_tzName(iana,tDst,dst)+(dst-std===60?'':_tzOffStr(-dst))+','+start+','+end};
}
)====="
// "YYYY-MM-DD HH:MM" in this browser's local time: the shape of the device's clock.local.
R"=====(
function _tzLocalStr(ms){const d=new Date(ms);
  return d.getFullYear()+'-'+_tzPad(d.getMonth()+1)+'-'+_tzPad(d.getDate())+' '+_tzPad(d.getHours())+':'+_tzPad(d.getMinutes());}
)====="
// Whether the device's local time is this computer's local time at the same instant
// (the old drift hint compared UTC epochs, which always agree once synced, so it could
// never catch a wrong timezone).
R"=====(
function tzMatchesBrowser(c){return !!(c&&c.local)&&_tzLocalStr(c.epoch*1000)===c.local;}
)====="
// The device takes a change at once and applies it a moment later (Cloud access in its relay, the battery in its main
// loop). _until reads the state until it shows what was asked for, after 1 s and then every 2 s (or every `gap` ms), for
// ms at most, and the page says "done" only then (lane E2-PAGE1).
// _again: a read that failed is asked for again after 6 s, or once the sub-tab or pane that holds e (an element or its
// id) shows. What a timer reads anyway (state, settings, Telegram) needs none.
R"=====(
const LATE='late';
function _again(e,f){clearTimeout(f.t);f.t=setTimeout(()=>($(e)||e).closest('[id*=pane-]').offsetParent&&canPoll()?f():_again(e,f),6000);}
function _until(is,ms,gap){
  const end=Date.now()+ms;
  return new Promise((ok,no)=>{
    const ask=()=>{const g=_wg;fetch('/api/state').then(jok).then(d=>{if(_fresh(g))applyState(d);return is(d);}).catch(()=>false)
      .then(yes=>yes?ok():Date.now()>end?no(LATE):setTimeout(ask,gap||2000));};
    setTimeout(ask,gap||1000);});
}
function loadState(){if(!canPoll())return;const g=_wg,t=Date.now();fetch('/api/state').then(jok).then(d=>{_away(0);if(_fresh(g))applyState(d);}).catch(e=>{if(e!==401&&(HOSTED||e!==CARD_BUSY))_away(t);});}
)====="
// The device went away while the page is open: after about 15 s without an answer one line on every screen says so and
// from when the figures are, until the next answer. A restart, an update or an erase that the person started (_leaves)
// is no surprise and gets none for five minutes.
R"=====(
let _seenAt=0,_lostAt=0,_leftAt=0;
function _leaves(){_leftAt=Date.now();}
function _away(from){
  const a=$('away'),now=Date.now();
  if(!from){_seenAt=now;_lostAt=0;a.hidden=true;return;}
  _lostAt=_lostAt||from;
  a.hidden=!_seenAt||now-_lostAt<15000||now-_leftAt<300000;
  if(!a.hidden)a.textContent='No answer from '+connDev()+'. What you see is from '+new Date(_seenAt).toTimeString().slice(0,5)+'. Trying again.';
}
)====="
// Poll /api/state until an OTA check settles to a definitive otaResult, so the
// "Check for updates" verdict is read from the SAME field the panel shows and
// can never disagree with it (CUM-249). Resolves {result,latest}; if the check
// is still running after the budget, resolves result:'pending' so the caller can
// honestly say "still checking" rather than guess a verdict.
R"=====(
)====="
// E2-Z65: the check settled with no image for this device's release type: say what is the case and the way.
R"=====(
function otaNoImageMsg(type){
  return 'No update for this device\'s release type ('+(type||'not set')+'). To install one, connect it to a computer with a USB cable and open docs.cumulo-nimbus.ai/flash in Chrome or Edge. That install starts the device\'s settings over.';
}
function pollOtaResult(tries){
  tries=(tries==null)?15:tries;
  var again=()=>(tries<=0)?{result:'pending',latest:''}
    :new Promise(rs=>setTimeout(rs,700)).then(()=>pollOtaResult(tries-1));
  return fetch('/api/state').then(r=>r.json()).then(d=>{
    var res=d.otaResult||'';
    if(res&&res!=='pending')return {result:res,latest:d.otaLatest||'',noImage:!!d.otaNoImage,type:d.otaType||''};
    return again();                 // still checking - wait and re-read
)====="
// transient blip - retry within the budget
R"=====(
  }).catch(again);
}
)====="
// The setup-AP password + auth token are OFF /api/state (secrets); fetch them
// from the token-gated /api/connect only when the Connectivity tab is opened.
// The fetch shim attaches the token to every request, GETs included.
// Unauthenticated -> 401 -> show a "scan the QR" hint.
R"=====(
function loadConnect(){
  fetch('/api/connect')
   .then(r=>r.ok?r.json():Promise.reject(r.status))
   .then(c=>{
     if($('cxName'))$('cxName').textContent=c.name||'Nimbus';
     if($('cxApSsid'))$('cxApSsid').textContent=c.apSsid||'';
     if($('cxApPass'))$('cxApPass').textContent=c.apPass||'';
     if($('cxToken'))$('cxToken').textContent=c.token||'';
)====="
     // Access token also shown in Device → identity (owner ask); click to copy.
R"=====(
     if($('idToken')){$('idToken').textContent=c.token||'-';
       $('idToken').onclick=()=>{if(c.token)_copy(c.token,'Sign-in code copied');};}
)====="
     // Every address links to ITSELF. This used to render one link labelled with the
     // mDNS name whose href was the raw-IP URL, so clicking "nimbus.local" signed you in
     // at the IP origin and the name kept asking for the token forever (the token is
     // stored per origin). Each address carries its own one-time ?c= sign-in code
     // (exchanged for the token over POST), so either one signs in with one click.
R"=====(
     if($('cxLan')&&(c.url||c.mdnsUrl)){
       const link=(href,label)=>'<a class=act href="'+href+'" target=_blank rel=noopener>'+label+'</a>';
       const parts=[];
       if(c.mdnsUrl&&c.mdns)parts.push(link(c.mdnsUrl,c.mdns));
       if(c.url)parts.push(link(c.url,c.ip||c.apIp||'this device'));
       $('cxLan').innerHTML=parts.join(' <span class=fsep>&middot;</span> ');
)====="
       // Copy affordance for the reach address (proposal §1): the plain mDNS name, else
       // the IP - what an owner types to get back, without the sign-in query string.
R"=====(
       const cb=$('cxLanCopy'), addr=c.mdns||c.ip||c.apIp||'';
       if(cb&&addr){cb.style.display='';cb.onclick=()=>_copy(addr,'Address copied');}
     }
)====="
     // Bluetooth (Notifier link) state
R"=====(
     if($('btState'))$('btState').textContent=c.bleOn?(c.bleConn?'on · a device is connected':'on · advertising'):'off (Notifier mode only)';
     if($('btBonds'))$('btBonds').textContent=(c.bleBonds||0)+' paired'+((c.bleBonds||0)?' · pairing survives restart':'');
     if($('btMac'))$('btMac').textContent=c.bleMac||'-';
   })
   .catch(()=>{const h='🔒 Scan the Sign-in QR on the device';
     if($('cxApPass'))$('cxApPass').textContent=h;
     if($('cxToken'))$('cxToken').textContent=h;});
}
)====="
// Forget all BLE bonds (Connectivity → Bluetooth) - every paired device must re-pair.
R"=====(
(function(){const b=$('btForget'); if(!b)return; b.onclick=()=>{
  uiConfirm('Forget all paired devices?\n\nEach computer pairs again automatically the next time its broker connects.',{ok:'Forget Devices',danger:true}).then(ok=>{ if(!ok)return;
  fetch('/api/ble/forget',{method:'POST'}).then(r=>r.ok?r.json():Promise.reject(r.status)).then(()=>{
    toast('Bluetooth pairings cleared'); if(typeof loadConnect==='function')loadConnect();
  }).catch(()=>toast('Couldn\'t forget pairings - try again'));});};
})();
)====="
// Rotate the auth token: POST /api/token/regen (authenticated with the current token),
// then persist the NEW token locally so THIS browser stays in; every other browser 401s
// on its next call and gets the identify gate.
R"=====(
(function(){const b=$('regenTok'); if(!b)return; b.onclick=()=>{
  uiConfirm('Generate a new device sign-in code?\n\nEvery browser is signed out except this one. Scan the new Sign-in QR on each other device.',{ok:'Generate Code'}).then(ok=>{ if(!ok)return;
  fetch('/api/token/regen',{method:'POST'}).then(jok).then(o=>{
    if(o&&o.token){setTok(o.token);
      if($('cxToken'))$('cxToken').textContent=o.token;
      toast('New token set');}
  }).catch(e=>{if(hasServerText(e))failToast(e);else toast('Couldn\'t generate a token - try again');});});};
})();
)====="
// Erase storage: type-to-confirm SD wipe (keeps config, keeps the token, so no
// localStorage cleanup needed - the device reboots on the same network).
R"=====(
(function(){const b=$('sdReset'); if(!b)return; b.onclick=()=>{
  uiPrompt('Erase all stored data on the SD card?\n\nThis deletes every memory, all conversation history, saved files, and media. Wi-Fi, keys, and settings are kept. The device restarts.\n\nType ERASE STORAGE to confirm:',{ok:'Erase Storage',danger:true,confirmWord:'ERASE STORAGE',placeholder:'ERASE STORAGE'}).then(p=>{
  if(p===null)return;
  if(p.trim().toUpperCase()!=='ERASE STORAGE'){toast('Not erased - the phrase didn\'t match');return;}
  const fd=new FormData();fd.append('confirm','ERASE STORAGE');
  fetch('/api/sdreset',{method:'POST',body:fd}).then(async r=>{const j=await r.json().catch(()=>({}));
    if(!r.ok){const w=j.message||j.error;if(w)uiAlert(w);else toast('Couldn\'t erase - try again');return;}
    _leaves();toast('Erasing storage - the device is restarting');})
    .catch(()=>toast('Couldn\'t erase - try again'));});};
})();
)====="
// Factory reset: type-to-confirm, then POST the exact confirm phrase the device requires.
R"=====(
(function(){const b=$('factoryReset'); if(!b)return; b.onclick=()=>{
  const alsoSd=$('factoryEraseSd')&&$('factoryEraseSd').checked;
)====="
  // CUM-514 (L20 docs audit): memory lives in storage, which this reset erases
  // ONLY with the box ticked - the sentence follows the box.
R"=====(
  uiPrompt('Erase all content and settings?\n\nThis removes Wi-Fi, API keys, the Telegram list, Bluetooth pairings, the device name, and the device sign-in code, then restarts into first-time setup as a fresh device.'+(alsoSd?'\n\nStorage is erased too: memories, conversation history, saved files, routines and logs (up to a minute).':'\n\nMemories, conversation history and saved files are kept. To remove them too, tick Also erase storage.')+'\n\nType FACTORY RESET to confirm:',{ok:'Factory Reset',danger:true,confirmWord:'FACTORY RESET',placeholder:'FACTORY RESET'}).then(p=>{
  if(p===null)return;
  if(p.trim().toUpperCase()!=='FACTORY RESET'){toast('Not reset - the phrase didn\'t match');return;}
  const fd=new FormData();fd.append('confirm','FACTORY RESET');fd.append('eraseSd',alsoSd?'1':'0');
  fetch('/api/factory-reset',{method:'POST',body:fd}).then(r=>r.ok?r.json():Promise.reject(r.status)).then(()=>{
)====="
    // The erase wipes this device's auth token, so our stored one is now stale -
    // drop it so we don't 401-loop against the old token when it reboots into the
    // setup AP + onboarding wizard (which re-issues a fresh token via the captive
    // portal / GET /?t=).
R"=====(
    _memTok='';try{localStorage.removeItem('nimbusTok');}catch(e){_quiet(e);}
    _over('resetScreen','Device is resetting…','Everything has been erased and the device is restarting into first-time setup. '+
      'Reconnect to its <b>&ldquo;…-setup&rdquo;</b> Wi-Fi network to run the setup wizard.');
  }).catch(st=>toast(st===409?'Couldn\'t erase - reseat the SD card':'Reset failed - try again'));});};
})();
)====="
// The device goes down (restart, power off, reset): one screen over the whole page says so, and the timers stop. The page
// stays under it, out of reach, so an answer that is still on its way finds the elements it draws into (lane E2-PAGE1:
// replacing the body made every late answer fail).
R"=====(
function _over(id,title,text){
  _authPaused=true;
  [...document.body.children].forEach(e=>{e.inert=true;});
  document.documentElement.style.overflow='hidden';
  document.body.insertAdjacentHTML('beforeend','<div id='+id+' style="position:fixed;inset:0;z-index:10000;overflow-y:auto;background:var(--bg);color:var(--ink);text-align:center;padding:18vh 20px 20px"><div style="max-width:460px;margin:0 auto">'+
    '<img src=/logo.svg style="width:52px;height:52px"><h2 style="margin:14px 0 8px">'+title+'</h2><p style="color:var(--ink2);line-height:1.5">'+text+'</p></div></div>');
}
)====="
// Restart (CUM-270): styled confirm, POST /api/restart (token-gated, deferred on
// the device to the main task), then an honest interstitial that polls /api/state
// until the device answers and reloads. Bound to the Home quick action, the
// Settings > Power row, and the battery-monitor "Restart now" hint.
R"=====(
function doRestart(){
  uiConfirm('Restart the device?\n\nIt restarts and reconnects on its own in about a minute. Nothing is erased.',{ok:'Restart'}).then(go=>{
    if(!go)return;
    fetch('/api/restart',{method:'POST'}).then(r=>r.ok?r.json():Promise.reject(r.status)).then(()=>{
      _over('restartScreen','Restarting','It reconnects on its own in about a minute. This page returns when it is back.');
      let tries=0; const ping=()=>{ tries++;
        fetch('/api/state',{cache:'no-store'})
          .then(r=>{ if(r.ok) location.reload(); else throw 0; })
          .catch(()=>{ if(tries<60) setTimeout(ping,2000);
            else{const s=$('restartScreen'); if(s)s.querySelector('p').textContent='Still reconnecting - reload the page once the device is back.'; } }); };
      setTimeout(ping,5000);   // let the restart begin before polling
    }).catch((e)=>toast(e===401?'Sign in required':'Couldn\'t restart - try again'));
  });
}

)====="
// Power off (CUM-224 flow, restated behind the styled modal per CUM-270): POST
// /api/poweroff, then an honest offline interstitial. The device goes to deep
// sleep, so the page cannot poll it back - it covers itself with a clear "it
// is asleep" screen. The wake copy follows the response's tapWakes. Bound to the
// Settings > Power row and the Home quick action.
R"=====(
function doPowerOff(){
  uiConfirm('Power the device off?\n\nIt saves everything and goes to sleep. Touch models wake when you tap the screen; others wake when you reconnect power.',{ok:'Power Off',danger:true}).then(go=>{
    if(!go)return;
    fetch('/api/poweroff',{method:'POST'}).then(r=>r.ok?r.json():Promise.reject(r.status)).then((j)=>{
      const wake=(j&&j.tapWakes)?'Tap its screen to wake it.':'Reconnect its power to turn it back on.';
      _over('sleepScreen','The device is off','The screen is off and the device is asleep. '+wake);
    }).catch((e)=>toast(e===401?'Sign in required':'Couldn\'t power off - try again'));
  });
}
(function(){
  ['powerOff','homePowerOff'].forEach(id=>{const b=$(id); if(b)b.onclick=doPowerOff;});
  ['homeRestart','deviceRestart','battRestart'].forEach(id=>{const b=$(id); if(b)b.onclick=doRestart;});
})();
)====="
// Full-card format (CUM-15): its own typed confirm, distinct from Erase Storage.
// E2-F1: what a Format card did, in the device's own words (files.formatNote, nimbus/sys/card_format.h), served on the
// first boot after the format or, for a request refused before anything, until the next restart. Shown even when
// Format Card is hidden (the card does not open).
R"=====(
function _sdFormatNote(f){const el=$('sdFormatNote'); if(!el)return;
  const t=f&&f.format&&f.formatNote; el.style.display=t?'block':'none'; if(!t)return;
  if(el.textContent!==t)el.textContent=t; el.style.color=f.formatCrit?'var(--crit)':'';}
(function(){const b=$('sdFormat'); if(!b)return; b.onclick=()=>{
  uiPrompt('Reformat the entire SD card?\n\nThis erases the WHOLE card, not just the assistant\'s data. Use it only if the card is corrupted. The device restarts. This can take a few minutes.\n\nType FORMAT CARD to confirm:',{ok:'Format Card',danger:true,confirmWord:'FORMAT CARD',placeholder:'FORMAT CARD'}).then(p=>{
  if(p===null)return;
  if(p.trim().toUpperCase()!=='FORMAT CARD'){toast('Not formatted - the phrase didn\'t match');return;}
  const fd=new FormData();fd.append('confirm','FORMAT CARD');
  fetch('/api/sdformat',{method:'POST',body:fd}).then(r=>r.json().then(j=>({ok:r.ok,j})))
    .then(({ok,j})=>{ if(ok){_leaves();toast('Formatting the SD card');}
      else{toast('Couldn\'t format the card'); if(j&&j.error)_sdFormatNote({format:j.refused||'refused',formatNote:j.error,formatCrit:false});} })
    .catch(()=>toast('Couldn\'t format - try again'));});};
})();
)====="
// --- Local Loops ---
R"=====(
)====="
// A change of a routine or a wake-up waits while an answer runs (contract B6: "queued" in /api/wakeups, the header
// X-Nimbus-Queued on the list of routines). _queued says so in the status line `id` and reads again every 3 s; once
// nothing waits, the line says again what it said before, which is true by then. Between two answers the device needs
// about a second: the first read only asks again.
R"=====(
const QUEUED='Applies when the current answer is done.',_waits={};
function _queued(id,on,load){
  const w=_waits[id]||(_waits[id]={n:0}),e=$(id),told=e.textContent===QUEUED;
  clearTimeout(w.t);
  if(!on){if(told)fbState(id,w.was[0]||'idle',w.was[1]);w.n=0;return;}
  if(w.n++&&!told){w.was=[e.getAttribute('data-fb'),e.textContent];fbState(id,'pending',QUEUED);}
  w.t=setTimeout(()=>{if($('loopList').offsetParent!==null&&canPoll())load();},w.n>1?3000:1000);
}
)====="
// What was pressed and does not show yet: the rows whose change waits (_lpHeld), and the routine a person just made
// (_lpNew). "Created" is said once the list has it, and only then the form is empty again.
R"=====(
let _lpHeld={},_lpNew=null,_lpIds=[];
function _lpMade(list,waits){
  const n=_lpNew;
  if(list.some(l=>!n.ids.includes(l.id)&&!l.byAgent)){_lpNew=null;fbState('lpMsg','ok','Created');
    [['lpName',n.name],['lpPrompt',n.prompt]].forEach(([i,v])=>{if($(i).value.trim()===v)$(i).value='';});}
  else if(!waits){_lpNew=null;fbState('lpMsg','error','The routine was not created. Look at the list above, then try again.');}
  else fbState('lpMsg','pending',QUEUED);
  $('lpCreate').disabled=!!_lpNew;
}
const _lpAll={},_days=m=>m?'every '+['Sun','Mon','Tue','Wed','Thu','Fri','Sat'].filter((d,i)=>m>>i&1).join(', '):'';
function loadLoops(){
  const el=$('loopList'); if(!el)return;
  const esc=s=>(s||'').replace(/[<>&]/g,c=>({'<':'&lt;','>':'&gt;','&':'&amp;'}[c]));
)====="
// what was pressed after this read began is not in its answer
R"=====(
  let waits;const asked=_lpNew,held=Object.keys(_lpHeld);
  fetch('/api/loops').then(r=>{if(!r.ok)return jok(r);waits=r.headers.get('X-Nimbus-Queued')==='1';_queued('loopMsg',waits,loadLoops);return r.json();}).then(list=>{
    if(!waits)held.forEach(i=>delete _lpHeld[i]);
    if(asked&&asked===_lpNew)_lpMade(list,waits);_lpIds=list.length?list.map(l=>l.id):[];
    if(!list.length){el.innerHTML='<span class=hint>No routines yet - create one below, or ask in chat.</span>';return;}
    const fmtIn=s=>{if(s<=0)return 'due';if(s<3600)return 'in '+Math.round(s/60)+'m';
      if(s<172800)return 'in '+Math.round(s/3600)+'h';return 'in '+Math.round(s/86400)+'d';};
    el.innerHTML='<table class="stk loopt"><tbody>'+list.map(l=>{
      let sched=l.kind==='interval'?('every '+Math.round(l.everySec/60)+'m'):
        (l.kind==='once'?'one-time wakeup':((l.kind==='weekly'&&_days(l.weekMask)||l.kind)+' '+(l.at||'')));
)====="
      // why (from the device) is the authoritative block reason (no clock synced,
      // a governor cap, rate limit, or a paused-with-reason); empty = firing or
      // simply scheduled, so we show the next-run countdown instead.
R"=====(
      const CK=window.CLOCK;
      if(l.enabled&&!l.why&&l.nextRun>0&&CK&&CK.synced)sched+='<br><span class=hint>'+fmtIn(l.nextRun-CK.epoch)+'</span>';
      const pend=l.byAgent&&!l.approved;
      const LASTRUN={ok:'worked',fail:'didn\'t finish',skipped:'skipped',none:'not run yet',paused:'paused'};
      const lr=l.lastResult||'ok';
      const status=pend?'<b style="color:#e5a">pending approval</b>':(l.why?'<span class=hint>'+esc(l.why)+'</span>':esc('Last run: '+(LASTRUN[lr]||lr)));
      const btns=_lpHeld[l.id]?'<button disabled>Waiting</button>':pend
        ?'<button data-act=approve data-id="'+l.id+'">Approve</button><button class=quiet data-act=delete data-id="'+l.id+'">Decline</button>'
        :(l.enabled?'<button data-act=pause data-id="'+l.id+'">Pause</button>':'<button data-act=resume data-id="'+l.id+'">Resume</button>')+(l.reserved?'':'<button class=del data-act=delete data-id="'+l.id+'">Delete</button>');
      const tx=l.prompt||'',cut=!pend&&tx.length>90&&!_lpAll[l.id];   // what waits for a yes is there to be read whole
      return '<tr><td><b>'+esc(l.name)+'</b><br><span class=hint>'+esc(cut?tx.slice(0,64)+'... ':tx)+(cut?'<a href="#" class=act data-all="'+l.id+'">Show All</a>':'')+'</span></td><td>'+sched+'</td><td>'+status+'<br><span class=hint>Ran '+(l.firesToday||0)+' time'+((l.firesToday||0)===1?'':'s')+' today</span></td><td class=end><div class=btns>'+btns+'</div></td></tr>';
    }).join('')+'</tbody></table>';
    el.querySelectorAll('a[data-all]').forEach(a=>a.onclick=()=>{const l=list.find(x=>String(x.id)===a.dataset.all);_lpAll[l.id]=1;a.parentElement.textContent=l.prompt;return false;});
    el.querySelectorAll('button[data-act]').forEach(b=>b.onclick=()=>{
      const fd=new FormData(); fd.append('action',b.dataset.act); fd.append('id',b.dataset.id);
)====="
      // nimbusd answers {"ok":false} when the id no longer exists (a stale row,
      // the same honest no-op the wake-up card surfaces); the device always
      // stages ok:true. Either way the list reloads to the truth, but a no-op
      // or a failed request must say so, where the finger was (A4, A+3).
R"=====(
      const go=()=>{b.disabled=true;fbState('loopMsg','idle');
      fetch('/api/loops',{method:'POST',body:fd}).then(jok).then(x=>{
        if(x&&x.ok===false)_lpSay('That routine is no longer available. The list is up to date.');else _lpHeld[b.dataset.id]=1;
      }).catch(e=>{b.disabled=false;_lpSay(saveFailText(e,'Couldn\'t change the routine. Try again.'));}).then(()=>setTimeout(loadLoops,500));};
      if(!b.classList.contains('del'))return go();   // Decline is an answer already
      uiConfirm('Delete the routine "'+((list.find(l=>String(l.id)===b.dataset.id)||{}).name||b.dataset.id)+'"?',{ok:'Delete Routine',danger:true}).then(ok=>{if(ok)go();});
    });
  }).catch(()=>{el.innerHTML='<span class=hint>Couldn\'t load routines. Trying again.</span>';if(_waits.loopMsg&&_waits.loopMsg.n)_queued('loopMsg',true,loadLoops);else _again(el,loadLoops);});
}
function _lpSay(t){fbState('loopMsg','error',t);toast(t,6000);}
)====="
// ---- Wake-ups (CUM-72, N2 /api/wakeups) ------------------------------------
// Default silent-allow; "ask me first" surfaces at most ONE pending approval as a single
// yes/no card. The device's contract (CUM-514): GET answers {approvalMode:"ask"|"auto",
// quietEnd:<minute of day>, wakeups:[{id,name,note,enabled,pending,inSec}]}; POST takes
// action=mode&value=ask|auto, action=quiet_end&value=HH:MM, or action=approve|cancel&id=<id>.
R"=====(
function wkIn(s){if(s==null)return '';const m=Math.round(s/60);
  return m<1?'in under a minute':(m<120?'in ~'+m+' min':'in ~'+Math.round(m/60)+' h');}
)====="
// GATE2: a 200 body of {"ok":false} is the server's honest no-op (a stale row:
// the wake-up already fired or was removed between the page's GET and the
// click). jok() only guards the HTTP status, so the seam itself rejects - no
// caller can render a success state for a no-op.
R"=====(
const WK_GONE='gone';
function wkPost(body){return fetch('/api/wakeups',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams(body).toString()}).then(jok).then(j=>((j&&j.ok===false)?Promise.reject(WK_GONE):j));}
)====="
// The two settings are wired at once, not by the first answer: a choice made before it arrives is sent too.
R"=====(
)====="
// the line that spoke last; the two settings have been shown once
R"=====(
let _wkSaid='wkMsg',_wkDrawn=false;
function _wkRead(id){_wkSaid=id;setTimeout(loadWakeups,400);}
function wkSave(action,value,said){run({status:'wkMsg',pending:'Saving…',work:()=>wkPost({action:action,value:value}),ok:()=>{_wkRead('wkMsg');return said;},
  error:e=>e===WK_GONE?(_wkRead('wkMsg'),'That save did not apply - try again.'):saveFailText(e)});}
$('wkPolicy').onchange=()=>{const v=$('wkPolicy').value;wkSave('mode',v,v==='ask'?'Ask me first - new wake-ups wait for approval.':'Wake-ups run silently.');};
$('wkQuietEnd').onchange=()=>{const v=$('wkQuietEnd').value;wkSave('quiet_end',v,'Quiet hours now end at '+v+'.');};
function loadWakeups(){
  const sel=$('wkPolicy'); if(!sel)return;
  fetch('/api/wakeups').then(r=>r.ok?r.json():Promise.reject(r.status)).then(d=>{
)====="
    // While a change waits, the answer still holds the old settings: what the owner chose stays on the screen.
R"=====(
    if(loadWakeups.bad)fbState('wkMsg','idle');loadWakeups.bad=0;
    _waiting('wk',false);const show=!d.queued||!_wkDrawn;_wkDrawn=true;
    if(d.queued)_queued(_wkSaid,true,loadWakeups);else ['wkMsg','wkPendMsg'].forEach(id=>_queued(id,false));
    if(show&&document.activeElement!==sel)sel.value=d.approvalMode==='ask'?'ask':'auto';
)====="
    // Quiet hours end (owner design 9/11 Nov): self-wakeups fire at this minute.
R"=====(
    const qe=$('wkQuietEnd');
    if(qe){
      if(show&&document.activeElement!==qe&&typeof d.quietEnd==='number'){
        const mm=Math.max(0,Math.min(1439,d.quietEnd|0));
        qe.value=String(Math.floor(mm/60)).padStart(2,'0')+':'+String(mm%60).padStart(2,'0');
      }
    }
    const items=(d.wakeups||[]).filter(w=>w);
)====="
    // A single pending approval card (never a loop): only the FIRST pending item.
R"=====(
    const p=items.find(w=>w.pending), box=$('wkPending');
    if(box){
      if(p){box.style.display='block';
        $('wkPendLabel').textContent=p.name||'A new wake-up';
        $('wkPendWhen').textContent=(p.inSec!=null?('When: '+wkIn(p.inSec)+'. '):'')+(p.note||'The assistant wants to follow up later.');
        const act=(a,word,msg)=>run({status:'wkPendMsg',pending:msg,
          work:()=>wkPost({action:a,id:p.id||''}),
          ok:()=>{_wkRead('wkPendMsg');return a==='approve'?'Approved.':'Declined.';},
          error:e=>{if(e===WK_GONE){_wkRead('wkPendMsg');return 'That wake-up is no longer pending - the list is up to date.';}
            return saveFailText(e,'Couldn\'t '+word+' - try again.');}});
        $('wkApprove').onclick=()=>act('approve','approve','Approving…');
        $('wkDeny').onclick=()=>act('cancel','decline','Declining…');
      } else box.style.display='none';
    }
    const list=$('wkList');
    if(list){const live=items.filter(w=>w.enabled);
      list.innerHTML=live.length?('Scheduled: '+live.map(w=>_sEsc(w.name||'wake-up')+(w.inSec!=null?' ('+wkIn(w.inSec)+')':'')+(w.pending?' (waiting for approval)':'')).join(' &middot; ')):'No wake-ups scheduled.';}
  }).catch(()=>{const w=_waits[_wkSaid];if(w&&w.n)_queued(_wkSaid,true,loadWakeups);else{fbState('wkMsg','error','Couldn\'t load wake-ups. Trying again.');loadWakeups.bad=1;_again(sel,loadWakeups);}});
}
function initLoopForm(){
  const kind=$('lpKind'); if(!kind)return;
  const upd=()=>{$('lpEveryRow').style.display=kind.value==='interval'?'':'none';
    $('lpAtRow').style.display=kind.value==='interval'?'none':'';
    $('lpDaysRow').style.display=kind.value==='weekly'?'':'none';};
  kind.onchange=upd; upd();
  $('lpCreate').onclick=()=>{
    const name=$('lpName').value.trim(), prompt=$('lpPrompt').value.trim(), b=$('lpCreate');
    if(!name||!prompt){fbState('lpMsg','error','Add a name and what the routine should do.');return;}
    const sched={kind:kind.value};
    if(kind.value==='interval') sched.every_seconds=Math.max(300,(+$('lpEvery').value||360)*60);
    else{ sched.at=$('lpAt').value; if(kind.value==='weekly') sched.days=[...document.querySelectorAll('.lpday:checked')].map(c=>c.value); }
    if(sched.days&&!sched.days.length){fbState('lpMsg','error','Pick at least one day.');return;}
    const fd=new FormData(); fd.append('action','create'); fd.append('name',name);
    fd.append('prompt',prompt); fd.append('chatId',$('lpChat').value.trim());
    fd.append('schedule',JSON.stringify(sched));
    b.disabled=true;fbState('lpMsg','pending','Creating...');
    fetch('/api/loops',{method:'POST',body:fd}).then(jok).then(()=>{_lpNew={name:name,prompt:prompt,ids:_lpIds};setTimeout(loadLoops,500);})
      .catch(e=>{b.disabled=false;fbState('lpMsg','error',saveFailText(e,'Couldn\'t create the routine. Try again.'));});
  };
}
document.addEventListener('DOMContentLoaded',initLoopForm);
)====="
// Shared response guard: a 401 body is valid JSON, so jok() throws the status rather
// than let a false "Saved" toast. A 507 (CUM-479, settings storage full) and a 400
// (CUM-514, a refused value) keep the device's sentence for failToast and the inline
// status; a code ("bad_action") is not a sentence and is not shown. STORAGE_FULL_MSG
// mirrors nimbus::store::kStorageFullMessage for a body that did not parse.
R"=====(
const STORAGE_FULL_MSG='Couldn\'t save: device storage is full. Remove an unused provider key or connector and try again.';
let _saveErr='',_refuseErr='',_lastFail=0;
function refusalText(j){const s=j&&j.error;
  return(typeof s==='string'&&/^[A-Z]/.test(s)&&s.indexOf(' ')>0&&s.length<=300)?s:'';}
)====="
// What the device says for a person in a refusal: its message, or an error that is a sentence and not a code.
R"=====(
function _why(j){const e=String(j&&j.error||'');return j&&j.message||(e.indexOf(' ')>0?e:'');}
function jok(r){
  if(r.ok)return r.json();
)====="
// busy (503 + Retry-After): rejects with CARD_BUSY, defined below
R"=====(
  busyGuard(r);
  if(r.status===400)return r.json().catch(()=>({})).then(j=>{_refuseErr=refusalText(j);throw 400;});
  if(r.status!==507)return r.json().catch(()=>({})).then(j=>{if(!j||!j.message)throw r.status;_refuseErr=j.message;throw 400;});   // any other refusal that brings a sentence
  return r.json().catch(()=>({})).then(j=>{_saveErr=(j&&j.message)||STORAGE_FULL_MSG;throw 507;});
}
)====="
// Whether a failure carries the device's own sentence (storage full, a refusal).
R"=====(
function hasServerText(e){return e===507||(e===400&&!!_refuseErr);}
)====="
// The failure sentence for a status: storage-full and a refusal get the device's
// sentence, any other failure the caller's fallback.
R"=====(
function saveFailText(e,dflt){
  if(e==='timeout')return 'No answer in time. Reload to see what was stored.';
  if(e===507)return _saveErr||STORAGE_FULL_MSG;
  if(e===400&&_refuseErr)return _refuseErr;
  if(e===CARD_BUSY)return HOSTED?'The assistant is busy answering. Try again in a moment.':'Try again shortly - device busy';   // the card or memory, for a moment
  return dflt||'Couldn\'t save - try again';}
)====="
// For callers that only see apply()/orchApply()'s false: the last failure's text.
R"=====(
function lastFailText(dflt){return saveFailText(_lastFail,dflt);}
)====="
// ---- Busy answers (503 + Retry-After) ----------------------------------------------
// While a tool holds the SD card, or working memory is short, the device answers 503
// with Retry-After (card: {"error":"busy"}): "busy, retrying", never an error or an empty
// state. The last view stays, a busy note shows above it, and the load runs again after
// Retry-After. cardJson reads an answer like r.json() and jok() like itself, but a busy
// one rejects with CARD_BUSY. A 503 with no Retry-After is an answer, not busy.
R"=====(
const CARD_BUSY='card-busy';
let _busyMs=5000,_busyCard=true;
)====="
// A hosted instance answers any read during a turn with a plain 503: the same wait.
R"=====(
function isBusy(r){return r.status===503&&(HOSTED||!!r.headers.get('Retry-After'));}
function noteBusy(r){const s=parseInt(r.headers.get('Retry-After'),10);
  _busyMs=Math.min(Math.max(isNaN(s)?5:s,2),30)*1000;
  _busyCard=/json/.test(r.headers.get('Content-Type')||'');}
function busyGuard(r){if(isBusy(r)){noteBusy(r);throw CARD_BUSY;}return r;}
function cardJson(r){return busyGuard(r).json();}
function busyWhat(){return HOSTED?'The assistant is busy right now.':_busyCard?'The SD card is busy right now.':'The device is busy right now.';}
)====="
// The busy note for `anchor` (an id or a node): one line above it, or inside it when it
// is an empty card (a panel that never loaded); on while busy, gone once data arrives.
R"=====(
function _busyNoteOf(a){
  const f=a.firstElementChild,p=a.previousElementSibling;
  if(f&&f.classList.contains('cardbusy'))return f;
  return (p&&p.classList.contains('cardbusy'))?p:null;
}
function cardBusyNote(anchor,on){
  const a=(typeof anchor==='string')?$(anchor):anchor;if(!a||!a.parentNode)return;
  let n=_busyNoteOf(a);
  if(!on){if(n)n.remove();return;}
  if(!n){
    n=document.createElement('div');n.className='cardbusy fb-line';n.setAttribute('role','status');
    n.innerHTML='<span class=fb-dot></span><span class=fb-msg></span>';
    if(a.classList.contains('sec')&&!a.childNodes.length)a.appendChild(n);else a.parentNode.insertBefore(n,a);
  }
  n.lastChild.textContent=busyWhat()+' Retrying in a few seconds.';
}
)====="
// A loader's failure: a busy answer shows the note and runs `retry` once after
// Retry-After (one timer per key, so a polled loader never stacks timers; the newest
// retry wins, so a busy view the owner moved on from is not the one retried).
// True when it was busy. Any other failure of a loader (a function with a name) is asked for again by _again; a retry
// written in place belongs to what the person picked (one skill, one chat) and is theirs.
R"=====(
const _busyTimers={},_busyRetry={};
function onCardBusy(e,key,retry,anchor){
  if(e!==CARD_BUSY){if(retry.name)_again(anchor,retry);return false;}
  cardBusyNote(anchor,true);
  _busyRetry[key]=retry;
  if(!_busyTimers[key])_busyTimers[key]=setTimeout(()=>{delete _busyTimers[key];_busyRetry[key]();},_busyMs);
  return true;
}
)====="
// A download, preview or detail fetch: waits out busy answers (`tries` more fetches,
// each after Retry-After); onBusy() runs at the first so the page can say it waits.
R"=====(
function cardFetch(url,onBusy,tries=2,own=false){
)====="
// E2-OWN1 (second read 1): `own` for a person's own card read (a download, a preview, a file's text, an archive
// day, a glass-box text), which may take longer than the read queue's 18 s cut: it carries its own signal, so it
// never waits in that queue, is never merged with another read and is never cut. A poll (the summary card) is not.
R"=====(
  return fetch(url,own?{signal:new AbortController().signal}:undefined).then(r=>{
    if(!isBusy(r)||tries<=0)return r;
    noteBusy(r);if(onBusy)onBusy();
    return new Promise(res=>setTimeout(res,_busyMs)).then(()=>cardFetch(url,null,tries-1,own));
  });
}
function busyToast(){toast(HOSTED?'Waiting for the assistant':_busyCard?'Waiting for the SD card':'Waiting for the device');}
)====="
// Fetch plain text, surfacing the SERVER's reason on failure. The glass-box
// endpoints answer 404 with a human sentence ("off: …", "nosd: …", "evicted: …")
// precisely so the chat can say why instead of showing an empty panel. A busy card
// is waited out first (cardFetch, defined below and hoisted).
R"=====(
function _tfetch(url){
  return cardFetch(url,null,5,true).then(r=>r.text().then(t=>{
    if(r.ok)return t;
    const i=t.indexOf(': ');
    throw new Error((i>0?t.slice(i+2):t)||('Error '+r.status));
  }));
}
function failToast(e){_lastFail=e;
  if(hasServerText(e)||(HOSTED&&e===CARD_BUSY)){toast(saveFailText(e),6000);return;}
  toast(e===401?'Sign in required':saveFailText(e));}

)====="
// ---- Feedback-state system (CUM-31) ----------------------------------------
// One helper renders every async action through pending -> result, so nothing
// ever just "disappears": the status element shows a pending state, then exactly
// one of success / nothing-found / error, and an error always names the next
// step. A determinate progress bar is shown when a percent is knowable.
//
// fbState(el, state, msg, pct):
//   state = 'pending' | 'ok' | 'none' | 'error' | 'idle'
//   pct   = 0..100 for a determinate bar, or undefined for none / an
//           indeterminate pending shimmer.
R"=====(
function fbState(el, state, msg, pct){
  el = (typeof el==='string')?$(el):el; if(!el)return;
  el.classList.remove('fb-pending','fb-ok','fb-none','fb-error');
  if(state==='idle'){el.textContent='';el.removeAttribute('data-fb');el.style.display='none';return;}
  el.style.display='';
  el.classList.add('fb-'+state);
  const was=el.getAttribute('data-fb');el.setAttribute('data-fb',state);
  el.setAttribute('role','status');
  const hasBar=(state==='pending'||state==='ok'||state==='error')&&typeof pct==='number';
  el.innerHTML='';
  const line=document.createElement('div');line.className='fb-line';
  const dot=document.createElement('span');dot.className='fb-dot';
  const txt=document.createElement('span');txt.className='fb-msg';txt.textContent=msg||'';
  line.appendChild(dot);line.appendChild(txt);el.appendChild(line);
  if(hasBar){
    const wrap=document.createElement('div');wrap.className='fb-bar';
    const fill=document.createElement('i');fill.style.width=Math.max(0,Math.min(100,pct))+'%';
    wrap.appendChild(fill);el.appendChild(wrap);
  } else if(state==='pending'){
    const wrap=document.createElement('div');wrap.className='fb-bar fb-indet';
    wrap.appendChild(document.createElement('i'));el.appendChild(wrap);
  }
  if(was===state)return;   // the next percent of an upload moves nothing
  const b=el.getBoundingClientRect();if(b.height&&b.top>0&&b.top<innerHeight&&b.bottom>innerHeight-90)el.scrollIntoView({block:'nearest'});   // not behind the bar of a phone
}
)====="
// run(opts): drive one async action through the feedback states.
//   opts.status  : status element (id or node) - required
//   opts.btn     : optional button to disable while pending
//   opts.pending : pending message (default "Working...")
//   opts.work()  : returns a promise for the action's result - required
//   opts.ok(res) : string result message, OR return {none:true, msg} to render
//                  the "nothing found" state instead of success
//   opts.none    : default "nothing found" message
//   opts.error(e): error message (should name the next step); default provided
// Returns the work() promise so callers can chain. Never leaves a pending state.
R"=====(
function run(opts){
  const el=(typeof opts.status==='string')?$(opts.status):opts.status;
  const btn=opts.btn;
  fbState(el,'pending',opts.pending||'Working...');
  if(btn)btn.disabled=true;
  return Promise.resolve().then(opts.work).then(res=>{
    let msg=opts.ok?opts.ok(res):'Done.';
    if(msg&&typeof msg==='object'&&msg.none){fbState(el,'none',msg.msg||opts.none||'Nothing found.');}
    else fbState(el,'ok',(typeof msg==='string')?msg:(opts.okMsg||'Done.'));
    return res;
  }).catch(e=>{
    const m=opts.error?opts.error(e):((e===401||e&&e.status===401)?'Sign in required, then try again.':'Something went wrong - try again.');
    fbState(el,'error',m);
  }).finally(()=>{ if(btn)btn.disabled=false; });
}
)====="
// Live ring demo: POSTs the ring simulator's CURRENT selection - its posture
// picks the battery mode (Full/Balanced/Dark), its status picks what the ring
// shows - so the device mirrors exactly what the on-page simulator is showing,
// not just the theme. The device drives the ring for ~4s and auto-reverts.
R"=====(
document.addEventListener('DOMContentLoaded',()=>{const b=document.getElementById('prevBtn');
 if(b)b.onclick=()=>{
  const POST={Full:2,Balanced:1,Dark:0};        // posture -> profile (battery mode)
  const ROLE2ST={'-2':0,'0':1,'1':2,'3':3,'2':4,'-1':5};  // sim role -> ring Status
  const body=new URLSearchParams();
  body.set('profile',String(typeof _rs!=='undefined'&&POST[_rs.posture]!=null?POST[_rs.posture]:1));
  const st=typeof _rs!=='undefined'?ROLE2ST[String(_rs.role)]:undefined;
  if(st!=null)body.set('status',String(st));
  fetch('/api/preview',{method:'POST',body}).then(jok).then(()=>toast('Playing on device')).catch(failToast);};});
function apply(body){
)====="
  // Resolves to true/false so callers can react HONESTLY: the old bare
  // .catch(failToast) swallowed the rejection, so chained .then()s reported
  // success even on a 401/network failure (audit P1.5).
R"=====(
  return fetch('/api/config',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:new URLSearchParams(body).toString()})
   .then(jok).then(()=>{toast('Saved');loadState();return true;})
   .catch(e=>{failToast(e);return false;});
}

)====="
// Switching Notifier<->Orchestrator restarts the device, so the config POST's connection
// drops mid-flight: fire the change, tell the owner it is restarting, then (Orchestrator
// direction only) poll until it answers and reload; that is why the mode controls skip
// apply(). Notifier runs with Wi-Fi off (no web server), so switching to it never
// reconnects: say so plainly. Resolves false if the owner cancels (the caller reverts the
// dropdown).
R"=====(
const TO_NOTIFIER=' device restarts as a Bluetooth status light. Wi-Fi and this web page turn off. To come back to Orchestrator, use Settings > Mode on the device\'s screen.';
function switchMode(mv){
  return uiConfirm('Switch to '+(mv?'Orchestrator?\n\nThe device restarts to change modes. This takes a few seconds.':'Notifier?\n\nThe'+TO_NOTIFIER),{ok:mv?'Switch To Orchestrator':'Switch To Notifier'}).then(go=>{
    if(!go)return false;
)====="
    // A dropped connection is the expected reboot; an error answer stops the switch -
    // a 507 means the device could not store the new mode and does NOT restart (CUM-479).
R"=====(
    _leaves();
    return fetch('/api/config',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
      body:new URLSearchParams({mode:mv}).toString()}).then(r=>{if(!r.ok)return jok(r);},()=>{})
     .then(()=>{
)====="
// -> Notifier: no WiFi in that mode, so the web app cannot reconnect
R"=====(
      if(!mv){
        toast('Restarting into Notifier - the web app won\'t be reachable there');
        return true;
      }
      toast('Restarting to switch');
      let tries=0;
      const ping=()=>{ tries++;
        fetch('/api/state',{cache:'no-store'})
          .then(r=>{ if(r.ok) location.reload(); else throw 0; })
          .catch(()=>{ if(tries<40) setTimeout(ping,1500); else toast('Reload the page'); }); };
      setTimeout(ping,4000);   // let the reboot begin before polling
      return true;
     }).catch(e=>{failToast(e);return false;});
  });
}

)====="
// Revert-to-defaults (owner 2026-07-18): drop EVERY per-param override so the
// active battery mode runs on its pure reference preset. Confirmed - it
// discards all customization in one click.
R"=====(
if($('revertProf'))$('revertProf').onclick=()=>{
  uiConfirm('Reset this battery mode to its defaults?\n\nEvery customized value returns to the preset.',{ok:'Reset To Defaults',danger:true}).then(go=>{ if(!go)return;
  apply({revert_overrides:1}).then(ok=>{
    if(ok){$('revertMsg').textContent='All customizations cleared - this battery mode is back on its defaults.';}
  });});
};

)====="
// ---- Orchestrator control surface (ROUND 3 Part A) ----
R"=====(
const PROVLBL={cumulo:'Cumulo Nimbus',openai:'OpenAI',anthropic:'Anthropic',mistral:'Mistral',zai:'Z.ai'};
)====="
// one-shot guard for auto-opening "Providers & keys" (CUM-214)
R"=====(
let _provOpenDone=false;
)====="
// VPOLL: verify polls PER PROVIDER (review: a single global let a
// second provider's verify kill the first's completion poll,
// stranding its button disabled at "checking..." forever)
R"=====(
let ORCH=null, VPOLL={};

)====="
// LED theme palettes come from the device (GET /api/themes -> [{name,colors:[[r,g,b],...]}]),
// the single source of truth in nimbus::theme - the page no longer hardcodes RGBs.
// Fetched once and cached; #themeChips renders a swatch strip per theme, click = save.
R"=====(
let THEMES=null, _curTheme=null, _themesReq=false;
const THEME_FB=[{name:'teal',colors:[[127,209,200],[80,190,180],[40,150,155],[170,230,220]]}];
function renderThemeChips(){
  const box=$('themeChips'); if(!box||!THEMES)return; box.innerHTML='';
  THEMES.forEach(t=>{const name=t.name, cols=t.colors||[];
    const row=document.createElement('button');row.type='button';
    row.style.cssText='display:flex;align-items:center;gap:0;width:100%;margin:8px 0 0;padding:4px;cursor:pointer;border-radius:8px;background:#181818;border:'+(name===_curTheme?'2px solid #7fd1c8':'1px solid #0003');
    const lab=document.createElement('span');lab.textContent=name+(name===_curTheme?' ✓':'');
    lab.style.cssText='color:#ccc;font-size:13px;min-width:78px;text-align:left;padding-left:6px';
    const strip=document.createElement('span');strip.style.cssText='display:flex;flex:1;height:22px;border-radius:5px;overflow:hidden;margin-left:6px';
    cols.forEach(c=>{const sw=document.createElement('span');sw.style.cssText='flex:1;background:rgb('+c.join(',')+')';strip.appendChild(sw);});
    row.appendChild(lab);row.appendChild(strip);
    row.onclick=()=>orchApply({theme:name});box.appendChild(row);});
}
function loadThemes(){
  if(THEMES||_themesReq)return; _themesReq=true;
  fetch('/api/themes').then(r=>r.json())
    .then(o=>{const a=(o&&o.themes)||o;THEMES=(Array.isArray(a)&&a.length)?a:THEME_FB;
              if(o&&o.roles)ROLES=o.roles;renderThemeChips();renderStatusLegend();renderRingSimControls();ringSimStart();})
    .catch(()=>{THEMES=THEME_FB;renderThemeChips();renderStatusLegend();renderRingSimControls();ringSimStart();});
}
)====="
// Status legend fallback ONLY (used when /api/themes is unreachable): the LIVE
// legend now arrives as roles[] from the device itself (generated from
// status_style.cpp), so it can never drift. ROLES holds it.
R"=====(
let ROLES=null;
const STATUS_LEGEND=[
  {s:'Running',       role:0, pat:'comet',   d:'working'},
  {s:'Needs input',   role:1, pat:'breathe', d:'waiting on you'},
  {s:'Approval',      role:3, pat:'blink',   d:'needs your decision'},
  {s:'Done',          role:2, pat:'fade',    d:'finished'},
  {s:'Error',         role:-1,pat:'solid',   d:'something went wrong'},
];
function renderStatusLegend(){
  const box=$('statusLegend'); if(!box)return; box.innerHTML='';
  const t=(THEMES||[]).find(x=>x.name===_curTheme)||(THEMES||[])[0]; const cols=(t&&t.colors)||[];
  const rows=ROLES?ROLES.map(r=>({s:r.status,role:r.role,pat:r.anim,d:r.desc})):STATUS_LEGEND;
  rows.forEach(e=>{
    const row=document.createElement('div');
    row.style.cssText='display:flex;align-items:center;gap:8px;margin:2px 0;font-size:12px;color:#bbb';
    const sw=document.createElement('span');
    const c=e.role<0?(cols[cols.length-1]||[200,40,40]):(cols[e.role]||[120,120,120]);
    sw.style.cssText='width:16px;height:16px;border-radius:4px;flex:0 0 auto;background:rgb('+c.join(',')+')';
    const lab=document.createElement('span');lab.style.cssText='min-width:92px;color:#ddd';lab.textContent=e.s;
    const pat=document.createElement('span');pat.style.cssText='min-width:64px;color:#7fd1c8';pat.textContent=e.pat;
    const dsc=document.createElement('span');dsc.textContent=e.d;
    row.appendChild(sw);row.appendChild(lab);row.appendChild(pat);row.appendChild(dsc);box.appendChild(row);});
}

)====="
// ---- Live LED-ring simulator: draws the 45-LED ring in the SELECTED theme + the
// selected status's animation, so a theme/mode choice is previewable on the page.
// Reads THEMES/_curTheme live each frame, so applying a theme recolours it instantly.
// Mirrors the on-device status language: comet=running, breathe=needs-you/approval/
// error, fade=done-ember, static=idle; Full lights the whole ring, Balanced/Dark the
// single cue LED (Dark idle/done = off).
R"=====(
let _rs={status:'Running',role:0,anim:'comet',posture:'Full',t0:null,ready:false};
function ringPalette(){const t=(THEMES||[]).find(x=>x.name===_curTheme)||(THEMES||[])[0];return (t&&t.colors)||[[127,209,200]];}
function ringStatuses(){
  const base=ROLES?ROLES.map(r=>({s:r.status,role:r.role,anim:r.anim})):STATUS_LEGEND.map(e=>({s:e.s,role:e.role,anim:e.pat}));
  return base.concat([{s:'Idle',role:-2,anim:'static'}]);
}
function _rsBtn(on){return 'padding:5px 10px;font-size:12px;border-radius:7px;cursor:pointer;border:1px solid '+(on?'#7fd1c8':'#333')+';background:'+(on?'#12312e':'#1a1a1a')+';color:'+(on?'#7fd1c8':'#9ab');}
function renderRingSimControls(){
  const sb=$('ringsimStatus'), pb=$('ringsimPosture'); if(!sb||!pb)return;
  sb.innerHTML='';pb.innerHTML='';
  ringStatuses().forEach(st=>{const b=document.createElement('button');b.type='button';b.textContent=st.s;
    b.style.cssText=_rsBtn(st.s===_rs.status);
    b.onclick=()=>{_rs.status=st.s;_rs.role=st.role;_rs.anim=st.anim;_rs.t0=null;renderRingSimControls();};sb.appendChild(b);});
  ['Full','Balanced','Dark'].forEach(p=>{const b=document.createElement('button');b.type='button';b.textContent=p;
    b.style.cssText=_rsBtn(p===_rs.posture);b.onclick=()=>{_rs.posture=p;_rs.t0=null;renderRingSimControls();};pb.appendChild(b);});
}
function ringSimStart(){
  const cv=$('ringsim'); if(!cv||_rs.ready)return; _rs.ready=true;
  const ctx=cv.getContext('2d'), N=45, R=190, cx=220, cy=220;
  const reduce=matchMedia('(prefers-reduced-motion:reduce)').matches;
  function frame(ts){
    if(_rs.t0===null)_rs.t0=ts; const el=(ts-_rs.t0)/1000;
    const pal=ringPalette();
    const col=_rs.role===-2?[70,80,90]:(_rs.role<0?(pal[pal.length-1]||[220,60,70]):(pal[_rs.role]||pal[0]));
    ctx.clearRect(0,0,440,440);
    ctx.beginPath();ctx.arc(cx,cy,R,0,Math.PI*2);ctx.strokeStyle='rgba(255,255,255,.04)';ctx.lineWidth=2;ctx.stroke();
    const breathe=0.5+0.5*Math.sin(el*2.4), comet=(el*0.16)%1;
    const single=_rs.posture!=='Full', dark=_rs.posture==='Dark', idle=_rs.role===-2, fade=_rs.anim==='fade', err=_rs.role===-1;
)====="
    // Rainbow theme: rotating full-wheel gradient (~6 s/rev, matches the device's
    // nowMs*11 16-bit phase = 60.4 deg/s). Error keeps its fixed alert hue and Idle
    // stays dull - same exemptions as the firmware Animator.
R"=====(
    const rb=_curTheme==='rainbow'&&!err&&!idle;
    const ledCol=i=>{if(!rb)return 'rgb('+col[0]+','+col[1]+','+col[2]+')';
      return 'hsl('+(((i/N)*360+el*60.4)%360).toFixed(1)+',100%,55%)';};
    for(let i=0;i<N;i++){
      const a=(i/N)*Math.PI*2-Math.PI/2, x=cx+Math.cos(a)*R, y=cy+Math.sin(a)*R;
      let alpha=0, glow=0;
      if(single){
        if(i!==0){alpha=0;}
        else if(dark){ if(err){alpha=0.3+0.7*breathe;glow=8+8*breathe;} else {alpha=0;} }  // Dark = OFF, only Error breathes red
        else if(_rs.anim==='comet'||_rs.anim==='breathe'){alpha=0.3+0.7*breathe;glow=8+8*breathe;}  // Balanced single cue
        else if(fade){alpha=0.38;glow=4;}
        else if(idle){alpha=0.14;glow=0;}
        else {alpha=0.55;glow=4;}
      } else if(idle){alpha=0.12;glow=0;}
      else if(_rs.anim==='comet'){let d=Math.abs(((i/N-comet)+1)%1);d=Math.min(d,1-d);const h=Math.max(0,1-d*7);alpha=0.25+0.75*h;glow=5+14*h;}
      else if(_rs.anim==='breathe'){alpha=0.3+0.65*breathe;glow=6+8*breathe;}
      else if(fade){alpha=0.38;glow=4;}
      else {alpha=0.7;glow=5;}
      if(alpha<=0)continue;
      const cc=ledCol(i);
      ctx.beginPath();ctx.arc(x,y,7,0,Math.PI*2);
      ctx.globalAlpha=alpha;ctx.fillStyle=cc;
      ctx.shadowColor=cc;ctx.shadowBlur=glow;ctx.fill();ctx.shadowBlur=0;ctx.globalAlpha=1;
    }
    if(!reduce)requestAnimationFrame(frame);
  }
  requestAnimationFrame(frame);
}

)====="
// Distinct, honest copy per verify-reason (L1's /api/orch reason contract). Each
// tells the owner WHAT is wrong and the one next step, instead of a bare "key
// rejected"/"couldn't verify". Class picks the color: bad (red) = a key problem,
// warn (amber) = a router/environment problem, unk (neutral) = transient/unknown.
R"=====(
const VFYREASON={
  nocredits:      {cls:'bad', txt:'Needs credits or subscription'},
  suspended:      {cls:'bad', txt:'Account suspended'},
  router_outdated:{cls:'warn',txt:'Your access key is saved. It can\'t be checked yet because the Cumulo service is updating; tap Verify again later.'},
  'low-memory':   {cls:'unk', txt:'Check waiting'},
  connectfail:    {cls:'unk', txt:'Couldn\'t reach the provider'},
  tlsbusy:        {cls:'unk', txt:'Busy now. Retry in a moment.'},
  cleartext:      {cls:'bad', txt:'Needs an https:// address'},
};
)====="
// CUM-447: the full "what happened, what happens next" line for a low-memory
// deferral, shared by the pill hover and the hint under the key field. The copy pass
// of 15 Dec 2026: no byte figures (the device log and /api/orch keep vfyMax8/vfyFloor).
R"=====(
const DEFER_MSG='The device is busy, so the check of your access key waits. The key is saved and is checked automatically soon, or tap Verify to try now.';
function vfyBadge(v,ts,reason,p){
  if(v===1) return '<span class="badge vfy ok">verified</span>';   // a real pass always wins
)====="
  // An honest reason from the verify surface renders whenever present (item 4).
R"=====(
  const r=reason&&VFYREASON[reason];
  if(r){const tip=reason==='low-memory'?' title="'+DEFER_MSG.replace(/"/g,'&quot;')+'"':'';
    return '<span class="badge vfy '+r.cls+'"'+tip+'>'+r.txt+'</span>';}
  if(ts===0) return p&&p.keyOk?'<span class="badge vfy ok">key accepted, models not checked</span>':'<span class="badge vfy unk">unverified</span>';
  if(v===0)  return '<span class="badge vfy bad">key rejected</span>';
)====="
  // v===-1: couldn't verify. In Notifier mode the TLS handshake can't get enough
  // free memory - guide the user to verify from Orchestrator mode.
R"=====(
  const hint=(ORCH && !ORCH.running) ? 'verify from Orchestrator mode' : 'Couldn\'t verify - retry';
  return '<span class="badge vfy unk">'+hint+'</span>';
}
)====="
// ---- Which provider a pasted key belongs to (QW5) --------------------------------
// Row for row the device's nimbus/orch/key_home.h; the harness checks both against
// test/support/fixtures/key_home_cases.json. The setup wizard preselects Cumulo
// Nimbus, so a direct key pasted there used to be stored in the Cumulo slot and come
// back "Rejected - check the key": the page now reads the key and puts it where it goes.
R"=====(
function keyHome(k){
  k=(k||'').replace(/^ +| +$/g,'');
  if(!k)return '';
  if(k.indexOf('cumulo_sk_')===0)return 'cumulo';
  if(k.indexOf('sk-ant-')===0)return 'anthropic';
  if(k.indexOf('sk-or-')===0)return '';
  if(k.indexOf('sk-')===0)return 'openai';
  if(k.indexOf('tvly-')===0)return 'tavily';
  if(/^[0-9]{5,12}:[A-Za-z0-9_-]{30,}$/.test(k))return 'telegram';
  if(/^[A-Za-z0-9]{20,64}\.[A-Za-z0-9]{8,64}$/.test(k))return 'zai';
  if(/^[A-Za-z0-9]{32}$/.test(k))return 'mistral';
  return '';
}
)====="
// Whether keyHome(k) is certain (a published prefix or the bot token's form), not a
// shape alone (key_home.h keyHomeSure).
R"=====(
function keyHomeSure(k){
  k=(k||'').replace(/^ +| +$/g,'');
  const h=keyHome(k);
  if(h==='openai')return /^sk-(proj|svcacct|admin)-/.test(k)||/^sk-[A-Za-z0-9]{48}$/.test(k);
  return h==='cumulo'||h==='anthropic'||h==='tavily'||h==='telegram';
}
const PROVNOUN={cumulo:'a Cumulo Nimbus key',anthropic:'an Anthropic key',openai:'an OpenAI key',mistral:'a Mistral key',zai:'a Z.ai key'};
)====="
// Every guarded secret slot: [field, noun, where] (key_home.h keyHomeSlot).
R"=====(
const KEYSLOT={cumulo:['cumuloKey','a Cumulo Nimbus key','under Cumulo Nimbus'],anthropic:['antKey','an Anthropic key','under Anthropic'],
  openai:['oaiKey','an OpenAI key','under OpenAI'],mistral:['mistKey','a Mistral key','under Mistral'],zai:['zaiKey','a Z.ai key','under Z.ai'],
  tavily:['tavKey','a Tavily web search key','under Abilities > Web search'],
  telegram:['tgToken','a Telegram bot token','under Connected apps > Telegram']};
)====="
// The refusal for a value posted to a guarded slot, or '' (key_home.h misplacedKeyError,
// row for row): a certain home is refused in any other slot; the Cumulo, Telegram and
// Tavily slots take only their own form, so a provider key never reaches the router,
// api.telegram.org or Tavily; a shape-only guess is never refused in another provider's
// slot. The device refuses the same values; this also guards a Virtual Nimbus.
R"=====(
function slotError(field,v){
  const own={cumuloKey:['cumulo','a Cumulo Nimbus key','those start with cumulo_sk_. Choose the provider your key comes from and save it there.'],
    tgToken:['telegram','a Telegram bot token','a bot token looks like 123456789:AAH... Copy it from @BotFather.'],
    tavKey:['tavily','a Tavily key','those start with tvly-. Copy it from your Tavily account.']};
  if(!Object.values(KEYSLOT).some(x=>x[0]===field)||!(v||'').trim())return '';
  const home=keyHome(v),sure=keyHomeSure(v),slot=KEYSLOT[home];
  if(slot&&sure&&slot[0]!==field)return 'That is '+slot[1]+'. Save it '+slot[2]+'.';
  const f=own[field];
  if(!f||home===f[0])return '';
  if(slot)return (sure?'That is ':'That looks like ')+slot[1]+', not '+f[1]+'. Save it '+slot[2]+'.';
  return 'That is not '+f[1]+': '+f[2];
}
const PROVCONSOLE={cumulo:'app.cumulo-nimbus.ai',anthropic:'platform.claude.com',openai:'platform.openai.com',mistral:'console.mistral.ai',zai:'z.ai'};
)====="
// A key that is not an AI provider key at all: where it goes instead, or ''.
R"=====(
function notProviderKeyText(home){
  if(home==='telegram')return 'That is a Telegram bot token. It goes under Connected apps > Telegram (or the Telegram step of setup), not here.';
  if(home==='tavily')return 'That is a Tavily web search key. It goes under Abilities > Web search, not here.';
  return '';
}
)====="
// The plain-words outcome of a finished provider check, with the one next step: what
// the Models page badge says (vfyBadge), in a sentence. pv is /api/orch providers[p].
R"=====(
function vfyOutcome(p,pv){
  const lbl=PROVLBL[p]||(p==='telegram'?'Telegram':p), con=PROVCONSOLE[p], at=con?' at '+con:'';
  if(pv.verify===1)return {ok:true,txt:'Verified ✓'};
  if(pv.vfyReason==='cleartext')return {ok:false,txt:'The key is never sent to an http:// address. Use an https:// address, or clear the key.'};
  if(pv.verify===0)return {ok:false,txt:lbl+' rejected this key. Check that you copied all of it, or create a new key'+at+'.'};
  const r=pv.vfyReason;
  if(r==='nocredits')return {ok:false,txt:'The key works, but the '+lbl+' account has no credit. Add credit'+at+', then tap Save & Verify.'};
  if(r==='suspended')return {ok:false,txt:'The key works, but the '+lbl+' account is suspended. Credits do not lift this: contact support.'};
  if(r==='router_outdated')return {ok:false,txt:'The Cumulo Nimbus service needs an update before it can check keys. Your key is saved; try again later.'};
  if(r==='low-memory')return {ok:false,wait:true,txt:DEFER_MSG};
  if(r==='connectfail')return {ok:false,txt:'Couldn\'t reach '+lbl+'. '+(HOSTED?'Your key is saved; try again in a few minutes.':'Check that the device\'s Wi-Fi has internet, then tap Save & Verify.')};
  if(r==='tlsbusy')return {ok:false,txt:(HOSTED?'This instance':'The device')+' was busy. Your key is saved; tap Save & Verify again in a moment.'};
  return {ok:false,txt:'Couldn\'t verify: '+lbl+' gave an unexpected answer. Your key is saved; tap Save & Verify to try again.'};
}
)====="
// One check's live state from /api/orch: a provider row, or Telegram's own fields.
R"=====(
function vfyState(d,p){
  if(p==='telegram')return {verify:d.tgVerify,vts:d.tgVts,bot:d.tgBot,vfyReason:d.tgVfyReason||''};
  return (d.providers&&d.providers[p])||null;
}
)====="
// Start a check of provider p and report once it LANDS (QW5). say(text) shows progress;
// done(outcome, state) ends it. afterSave: the key was just saved (verdict time reset;
// Cumulo, Z.ai and Telegram start the check by themselves), so watch first and ask only
// when the device is free and nothing landed. A refused start (409) names why: a reply in
// flight, low memory (a recorded deferral), or another check running (wait, then ask).
R"=====(
function runVerify(p,say,done,afterSave){
  let prevVts=0,starts=0,needStart=true;
  const lost=()=>done({ok:false,txt:'Lost contact with the device. Check that this computer is on the same Wi-Fi, then try again.'},null);
)====="
  // Two-argument then: only a failed request retries; a throw in say/done is a page
  // bug, never reported as "lost contact".
R"=====(
  const poll=(left,ms)=>setTimeout(()=>fetch('/api/orch').then(r=>r.json()).then(d=>{
      const st=vfyState(d,p);
      if(st&&st.vts&&st.vts!==prevVts)return done(vfyOutcome(p,st),st);
      if(needStart&&!d.verifyPending)return start();
      if(left>0)return poll(left-1,2000);
      done(d.verifyPending?{ok:false,wait:true,txt:'The check is still running. Your key is saved; this page continues when it finishes, or tap Save & Verify to check again.'}
        :{ok:false,txt:'The check did not finish. Your key is saved; tap Save & Verify to try again.'},st);
    },()=>left>0?poll(left-1,2000):lost()),ms);
  const start=()=>{
    if(++starts>6)return done({ok:false,txt:'The device is still busy with another check. Your key is saved; tap Save & Verify again in a minute.'},null);
    fetch('/api/verify',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
      body:'provider='+encodeURIComponent(p)})
    .then(r=>r.ok?{ok:true}:r.json().catch(()=>({})).then(j=>({ok:false,status:r.status,why:j.why||''})),()=>null)
    .then(res=>{
      if(!res)return lost();
      if(res.ok){needStart=false;return poll(24,2000);}
      if(res.status!==409)return done({ok:false,txt:'Couldn\'t start the check. Reload the page and try again. (ref W06-'+res.status+')'},null);
      if(res.why==='turn'){needStart=false;say('The assistant is finishing a reply. Your key is saved and is checked right after.');return poll(45,2000);}
      if(res.why==='low-memory'){needStart=false;return poll(3,1000);}
      say('Another check is running. Waiting for it…');
      poll(30,2000);
    });
  };
  if(afterSave)return poll(30,300);
)====="
  // A re-check of a stored key lands as a NEW verdict time: read the current one first.
R"=====(
  fetch('/api/orch').then(r=>r.json()).then(d=>{const st=vfyState(d,p);prevVts=st?st.vts:0;start();})
    .catch(()=>start());
}
)====="
// ---- Full model catalog (GET /api/models, CUM-26) --------------------------
// The uncapped, capability-aware catalog per provider (loadModels fills it). The
// picker renders THIS when present - grouped, flagship-first, with size badges -
// and falls back to the 8-cap `choices` CSV before the first harvest lands. Keyed
// by provider slug -> array of model objects {id,roles[],size,upstream,deprecated}.
R"=====(
let MODELCAT={};
)====="
// bumped when the catalog changes, part of each select's sig
R"=====(
let MODELCAT_SIG='';
const SIZELBL={L:'Large',M:'Medium',S:'Small'};   // size class -> group name
)====="
// Option label: the id plus a size-class badge and a deprecated marker when known,
// and (lane DEF) its price per million input/output tokens when the device prices it,
// so the stronger models are offered with what they cost (~ = a built-in estimate).
R"=====(
function modelLabel(id,m,prov,key){
  let t=id;
  if(m&&m.size&&SIZELBL[m.size])t+=' · '+m.size;
  if(m&&m.deprecated)t+=' · deprecated';
  const p=_modelPrice(prov,key||id);
  if(p)t+=' · '+p;
  return t;
}
)====="
// "~$2/$10 per 1M" from the Usage page's price list (/api/usage/models), or "".
R"=====(
let _umAsked=false;
function _modelPrice(prov,id){
  const u=_um();
  if(!u){if(!_umAsked){_umAsked=true;loadUsageModels();}return '';}
  if(!prov)return '';
  const x=((u.editable||{})[prov]||[]).find(y=>y.m===id)||(u.models||[]).find(y=>y.prov===prov&&y.m===id);
  if(!x||!x.rIn||!x.rOut)return '';
  const d=v=>{const n=v/1e6;return '$'+(n>=1?(+n.toFixed(2)).toString():n.toFixed(2));};
  return (x.src==='est'?'~':'')+d(x.rIn)+'/'+d(x.rOut)+' per 1M';
}
)====="
// Pretty name for a cumulo upstream group header (reuses the provider label map).
R"=====(
function upstreamLabel(up){return PROVLBL[up]||(up.charAt(0).toUpperCase()+up.slice(1));}
)====="
// Group a provider's catalog for the dropdown: cumulo by upstream provider (its
// router shape is <upstream>/<model>); every other provider by size class, Large
// first. API order is preserved inside each group (the catalog is flagship-first).
R"=====(
function groupModels(prov,cat){
  const order=[],byKey={};
  const push=(key,label,m)=>{if(!byKey[key]){byKey[key]={label:label,items:[]};order.push(key);}byKey[key].items.push(m);};
  if(prov==='cumulo'){
    cat.forEach(m=>{const up=m.upstream||'other';push('up:'+up,upstreamLabel(up),m);});
  }else{
    cat.forEach(m=>{const sz=(m.size&&SIZELBL[m.size])?m.size:'X';push('sz:'+sz,sz==='X'?'Other':SIZELBL[sz],m);});
)====="
    // Rank by size letter, Large first. Note: L's rank is 0, so a `||` fallback would
    // treat it as missing - use an explicit undefined check.
R"=====(
    const rank={L:0,M:1,S:2,X:3},rk=k=>{const r=rank[k.slice(3)];return r===undefined?9:r;};
    order.sort((a,b)=>rk(a)-rk(b));
  }
  return order.map(k=>byKey[k]);
}
)====="
// Build the model <select>. `id` is orchM_<prov> / subM_<prov>; the provider slug
// and the role (orchestrator vs sub-agent) are derived from it so the same call
// site keeps working. With a catalog: a "Recommended" group (from `choices`) on
// top, then the full grouped list. Without one: the flat `choices` list, so cold
// start behaves exactly as before.
// CUM-530: a Cumulo router row's pick is its selector "<upstream>/<id>" (the
// catalog keeps the bare id + its upstream); a bare stored router value is the
// openai upstream, so "gpt-5.6" and "openai/gpt-5.6" are one choice.
R"=====(
function modelSelOf(prov,m){return (prov==='cumulo'&&m.upstream&&m.id.indexOf(m.upstream+'/')!==0)?m.upstream+'/'+m.id:m.id;}
function modelCurOf(prov,cur){return (prov==='cumulo'&&cur&&cur.indexOf('/')<0)?'openai/'+cur:(cur||'');}
function modelSel(id,cur,choices,verified){
  const s=document.createElement('select'); s.id=id; s.disabled=!verified;
  const prov=id.substring(id.indexOf('_')+1);
  const role=(id.indexOf('subM_')===0)?'sub-agent':'orchestrator';
  const d=document.createElement('option'); d.value=''; d.textContent='(default)';
  s.appendChild(d); s.setAttribute('aria-describedby',id+'_full');
  const seen={};
  const curSel=modelCurOf(prov,cur);
  const opt=(parent,val,label)=>{const o=document.createElement('option');
    o.value=val;o.textContent=label;o.dataset.s=val;const up=val.slice(0,val.indexOf('/')+1);o.dataset.full=up&&label.startsWith(val.slice(up.length))?up+label:label;if(val===curSel)o.selected=true;parent.appendChild(o);seen[val]=1;};
)====="
  // filter(Boolean): cumulo/zai have no static choice list, so choices is "" until a
  // verify harvest fills it - without this that produced one stray blank <option>.
R"=====(
  const recIds=(choices||'').split(',').map(x=>modelCurOf(prov,x.trim())).filter(Boolean);
  const cat=(MODELCAT[prov]||[]).filter(m=>m&&m.id&&(m.roles||[]).indexOf(role)>=0);
  if(cat.length){
)====="
    // Recommended is a curated shortcut on top (from choices); the grouped list below
    // holds the REST - a model shown in Recommended is not repeated in its group, so
    // the dropdown never lists the same id twice on a small panel.
R"=====(
    if(recIds.length){const g=document.createElement('optgroup');g.label='Recommended';
      recIds.forEach(rid=>{if(seen[rid])return;const m=cat.find(x=>modelSelOf(prov,x)===rid);opt(g,rid,modelLabel(rid,m,prov));});
      if(g.children.length)s.appendChild(g);}
    groupModels(prov,cat).forEach(gr=>{const items=gr.items.filter(m=>!seen[modelSelOf(prov,m)]);if(!items.length)return;
      const g=document.createElement('optgroup');g.label=gr.label;
      items.forEach(m=>opt(g,modelSelOf(prov,m),modelLabel(m.id,m,prov,modelSelOf(prov,m))));s.appendChild(g);});
  }else{
    recIds.forEach(m=>opt(s,m,m));
  }
)====="
  // CUM-530: the stored catalog was cut to its size bound - say so, never hide it.
R"=====(
  const more=(MODELCAT[prov]||[]).reduce((a,m)=>a+((m&&m.more)|0),0);
  if(more){const t=document.createElement('option');t.disabled=true;
    t.textContent=more+' more not shown (list truncated)';s.appendChild(t);}
)====="
  // Never silently drop a model the owner already set that the list does not carry.
R"=====(
  if(cur&&!seen[curSel])opt(s,curSel,cur);
  if(!verified){const t=document.createElement('option');
    t.value='';t.textContent='Verify the key to unlock';t.selected=!cur;s.appendChild(t);}
  s.dataset.sig=modelSelSig(choices,verified);   // rebuild-only-on-change signature (P1.1)
  s.onchange=()=>modelPick(id,s.value);
)====="
  // R5: opening the dropdown shows the cached list at once and asks for a fresh one.
R"=====(
  if(verified){s.addEventListener('focus',()=>modelsRefreshOnOpen(prov));
    s.addEventListener('mousedown',()=>modelsRefreshOnOpen(prov));}
  return s;
}
)====="
// ---- Model list refresh on open (R5) ----------------------------------------
// The device queues the refresh (at most one per provider an hour, run between
// turns) and answers at once; the page polls GET /api/models until the list's
// fetchedAt moves, then shows "Updated <time>" under the provider row.
R"=====(
let MODELFETCH={};   // provider -> fetchedAt (unix s) of the list shown
)====="
// provider -> when this page last asked (one ask per 30 s)
R"=====(
const MREFRESH={};
function updLabel(ts){
  if(!ts)return 'Updated just now';
  const d=new Date(ts*1000),hm=d.toLocaleTimeString([],{hour:'2-digit',minute:'2-digit'});
  return 'Updated '+(d.toDateString()===new Date().toDateString()?hm:d.toLocaleDateString([],{day:'numeric',month:'short'})+' '+hm);
}
function setUpd(prov,txt){const e=$('mupd_'+prov);if(e)e.textContent=txt;}
function modelsRefreshOnOpen(prov){
)====="
// a Virtual Nimbus keeps its list through its own verify
R"=====(
  if(HOSTED)return;
  const t=Date.now();if(MREFRESH[prov]&&t-MREFRESH[prov]<30000)return;MREFRESH[prov]=t;
  const before=MODELFETCH[prov]||0;
  fetch('/api/models/refresh',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:new URLSearchParams({provider:prov}).toString()})
   .then(r=>r.json()).then(j=>{
     if(!j||!j.ok)return;
     if(j.refresh==='recent'){if(j.fetchedAt)setUpd(prov,updLabel(j.fetchedAt));return;}
     setUpd(prov,'Checking for new models');
     pollModelsFor(prov,before,0);})
   .catch(()=>{});
}
function pollModelsFor(prov,before,n){
  setTimeout(()=>{fetch('/api/models?provider='+encodeURIComponent(prov)).then(r=>r.json()).then(d=>{
    const p=d&&d.providers&&d.providers[prov];if(!p)return;
    const fresh=(p.fetchedAt||0)>before;
    if(p.refreshPending&&!fresh&&n<20)return pollModelsFor(prov,before,n+1);
    MODELCAT[prov]=p.models||[];MODELFETCH[prov]=p.fetchedAt||0;
    MODELCAT_SIG+='+'+prov+(p.fetchedAt||n);
    resyncModelSels();
    setUpd(prov,fresh?updLabel(p.fetchedAt):(p.refreshPending?'Still checking for new models':
      'Couldn\'t check for new models. '+(p.fetchedAt?updLabel(p.fetchedAt)+'.':'Try again later.')));
  }).catch(()=>{});},2000);
}
)====="
// CUM-530: a model the device refuses answers 400 with the allowed values - show
// them under the provider row (it used to answer 200 and change nothing).
R"=====(
function modelPick(id,val){
  const prov=id.substring(id.indexOf('_')+1);
  return fetch('/api/orch',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:new URLSearchParams({[id]:val}).toString()})
   .then(r=>{
     if(r.status!==400)return jok(r).then(()=>{setProvMsg(prov,'');toast('Saved');loadOrch();});
     return r.json().catch(()=>({})).then(j=>{
       setProvMsg(prov,(j&&j.error)||'Couldn\'t save that model. Pick another one.',true);
)====="
       // Let the poll put the select back on the stored model (a focused select
       // is never re-synced - it would keep showing the refused one).
R"=====(
       const s=$(id);if(s)s.blur();
       toast('Pick another model');loadOrch();});})
   .catch(e=>{failToast(e);const s=$(id);if(s)s.blur();loadOrch();});
}
)====="
// Provider row header markup. Shared by provRow (build) and provSync (in-place
// poll update) so the Recommended badge + verify badge never drift between them.
R"=====(
function provHeadHtml(name,p){return '<b>'+(p.label||PROVLBL[name]||name)+'</b>'+
  ((p.recommended!==undefined?p.recommended:name==='cumulo')?' <span class="badge" style="background:#12312e;color:#7fd1c8;border:1px solid #2b6b63">Recommended</span>':'')+
  vfyBadge(p.verify,p.vts,p.vfyReason,p);}
)====="
// Key-field placeholder. Shared by provRow + provSync so the cumulo_sk_ hint on the
// Cumulo row is not stomped back to the generic "API key" by the in-place poll.
R"=====(
function keyPlaceholder(name,p){return p.hasKey?'Replace key'
  :(name==='cumulo'?'cumulo_sk_ key':'API key');}
)====="
// Lane E2-Z74: which key is set (its last four characters, the most the device sends) and
// where it is used now, then whose it is when the provider said so this boot. A provider
// that tells nothing shows no owner line at all.
R"=====(
function keySetText(tail){return tail?'Key set, ends in '+tail+'.':'Key set.';}
function keyUse(name){const d=ORCH||{},u=[];
  const has=csv=>(csv||'').split(',').map(s=>s.trim()).indexOf(name)>=0;
  if(headNow(d)===name)u.push('primary provider');
  if(has(d.provPrio))u.push('fallback order');
  if(has(d.subPrio))u.push('sessions');
  return u.length?' In use: '+u.join(', ')+'.':'';}
function keyOwnerText(p){if(!p)return '';
  const o=p.keyOrg?'Organization: '+p.keyOrg:'',w=p.keyWs?(o?', workspace: ':'Workspace: ')+p.keyWs:'';
  return o+w;}
function setKeyInfo(name,p){
  const e=$('kinfo_'+name),o=$('kown_'+name);
  if(e)e.textContent=p&&p.hasKey?keySetText(p.keyTail)+keyUse(name):'';
  if(o){const t=p&&p.hasKey?keyOwnerText(p):'';o.textContent=t;o.style.display=t?'':'none';}
}
)====="
// CUM-447: reflect a live low-memory deferral in the hint under the key field (the full
// sentence, also on the hover).
R"=====(
function _aiNow(d){const h=headNow(d),p=(d.providers||{})[h]||(h==='custom'?{orchModel:(d.cust||{}).model}:{}),m=p.orchModelName||p.orchModel;
  $('aiNow').textContent=!h?'No key yet, so the assistant cannot answer.':'The assistant runs on '+(h==='cumulo'?ONE_BALANCE:(PROVLBL[h]||h)+', with your own key')+'.'+(m?' Model: '+m+'.':'');
  $('aiKeys').textContent='Use my own keys';
  document.querySelectorAll('.provrow').forEach(e=>{e.classList.toggle('now',e.id==='prov_'+h);e.classList.toggle('ask',!h&&e.id==='prov_cumulo');});}
function setDeferHint(name,p){
  const e=$('dhint_'+name); if(!e)return;
  if(p&&p.verify===-1&&p.vfyReason==='low-memory'){
    e.textContent=DEFER_MSG; e.title=DEFER_MSG;
  }else{e.textContent=''; e.title='';}
}
function provRow(name,p){
  const w=document.createElement('div'); w.className='provrow'; w.id='prov_'+name;
  const h=document.createElement('div'); h.className='provhead';
  h.innerHTML=provHeadHtml(name,p);
  w.appendChild(h);
)====="
  // Cumulo Nimbus is the one-key, one-balance path: it carries the router base wiring
  // under the hood (no URL to type, unlike Custom endpoint) and Verify checks the key
  // against the router, not a third party (CUM-201 items 1-2).
R"=====(
  if(name==='cumulo'){const ch=document.createElement('div'); ch.className='hint';
    ch.innerHTML='One key and one prepaid balance for every AI service. At <a href="https://app.cumulo-nimbus.ai" target=_blank rel=noopener>app.cumulo-nimbus.ai</a>, add credit under Credits and create a key under API keys. Then paste it here.'+(HOSTED?'':' A device paired with the cloud can also get one under Cloud access.');
    w.appendChild(ch);}
  const row=document.createElement('div'); row.className='row';
  const k=document.createElement('input'); k.type='password'; k.id='key_'+name;
  k.placeholder=keyPlaceholder(name,p);
  row.appendChild(k);
  const vb=document.createElement('button'); vb.type='button'; vb.id='vfy_'+name;
)====="
  // verify needs Orchestrator-mode heap (a hosted instance always runs in it).
R"=====(
  const canV=!ORCH||ORCH.running;
  vb.textContent=canV?(p.hasKey?'Verify':'Save & Verify'):'Save Key';
  vb.title=canV?'check the key against the provider':'The key is saved now; to verify it, switch to Orchestrator mode';
  vb.onclick=()=>saveAndVerify(name);
  row.appendChild(vb);
  const cb=document.createElement('button'); cb.type='button'; cb.textContent='Clear';
  cb.onclick=()=>{uiConfirm('Remove the '+(PROVLBL[name]||name)+' key?',{ok:'Remove Key',danger:true}).then(ok=>{if(ok)orchApply({['clr_'+keyField(name)]:1});});};
  row.appendChild(cb); w.appendChild(row);
  const ki=document.createElement('div'); ki.className='hint'; ki.id='kinfo_'+name; w.appendChild(ki);
  const ko=document.createElement('div'); ko.className='hint'; ko.id='kown_'+name; w.appendChild(ko);
  setKeyInfo(name,p);
  const pm=document.createElement('div'); pm.className='hint'; pm.id='pmsg_'+name; w.appendChild(pm);
  const cn=document.createElement('div'); cn.className='hint'; cn.id='conn_'+name; w.appendChild(cn); connSumLine(name);
)====="
  // CUM-447: a persistent one-line hint under the field for a low-memory deferral,
  // separate from the transient pmsg so the 5s poll can keep it in sync with state.
R"=====(
  const dh=document.createElement('div'); dh.className='hint'; dh.id='dhint_'+name; w.appendChild(dh);
  setDeferHint(name,p);
  const mrow=document.createElement('div'); mrow.className='row mdls';
  const pick=(label,id,cur)=>{const l=document.createElement('div'),s=modelSel(id,cur,p.choices,p.verify===1); l.className='fill';
    l.innerHTML='<label for='+id+'>'+label+'</label><div class="hint mnote" id='+id+'_full></div>';
    l.insertBefore(s,l.lastChild); _full(s); mrow.appendChild(l);};
  pick('Model that answers you','orchM_'+name,p.orchModelName||p.orchModel);
  pick('Model for work in the background','subM_'+name,p.subModelName||p.subModel);
  w.appendChild(mrow);
  const mu=document.createElement('div'); mu.className='hint'; mu.id='mupd_'+name;   // R5: "Updated <time>"
  if(MODELFETCH[name])mu.textContent=updLabel(MODELFETCH[name]);
  w.appendChild(mu);
  return w;
}
)====="
// Maps a provider slug to its /api/orch key-write field. cumulo/zai have their own
// store slots and router/probed-host verify routing; the old two-way ternary sent
// everything else to mistKey, which silently wrote a cumulo_sk_ key into Mistral.
R"=====(
const KEYFIELD={openai:'oaiKey',anthropic:'antKey',mistral:'mistKey',cumulo:'cumuloKey',zai:'zaiKey'};
)====="
// Fallback is the slug's own field, NEVER another provider's: the old ||'mistKey'
// silently wrote an unknown provider's key into Mistral. The server now emits keyField
// per provider (merged into KEYFIELD in applyOrch), so this only bites truly-unknown
// slugs from a mismatched firmware, and even then routes to the provider's own field.
R"=====(
function keyField(p){return KEYFIELD[p]||(p+'Key');}

)====="
// In-place sync of a provider row on the 5s poll - the old unconditional rebuild of
// #provs destroyed the API-key input mid-typing (the field-QA "key deletes itself
// after 1-2s" bug, audit P1.1). The key input's VALUE is never server-synced (the
// server never returns keys) - only its placeholder; selects rebuild only when their
// choices/verified signature changes and never while focused.
R"=====(
function provSync(name,p){
  const w=$('prov_'+name); if(!w)return;
  const h=w.querySelector('.provhead');
  if(h)h.innerHTML=provHeadHtml(name,p);
  const k=$('key_'+name);
  if(k&&document.activeElement!==k&&!k.value)
    k.placeholder=keyPlaceholder(name,p);
  const vb=$('vfy_'+name);
  if(vb&&!vb.disabled){const canV=!ORCH||ORCH.running;
    vb.textContent=canV?(p.hasKey?'Verify':'Save & Verify'):'Save Key';}
  setDeferHint(name,p);
  setKeyInfo(name,p);
  syncModelSel('orchM_'+name,p.orchModelName||p.orchModel,p.choices,p.verify===1);
  syncModelSel('subM_'+name,p.subModelName||p.subModel,p.choices,p.verify===1);
}
)====="
// One signature for a model select, shared by the build and the poll's sync: they
// used to differ once prices loaded (the build added '|p'), so every 5 s poll rebuilt
// every model select.
R"=====(
function modelSelSig(choices,verified){return (choices||'')+'|'+(verified?1:0)+'|'+MODELCAT_SIG+'|'+(_um()?'p':'')+PHONE.matches;}
function syncModelSel(id,cur,choices,verified){
  const s=$(id); if(!s||document.activeElement===s)return;   // mid-pick: hands off
  const sig=modelSelSig(choices,verified);
  if(s.dataset.sig!==sig){s.replaceWith(modelSel(id,cur,choices,verified));_full($(id));return;}
  const want=modelCurOf(id.substring(id.indexOf('_')+1),cur);
  if(s.value!==want){s.value=want;_full(s);}
}
)====="
// Fetch the uncapped catalog (GET /api/models) into MODELCAT, then re-sync any
// open provider selects so they upgrade from the CSV fallback to the grouped list.
// Not on the 5s poll (the PSRAM-built payload is multi-KB): called when the Models
// pane opens and after a verify harvest.
R"=====(
function resyncModelSels(){
  if(ORCH&&ORCH.providers)Object.keys(ORCH.providers).forEach(n=>{const pp=ORCH.providers[n];if(!pp)return;
    syncModelSel('orchM_'+n,pp.orchModelName||pp.orchModel,pp.choices,pp.verify===1);
    syncModelSel('subM_'+n,pp.subModelName||pp.subModel,pp.choices,pp.verify===1);});
}
function loadModels(){
  if(!canPoll())return;
  fetch('/api/models').then(r=>r.json()).then(d=>{
    const provs=(d&&d.providers)||{};
    const next={};
    Object.keys(provs).forEach(p=>{next[p]=(provs[p]&&provs[p].models)||[];
      MODELFETCH[p]=(provs[p]&&provs[p].fetchedAt)||0;if(MODELFETCH[p])setUpd(p,updLabel(MODELFETCH[p]));});
    MODELCAT=next;
    MODELCAT_SIG=String((d&&d.generatedAt)||'')+':'+Object.keys(next).map(p=>p+next[p].length).join(',');
    resyncModelSels();
    const f=$('mdlFail');if(f)f.style.display='none';
  }).catch(()=>{const f=$('mdlFail');if(f){f.textContent='Could not load the model lists. Open AI again to retry.';f.style.display='';}});
}
)====="
// A Tool use switch: saved the moment it changes (no Save needed); while that save
// is in flight no refresh lands (the write ordering at the top), then it shows the
// stored value.
R"=====(
function _orchSwitch(id,v){const el=$(id);if(!el)return;
  el.onchange=()=>orchApply({[id]:el.checked?1:0});_put(el,v);}
)====="
// The Code sandbox status line, from the device's one PDF rule (pdfRoute). A
// Virtual Nimbus cannot collect a file a sub-agent builds, so it shows no switch.
R"=====(
var SBX_STAT={openai:'Ready. PDFs go through OpenAI.',anthropic:'Ready. PDFs go through Anthropic.',
  device:'PDFs are made on the device: text and tables only. Add an OpenAI or Anthropic key for charts.',
  devicepaused:'Your PDF provider is paused, so PDFs are made on the device for now: text and tables only.',
  paused:'Your PDF provider is paused. PDFs resume when the pause lifts.',
  nostore:'Insert an SD card to keep files.',sandboxoff:'Turn on Code sandbox to make PDFs through OpenAI.',
  nokey:'Add your OpenAI or Anthropic key to make PDFs.',nocapture:''};
function _sbxStatus(d){const row=$('codeSbxRow'),st=$('codeSbxStat');if(!st)return;
  if(HOSTED){if(row)row.style.display='none';st.style.display='none';return;}
  st.textContent=SBX_STAT[d.pdfRoute]||'';}
function applyOrch(d){
  ORCH=d;
  _try(drawWelcome);_try(setRows);
  const set=(id,v)=>_put($(id),v);
_try(()=>{
  _waiting('orch',false);if(ABL===null)_waiting('ab',false);
  if(HOSTED&&d.engine===2&&window.__prefsHid){window.__eng=2;window.__prefsHid.forEach(e=>{e.style.display='';});window.__prefsHid=null;loadPrefs();}   // the hosted Rules page runs on engine 2 only
  if(d.fetchPol!=null)_put($('fetchpol'),d.fetchPol);
  ['modInbound','modOutbound','modInjection'].forEach(k=>{if(d[k]!=null)_put($(k),d[k]);});
  $('modKey').textContent=(d.modInbound||d.modOutbound)&&!_abKey('mistral')?'There is no Mistral key, so the checks that are on cannot run. '+(d.modInbound?'Messages from guests and users get no answer. ':'')+'Add a Mistral key under AI, or switch them off.':'';
  $('orchoff').style.display=d.running?'none':'inline-block';
)====="
  // Inherit each provider's label + key-field from the server's canonical registry
  // (CUM-213) so a new provider needs no front-end edit; the hardcoded maps above are
  // only a fallback for firmware that predates these fields.
R"=====(
});
_try(()=>{
  if(!d.providers)return;
  Object.keys(d.providers).forEach(function(n){var pp=d.providers[n];if(!pp)return;
    if(pp.label)PROVLBL[n]=pp.label; if(pp.keyField)KEYFIELD[n]=pp.keyField;});
  const host=$('provs');
  const sig=Object.keys(d.providers).join();
  if(host.dataset.sig!==sig){       // first load / provider set changed -> build
    host.dataset.sig=sig; host.innerHTML='';
    Object.keys(d.providers).forEach(n=>host.appendChild(provRow(n,d.providers[n])));
  } else Object.keys(d.providers).forEach(n=>provSync(n,d.providers[n]));
  _aiNow(d);
)====="
  // A new user needs the key field first, but "Providers & keys" is collapsed by
  // default. Open it once, on first load, when no provider is verified yet - so
  // setup is visible without a hunt. Runs exactly once so it never fights a toggle
  // or re-opens on later polls (CUM-214).
R"=====(
});
_try(()=>{
  if(!_provOpenDone){
    _provOpenDone=true;
    const anyVerified=Object.keys(d.providers||{}).some(n=>d.providers[n]&&d.providers[n].verify===1);
    const grp=$('provs').closest('details.setgroup');
    if(grp&&!anyVerified)grp.open=true;
  }
)====="
  // only fill inputs the user is not editing right now
R"=====(
});
_try(()=>{
  if(!d.cust)return;
  set('custBase',d.cust.base||''); set('custConv',d.cust.conv); set('custModel',d.cust.model||'');
  $('custKey').placeholder=d.cust.hasKey?'Replace key':'API key';
  if($('custKeyInfo'))$('custKeyInfo').textContent=d.cust.hasKey?keySetText(d.cust.keyTail)+keyUse('custom'):'';
});
_try(()=>{
  _orchHostSync(d.orchHost||'');
  renderPrio('provPrioList','provPrio',d.provPrio||'');
  renderPrio('subPrioList','subPrio',d.subPrio||'');
});
_try(()=>{
)====="
// else GET /api/abilities says it, with who does it now (_abDraw)
R"=====(
  if(ABL===null){
    if(d.sttProv){set('sttProv',d.sttProv);$('sttProv').onchange=()=>orchApply({sttProv:$('sttProv').value});}
    if(d.ttsProv){set('ttsProv',d.ttsProv);$('ttsProv').onchange=()=>orchApply({ttsProv:$('ttsProv').value,ttsVoice:''});}
    if(d.ttsOn!==undefined){_put($('ttsOn'),d.ttsOn);$('ttsOn').onchange=()=>orchApply({ttsOn:$('ttsOn').checked?1:0});}
  }
  if(d.ttsProv&&ABL!==undefined){
)====="
    // Only rebuild the voice list when the PROVIDER changed (or first load). The
    // 5s state poll re-runs applyOrch; re-filling every time would clobber a voice
    // the user just picked (this was the "switch doesn't update / reverts" bug).
    // Also rebuild when the Cumulo key state flips, so the "Needs a Cumulo key" hint
    // clears the moment a key is added while Cumulo Nimbus is the chosen voice.
R"=====(
    const _ck=!!(d.providers&&d.providers.cumulo&&d.providers.cumulo.hasKey);
    const vo=(ABL&&ABL.voice_out)||{},vp=vo.now||d.ttsProv,   // the voices of who speaks now
)====="
// whose they are; while nobody can speak, the ones it had
R"=====(
      vw=vo.voices||(vp===window._vp&&window._vw)||'';
    if(window._vp!==vp||window._vck!==_ck||window._vw!==vw){window._vp=vp;window._vck=_ck;window._vw=vw;fillVoices(vp, d.ttsVoice||'', _ck, vw);}}
)====="
  // Theme swatches: palettes are fetched from /api/themes (cached in THEMES) and
  // rendered against the live selection. Fetch lazily on first sight of d.theme.
R"=====(
});
_try(_abLines);      // why a service is paused comes from here
_try(()=>{
  if(d.theme!==undefined){_curTheme=d.theme; if(THEMES){renderThemeChips();renderStatusLegend();}else loadThemes();}
});
_try(()=>{
  if(d.hasTav!==undefined){$('tavKey').placeholder=d.hasTav?'Replace key':'Tavily API key';
)====="
    // Honest three-state status (owner: "unverified? verified but no confirmation?"):
    // verified via a real search / rejected / saved-but-unverified / no key.
R"=====(
    const tv=!d.hasTav?(ABL!==null?'':'Web search is off - add a key to enable it')
      :d.tavVerify===1?'✓ Web search ready - key verified'
      :d.tavVerify===0?'✗ Key rejected by Tavily - check it'
      :HOSTED?'Key saved. The assistant says so if a search is refused.'
      :d.tavVts>0?'⚠ Key saved but not yet verified - save again to retry'
      :'⏳ Key saved - verifying…';
    $('tavstat').textContent=tv;
    if($('tavKeyInfo'))$('tavKeyInfo').textContent=d.hasTav?keySetText(d.tavTail):'';
    $('tavstat').style.color=!d.hasTav?'':d.tavVerify===1?'#7fd1c8':d.tavVerify===0?'#f0687a':'#e0b870';}
  $('tgToken').placeholder=d.hasTg?'Replace token':'Bot token';
)====="
  // Telegram READINESS (P2.6): every gate that silently eats a reply, made visible.
R"=====(
});
_try(()=>{
  {const r=$('tgReady');
   if(r){const parts=[];
    if(!d.hasTg)parts.push(HOSTED?'• No bot connected yet.':'• No bot token yet - Telegram is off (create one with @BotFather)');
    else if(!d.tgLive)parts.push(d.running
      ?'⚠ Token saved - restart the device to start Telegram'
      :'⚠ Token saved - Telegram runs in Orchestrator mode (switch modes to start it)');
    else parts.push('✓ Bot active');
)====="
    // Verify-on-save verdict (owner: "run a tiny verification"): a real getMe check.
    // A hosted bot is checked by the platform, and reports no verdict here.
R"=====(
    if(d.hasTg&&!HOSTED){
      if(d.tgVerify===1)parts.push('✓ Token verified'+(d.tgBot?(' - bot @'+d.tgBot):''));
      else if(d.tgVerify===0)parts.push('✗ Token rejected by Telegram - check it');
      else if(d.tgVts>0)parts.push('⚠ Couldn’t verify the token - retry');
      else parts.push('⏳ Verifying the token…');
)====="
      // Resolve the save-flow message once the verdict lands (it used to say
      // "verifying…" forever - the verdict only appeared in this readiness line).
R"=====(
      if(_tgVerifyWatch&&(d.tgVerify===1||d.tgVerify===0||d.tgVts>0)){
        _tgVerifyWatch=false;
        const m=$('orchmsg');
        if(m){
          m.textContent=d.tgVerify===1?'✓ Telegram token verified - the bot is live on the new token.'
                       :d.tgVerify===0?'✗ Telegram rejected the token - double-check it.'
                       :'⚠ Couldn’t verify the token yet - it is saved; try again in a moment.';
          m.style.cssText=d.tgVerify===1?'color:#7fd1c8;font-weight:bold':'color:#e0b870;font-weight:bold';
        }
      }
    }
    const ids=(d.tgAllow||'').split(',').filter(x=>x.trim());
    parts.push(ids.length?('✓ '+ids.length+' allowed chat'+(ids.length>1?'s':'')) :
      '• No one approved yet - message the bot once, then approve it below');
    const sp=d.sttProv&&d.providers&&d.providers[d.sttProv];
    const ck=d.providers&&d.providers.cumulo&&d.providers.cumulo.hasKey;
    const hears=ABL&&ABL.voice_in&&ABL.voice_in.state;
    if(HOSTED)parts.push(hears==='ok'?'Reads text, photos and voice notes':'Reads text and photos');
    else if(hears==='off')parts.push('• Voice notes are off. Turn them on under Abilities.');
    else parts.push(sp&&sp.hasKey?('✓ voice notes ('+d.sttProv+' STT)') :
      ck?'✓ voice notes (Cumulo Nimbus STT)' :
      '⚠ No '+(d.sttProv||'dictation')+' key - voice notes can’t be transcribed');
    r.textContent=parts.join('  ·  ');
)====="
    // Red is reserved for a genuine failure (a token Telegram rejected). Normal
    // not-set-up states use a neutral marker and neutral color, so a fresh device
    // does not read as a wall of errors (CUM-214).
R"=====(
    const bad=parts.some(p=>p[0]==='✗'),warn=parts.some(p=>p[0]==='⚠'||p[0]==='⏳'),setup=parts.some(p=>p[0]==='•');
    r.style.color=bad?'#e77':warn?'#e0b870':setup?'#a7adba':'#7fd1c8';}}
)====="
  // Tool use switches save on change; one the owner just flipped keeps its state
  // while its save is in flight, so the 5 s poll never puts the old value back.
R"=====(
});
_try(()=>{
  _orchSwitch('orchLoop',d.orchLoop);_orchSwitch('midFail',d.midFail);_orchSwitch('codeSbx',d.codeSbx);
)====="
  // Engine 2 (E2-P-SURF): a setting it does not read is hidden, with one line saying so.
R"=====(
});
_try(()=>{
  if(d.engine===2&&d.inert)d.inert.forEach(function(x){var e=$(x[0]);if(!e||e.dataset.inert)return;e.dataset.inert=1;
    var c=e.tagName==='INPUT'?(e.closest('label')||e):e,t=c,i,n=c.nextElementSibling,p=document.createElement('p');
    if(x[2]<0){p.className='hint';p.textContent=x[1];c.parentNode.insertBefore(p,n);return;}   // kept, with its line
    for(i=0;i<x[2];i++){t=t.previousElementSibling;if(t)t.style.display='none';}
    if(n&&n.classList.contains('tip'))n.style.display='none';
    c.style.display='none';p.className='hint';p.textContent=x[1];c.parentNode.insertBefore(p,c);});
});
_try(()=>{
  if(d.orchTrace!==undefined){_orchSwitch('orchTrace',d.orchTrace);
    GB.trace=!!d.orchTrace||d.engine===2;_chatTraceHint();}   // glass-box honesty; engine 2 always keeps its turn log
  _sbxStatus(d);
)====="
R"=====(
});
_try(()=>{
  if(d.loopRounds!==undefined)set('loopRounds',d.loopRounds);
  if(d.e2&&!$('e2Set')){const w=document.createElement('div');w.id='e2Set';d.e2.forEach(r=>w.insertAdjacentHTML('beforeend',
    _e2Row(r)));
    $('loopRounds').after(w);}
  if(d.e2)d.e2.forEach(r=>set(r[0],r[4]));
  if(d.compactKB!==undefined)set('compactKB',d.compactKB);
  if(d.compactEffKB!==undefined)$('compactEff').textContent='In effect now: '+d.compactEffKB+' KB.';
  if(d.tlsSlots!==undefined)set('tlsSlots',d.tlsSlots);
  if(d.tlsVerify!==undefined)_put($('tlsVerify'),d.tlsVerify);
  if(d.capProbe!==undefined)set('capProbe',d.capProbe);
  if(d.capProbeH!==undefined)set('capProbeH',d.capProbeH);
  if($('capProbe'))capProbeUpd();
  if(d.loopDeadline!==undefined)set('loopDeadline',d.loopDeadline);
)====="
  // Token usage tiles (real billed in/out tokens, last turn + session running total)
R"=====(
});
_try(()=>{
  if(d.usage&&$('usageTiles')){const u=d.usage,kt=n=>(n||0)>=1000?((n/1000).toFixed(1)+'K'):(''+(n||0));
    ['spCredit','abCredit'].forEach(i=>{$(i).hidden=!((d.providers||{}).cumulo||{}).hasKey;});
    $('usageTiles').innerHTML=
      _tile('This session',kt(u.sessIn+u.sessOut)+TOK,'in '+kt(u.sessIn)+' · out '+kt(u.sessOut)+' · '+(u.turns||0)+' turns · since the last restart',0,'')+
      _tile('Last turn',kt(u.lastIn+u.lastOut)+TOK,'in '+kt(u.lastIn)+' · out '+kt(u.lastOut),0,'');
    _usageBP=Array.isArray(u.byProvider)?u.byProvider:[];
    _usageCeil=u.ceiling||null;   // lane DEF: the monthly spend ceiling (renderCeiling)
    if(d.providers)_provSlugs=Object.keys(d.providers);
)====="
    // Refetch the per-model prices when the ledger moved (the list must add up to the tile).
R"=====(
    const _sig=JSON.stringify(_usageBP),_uv=$('subpane-usage');
    if(_sig!==_bpSig){_bpSig=_sig;if(_uv&&_uv.offsetParent)loadUsageModels();}
    renderUsageAll();}
});
_try(()=>{
  if(d.sfxLvlN!==undefined){set('sfxLvlN',d.sfxLvlN);set('sfxLvlO',d.sfxLvlO);set('sfxTheme',d.sfxTheme);
    if(d.sfxVol!==undefined){set('sfxVol',d.sfxVol);$('sfxVolPct').textContent=$('sfxVol').value+'%';}
    $('sfxtier').textContent='tier: '+d.sfxTier+(d.sfxSync&&d.sfxSync!=='idle'?' · '+d.sfxSync:'');}
)====="
  // Directive: stash the shipped default + cap (single source, from the server) so
  // the box can pre-fill it and "Revert to default" restores it. An empty stored
  // value shows the shipped default, matching what the assistant actually runs.
R"=====(
});
_try(()=>{
  window.__dirDefault=d.directiveDefault||''; window.__dirMax=d.directiveMax||1500;
)====="
// a missing field must never surface as literal "undefined" (CUM-214)
R"=====(
  set('directive',(d.directive&&d.directive.length)?d.directive:window.__dirDefault);
});
_try(()=>{
  $('memview').textContent=d.mem||'(empty)';
  const e1=!!d.running&&d.engine!==2;$('memNotes').style.display=e1?'':'none';$('memAt').style.display=e1?'none':'';   // engine 2 keeps no notes of its own
});
_try(()=>{
  const j=$('jobs'), dj=$('dashJobs');
  if(!d.jobs||!d.jobs.length){const t=d.running?'none running':'(Orchestrator mode is off)';
    if(j)j.textContent=t; if(dj)dj.textContent=t;}
  else{let h='<table class="stk jobt"><tr><th>Session</th><th>Provider</th><th>Model</th><th>Category</th><th>State</th></tr>';
    d.jobs.forEach(x=>{h+='<tr><td>'+_sEsc(x.tag)+'</td><td>'+_sEsc(x.backend)+'</td><td>'+_sEsc(x.model)+
      '</td><td>'+_sEsc(x.category)+'</td><td>'+_sEsc(x.state)+'</td></tr>';});
    h+='</table>'; if(j)j.innerHTML=h; if(dj)dj.innerHTML=h;}
});
}
)====="
// Per-provider monthly budget rows (owner: budget per provider). Each provider that
// has usage OR a set limit renders a labelled bar: tokens for LLM hosts, calls for
// search providers. Over-budget rows go red. 0 limit shows the raw count, no bar.
R"=====(
const BUDLBL={cumulo:'Cumulo Nimbus',openai:'OpenAI',anthropic:'Anthropic',mistral:'Mistral',zai:'Z.ai',tavily:'Tavily',custom:'Custom'};
)====="
// ---- W18: URL-download queue (policy select + pending/approve cards) --------
R"=====(
function loadFetchQ(){fetch('/api/fetchq').then(r=>r.json()).then(renderFetchQ).catch(()=>{});}
function renderFetchQ(rows){
  const box=$('fetchRows'); if(!box)return;
  const esc=t=>(t||'').replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));
  if(!rows.length){box.innerHTML='';return;}
  let h='';
  rows.forEach(r=>{
    const st=r.state;
    const badge=st==='pending'?'<span class="badge vfy warn">waiting for you</span>'
      :st==='done'?'<span class="badge vfy ok">saved</span>'
      :st==='failed'?'<span class="badge vfy bad">failed</span>'
      :st==='denied'?'<span class="badge vfy bad">declined</span>'
      :'<span class="badge vfy">'+st+'</span>';
    h+='<div class=provrow style="border-top:0;padding-top:8px;margin-top:8px">'+
       '<div class=row style="justify-content:space-between;gap:8px"><div style="min-width:0">'+
       '<b>'+esc(r.project)+'/'+esc(r.name)+'</b> '+badge+
       '<div class=hint style="overflow-wrap:anywhere">'+esc(r.url)+'</div>'+
       (r.err?'<div class=hint>'+esc(r.err)+'</div>':'')+
       (r.bytes?'<div class=hint>'+Math.round(r.bytes/1024)+' KB</div>':'')+'</div>'+
       (st==='pending'?('<div class=row style="flex:0 0 auto">'+
         '<button type=button onclick="fetchQAct('+r.id+',\'approve\')">Approve</button>'+
         '<button type=button class=warn onclick="fetchQAct('+r.id+',\'deny\')">Decline</button></div>'):'')+
       '</div></div>';
  });
  box.innerHTML=h;
}
function fetchQAct(id,op){
  fetch('/api/fetchq',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'id='+id+'&op='+op}).then(jok).catch(failToast).then(loadFetchQ);
}
)====="
// Safety ACTIVITY surface (CUM-215): the scanner's blocked/suspected log, per-entry
// owner actions (approve scoped / dismiss / report), and the scoped allowlist.
R"=====(
var _safetyReport={available:false,copy:''};
function loadSafety(){if(HOSTED)return;fetch('/api/safety').then(cardJson).then(function(d){cardBusyNote('safetyList',false);renderSafety(d);}).catch(function(e){if(onCardBusy(e,'safety',loadSafety,'safetyList'))return;var b=$('safetyList');if(b&&/loading/i.test(b.textContent))b.innerHTML='<p class=hint>Could not load activity. Trying again.</p>';
  var a=$('safetyAllow');if(a&&/loading/i.test(a.textContent))a.textContent='Could not load. Trying again.';});}
)====="
// Reuse the one full HTML escaper (connEsc, defined below and hoisted): it also
// escapes ' and ", so ids interpolated into inline handlers cannot break out (CUM-215).
R"=====(
)====="
// Lane E2-ASK1: how often a connector's tool ran after outside content, "<days since 1970> <number> <connector>__<tool> <c|n>"
// a line, the last at the end; a line that begins with @ is a tool list's checksum. The newest five stand open. A device that
// does not count sends nothing, and the section, the last of the page, stays away.
R"=====(
function safetyApps(t){
  $('safetyAppsSec').style.display=t===undefined?'none':'';
  const h=(t||'').split('\n').filter(l=>l>'0'&&l<'@').reverse().map(l=>{
    const [day,n,name,m]=l.split(' ');
    return '<div class=apprun style="border-top:1px solid var(--raise3);padding:6px 0;overflow-wrap:anywhere">'+connEsc(name).replace(/(.+?)__/,'<b>$1</b>: ')+'<div>'+
      (day>0?new Date(day*864e5).toLocaleDateString([],{timeZone:'UTC'}):'Day not known')+' &middot; '+(n==1?'once':connEsc(n)+' times')+
      ' &middot; '+(m==='c'?'':'not known if it ')+'changes something</div></div>';
  }),old=h.splice(5);
  $('safetyApps').innerHTML=(h.join('')||'None counted yet.')+(old[0]?'<details class=abmore><summary>Show '+old.length+' older</summary>'+old.join('')+'</details>':'');
}
function renderSafety(d){
  d=d||{};_safetyReport=d.report||{available:false,copy:''};
  var box=$('safetyList');
  if(box){
    var ents=d.entries||[];
    if(!ents.length){box.innerHTML='<p class=hint>Nothing flagged. Nothing has been blocked or held for review.</p>';}
    else{
      var h='';
      ents.forEach(function(e){
        var vbad=e.verdict==='blocked'?'<span class="badge vfy bad">blocked</span>':'<span class="badge vfy warn">suspected</span>';
        var sbad=e.status==='dismissed'?' <span class="badge vfy">dismissed</span>':e.status==='approved'?' <span class="badge vfy ok">approved</span>':'';
        var opts='<option value=pattern>this content</option>';
        if(e.sender)opts+='<option value=sender>this sender</option>';
)====="
        // "this type" (content-class) only for a genuine narrow category; a coarse
        // moderation rule would allow the whole gate, so it is not offered there.
R"=====(
        if(e.rule&&e.rule!=='moderation')opts+='<option value=content-class>this type</option>';
        var when=e.ts?new Date(e.ts*1000).toLocaleString():'';
        var rep=_safetyReport||{};var repNote='';
        var eid=connEsc(e.id);
        if(rep.pending&&rep.pendingId===e.id)repNote='<div class=hint>Reporting&hellip;</div>';
        else if(rep.last&&rep.last.id===e.id)repNote='<div class=hint>'+connEsc(rep.last.message||'')+'</div>';
        h+='<div class=provrow style="border-top:0;padding-top:8px;margin-top:8px"><div style="min-width:0">'+
           '<b>'+vbad+'</b>'+sbad+' <span class=hint>'+connEsc(e.rule)+' &middot; '+connEsc(e.channel)+(e.sender?' &middot; '+connEsc(e.sender):'')+'</span>'+
           '<div class=hint style="overflow-wrap:anywhere">'+connEsc(e.excerpt)+'</div>'+
           (when?'<div class=hint>'+connEsc(when)+'</div>':'')+
           '<div class=row style="margin-top:8px">'+
           '<select id="asc_'+eid+'" aria-label="Approve scope">'+opts+'</select>'+
           '<button type=button onclick="safetyApprove(\''+eid+'\')">Approve</button>'+
           '<button type=button class=warn onclick="safetyDismiss(\''+eid+'\')">Decline</button>'+
           '<button type=button onclick="safetyReport(\''+eid+'\')">Report</button>'+
           '</div>'+repNote+'</div></div>';
      });
      box.innerHTML=h;
    }
  }
  safetyApps(d.apps);
  var abox=$('safetyAllow');
  if(abox){
    var al=d.allow||[];
    if(!al.length){abox.innerHTML='None yet';}
    else{
      var scopeLabel={sender:'sender',"content-class":'type',pattern:'content'};
      var ah='';
      al.forEach(function(r){
        ah+='<div class=row style="justify-content:space-between;gap:8px;border-top:1px solid var(--raise3);padding:6px 0">'+
            '<div style="min-width:0;overflow-wrap:anywhere"><b>'+connEsc(scopeLabel[r.scope]||r.scope)+'</b>: '+connEsc(r.value)+'</div>'+
            '<button type=button class=warn style="flex:0 0 auto" onclick="safetyRevoke(\''+connEsc(r.id)+'\')">Revoke</button></div>';
      });
      abox.innerHTML=ah;
    }
  }
}
)====="
// The answer of an approve, dismiss or revoke by its status (review of 15 Dec 2026): 404 the item is gone, 409 the
// approved list is full, 401 the sign-in lapsed, 400 this choice can't approve it (the device's own sentence, a
// person's line, shown as it is: nothing is decided by its words), 507 storage is full; only a busy card (503) or a
// lost connection gets the plain retry. The list is read again after every answer: it says what is so now.
R"=====(
function _safetyDo(path,body,done,what){
  fetch('/api/safety/'+path,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams(body).toString()})
    .then(r=>r.json().catch(()=>({})).then(j=>({s:r.status,j:j})))
    .catch(()=>({s:0}))
    .then(x=>{toast(x.s===200?done:x.s===404?'That item was already handled. The list is now up to date.'
      :x.s===409?'The approved list is full. Remove an older approval, then try again.'
      :x.s===401?'Sign in again: scan the Sign-in QR on the device.'
      :x.s===400?(refusalText(x.j)||'This item can\'t be approved with that choice. Pick another choice, or dismiss it.')
      :x.s===507?STORAGE_FULL_MSG
      :'Couldn\'t '+what+'. Try again.',x.s===200?0:6000);loadSafety();});   // a reason stays long enough to read
}
function safetyApprove(id){
  var sel=$('asc_'+id);var scope=sel?sel.value:'pattern';
  _safetyDo('approve',{id:id,scope:scope},'Approved','approve');
}
function safetyDismiss(id){_safetyDo('dismiss',{id:id},'Declined','decline');}
function safetyRevoke(id){_safetyDo('allow/revoke',{id:id},'Revoked','revoke');}
function safetyReport(id){
)====="
  // The device queues the report on a worker task and returns 202 immediately; poll
  // GET /api/safety a few times to pick up the outcome (report.last) it records.
R"=====(
  fetch('/api/safety/report',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'id='+encodeURIComponent(id)})
    .then(r=>r.json().catch(()=>({})).then(j=>({s:r.status,j:j})))
    .then(x=>{
      if(x.s===202){toast('Reporting');_safetyPoll(6);}
      else toast(_why(x.j)||'Couldn\'t send the report. Try again.',6000);
      loadSafety();
    }).catch(failToast);
}
function _safetyPoll(n){
  if(n<=0)return;
  setTimeout(function(){
    fetch('/api/safety').then(cardJson).then(function(d){
      renderSafety(d);
      if(d&&d.report&&d.report.pending)_safetyPoll(n-1);   // still in flight: keep polling
    }).catch(function(e){if(e===CARD_BUSY)_safetyPoll(n-1);});   // busy: the next poll
  },1500);
}
if($('fetchpolsave'))$('fetchpolsave').onclick=()=>{
  const sv=_snap('fetchpolsave');orchApply({fetchPol:$('fetchpol').value}).then(ok=>{
    if(ok)sv();$('fetchpolmsg').textContent=ok?'Saved.':_NS();
  });
};
if($('modSave'))$('modSave').onclick=()=>{
  const sv=_snap('modSave');orchApply({modInbound:$('modInbound').checked?1:0,modOutbound:$('modOutbound').checked?1:0,
             modInjection:$('modInjection').checked?1:0}).then(ok=>{
    if(ok)sv();$('modmsg').textContent=ok?'Saved.':_NS();
  });
};
function renderBudgets(bp){
  const box=$('budgetRows'); if(!box)return;
  if(!bp.length){box.innerHTML='<p class=hint>No provider usage yet this month. Set a budget below to start tracking against a cap.</p>';return;}
  const kt=_kt2,P='<p class=hint style="margin:2px 0 0">';
  let h='';
  bp.forEach(p=>{
    const isCall=(p.callLimit>0)||(p.calls>0&&!p.tokens);
    const used=isCall?(p.calls||0):(p.tokens||0);
    const lim=isCall?(p.callLimit||0):(p.tokenLimit||0);
    const unit=isCall?'calls':'tokens';
)====="
    // W16: when a $ cap is set the bar tracks DOLLARS (the enforced axis);
    // otherwise the token/call axis as before. estCents is server-computed -
    // the same formula the refusal gate uses.
R"=====(
    const hasUsd=(p.centsLimit||0)>0;
    const pct=hasUsd?Math.min(100,(p.estCents||0)/p.centsLimit*100)
                    :(lim>0?Math.min(100,used/lim*100):0);
    const col=p.over?'#f0687a':(pct>80?'#e0b870':'#7fd1c8');
    const io=(p.tokIn||p.tokOut)?('in '+kt(p.tokIn)+' / out '+kt(p.tokOut)+' · '):'';
    const pr=((_um()||{}).provRate||{})[p.prov];
    const noPrice=hasUsd&&(p.unpriced||pr&&pr.src==='none'&&!pr.rCall);
    const approxCap=hasUsd&&!!p.approx&&!_d1Hint();
    const spend=hasUsd?(_usd(p.estCents||0,!!p.approx)+' / '+_usd(p.centsLimit,false))
                      :_usd(p.estCents||0,!!p.approx);
    const right=(lim>0?(kt(used)+' / '+kt(lim)+' '+unit):(kt(used)+' '+unit))+
                ' · '+spend+' · resets day '+(p.resetDay||1);
    h+='<div class=provrow style="border-top:0;padding-top:8px;margin-top:8px"><div class=row style="justify-content:space-between">'+
       '<b>'+(BUDLBL[p.prov]||p.prov)+(p.over?' <span class="badge vfy bad">over budget</span>':'')+'</b>'+
       '<span class=hint>'+io+right+'</span></div>'+
       ((lim>0||hasUsd)?'<div class=g style="margin-top:4px"><i style="width:'+pct+'%;background:'+col+'"></i></div>':'')+
       (noPrice?P+'Nothing prices this provider yet. Set a price under Prices so this cap can count.</p>':'')+
       (approxCap?P+'This cap now counts built-in estimates (~). Set your own under Prices to match your bill. <a href="#" class="act d1ok">Got it</a></p>':'')+'</div>';
  });
  box.innerHTML=h;
  box.querySelectorAll('.d1ok').forEach(a=>a.onclick=e=>{e.preventDefault();_d1Hint(1);renderBudgets(_usageBP);});
}
)====="
// D1: a $ cap counts built-in estimates; the Budgets row says so until "Got it".
R"=====(
let _d1Mem=false;
function _d1Hint(done){try{if(done){_d1Mem=true;localStorage.setItem('nimbusD1Hint','1');}return _d1Mem||localStorage.getItem('nimbusD1Hint')==='1';}catch(e){_quiet(e);return _d1Mem;}}
)====="
// ---- Spend graphs + $ estimates: every $ is the server's: a day's cost from /api/usage/history, the period's and all
// time's from its prices (/api/usage/models).
R"=====(
const PROVCOL={cumulo:'#e98fcf',openai:'#7fd1c8',anthropic:'#f0b45a',mistral:'#f0947a',zai:'#a3d977',tavily:'#6cb8ff',custom:'#c9a7f5'};
const OTHERCOL='#7b8290';
const SRCLBL={owner:'yours',router:'Cumulo price',provider:'your default',est:'~estimate',none:'not priced'};
function _bcls(s){return s==='owner'?'badge':(s==='router'||s==='provider')?'badge ext':'badge un';}
let _usageBP=[],_usageHist=null,_usageModels=null,_chartDays=30,_chartUnit='tok',_chartGroup='model',_chartHidden=new Set(),_provSlugs=null,_bpSig='';
try{const g=localStorage.getItem('nimbusUsageGroup');if(g==='model'||g==='prov')_chartGroup=g;}catch(e){_quiet(e);}
function _um(){const m=_usageModels;return (m&&Array.isArray(m.models))?m:null;}
function _aEsc(s){return _sEsc(String(s==null?'':s)).replace(/"/g,'&quot;');}
function _mLabel(prov,m){const pl=BUDLBL[prov]||prov;return !m?pl+' (before model tracking)':m==='~other'?pl+' other models':m;}
)====="
// A day's cost is the server's (usage_ledger.h bucketPrice): c what its requests cost when they were made, micro-USD;
// e an estimate; h part of it has no known model or price and counts at the provider's highest price.
R"=====(
function _addCost(k,b){k.c+=(b.c||0)/1e4;k.def=k.def||!!b.e;k.up=k.up||!!b.h;}
const _UPNOTE=' Some usage has no known model or price and counts at the highest price known for its provider, so the cost can read too high.';
function _usd(cents,approx){return '$'+(cents/100).toFixed(cents<10&&cents%1?3:2)+(approx?'~':'');}
function _usd0(cents){return '$'+(Math.round(cents)/100).toLocaleString('en-US',{minimumFractionDigits:Math.round(cents)%100?2:0});}   // an amount somebody set: $20, $12.50
function _usdOr(k){return k?(k.up?'up to ':'')+_usd(k.c,k.def):'$-';}
function _kt2(n){return (n||0)>=1e6?((n/1e6).toFixed(2)+'M'):(n||0)>=1000?((n/1000).toFixed(1)+'K'):(''+(n||0));}
function _allTimeCost(){   // the server's all-time estimate per provider (allEst)
  const u=_um();if(!u)return null;let c=0,def=false;
  Object.values(u.provRate||{}).forEach(r=>{c+=r.allEst||0;def=def||!!r.allApprox;});
  return {c:c,def:def};
}
const TOK='<small> tokens</small>';
function renderUsageSummary(){
  const box=$('usageSummary'); if(!box)return;
  let atI=0,atO=0,atC=0,pI=0,pO=0,pCost=0,pDef=false;
  _usageBP.forEach(p=>{atI+=p.totIn||0;atO+=p.totOut||0;atC+=p.totCalls||0;
    pI+=p.tokIn||0;pO+=p.tokOut||0;pCost+=p.estCents||0;pDef=pDef||!!p.approx;});
  const win=(days)=>{let i=0,o=0,c=0;const k={c:0,def:false,up:false};
)====="
    // today==0: clock never synced, and buckets carry real days - zeros until it is.
R"=====(
    if(_usageHist&&_usageHist.today&&Array.isArray(_usageHist.days)){const cut=_usageHist.today-days;
      _usageHist.days.forEach(b=>{if(b.d>cut){i+=b.in||0;o+=b.out||0;c+=b.calls||0;_addCost(k,b);}});}
    return {t:i+o,c:c,k:_usageHist?k:null};};
  const w7=win(7),w30=win(30);
  box.innerHTML=
    _tile('All time',_kt2(atI+atO)+TOK,_usdOr(_allTimeCost())+' est · '+_kt2(atC)+' calls',0,'')+
    _tile('This period',_kt2(pI+pO)+TOK,_usd(pCost,pDef)+' est · billing window',0,'')+
    _tile('Last 30 days',_kt2(w30.t)+TOK,_usdOr(w30.k)+' est · '+_kt2(w30.c)+' calls',0,'')+
    _tile('Last 7 days',_kt2(w7.t)+TOK,_usdOr(w7.k)+' est · '+_kt2(w7.c)+' calls',0,'')+
    (w30.k&&w30.k.up?'<p class=hint style="grid-column:1/-1;margin:0">'+_UPNOTE.trim()+'</p>':'');
}
)====="
// This period by model (the server's breakdown: rows add up to the provider and the tile).
R"=====(
function renderByModel(){
  const box=$('usageByModel'); if(!box)return;
  const u=_um(),kt=_kt2,live=_usageBP.filter(p=>(p.tokIn||0)+(p.tokOut||0)+(p.calls||0)>0);
  if(!u||!live.length){box.innerHTML='';return;}
  let h='<div class=bym><div class=bh>This period by model</div>';
  const row=(name,v,c,est)=>'<div class=br><span class=bn>'+name+'</span><span class=bv>'+v+' · '+_usd(c||0,est)+'</span></div>';
  live.forEach(p=>{const has=x=>x.prov===p.prov&&((x.pIn||0)+(x.pOut||0)+(x.pCr||0)+(x.pCw||0))>0;
    const tok=(p.tokIn||0)+(p.tokOut||0),pr=(u.provRate||{})[p.prov]||{};
    h+='<div class=bp><span>'+_sEsc(BUDLBL[p.prov]||p.prov)+'</span><span class=bv>'+
       (tok||!p.calls?kt(tok)+' tokens':kt(p.calls)+' calls')+' · '+_usd(p.estCents||0,!!p.approx)+'</span></div>';
    u.models.filter(has).forEach(x=>{h+=row(_sEsc(_mLabel(p.prov,x.m))+' <span class="'+_bcls(x.src)+'">'+(SRCLBL[x.src]||x.src)+'</span>',
      kt((x.pIn||0)+(x.pOut||0))+' tokens',x.est,x.src==='est');});
    (u.residual||[]).filter(has).forEach(r=>{h+=row('Earlier usage, model not recorded',kt((r.pIn||0)+(r.pOut||0))+' tokens',r.est,r.src==='est');});
    if(p.calls>0)h+=row('Searches',kt(p.calls)+' calls',pr.callEst,pr.srcCall==='est');
)====="
    // A paid custom endpoint with no price of yours counts at the highest built-in rate.
R"=====(
    if(p.prov==='custom'&&u.models.some(x=>has(x)&&x.src==='est'))
      h+='<p class=hint style="margin:2px 0 6px">Custom endpoint: an estimate at the highest built-in price until you set its real price under Prices.</p>';});
  box.innerHTML=h+'</div>';
}
function loadUsageDays(){fetch('/api/usage/history').then(jok).then(d=>{_usageHist=d;renderUsageSummary();renderUsageChart();}).catch(()=>{});}
function loadUsageHistory(){loadUsageDays();loadUsageModels();}
function loadUsageModels(){
  fetch('/api/usage/models').then(jok).then(d=>{_usageModels=(d&&Array.isArray(d.models))?d:null;renderUsageAll();}).catch(()=>{});
}
function renderUsageAll(){renderCeiling();renderBudgetLog();renderBudgets(_usageBP);budFill();renderUsageSummary();renderByModel();renderUsageChart();renderPrices();}
)====="
// Lane DEF: the monthly spend ceiling across all providers (GET /api/orch usage.ceiling):
// this month's estimate against the ceiling, and whether paid calls are paused.
R"=====(
let _usageCeil=null;
)====="
// Lane DEF2: the ceiling can be off (the owner's choice, or provider limits set), each
// provider's own monthly limit is a hard stop listed below it, and a daily warning.
R"=====(
function _ceilMeter(c){
  if(c.active===false)return '<div class=row style="justify-content:space-between"><b>'+_usd(c.spentCents,true)+
    ' this month, no overall ceiling</b><span class=hint>'+(c.ownerSet?'Turned off':'Off: your provider limits apply')+
    '</span></div>';
  const pct=c.limitCents>0?Math.min(100,c.spentCents/c.limitCents*100):0;
  const col=c.frozen?'#f0687a':(pct>=80?'#e0b870':'#7fd1c8');
  return '<div class=row style="justify-content:space-between"><b>'+_usd(c.spentCents,true)+' of '+
    _usd(c.limitCents,false)+' this month'+(c.frozen?' <span class="badge vfy bad">paid calls paused</span>':'')+
    '</b><span class=hint>'+(c.resetsOn?'Starts again '+_sEsc(c.resetsOn):'')+'</span></div>'+
    '<div class=g style="margin-top:4px"><i style="width:'+pct+'%;background:'+col+'"></i></div>';
}
function _ceilProviders(c){
  const rows=(c.providers||[]).filter(p=>p.capCents>0);
  if(!rows.length)return '';
  return '<p class=hint style="margin:6px 0 2px">Provider limits (every paid call counts; at its limit a provider pauses and the others keep working):</p>'+
    rows.map(p=>'<div class=row style="justify-content:space-between"><span>'+_sEsc(_provLabel(p.p))+': '+
      _usd(p.spentCents,true)+' of '+_usd(p.capCents,false)+
      (p.frozen?' <span class="badge vfy bad">paused</span>':'')+'</span><span class=hint>'+
      (p.resetsOn?'Starts again '+_sEsc(p.resetsOn):'')+'</span></div>').join('');
}
function _provLabel(slug){const m={anthropic:'Anthropic',openai:'OpenAI',mistral:'Mistral',zai:'Z.ai',cumulo:'Cumulo Nimbus',tavily:'Tavily',custom:'Custom endpoint'};return m[slug]||slug;}
function renderCeiling(){
  const box=$('ceilMeter'),c=_usageCeil; if(!box)return;
  if($('dailyRow'))$('dailyRow').hidden=!c||c.dailyWarnCents===undefined;   // a device without the daily warning
)====="
// the device itself may not know its limits yet, right after a start
R"=====(
  if(!_WAIT.orch&&(!c||c.loaded))_waiting('ceil',false);
  if(!c||!c.loaded){box.innerHTML='';if($('ceilProv'))$('ceilProv').innerHTML='';return;}
  box.innerHTML=_ceilMeter(c);
  if($('ceilProv'))$('ceilProv').innerHTML=_ceilProviders(c);
  const on=$('ceil_on'),inp=$('ceil_usd'),day=$('daily_usd');
  if(on&&!on.dataset.edited)on.checked=c.active!==false;
  if(inp&&document.activeElement!==inp&&!inp.dataset.edited)inp.value=c.limitCents>0?c.limitCents/100:'';
  if(day&&document.activeElement!==day&&!day.dataset.edited)day.value=c.dailyWarnCents>0?(c.dailyWarnCents/100):'';
  if($('dailymsg')&&c.dailyWarnCents>0&&!$('dailymsg').dataset.said)
    $('dailymsg').textContent='Today so far: '+_usd(c.todayCents||0,true)+'. One message a day past the warning.';
}
)====="
// Lane BUD: the limit changes made with /budget from Telegram or the web chat (GET
// /api/orch usage.ceiling.changes, newest first): when, from where, what changed.
R"=====(
function renderBudgetLog(){
  const box=$('budLog'),c=_usageCeil; if(!box)return;
  const rows=(c&&Array.isArray(c.changes))?c.changes.slice(0,3):[];
  if(!rows.length){box.innerHTML='';return;}
  const src={telegram:'Telegram',web:'web chat',serial:'serial console'};
  const when=t=>t?new Date(t*1000).toLocaleString([],{day:'numeric',month:'short',hour:'2-digit',minute:'2-digit'}):'Time not known';
  box.innerHTML='<p class=hint style="margin:6px 0 2px">Changed by command:</p>'+rows.map(r=>
    '<div class=hint>'+_sEsc(when(r.t))+' ('+_sEsc(Object.prototype.hasOwnProperty.call(src,r.src)?src[r.src]:String(r.src||''))+'): '+_sEsc(String(r.text||''))+'</div>').join('');
}
if($('ceil_usd'))$('ceil_usd').oninput=()=>{$('ceil_usd').dataset.edited='1';};
if($('ceil_on'))$('ceil_on').onchange=()=>{$('ceil_on').dataset.edited='1';};
if($('daily_usd'))$('daily_usd').oninput=()=>{$('daily_usd').dataset.edited='1';};
)====="
// The ceiling is dollars in the UI, CENTS on the wire (spendCeil, 1 to 100,000 USD; off).
R"=====(
if($('ceilsave'))$('ceilsave').onclick=()=>{
  if($('ceil_on')&&!$('ceil_on').checked){
    orchApply({spendCeil:'off'}).then(ok=>{
      if(ok===false){$('ceilmsg').textContent=_NS();return;}
      delete $('ceil_on').dataset.edited;
      $('ceilmsg').textContent=HOSTED?'No monthly limit now. Paid calls never pause on this instance.':'The overall monthly ceiling is off. Provider limits still apply.';
      loadOrch();
    });
    return;
  }
  const usd=+$('ceil_usd').value||0;
  if(usd<1||usd>100000){$('ceilmsg').textContent='Enter an amount from $1 to $100,000.';return;}
  orchApply({spendCeil:Math.round(usd*100)}).then(ok=>{
    if(ok===false){$('ceilmsg').textContent=_NS();return;}
    delete $('ceil_usd').dataset.edited;
    if($('ceil_on'))delete $('ceil_on').dataset.edited;
    $('ceilmsg').textContent='Monthly spend ceiling set to '+_usd0(usd*100)+'.';
    loadOrch();
  });
};
)====="
// The daily warning: dollars in the UI, CENTS on the wire (dailyWarn; 0 = the built-in rule).
R"=====(
if($('dailysave'))$('dailysave').onclick=()=>{
  const raw=$('daily_usd').value.trim(),usd=raw===''?0:+raw;
  if(!(usd>=0)||usd>100000){$('dailymsg').textContent='Enter an amount from $0.01 to $100,000, or leave it empty.';return;}
  const cents=Math.round(usd*100);
  if(usd>0&&cents<1){$('dailymsg').textContent='Enter at least $0.01, or leave it empty.';return;}
  orchApply({dailyWarn:cents}).then(ok=>{
    $('dailymsg').dataset.said='1';
    if(ok===false){$('dailymsg').textContent=_NS();return;}
    delete $('daily_usd').dataset.edited;
    $('dailymsg').textContent=cents?'Daily spend warning set to $'+(cents/100).toFixed(2)+'.':'The built-in daily warning per provider applies.';
    loadOrch();
  });
};
)====="
// One provider's models: its color mixed toward black or white by rank.
R"=====(
function _shade(hex,r){const n=parseInt(hex.slice(1),16),f=[0,-.35,.4,-.55,.65,-.2,.22,-.68][r%8];
  return 'rgb('+[16,8,0].map(s=>{const c=n>>s&255;return Math.round(f<0?c*(1+f):c+(255-c)*f);}).join()+')';}
function _cssVar(n,d){try{return getComputedStyle(document.documentElement).getPropertyValue(n).trim()||d;}catch(e){_quiet(e);return d;}}
function _chartSeries(today,days){
  const perDay={},tot={},meta={},k={c:0};
  (_usageHist.days||[]).forEach(b=>{const off=today-b.d;if(off<0||off>=days)return;
    const m=b.m||'',key=_chartGroup==='prov'?b.prov:(b.prov+'|'+m);
    let v=(b.in||0)+(b.out||0);
    if(_chartUnit!=='tok'){v=(b.c||0)/1e4;_addCost(k,b);}
    (perDay[b.d]=perDay[b.d]||{})[key]=(perDay[b.d][key]||0)+v;
    tot[key]=(tot[key]||0)+v;meta[key]={prov:b.prov,m:_chartGroup==='prov'?null:m};});
  return {perDay:perDay,tot:tot,meta:meta,def:k.def,up:k.up};
}
)====="
// Top 8 series, the rest folded into "Other models".
R"=====(
function _chartPlan(s){
  const keys=Object.keys(s.tot).filter(k=>s.tot[k]>0).sort((a,b)=>s.tot[b]-s.tot[a]),rank={},out=[];
  keys.slice(0,8).forEach(k=>{const t=s.meta[k],p=t.prov,c=PROVCOL[p]||OTHERCOL,r=rank[p]||0;rank[p]=r+1;
    out.push({k:k,keys:[k],p:p,col:t.m===null?c:_shade(c,r),label:t.m===null?(BUDLBL[p]||p):
      _mLabel(p,t.m)+(t.m&&t.m!=='~other'?' ('+(p==='cumulo'?'Cumulo':BUDLBL[p]||p)+')':'')});});
  out.sort((a,b)=>a.p<b.p?-1:a.p>b.p?1:s.tot[b.k]-s.tot[a.k]);
  if(keys.length>8)out.push({k:'~fold',keys:keys.slice(8),col:OTHERCOL,label:'Other models'});
  return out;
}
function renderUsageChart(){
  const cv=$('usageChart'); if(!cv)return;
)====="
  // Nothing to draw: a slim empty-state line, not a large empty canvas (CUM-214).
R"=====(
  const msg=$('usageChartMsg'),lg=$('usageLegend');
  const show=(on,t)=>{cv.style.display=on?'':'none';if(lg)lg.style.display=on?'':'none';if(msg)msg.textContent=t;return on;};
  const run=' - run a chat or Telegram turn and it will appear here.';
  if(!_usageHist||!Array.isArray(_usageHist.days))return show(false,'No usage recorded yet'+run);
  const today=_usageHist.today||0,days=_chartDays;
  if(!today)return show(false,'Device clock not set yet - daily history starts once it syncs.');
  const s=_chartSeries(today,days),series=_chartPlan(s),shown=series.filter(x=>!_chartHidden.has(x.k));
  const sum=(row,x)=>x.keys.reduce((a,k)=>a+(row[k]||0),0);
  let maxV=0;
  for(let i=0;i<days;i++){const row=s.perDay[today-days+1+i];if(row)maxV=Math.max(maxV,shown.reduce((a,x)=>a+sum(row,x),0));}
  if(!series.length)return show(false,'No usage recorded in this window yet'+run);
  show(true,(s.def?'~ marks a built-in price estimate, or a day that got its price later.':'')+(s.up?_UPNOTE:''));
  const dpr=window.devicePixelRatio||1,W=Math.max(280,cv.clientWidth||880),H=W<560?210:260;
  cv.width=Math.round(W*dpr);cv.height=Math.round(H*dpr);cv.style.height=H+'px';
  const ctx=cv.getContext('2d');ctx.setTransform(dpr,0,0,dpr,0,0);ctx.clearRect(0,0,W,H);
)====="
  // Round gridlines (1/2/2.5/5 x 10^k): the axis tops out at the first step past the tallest day.
R"=====(
  const p10=maxV?Math.pow(10,Math.floor(Math.log10(maxV/3))):1,f=maxV/3/p10,step=(f<=1?1:f<=2?2:f<=2.5?2.5:f<=5?5:10)*p10,top=maxV?step*Math.ceil(maxV/step):0;
  const padL=W<560?44:52,padB=22,ph=H-10-padB,ink=_cssVar('--ink3','#8790a0'),scale=top?ph/top:0;
  ctx.font='12px system-ui';ctx.fillStyle=ink;ctx.strokeStyle=_cssVar('--line','#2a2d36');
  for(let v=0;top&&v<=top+step/2;v+=step){const y=H-padB-v*scale;
    ctx.beginPath();ctx.moveTo(padL,y);ctx.lineTo(W-6,y);ctx.stroke();
    ctx.fillText(_chartUnit==='tok'?_kt2(Math.round(v)):('$'+(v/100).toFixed(v>=100&&v%100===0?0:2)),4,y+4);}
  const slot=(W-padL-10)/days,bw=Math.max(2,Math.floor(slot)-2),every=Math.ceil(days/Math.max(2,Math.floor((W-padL)/56)));
  for(let i=0;i<days;i++){
    const d=today-days+1+i,row=s.perDay[d],x=padL+i*slot;let y=H-padB;
    if(row)shown.forEach(z=>{const h=sum(row,z)*scale;if(h){ctx.fillStyle=z.col;ctx.fillRect(x,y-h,bw,h);y-=h;}});
    if(days<=7||i%every===0){const dt=new Date(d*86400000);ctx.fillStyle=ink;ctx.fillText((dt.getUTCMonth()+1)+'/'+dt.getUTCDate(),x-2,H-6);}
  }
  if(lg){lg.innerHTML=series.map(x=>{const off=_chartHidden.has(x.k);return '<button type=button class="lchip'+(off?' off':'')+'" data-k="'+_aEsc(x.k)+
      '" aria-pressed='+!off+'><i style="background:'+x.col+'"></i>'+_sEsc(x.label)+'</button>';}).join('');
    lg.querySelectorAll('.lchip').forEach(b=>b.onclick=()=>{const k=b.dataset.k;if(!_chartHidden.delete(k))_chartHidden.add(k);renderUsageChart();});}
}
document.querySelectorAll('.rangeBtn').forEach(b=>b.onclick=()=>{_chartDays=+b.dataset.days;_syncChartBtns();renderUsageChart();});
const _CB=[['unitTok','u','tok'],['unitUsd','u','usd'],['groupModel','g','model'],['groupProv','g','prov']];
_CB.forEach(([id,k,v])=>{if($(id))$(id).onclick=()=>{if(k==='g'){_chartGroup=v;try{localStorage.setItem('nimbusUsageGroup',v);}catch(e){_quiet(e);}}
  else _chartUnit=v;_syncChartBtns();renderUsageChart();};});
function _syncChartBtns(){
  const css=a=>(PHONE.matches?'':'padding:5px 10px;')+'font-size:12px'+(a?';background:var(--teal);color:#052420':';background:var(--raise3);color:var(--ink2)');
  document.querySelectorAll('.rangeBtn').forEach(b=>b.style.cssText=css(+b.dataset.days===_chartDays));
  _CB.forEach(([id,k,v])=>{const b=$(id),a=(k==='g'?_chartGroup:_chartUnit)===v;if(b){b.style.cssText=css(a);b.setAttribute('aria-pressed',a);}});
}
)====="
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-SPD1: the month like a phone's data screen: this month's spend added up day by day (the usage history's
// UTC days, each at what it cost) against the monthly warning and ceiling, with a text summary for a screen reader;
// today's and the month's totals from the spend counter (GET /api/orch usage.ceiling). The monthly warning and the
// daily cap are set here (monthWarn, dailyCap, cents; 0 = the built-in warning, no cap).
R"=====(
function _mDays(c){const y=c.month/100|0,m=c.month%100,v=Array(new Date(Date.UTC(y,m,0)).getUTCDate()).fill(0);
((_usageHist||{}).days||[]).forEach(b=>{const t=new Date(b.d*864e5);if(t.getUTCFullYear()==y&&t.getUTCMonth()+1==m){v[t.getUTCDate()-1]+=(b.c||0)/1e4;v.up=v.up||!!b.h;}});return v;}
function renderSpend(){const cv=$('spC'),c=_usageCeil,M=$('spM'),has=!!c&&c.dayCapCents!==undefined,dm=$('dailymsg');if(!cv)return;
$('spendSec').hidden=!has;document.querySelectorAll('.figrow').forEach(r=>{const i=r.querySelector('input'),v=has&&c[i.dataset.c];r.hidden=!has;if(document.activeElement!==i&&!i.dataset.edited)i.value=v>0?v/100:'';});
if(has&&!c.dailyWarnCents&&!dm.dataset.said)dm.textContent="One message a day once today's spend passes it. Empty or 0: the built-in warning, for each provider past the larger of $5 or three times its usual day.";
const say=t=>{cv.hidden=!!t;$('spS').textContent='';M.textContent=t||'Days are UTC dates; the caps count your local day.';};
if(!has||!c.loaded||!c.month)return say('Shown once the clock is set.');
const cap=c.active?c.limitCents:0,w=c.monthWarnCents||cap*.8,of=(x,l)=>_usd(x,x>0)+(l?' of '+_usd(l,0):'');
$('spH').textContent='Today '+of(c.todayCents,c.dayCapCents)+(c.stop=='day'?', paused until midnight':'')+' · this month '+of(c.spentCents,cap)+(c.stop=='month'?', paused':'')+(c.figuresUnread?" \u00b7 caps not applied":'');
if(!_usageHist)return say('Usage is loading.');
let v=_mDays(c),s=0;const up=v.up,d=new Date(((_usageHist||{}).today||Date.now()/864e5|0)*864e5),t=d.getUTCMonth()+1==c.month%100?d.getUTCDate()-1:v.length-1;
v=v.map((x,i)=>i>t?null:s+=x);
if(!(s>0))return say('No spending recorded this month yet.');
say('');if(up)M.textContent+=_UPNOTE;const sum='Month so far '+_usd(c.spentCents,1)+(cap?' of '+_usd(cap,0)+' ceiling':'')+(w?', warning at '+_usd(w,0):'');$('spS').textContent=sum;cv.setAttribute('aria-label',sum);
const r=window.devicePixelRatio||1,W=Math.max(280,cv.clientWidth||880),H=W<560?190:230,g=cv.getContext('2d'),ln=[[w,c.monthWarnCents?'Warning':'Built-in warning'],[cap,'Ceiling']];
cv.width=W*r|0;cv.height=H*r|0;cv.style.height=H+'px';g.setTransform(r,0,0,r,0,0);g.clearRect(0,0,W,H);
const top=Math.max(1,s,cap,w)*1.12,L=48,B=20,y=x=>H-B-x/top*(H-10-B),n=v.length,sl=(W-L-8)/n,ink=_cssVar('--ink3','#8790a0');
g.font='12px system-ui';g.fillStyle=ink;g.fillText(_usd(top/1.12,0),2,y(top/1.12)+4);g.fillText('$0',2,H-B+4);
for(let i=0;i<n;i+=5)g.fillText(i+1,L+i*sl,H-5);
g.fillStyle=g.strokeStyle=_cssVar('--teal','#3cc8b4');g.lineWidth=2;g.beginPath();let e=L;
v.forEach((x,i)=>{if(x!=null)i?g.lineTo(e=L+i*sl+sl/2,y(x)):g.moveTo(L+sl/2,y(x));});
g.stroke();g.lineTo(e,H-B);g.lineTo(L+sl/2,H-B);g.globalAlpha=.18;g.fill();g.globalAlpha=1;
ln.forEach(([x,l],j)=>{if(!x)return;g.strokeStyle=g.fillStyle=_cssVar(j?'--crit':'--warn','#f0687a');g.lineWidth=1.5;g.setLineDash(j?[]:[5,4]);
g.beginPath();g.moveTo(L,y(x));g.lineTo(W-8,y(x));g.stroke();g.setLineDash([]);g.fillText(l+' '+_usd(x,0),L+4,y(x)-4);});}
document.querySelectorAll('.figrow').forEach(r=>{const i=r.querySelector('input'),h=r.querySelector('.hint'),k=i.dataset.k,cap=k=='dailyCap';i.oninput=()=>{i.dataset.edited=1;};
r.querySelector('button').onclick=()=>{const c=Math.round((+i.value||0)*100);
if(i.validity.badInput||!(c>=0)||c>1e7||cap&&c&&c<100){h.textContent='Enter '+(cap?'$1':'$0.01')+' to $100,000, or leave it empty.';return;}
orchApply({[k]:c}).then(ok=>{if(ok===false){h.textContent=_NS();return;}delete i.dataset.edited;h.textContent=c?'Saved: '+_usd(c,0)+'.':cap?'No daily cap.':'The built-in warning applies.';loadOrch();});};});
{const a=renderCeiling,b=renderUsageChart;renderCeiling=function(){a();renderSpend();};renderUsageChart=function(){b();renderSpend();};}
)====="
#endif
// ---- Prices: per model (mrate2: in, out, cached read, 5-minute and 1-hour write, micro-USD
// per 1M) + "Any other" (rates, cents).
R"=====(
function _priceProvs(){return (_provSlugs||[]).concat(Object.keys(PROVLBL),['custom','tavily']).filter((v,i,a)=>a.indexOf(v)===i);}
function _provOptLabel(p){return p==='tavily'?'Tavily (search)':(BUDLBL[p]||p);}
function _fillProvSelect(sel,dflt){
  const provs=_priceProvs(),sig=provs.join();
  if(!sel||sel.dataset.sig===sig)return;
  const cur=sel.value;sel.dataset.sig=sig;
  sel.innerHTML=provs.map(p=>'<option value="'+_aEsc(p)+'">'+_sEsc(_provOptLabel(p))+'</option>').join('');
  sel.value=provs.indexOf(cur)>=0?cur:dflt;
}
function _dollars(micro){return micro?String(+(micro/1e6).toFixed(4)):'';}
function _ph(v,src){return v?(src==='est'?'~':'')+_dollars(v):'';}
function _priceIn(m,f,cap,v,ph,name){
  return '<label class=pi><span>'+cap+'</span><input type=number min=0 step=0.01 data-f='+f+
    ' data-m="'+_aEsc(m)+'" value="'+_aEsc(v)+'" placeholder="'+_aEsc(ph)+'" aria-label="'+_aEsc(name+' '+cap)+'"></label>';
}
const _PF=[['out','$ per 1M out'],['cr','Cached read, $ per 1M tokens'],['w5','5-minute write, $ per 1M tokens'],['w1h','1-hour write, $ per 1M tokens']];
function _priceRow(m,name,sub,v,ph,src){   // v, ph: [in,out,cr,w5,w1h], [in,out] or [searches]
  const b=a=>'<button type=button'+(a==='clear'?' class=clr':'')+' data-a='+a+' data-m="'+_aEsc(m)+'">'+(a==='clear'?'Clear':'Save')+'</button>';
  return '<div class=pm>'+_sEsc(name)+(sub?'<small>'+sub+'</small>':'')+'</div>'+
    _priceIn(m,'in',v.length>1?'$ per 1M in':'$ per 1,000',v[0],ph[0],name)+
    _PF.map(([f,cap],i)=>v.length>i+1?_priceIn(m,f,cap,v[i+1],ph[i+1],name):'<span></span>').join('')+
    '<span><span class="'+_bcls(src)+'">'+(SRCLBL[src]||src)+'</span></span><div class=pa>'+b('save')+b('clear')+'</div>';
}
function renderPrices(force){
  const box=$('priceRows'),sel=$('price_prov');if(!box||!sel)return;
  _fillProvSelect(sel,'openai');_fillProvSelect($('bud_prov'),'openai');
)====="
  // Only another provider chosen (force) clobbers a price being typed or not yet saved: not the 5 s poll, and not the
  // answer that comes after the tab was opened (E2-FIX651).
R"=====(
  if(!force&&(box.contains(document.activeElement)||[...box.querySelectorAll('input')].some(i=>i.value!==i.defaultValue)))return;
  const u=_um(),prov=sel.value;
  if(!u){box.innerHTML='<p class=hint style="grid-column:1/-1">Prices are loading.</p>';return;}
  const pr=(u.provRate||{})[prov]||{},bp=_usageBP.find(x=>x.prov===prov)||{},c=v=>v?String(v/100):'';
  let h=['Model','$ per 1M in','$ per 1M out','Cached read','5-minute write','1-hour write','Price',''].map(t=>'<div class=ph>'+t+'</div>').join('');
  if(prov==='tavily')h+=_priceRow('*','Searches','Dollars per 1,000 searches',[c(bp.rateCall)],[_ph(pr.rCall,pr.srcCall)],pr.srcCall||'none');
  else{((u.editable||{})[prov]||[]).forEach(r=>{h+=_priceRow(r.m,r.m,'',[r.oIn,r.oOut,r.oCr,r.oW5,r.oW1h].map(_dollars),
       [_ph(r.rIn,r.src),_ph(r.rOut,r.src),_ph(r.rCr,r.src),_ph(r.rW5,r.src),_ph(r.rW1h,r.src)],r.src);});
    h+='<div class=sep></div>'+_priceRow('*','Default for '+_provOptLabel(prov)+' models','Used instead of ~estimates and for unpriced models',[c(bp.rateIn),c(bp.rateOut)],
       [_ph(pr.fIn,pr.fSrc),_ph(pr.fOut,pr.fSrc)],pr.fSrc||'none');}
  box.innerHTML=h;
  box.querySelectorAll('button[data-a]').forEach(b=>b.onclick=()=>_savePrice(prov,b.dataset.m,b.dataset.a==='clear'));
}
function _savePrice(prov,m,clear){
  const box=$('priceRows'),msg=$('ratemsg'),bp=_usageBP.find(x=>x.prov===prov)||{};
  const val=f=>{const i=[...box.querySelectorAll('input[data-f='+f+']')].find(x=>x.dataset.m===m);return clear||!i?0:parseFloat(i.value)||0;};
  const mi=f=>Math.min(4294967295,Math.max(0,Math.round(val(f)*1e6))),c=f=>Math.max(0,Math.round(val(f)*100));
  const body=m!=='*'?{mrate2:[prov,mi('in'),mi('out'),mi('cr'),mi('w5'),mi('w1h'),m].join(':')}
    :{rates:prov+':'+(prov==='tavily'?(bp.rateIn||0)+':'+(bp.rateOut||0)+':'+c('in'):c('in')+':'+c('out')+':'+(bp.rateCall||0))};
  if(msg)msg.textContent='';
  if(box.contains(document.activeElement))document.activeElement.blur();
)====="
  // Only the saved row turns clean: a price typed in another row survives the reload.
R"=====(
  orchApply(body).then(ok=>{if(msg)msg.textContent=ok===false?lastFailText():(clear?'Price cleared':'Price saved')+' - estimates updated. Days counted since version 6.5.1 at a known price keep their cost.';
    if(ok!==false){box.querySelectorAll('input').forEach(i=>{if(i.dataset.m===m){if(clear)i.value='';i.defaultValue=i.value;}});loadUsageModels();loadUsageDays();}});
}
if($('price_prov'))$('price_prov').onchange=()=>{if($('ratemsg'))$('ratemsg').textContent='';renderPrices(1);};
)====="
// Hosted (CUM-279): no usage ledger there yet, so no price and budget editors. It has the monthly limit, and at the
// limit the chat sends the person here to raise it (E2-PAGE2 N1): of Budgets that row stays.
R"=====(
function applyHostedUsage(){
  if(!HOSTED)return;
  try{const ps=$('pricesSec'),bs=$('budgetsSec');
    if(bs)[...bs.children].forEach(e=>{if(e.tagName==='H2')e.textContent='Monthly limit';else if(e.id!=='ceilSec')e.style.display='none';});
    if(ps&&!$('hostedUsageLine')){ps.style.display='none';
      const n=document.createElement('div');n.id='hostedUsageLine';n.className='hint';n.style.margin='14px 0';
      n.textContent='Prices are built-in estimates on this instance.';
      ps.parentNode.insertBefore(n,ps);}
  }catch(e){_tell(e);}
}
applyHostedUsage();
_syncChartBtns();
_fillProvSelect($('bud_prov'),'openai');
_fillProvSelect($('price_prov'),'openai');
)====="
// History loads lazily on the Usage tab (review: an unconditional page-load fetch
// pulled the multi-KB bucket payload in EVERY mode, including Notifier).
R"=====(
function loadOrch(){if(!canPoll())return;const g=_wg;fetch('/api/orch').then(jok).then(d=>{if(_fresh(g))applyOrch(d);}).catch(()=>{});}
)====="
// Connectors: GET is SANITIZED (secrets -> hasTok/hasOauth flags), shown as status
// only; the textarea is for authoring and a save REPLACES the whole list (so a
// round-trip can never silently strip a stored token).
R"=====(
function connRe(t){window._connPolls=0;t?setTimeout(loadConnectors,t):loadConnectors();}
var CONN_NS='<span class="badge vfy unk">not saved</span>';
function connPost(b,u){return fetch(u||'/api/connectors',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams(b).toString()});}
function connEsc(s){return String(s==null?'':s).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));}
)====="
// Which providers actually run this connector, and how, right now.
R"=====(
function connAvail(prov,host,keyed,auth,ws){
if(prov==='any')prov=host||'openai';
if(!keyed||!keyed[prov])return{cls:'unk',txt:prov+' key missing'};
if(auth===0)return{cls:'bad',txt:'refused'};
if(prov==='openai')return host==='openai'?{cls:'ok',txt:'live on your turns'}:{cls:'ext',txt:'via sessions'};
if(prov==='anthropic')return{cls:'ext',txt:'via sessions'};
if(prov==='mistral'){
)====="
    // A Mistral Studio connector authenticates in the owner's Mistral account (auth==2: not
    // connected there yet), so say exactly that. Once connected it runs on Mistral turns or a
    // spawned Mistral sub-session (core connectorScope SubsessionsOnly). CUM-537: until the
    // device's post-save workspace check lands it is unchecked, not missing. Lane CONN: a head
    // that refuses built-in connectors (mistral-large-4-0) never runs them on its own turns,
    // so even a connected one is via sessions.
R"=====(
if(ws==='checking')return{cls:'unk',txt:'checking your Mistral workspace'};
if(ws==='unchecked')return{cls:'unk',txt:'Mistral workspace not checked'};
if(auth===2)return{cls:'unk',txt:'connect it in Mistral'};
return host==='mistral'&&!window._connRefuses?{cls:'ok',txt:'live on your turns'}:{cls:'ext',txt:'via sessions'};
}
return{cls:'unk',txt:'configured'};
}
)====="
// The kind a connector attaches as depends on the chosen provider.
R"=====(
var MISTRAL_BUILTINS={web_search:1,web_search_premium:1,code_interpreter:1,image_generation:1,document_library:1};
function connKindFor(prov,k){
)====="
// hosted tool vs Studio connector
R"=====(
if(prov==='mistral')return MISTRAL_BUILTINS[k.id]?'builtin':'connector';
)====="
// OpenAI first-party connector_id
R"=====(
if(prov==='openai'&&k.cid)return 'connector';
)====="
// BYO remote MCP by URL (+ token)
R"=====(
return 'mcp';
}
)====="
// Does one account answer? One found with a key whose last check did, or an app the instance calls itself that has told its tools.
R"=====(
function _appAnswers(cfg,d){const m=(d.discovered||{}).mistral;
return ((m&&m.connectors)||[]).some(c=>c.active!==false&&c.accounts.some(a=>a.state==='answers'))||cfg.some(c=>c.en&&connOwn(c)&&c.appr===1&&c.auth!==0&&connRows(c).length>0);}
)====="
// The connector_id to prefill: Mistral's own workspace id (gcal -> google_calendar)
// when Mistral runs it, else the OpenAI first-party default.
R"=====(
function connCidDefault(prov,k){ return prov==='mistral'?(k.mcid||k.id):(k.cid||''); }
function loadConnectors(poll){
)====="
  // A poll (the timer below, poll===true) stops once signed out or paused, like
  // every poller. Any other call (tab open, save, a handler's event) loads in full.
R"=====(
if(poll===true&&!canPoll())return;
const g=_wg;
fetch('/api/connectors').then(jok).then(d=>{
)====="
// legacy-shape guard
R"=====(
if(Array.isArray(d))d={configured:d,known:[],keyed:{},host:''};
d.old=!_fresh(g);
const cfg=d.configured||[],keyed=d.keyed||{},host=d.host||'';let known=d.known||[];window._connSays=d.says;
)====="
// The apps that are on: those set here and those found with a key, each once.
R"=====(
{const on=cfg.filter(c=>c.en&&c.kind!=='builtin').map(c=>(c.cid||c.name||'').toLowerCase()),m=(d.discovered||{}).mistral;
window._apps=new Set(on.concat(((m&&m.connectors)||[]).filter(c=>c.active!==false&&c.accounts.length).map(c=>c.name.toLowerCase()))).size;}
window._appOk=_appAnswers(cfg,d);
_try(drawWelcome);_try(setRows);
const byId={};cfg.forEach((c,i)=>{c.nth=cfg.slice(0,i).filter(x=>x.name===c.name).length;byId[c.type||c.name]=c;if(!byId[c.name])byId[c.name]=c;});
const knownIds={};known.forEach(k=>knownIds[k.id]=1);
)====="
  // Code Interpreter is the Code sandbox switch under Tools, never a card here.
R"=====(
const CS='code_interpreter';
const extra=cfg.filter(c=>!knownIds[c.type]&&!knownIds[c.name]&&c.type!==CS&&c.name!==CS);
known=known.filter(k=>k.id!==CS&&(k.kind!=='builtin'||keyed.mistral||byId[k.id]));
known.forEach(k=>{k.providers=(k.providers||'').split(',').sort((a,b)=>!!keyed[b]-!!keyed[a]).join();});   // one he has a key for is offered first
const cards=known.map(k=>[k,byId[k.id]]).concat(extra.map(c=>[{id:c.name,name:c.name,providers:c.prov,kind:c.kind,cid:c.cid||'',cred:'Credential / token',desc:'Added by hand.',docs:''},c]))
.sort(([j,a],[k,b])=>!!b-!!a||(j.kind==='builtin')-(k.kind==='builtin'));   // what is set up first, Mistral's own tools last
)====="
  // CUM-537: a poll refreshes only each card's status badge. Rebuilding the cards
  // would wipe a token being typed or a provider being picked (focused or not); a
  // card that is new since the last full load waits for the next one.
R"=====(
window._connWs={miss:d.wsMiss,recheck:d.wsRecheckS};
window._connRefuses=!!d.hostRefuses;
connDisc(d);
connWarn(d.mistralTools|0,d.mistralToolsAdvised||2);
if(poll===true){
cards.forEach(([k,c])=>{const st=$('cc_'+k.id+'_st');
if(st&&!window._connDrafts[k.id]){st.innerHTML=connStatus(k,c,keyed,host);$('cc_'+k.id+'_ps').outerHTML=connSum(k,c,keyed,host);}
const w=$('cc_'+k.id+'_ws');if(w)w.innerHTML=connWsLine(k,c);});
}else{
$('connhost').textContent=host&&!(ORCH&&ORCH.providers&&!hasAi())?'Your assistant runs on '+(PROVLBL[host]||host)+'. It uses your apps itself. For an app set up to run at an AI provider, it asks a helper there.':'';
window._connKnown=known;
window._connCtx={keyed:keyed,host:host,cards:{}};
cards.forEach(([k,c])=>{window._connCtx.cards[k.id]={k:k,c:c};});
const nSet=cards.filter(x=>x[1]).length;
$('conncards').innerHTML=cards.map(([k,c],i)=>(nSet&&i===nSet?'<div class=slab>More apps</div>':'')+connCard(k,c,keyed,host)).join('')||'<p class=hint>No apps to connect yet.</p>';
connRestoreDrafts();
}
$('connstat').textContent=cfg.length?(cfg.length+' configured'):'';
)====="
  // CUM-537: while the workspace check runs, refresh the badges so they turn to
  // their real state without a reload. Bounded (~7 min) to cover the device's retries.
R"=====(
clearTimeout(window._connPoll);
)====="
// E2-C1: progress restarts the count
R"=====(
const _ck=d.discovered&&d.discovered.mistral?d.discovered.mistral.checked:-1;
if(_ck!==window._connLastChk){window._connLastChk=_ck;window._connPolls=0;}
if(d.wsChecking&&(window._connPolls=(window._connPolls||0)+1)<=100)window._connPoll=setTimeout(()=>loadConnectors(true),4000);
else if(!d.wsChecking)window._connPolls=0;
)====="
// E2-C1: past the poll cap
R"=====(
else if(d.discovered&&$('conndiscst')){$('conndiscst').textContent='The check is still going, but this page stopped updating. Press Refresh to see the latest.';$('connRefresh').disabled=false;}
}).catch(()=>{const c=$('conncards');if(!c.querySelector('[id^=cc_]'))c.innerHTML='<p class=hint>Couldn\'t load connected apps. Trying again.</p>';if(poll===true)window._connPoll=setTimeout(()=>loadConnectors(true),6000);else _again(c,loadConnectors);});}
function connProvs(k,has){const p=(k.providers||'').split(',').filter(Boolean);if(k.url&&!p.includes('any'))p[HOSTED||k.signin?'unshift':'push']('any');if(!p.length)p.push('any');if(has&&!p.includes(has))p.unshift(has);return p;}
)====="
// Lane E2-C1: the connectors and accounts the Mistral key was found to reach (GET
// /api/connectors discovered.mistral), "N of M checked" while a sweep runs, a Refresh, and
// one line per provider on the AI tab. Rebuilt on every load and poll: it holds no input.
R"=====(
var CONN_STOP={'no answer':'Mistral did not answer'},CONN_SUM={};
function connN(n,w){return n+' '+w+(n===1?'':'s');}
function connDev(){return HOSTED?'this Virtual Nimbus':'the device';}
function connDiscStatus(x,keyed,ck){
if(!keyed.mistral)return 'Add a Mistral key under AI to find the apps it reaches.';
const at=x?(x.checked+' of '+x.total+' checked'):'';
if(ck&&x)return x.phase==='list'||!x.total?'Reading the connector list.':at;
if(x&&x.stopped==='key refused')return 'Stopped at '+at+': Mistral refused the key. Check or replace the Mistral key under AI.';
if(x&&x.stopped)return 'Stopped at '+at+': '+(x.stopped==='rate limited'?'Mistral asked '+connDev()+' to slow down':CONN_STOP[x.stopped]||x.stopped)+'. Press Refresh to check again.';
if(x&&x.phase!=='idle')return 'Paused at '+at+'. Press Refresh to go on.';
if(!x||!x.refreshed)return 'Not checked yet. Press Refresh to look.';
return 'Last refreshed '+(x.refreshed>1e9?new Date(x.refreshed*1000).toLocaleString():'before the clock was set')+'.'+(x.cut?' There were more connectors or accounts than '+connDev()+' keeps, so some are not shown.':'');
}
function connB(t,c){return '<span class="badge '+(c||'ext')+'">'+connEsc(t)+'</span>';}
)====="
// Lane E2-C2: the Check button (one read-only tool that needs no input; never by itself), what a tool error asks
// for, each connector's tools with the ones that change data marked, and the owner's switch for answers going to
// a model on another provider.
R"=====(
function connCanCheck(c){return c.active!==false&&(!c.marksRead||(c.marks||[]).some(t=>t.noArgs));}
function connAcct(a,c){
)====="
// the device says its Check is queued or running
R"=====(
const busy=!!a.checking;
return '<div class=row style="margin:8px 0 2px 12px"><span>'+connEsc(a.title||a.cred)+'</span>'+(a.handle?'<span class=hint>'+connEsc(a.handle)+'</span>':'')
+connB(a.scope)+(a.default?connB('default'):'')+connB(busy?'checking':a.state,a.state==='answers'&&!busy?' ':'un')
+(connCanCheck(c)?'<button type=button class=small data-c="'+connEsc(c.name)+'" data-a="'+connEsc(a.cred)+'" onclick="connCheck(this)"'+(busy?' disabled':'')+'>Check</button>':'')+'</div>'
+(busy?'':connEnd(a).map(t=>'<div class=hint data-end="'+connEsc(a.cred)+'" style="margin-left:12px">'+connEsc(t)+'</div>').join(''));
}
)====="
// Lane E2-Z79: how an account's last check ended, as two plain parts: what happened (the provider's words marked as
// theirs, as the device keeps them: at most 128 bytes, kRegMaxNote), then what the owner can do. Decided by the
// stored end (a status, connector_registry.h) and the state only: 200 with answers or tool error a verdict, 200 with
// not checked a whole answer with no result in it (1200 the same for the connector's tools listing), 0 with tool
// error a check whose end was not stored, 1 no whole answer, 1000 + a status the connector's tools read (401 and 403
// there: that connector's sign-in), else the call's status.
R"=====(
function connEnd(a){
const e=a.end|0,t=e>1000,s=e%1000,n=a.note||'',w=n?' Mistral said: "'+n+'"':'',H=' (HTTP '+s+').',
r=' in Mistral Studio: Connectors, the connector, then Credentials.',L='Try again later.';
if(a.state==='answers'||!e&&a.state!=='tool error')return [];
if(e===1)return ['No whole answer came within 30 s.',L];
if(s===401||s===403)return ['Mistral refused '+(t?'to list this connector\'s tools':'this account\'s sign-in')+H+w,'Reconnect '+(t?'the connector':'this account')+r+' Then press Check.'];
if(a.state==='tool error')return [(e===200?'The tool answered with an error.':'The last check failed.')+w,'If it keeps happening, reconnect this account'+r];
if(s===200)return ['Mistral answered'+(t?' this connector\'s tools listing':'')+', but with no result in it.',L];
if(s===404)return ['Mistral did not find this connector'+(t?'':', its tool or this account')+H,'Press Refresh above, then Check again.'];
if(s===429)return ['Mistral asked '+connDev()+' to slow down'+H,'Try again in a minute.'];
return [s>=500?'Mistral could not answer'+H:'Mistral answered HTTP '+s+'.',L];
}
)====="
// Lane E2-Z79: what the key's found connector gives a card, true in every state of its accounts' last checks (each
// account's state and end are stored with the registry: a restart and a new sweep keep them, a changed key drops them).
R"=====(
function connReach(as){
const n=as.length,ok=as.filter(a=>a.state==='answers').length,F=as.filter(a=>a.state==='tool error'||a.end&&a.state!=='answers'),bad=F.length,K=' through your Mistral key above',N=' of '+connN(n,'account');
if(bad)return 'Found'+K+', but '+bad+N+' failed the last check'+(F.some(a=>a.checking)?'; checking again.':' (see above).');
if(ok===n)return 'Already reached'+K+'.';
return ok?'Reached'+K+' for '+ok+N+'; the rest are not checked yet.':'Found'+K+(n===1?'; its account is':'; its accounts are')+' not checked yet.';
}
function connTools(c){
if(!c.marksRead)return '';
const m=c.marks||[],dev=connDev(),chg=Math.max(0,(c.tools|0)-(c.readOnly|0));
const why=connCanCheck(c)||c.active===false?'':' '+(c.marksFull?(HOSTED?'This Virtual Nimbus':'The device')+' keeps no more tool lists':'None of its read-only tools works without input')+', so its accounts cannot be checked here.';
return '<div class=hint style="margin:2px 0 2px 12px">'+(m.length?'Read-only tools: '+m.map(t=>connEsc(t.name)).join(', ')+(c.marksCut?', and more not kept':'')+'.':'No read-only tools kept.')
+(chg?' '+chg+(chg===1?' more changes data and is':' more change data and are')+' not used by '+dev+' yet.':'')+why+'</div>';
}
function connShareBox(x,keyed,d){
const el=$('connshare');if(!el)return;
if(!keyed.mistral||!x){el.innerHTML='';return;}
const now=window._connHead=d.headNow||'',lbl=PROVLBL[now]||now||'not set',w=window._connShare;
)====="
// Lane E2-FBK1: until the device has the click a read says the old value: the person's own stays. A click that failed goes
// back to what the device said last, and the list is read again. A read that began before a click says nothing of the switch.
R"=====(
if(!d.old||window._connSaid==null)window._connSaid=!!x.share;
x.share=w?w.on:window._connSaid;
el.innerHTML='<label class=pr style="text-transform:none;letter-spacing:normal;font-weight:400"><input type=checkbox id=connShareBox'+(x.share?' checked':'')+' onchange="connShare(this.checked)"> <span>Let answers from Mistral connectors go to the assistant\'s model when it runs on another provider</span></label>'
+'<p class=hint id=connShareSays>'+connShareSays(x.share)+'</p>'
+connFold('share','','Details','<p class=hint>The assistant\'s model runs on '+connEsc(lbl)+' now.</p><p class=hint>What the assistant writes about these answers stays in the conversation, and any model it runs on later reads it.</p>','abmore');
}
function connShareSays(on){const n=PROVLBL[window._connHead]||window._connHead;return window._connHead==='mistral'?'Not needed now: the assistant runs on Mistral.':on?'The assistant runs on '+n+' and gets these answers.':'The assistant runs on '+n+' and cannot read these apps while this is off.';}
function connShare(on){
const w=window._connShare={on:on},mine=()=>window._connShare===w&&!(window._connShare=0),put=v=>{const b=$('connShareBox');if(b){b.checked=v;$('connShareSays').textContent=connShareSays(v);}};
put(on);
connPost({on:on?'1':'0'},'/api/connectors/share')
.then(jok).then(()=>{mine();window._connSaid=on;toast('Switch turned '+(on?'on':'off'));setTimeout(loadConnectors,1500);})
.catch(e=>{if(mine()){put(window._connSaid);loadConnectors();}failToast(e);});
}
function connCheck(b){
const c=b.dataset.c,a=b.dataset.a;
connPost({connector:c,cred:a},'/api/connectors/account')
.then(jok).then(()=>{toast('Checking account');b.disabled=true;connRe(1500);}).catch(failToast);
}
function connDisc(d){
const el=$('conndisc'),sec=$('conndiscsec');if(!el)return;
)====="
// an engine-1 device finds none: no section
R"=====(
if(sec)sec.style.display=d.discovered&&(d.keyed||{}).mistral?'':'none';
if(!d.discovered)return;
const x=d.discovered&&d.discovered.mistral,keyed=d.keyed||{},ck=!!d.wsChecking,cs=(x&&x.connectors)||[],hand={};
$('connstore').textContent='A connector\'s results are stored with the conversation '+(HOSTED?'on this Virtual Nimbus.':'on the SD card (without one, in the device\'s own storage, where the oldest closed conversations leave first when it fills). Erase Storage deletes them.')+' /clear starts a new conversation and keeps the earlier one, where the assistant can still look them up as the switch allows. They are not written to the '+(HOSTED?'log.':'device log.');
$('conndiscst').textContent=connDiscStatus(x,keyed,ck);
)====="
// lane E2-C2
R"=====(
connShareBox(x,keyed,d);
$('connRefresh').disabled=!keyed.mistral||ck;
)====="
// Lane E2-C6: a title shown once, and never again under "no account" when a connector with one shows it.
R"=====(
const ttl=c=>c.title||c.name,lc=v=>v.toLowerCase(),seen={},off=[],R=window._connReached={},on=cs.filter(c=>c.accounts.length);
let nA=0,nC=0;on.forEach(c=>{seen[lc(ttl(c))]=1;if(c.active!==false){R[lc(c.name)]=c;nC++;nA+=c.accounts.length;}});
cs.forEach(c=>{const t=ttl(c),l=lc(t);if(!c.accounts.length&&!seen[l]){seen[l]=1;off.push(connEsc(t));}});
el.innerHTML=on.map(c=>connFold('f '+c.name,'','<b>'+connEsc(ttl(c))+'</b>'+connFound(c),'<div class=row style="gap:6px;flex-wrap:wrap">'+connB('mistral')+'<span class=hint>'
+(c.active===false?'Mistral lists it as inactive':c.tools<0?'tools not read yet':connN(c.tools,'tool')+', '+c.readOnly+' read-only')+'</span></div>'+connTools(c)+c.accounts.map(a=>connAcct(a,c)).join(''))).join('')
+(off.length?'<p class=hint>Also offered, no account connected: '+off.join(', ')+'.</p>':'');
(d.configured||[]).forEach(c=>{if(c.type!=='code_interpreter'&&c.name!=='code_interpreter')hand[c.prov]=(hand[c.prov]||0)+1;});
CONN_SUM={hand:hand,m:x&&x.total?connN(nC,'connector')+', '+connN(nA,'account')+(ck?' (checking)':''):''};
Object.keys(PROVLBL).forEach(connSumLine);
}
function connSumLine(p){
const el=$('conn_'+p),n=(CONN_SUM.hand||{})[p],t=[];if(!el)return;
if(p==='mistral'&&CONN_SUM.m)t.push(CONN_SUM.m);
if(n)t.push(connN(n,'connector')+' set up by hand');
el.textContent=t.length?'Connectors: '+t.join('; '):'';
}
function connRefresh(){
fetch('/api/connectors/check',{method:'POST'}).then(r=>{if(!r.ok)throw 0;toast('Refreshing connectors');connRe(1500);}).catch(failToast);
}
)====="
// Too many tools on one Mistral request make its turns slow (each rides the same
// synchronous call the device stops waiting for at about a minute).
R"=====(
function connWarn(n,adv){const w=$('connwarn');if(!w)return;
w.textContent=n>adv?(n+' Mistral connectors and built-ins are on. Mistral answers slowly with more than '+adv+' at once, so turn off the ones you don\'t use.'):'';
w.style.display=n>adv?'block':'none';}
)====="
// The workspace line under a Mistral connector's badge: why it is not confirmed yet,
// when the device checks again, and a Check Now button that queues the check alone.
R"=====(
var CONN_MISS={memory:'the device was low on memory',busy:'the assistant was busy',network:'the connection was busy',noanswer:'Mistral did not answer'};
function connWsLine(k,c){
if(!c||c.prov!=='mistral'||c.kind!=='connector'||!(c.en==1||c.en===true))return '';
if(c.ws!=='unchecked'&&c.ws!=='unlisted')return '';
const ws=window._connWs||{},why=CONN_MISS[ws.miss];
let t=c.ws==='unlisted'?('Your Mistral workspace does not offer '+(k.name||c.name)+' yet. Connect it in Mistral Studio, then press Check Now.')
:('Not checked yet.'+(why?(' The last check did not finish: '+why+'.'):''));
if(ws.recheck!=null)t+=' Next automatic check in '+Math.max(1,Math.round(ws.recheck/60))+' min.';
return connEsc(t)+' <button type=button onclick="connCheckNow(\''+connEsc(k.id)+'\')">Check Now</button>';
}
function connCheckNow(id){
const el=$('cc_'+id+'_ws');
fetch('/api/connectors/check',{method:'POST'}).then(r=>r.json().catch(()=>({})).then(j=>({s:r.status,j:j}))).then(x=>{
if(x.s===409){if(el)el.textContent=x.j.message||'Add your Mistral key first.';return;}
if(x.s!==200){failToast();return;}
toast(x.j.queued?'Checking workspace':'Already confirmed');connRe();
}).catch(failToast);
}
)====="
// A card is a fold: its name and plain state, and the rest after a tap. What was open stays open when the list is drawn
// again. The state is read from the badge connStatus makes, which stands with the other technical words inside.
R"=====(
const _connOpen={};
function connKeep(d){const k=d.dataset.k;if(d.open)_connOpen[k]=1;else delete _connOpen[k];}
function connFold(k,at,head,body,cls){return '<details class="'+(cls||'tile app')+'" data-k="'+connEsc(k)+'" ontoggle="connKeep(this)"'+(_connOpen[k]?' open':'')+at+'><summary>'+(cls?head:'<span>'+head+'</span>')+'</summary><div>'+body+'</div></details>';}
function connFound(c){const n=c.accounts.length,ok=c.accounts.filter(a=>a.state==='answers').length;
return '<small'+(ok===n?' class=on':'')+'>'+(c.active===false?'Mistral lists it as inactive':ok?(ok<n?ok+' of ':'')+connN(n,'account')+(n===1?' answers':' answer'):connN(n,'account')+', not checked yet')+'</small>';}
function connReached(k,c){const R=window._connReached||{},n=String(k.mcid||k.id).toLowerCase(),o=k.kind==='connector'&&Object.keys(R).find(r=>r.startsWith(n+'_'));return R[n]||R[o]||c&&R[String(c.name).toLowerCase()];}
function connSum(k,c,keyed,host){
const t=document.createElement('template');t.innerHTML=connStatus(k,c,keyed,host);const b=t.content.firstChild,bad=b.classList.contains('bad'),on=!bad&&!b.classList.contains('unk'),w=b.textContent,f=connReached(k,c);
return '<small id="cc_'+connEsc(k.id)+'_ps"'+(on?' class=on':bad?' class=bad':'')+'>'+connEsc(on?'On':!c?f?connReach(f.accounts):k.desc||'':c.en&&connOwn(c)&&c.appr==null?'Waiting for your approval':w[0].toUpperCase()+w.slice(1))+'</small>';
}
)====="
// One card's status badge (its own span, so a poll can refresh it alone).
R"=====(
function connStatus(k,c,keyed,host){
const set=!!c,en=set&&(c.en==1||c.en===true);
if(!set)return '<span class="badge vfy unk">not set</span>';
if(!en)return '<span class="badge vfy unk">off</span>';
if(connOwn(c))return '<span class="badge vfy '+(c.appr!==1?'unk">not in use':c.auth===0?'bad">refused':k.url&&!c.hasTok&&!c.hasOauth?'unk">'+(k.signin?'not signed in':'no token yet'):'ok">called by '+connDev())+'</span>';
const a=connAvail(c.prov,host,keyed,(c.auth!==undefined)?c.auth:-1,c.ws);
return '<span class="badge vfy '+a.cls+'">'+connEsc(a.txt)+'</span>';
}
)====="
// Lane E2-ASK1: a connector only the device calls: marked for it, and `prov` names none of the three (core forwardsToProviderHead).
// Its card has no provider field, and Save leaves its provider, kind and type as they are stored: a provider's name there
// would give that provider the server's address and token. The mark goes along: an entry removed meanwhile comes back with it.
R"=====(
function connOwn(c){return c&&c.dev&&!['openai','anthropic','mistral'].includes(c.prov);}
)====="
// What a connector the device calls itself says each of its tools does: its rows of `says`, " <server>__<tool> <r|c|n>" a line,
// " <server>__ n" for one that has none; absent from a device that does not send them. Its own word, and the card says so.
// With no tool to show the card says why. 48: connectors.cpp kMaxToolsPerSrv.
R"=====(
function connRows(c){
const p=' '+(String(c.name).toLowerCase().replace(/[^a-z0-9]+/g,'_').replace(/^_|_$/g,'')||'server').slice(0,48)+'__';
return (window._connSays||'').split('\n').filter(l=>l.startsWith(p)).map(l=>l.slice(p.length));
}
function connSays(c,en){
if(window._connSays===undefined)return '';
const mine=connRows(c),D=HOSTED?'This Virtual Nimbus':'The device';
const h=!en||mine[0]===' n'?'':[['r','Only reads'],['c','Changes something'],['n','Does not say']].map(([m,w])=>{
const n=mine.filter(l=>l.endsWith(' '+m)).map(l=>l.slice(0,-2)).join(', ');
return n?'<p class=hint data-tools='+m+' style="margin:2px 0;overflow-wrap:anywhere"><b>'+w+':</b> '+connEsc(n)+'</p>':'';}).join('');
return '<p class="hint connsays" style="margin:8px 0 2px">'+(h?'What this connector says about its tools. Nimbus has not checked it.'+(mine.length<48?'':' '+D+' uses the first 48 tools of a connector and no more.')
:!en?'This connector is off.':mine[0]?'This connector offers no tools.'
:'No tools known yet. '+D+' tries to read them when you write to the assistant, one connector per message. Open this tab again after that. If this stays, check the address and that the service is running.')+'</p>'+h;
}
)====="
// Lane E2-ASK2, the owner's two ticks of a connector whose tools the device knows: "Only I write in this app" (what is read
// there is not text from outside), and per tool that does not only read "Runs without asking". Saved at once, apart from the card's Save.
R"=====(
function connTick(v,on,t){const s='event.stopPropagation()';
return '<label class=pr style="display:block;text-transform:none;letter-spacing:normal;font-weight:400;overflow-wrap:anywhere"><input type=checkbox value="'+connEsc(v)+'"'+(on?' checked':'')+' oninput="'+s+'" onchange="'+s+';connTicked(this)"> <span>'+t+'</span></label>';}
function connTicks(c){
const w=connRows(c).filter(l=>!l.endsWith(' r')).map(l=>l.slice(0,-2)).filter(Boolean),f=c.free||[];
return w.length?'<div class=connticks data-name="'+connEsc(c.name)+'"><p class=hint style="margin:8px 0 2px">After the assistant has read something from outside, these tools ask you first.</p>'
+connTick('',c.own,'Only I write in this app, so what it holds is not from outside. Never right for mail, or for a calendar that takes invitations.')
+'<p class=hint style="margin:6px 0 2px">Runs without asking:</p>'+w.map(t=>connTick(t,f.includes(t),connEsc(t))).join('')+'</div>':'';
}
function connTicked(e){const d=e.closest('.connticks'),t=[...d.querySelectorAll('input')];
connPost({patch:JSON.stringify({name:d.dataset.name,own:t[0].checked?1:0,free:t.slice(1).filter(x=>x.checked).map(x=>x.value)})})
.then(jok).then(()=>toast('Saved')).catch(x=>{connRe();failToast(x);});}
function connCard(k,c,keyed,host,provPick){
const set=!!c,own=connOwn(c),provs=connProvs(k,set&&!own&&c.prov);
const curProv=own?'any':provPick||(set?c.prov:provs[0]);
)====="
  // Lane E2-SIGN1: a service with a tool server of its own (k.url), which the Nimbus calls itself: its address is known, and
  // where the person signs in (k.signin) there is nothing to type at all.
R"=====(
const self=curProv==='any'&&!!k.url,signs=self&&!!k.signin,en=set?(c.en==1||c.en===true):self;
const id=k.id,kind=connKindFor(curProv,k),easy=!set&&k.kind==='connector'&&curProv==='mistral',signed=set&&(c.hasOauth||c.hasTok);
const badges=own?'':provs.filter(p=>p!=='any'||!k.url).map(p=>'<span class="badge ext" style="margin-left:4px">'+connEsc(p)+'</span>').join('');
const provSel='<select id="cc_'+id+'_prov" onchange="connProvChange(\''+connEsc(id)+'\')">'+provs.map(p=>'<option value="'+connEsc(p)+'"'+(p===curProv?' selected':'')+'>'+connEsc(p==='any'&&k.url?connDev():p)+'</option>').join('')+'</select>';
let h='',tech='<div style="display:flex;align-items:center;gap:6px;flex-wrap:wrap">'+badges+(c&&c.byHand?'<span class="badge un" style="margin-left:4px">set up by hand</span>':'')+'<span id="cc_'+connEsc(id)+'_st">'+connStatus(k,c,keyed,host)+'</span></div>';
h+='<div class=hint id="cc_'+connEsc(id)+'_ws" style="margin:4px 0">'+connWsLine(k,c)+'</div>';
const f=connReached(k,c);if(f)h+='<p class=hint style="margin:4px 0">'+connReach(f.accounts)+'</p>';
h+='<p class=hint style="margin:6px 0">'+(c?connEsc(k.desc||''):'')+(k.docs?(' <a href="https://docs.cumulo-nimbus.ai/guides/connectors#'+connEsc(k.docs)+'" target=_blank class=act>Guide with every step &rarr;</a>'):'')+'</p>';
if(easy)h+=connSteps(k,f,keyed,host);
if(!own&&(provs.length>1||!k.url))tech+='<label>Which AI provider runs it</label><div class=row>'+provSel+'</div>';
if(!easy&&!own&&PROVLBL[curProv]&&keyed&&!keyed[curProv])h+='<p class=warnbox style="margin:6px 0">Add a '+connEsc(PROVLBL[curProv])+' key first: '+connEsc(k.name)+' is reached through it. <button type=button class=quiet onclick="connKey()">Add a key</button></p>';
)====="
  // Mistral connectors (Studio connectors + hosted built-ins) carry NO credential on
  // this device: they are authorized in the owner's Mistral account, and the device
  // only references them by name. Enabling the checkbox here is not enough, so say the
  // real step plainly - otherwise it reads as "on but broken" (the gcal confusion).
R"=====(
if(curProv==='mistral'&&kind!=='mcp'){
if(!easy&&(kind==='builtin'||!set))h+='<p class=hint style="margin:6px 0;color:var(--amber)">'+(kind==='builtin'
?'This runs inside Mistral with your Mistral key. There is nothing to paste here.'
:'Connect '+connEsc(k.name)+' in Mistral Studio (Connectors), then tick enabled and press Save. There is nothing to paste here.')+'</p>';
}else if(!set&&curProv!=='any')h+='<p class=hint style="margin:6px 0">'+(kind==='mcp'?'Paste the address of the service and a key for it, tick enabled and press Save. The guide says where to get both.'
:'Through OpenAI this needs an OAuth token of your own, entered as raw JSON under Advanced. Through Mistral there is nothing to paste.')+'</p>';
)====="
  // token field only for remote MCP (a pasted PAT/bearer). Mistral connectors carry
  // no device secret (Studio-auth); OpenAI first-party needs the OAuth block (helper
  // script / raw editor), not a single token.
R"=====(
const mcp=kind==='mcp',showUrl=mcp&&!(self&&(!set||c.url===k.url)),showCid=kind==='connector',showTok=mcp&&(!signs||set&&!!c.hasTok);
h+='<div class=row id="cc_'+id+'_urlrow" style="margin-top:6px;display:'+(showUrl?'flex':'none')+'"><input id="cc_'+id+'_url" aria-label="MCP server URL" placeholder="'+(PHONE.matches?'Server address':'MCP server URL'+(k.id==='github'?' (e.g. https://api.githubcopilot.com/mcp/)':''))+'" value="'+connEsc(set?(c.url||''):self?k.url:'')+'"></div>';
if(showUrl&&k.id==='github'&&!(set&&c.url))h+='<p class="hint ponly">For example https://api.githubcopilot.com/mcp/</p>';
tech+='<div class=row id="cc_'+id+'_cidrow" style="margin-top:6px;display:'+(showCid?'flex':'none')+'"><input id="cc_'+id+'_cid" placeholder="Connector name or ID" value="'+connEsc(set&&c.cid?c.cid:connCidDefault(curProv,k))+'"></div>';
const ph=(set&&c.hasTok)?'•••• saved - leave blank to keep':(k.cred||'Credential / token');
h+='<div class=row id="cc_'+id+'_tokrow" style="margin-top:6px;display:'+(showTok?'flex':'none')+'"><input id="cc_'+id+'_tok" type=password placeholder="'+connEsc(ph)+'"></div>';
)====="
  // MCP OAuth sign-in (CUM-256): for a saved MCP server that signs in through the
  // browser (no pasted token), offer Sign in. The device runs the flow and shows a
  // link + code here; the owner approves on their phone/laptop on the same network.
R"=====(
if(signs||mcp&&set&&c.url&&!self){
const on=set&&c.hasOauth,mine=HOSTED&&(self||own);
h+='<div class=row id="cc_'+id+'_oauthrow" style="margin-top:6px;align-items:center;gap:8px">';
h+='<button type=button onclick="connSignIn(\''+connEsc(id)+'\')">'+(on?'Sign in again':'Sign in')+'</button>';
h+='<span class=hint>'+(mine?'Opens the service\'s own page. Once you have signed in there, the assistant can use its tools. After it has read something from outside, a tool that changes something asks you first.'
:signs?'Shows a link for your phone or laptop. Nothing to paste here.':'For a hosted server that signs in through your browser.')+'</span></div>';
h+='<div class=hint id="cc_'+id+'_oauth" style="margin-top:4px">'+(!on||c.auth===0?'':HOSTED?'Connected'+(c.who?' as '+connEsc(c.who):'')+'.':'')+'</div>';
if(on)h+='<p class=hint style="margin:4px 0">Remove deletes the sign-in here. To end it at the service too, remove Nimbus there, in its settings.</p>';
}
)====="
  // MCP device-dialed server approval (per CUM-33): a "dev" mcp server is only
  // dialed once the owner approves it. Render its approval state + Approve/Deny (appr 0: he said no),
  // which flip the connectors-blob "appr" bit through the existing owner-gated
  // write. Enforcement + persistence live in N4's lane; this only renders + writes.
  // On a Virtual Nimbus, Sign in is the approval of a service that has one (lane E2-SIGN1): no second button until then.
R"=====(
const alone=kind==='connector'?'<p class=hint style="margin:4px 0">'+connEsc(PROVLBL[curProv]||'The AI provider')+' runs all of its tools without asking you, also those that send or change something.</p>':'';
if(set)h+=alone;
if(own&&en&&c.appr===1&&c.auth===0)h+='<p class="hint bad" style="margin:6px 0">The service refused '+(c.hasOauth?'this sign-in. Press Sign in again.':c.hasTok?'the token. Paste a new token and press Save.':'to answer without a token. Paste one and press Save.')+'</p>';
if(set&&c.dev&&!(HOSTED&&signs&&!c.hasOauth&&!c.hasTok&&c.appr!==1)){
const appr=c.appr===1;
h+='<div class=row style="margin-top:6px;align-items:center;gap:8px">';
h+= appr
? '<span class="badge vfy ok">approved</span><button type=button onclick="mcpApprove(\''+connEsc(c.name)+'\',0)">Revoke</button>'
: '<span class="badge" style="background:var(--amber-soft);color:var(--amber)">'+(c.appr===0?'not approved':'pending approval')+'</span>'+
'<button type=button onclick="mcpApprove(\''+connEsc(c.name)+'\',1)">Approve</button>'+
(c.appr===0?'':'<button type=button onclick="mcpApprove(\''+connEsc(c.name)+'\',0)">Decline</button>');
h+='</div>'+(appr?connSays(c,en):'<p class=hint style="margin:4px 0">Once approved, the assistant can use its tools. After it has read something from outside, a tool that changes something asks you first.</p>');
}
if(own||signs)h+='<p class=hint style="margin:4px 0">Only you, and people you gave the role Admin, can use it.</p>';
if(set&&en&&(!c.dev||c.appr===1))h+=connTicks(c);
let end=signs&&!signed?'':'<label class=pr><input type=checkbox id="cc_'+id+'_en"'+(en?' checked':'')+'> enabled</label><button type=button onclick="saveConnCard(\''+connEsc(id)+'\')">Save</button>';
if(set&&c.name)end+='<button type=button onclick="delConn(\''+connEsc(c.name)+'\','+(c.nth||0)+')">Remove</button>';
if(end)end='<div class=row style="margin-top:8px">'+end+'</div>';
h+=easy?connFold('h '+id,'','Advanced: set up by hand',alone+tech+end,'abmore'):end+connFold('t '+id,'','Technical details',tech,'abmore');
return connFold(id,' id="cc_'+connEsc(id)+'_tile" oninput="connDraftNote(\''+connEsc(id)+'\')" onchange="connDraftNote(\''+connEsc(id)+'\')"','<b>'+connEsc(k.name)+'</b>'+connSum(k,c,keyed,host),h);
}
function connKey(){if(PHONE.matches)return openTopic('keys');_goSub('llm');$('keyGroup').open=true;}
)====="
// Ruling 748: an app that Mistral holds (kind "connector": Gmail, Calendar, Drive, Outlook, Slack) has one way: its account is
// connected in Mistral Studio and then found with the key; the tools that change something are never given to the assistant
// there (connTools). Setting one up by hand, where Mistral runs all of its tools, is under Advanced.
R"=====(
function connSteps(k,f,keyed,host){
const n=connEsc(k.name),s=[],sw=host&&host!=='mistral'&&!window._connSaid?'The assistant runs on '+connEsc(PROVLBL[host]||host)+', so turn on the switch under Found from your keys.':'';
if(!f){if(!keyed.mistral)s.push('Add a Mistral key. <button type=button class=quiet onclick="connKey()">Add a key</button>');
s.push('Connect your account in Mistral Studio, in the workspace your key belongs to. <a class=act href="https://console.mistral.ai/build/connectors" target=_blank rel=noopener>Open Connectors</a>');
s.push('Press Refresh. '+n+' then appears under Found from your keys.'+(keyed.mistral?' <button type=button class=quiet onclick="connRefresh()">Refresh</button>':''));}
if(sw)s.push(sw);
return (f?sw?'<p class=hint style="margin:4px 0">'+sw+'</p>':'':'<ol class=hint><li>'+s.join('</li><li>')+'</li></ol>')+'<p class=hint style="margin:4px 0">The assistant can read there and change nothing.</p>';
}
)====="
// Unsaved edits per card (wf_plan 4c): a Save or Remove on one card rebuilds every
// card, and a provider switch redraws its own card - neither may throw away what
// the owner typed or picked on a card they have not saved yet.
R"=====(
window._connDrafts=window._connDrafts||{};
function connDraftRead(id){const g=s=>{const e=$('cc_'+id+'_'+s);return e?e.value:'';};
const en=$('cc_'+id+'_en');return {prov:g('prov'),url:g('url'),cid:g('cid'),tok:g('tok'),en:en?en.checked:false};}
function connUnsaved(id){const st=$('cc_'+id+'_st');if(!st)return;st.innerHTML=CONN_NS;$('cc_'+id+'_ps').textContent='Not saved yet';$('cc_'+id+'_ps').className='';}
function connDraftNote(id){window._connDrafts[id]=connDraftRead(id);connUnsaved(id);}
function connDraftApply(id,d){const put=(s,v)=>{const e=$('cc_'+id+'_'+s);if(e&&v!=null)e.value=v;};
put('url',d.url);put('cid',d.cid);put('tok',d.tok);
const en=$('cc_'+id+'_en');if(en)en.checked=!!d.en;connUnsaved(id);}
function connRestoreDrafts(){const ctx=window._connCtx||{cards:{}};
Object.keys(window._connDrafts).forEach(id=>{const d=window._connDrafts[id],e=ctx.cards[id];
if(!e||!$('cc_'+id+'_tile'))return;
if(d.prov&&$('cc_'+id+'_prov')&&$('cc_'+id+'_prov').value!==d.prov)connRedraw(id,d.prov);
connDraftApply(id,d);});}
)====="
// Redraw one card for a provider: its hint, fields and badge follow the choice.
R"=====(
function connRedraw(id,prov){const ctx=window._connCtx,e=ctx&&ctx.cards[id],tile=$('cc_'+id+'_tile');
if(!e||!tile)return false;
tile.outerHTML=connCard(e.k,e.c,ctx.keyed,ctx.host,prov);return true;}
)====="
// Flip the mcp "appr" bit through the owner-gated connectors write (per CUM-33).
// A patch-upsert preserves omitted fields (incl. the saved token); the device
// reconciles on its next turn (discovers on approve, retracts tools on deny).
R"=====(
function mcpApprove(name,bit){
const was=Object.values((window._connCtx||{}).cards||{}).map(e=>e.c||{}).find(c=>c.name===name)||{};   // a new approval starts without his ticks
connPost({patch:JSON.stringify(Object.assign({name:name,appr:bit},bit&&(was.own||was.free)?{own:0,free:[]}:{}))}).then(jok)
.then(()=>{toast('Connector '+(bit?'':'not ')+'approved',4000);connRe();}).catch(failToast);
}
)====="
// MCP OAuth sign-in (CUM-256): arm the flow on the device, then poll status and
// render the link + code + QR the owner opens on their phone/laptop.
R"=====(
function connSignIn(id){
const k=connFindKnown(id),e=window._connCtx.cards[id],c=e&&e.c,name=c&&c.name||id,el=$('cc_'+id+'_oauth');
if(!k.signin||!connOwn(c)&&(($('cc_'+id+'_prov')||{}).value||'any')!=='any')return mcpOauthStart(name,id);
const patch=connPatch(id);patch.en=1;
connPost({patch:JSON.stringify(patch)}).then(jok).then(()=>{delete window._connDrafts[id];mcpOauthStart(name,id);}).catch(x=>{if(el)el.textContent=saveFailText(x,'Couldn\'t save. Try again.');});
}
function mcpOauthStart(name,id){
var el=$('cc_'+id+'_oauth');if(el)el.textContent='Starting sign-in…';
connPost({name:name},'/api/connectors/oauth/start')
.then(r=>r.json()).then(x=>{if(x.error){if(el)el.textContent=_why(x)||'Couldn\'t start the sign-in. Try again.';return;}mcpOauthPoll(id);})
.catch(()=>{if(el)el.textContent='Couldn\'t start the sign-in. Try again.';});
}
function mcpOauthPoll(id){
var el=$('cc_'+id+'_oauth');if(!el)return;
fetch('/api/connectors/oauth/status').then(r=>r.json()).then(s=>{
if(!s.active){el.textContent=s.error||'';return;}
)====="
// Lane E2-SIGN1: a Virtual Nimbus sends this very browser to the service; it comes back through Cumulo's page (connReturn).
// An address he typed names its own sign-in page: he reads whose that is before he goes there.
R"=====(
if(s.phase==='awaiting-consent'&&s.go){if(!s.go.startsWith('https://'))return;
el.textContent='You sign in at '+s.at+' for '+s.for+'. ';
if((connFindKnown(id).url||'').startsWith('https://'+s.for+'/')){location.href=s.go;return;}
const b=document.createElement('button');b.type='button';b.textContent='Continue';b.onclick=()=>{location.href=s.go;};el.append(b);return;}
if(s.phase==='awaiting-consent'&&s.verifyUrl){
el.innerHTML='Open this on your phone or laptop to sign in:<br>'+
'<a href="'+connEsc(s.verifyUrl)+'" target=_blank>'+connEsc(s.verifyUrl)+'</a>'+
(s.userCode?(' (code '+connEsc(s.userCode)+')'):'')+
'<br><img alt="sign-in QR" style="width:160px;height:160px" src="/api/qr?data='+encodeURIComponent(s.verifyUrl)+'">';
setTimeout(()=>mcpOauthPoll(id),2000);
}else if(s.phase==='connected'){el.textContent='Signed in. This connector is ready.';setTimeout(loadConnectors,600);}
else if(s.phase==='failed'){el.textContent=s.error||'Sign-in failed.';}
else{el.textContent=(s.phase||'working')+'…';setTimeout(()=>mcpOauthPoll(id),1500);}
}).catch(()=>{el.textContent='Lost contact during sign-in.';});
}
)====="
// Lane E2-SIGN1: back from a service's sign-in page. Code and state are in the address's fragment, which no server sees:
// taken out of the address bar first, handed to the instance, and the result said above the cards.
R"=====(
function connReturn(){
if(!HOSTED||!location.hash.startsWith('#connect?'))return;
const q=new URLSearchParams(location.hash.slice(9)),b={};
history.replaceState(null,'',location.pathname+location.search);
['state','code','iss','error'].forEach(n=>{b[n]=q.get(n)||'';});
const el=$('connret'),say=(t,bad)=>{el.style.display=t?'block':'none';el.className=bad?'warnbox':'okbox';el.textContent=t;};
_goSub('connectors');say('Finishing the sign-in…');
const look=()=>fetch('/api/connectors/oauth/status').then(jok).then(s=>{
const n=connFindKnown(s.conn).name||s.conn;
if(s.phase==='connected'){say(n+' is connected'+(s.who?' as '+s.who:'')+'. The assistant can use it from your next message on.');loadConnectors();}
else if(s.phase==='failed')say(n+' is not connected. '+s.error,1);
else if(s.phase==='finishing')setTimeout(()=>look().catch(lost),1000);
else say('');
}),lost=()=>say('Lost contact during the sign-in. Open this tab again to see whether the service is connected.',1);
connPost(b,'/api/connectors/oauth/callback').then(r=>r.json()).then(x=>x.error?say(_why(x)||x.error,1):look()).catch(lost);
}
setTimeout(connReturn,0);
function connFindKnown(id){return (window._connKnown||[]).find(k=>k.id===id)||{id:id,kind:'mcp',cid:''};}
function connProvChange(id){
const k=connFindKnown(id),prov=$('cc_'+id+'_prov').value,kind=connKindFor(prov,k);
const was=connDraftRead(id);
)====="
  // Redraw the whole card for the new provider (its hint, fields and badge), then put
  // back what the owner typed; the id takes this provider's default unless typed.
R"=====(
if(!connRedraw(id,prov)){
const set=(row,on)=>{const e=$('cc_'+id+'_'+row);if(e)e.style.display=on?'flex':'none';};
set('urlrow',kind==='mcp');set('cidrow',kind==='connector');set('tokrow',kind==='mcp');}
if(!was.cid||was.cid===(k.cid||'')||was.cid===(k.mcid||k.id))was.cid=connCidDefault(prov,k);
was.prov=prov;window._connDrafts[id]=was;connDraftApply(id,was);
}
function connPatch(id){
const g=s=>{const e=$('cc_'+id+'_'+s);return e?e.value:'';};
const k=connFindKnown(id),c=window._connCtx.cards[id].c,prov=g('prov')||(k.url?'any':''),kind=connKindFor(prov,k);
const patch=connOwn(c)?{name:c.name,dev:1}:{name:c&&c.name||id,type:id,prov:prov,kind:kind};
if(prov==='any'&&k.url)patch.dev=1;
const on=$('cc_'+id+'_en');patch.en=!on||on.checked?1:0;   // no switch before the sign-in
if(kind==='mcp')patch.url=g('url')||(patch.dev&&k.url)||'';
if(kind==='connector')patch.cid=g('cid');
if(kind!=='builtin'){const t=g('tok');if(t)patch.tok=t;}
return patch;
}
function saveConnCard(id){
connPost({patch:JSON.stringify(connPatch(id))})
.then(jok).then(x=>{toast(x.ok?'Saved':'Rejected');if(x.ok)delete window._connDrafts[id];connRe();}).catch(failToast);
}
function delConn(name,nth){uiConfirm('Remove the '+name+' connector?',{ok:'Remove Connector',danger:true}).then(ok=>{ if(!ok)return;
connPost(nth?{del:name,nth:nth}:{del:name})
.then(jok).then(x=>{toast('Removed');delete window._connDrafts[name];connRe();}).catch(failToast);});
}
)====="
// The raw box (ruling 747): what stands in it is added, or changes the app of the same name; an app it does not name stays.
// One entry, several with commas between, or a list: the service reads all three and says what is wrong.
R"=====(
function saveConnectors(){
const v=$('connBlob').value.trim(); if(!v){toast('Paste an entry first');return;}
connPost({patch:v})
.then(jok).then(()=>{toast('Saved');$('connBlob').value='';connRe();})
.catch(failToast);
}
function orchApply(body){
)====="
  // Resolves to true/false (never rejects) - see apply() / audit P1.5.
  // QW5: a key or token in the wrong slot is refused here with where it goes, for
  // every caller (the device refuses it too; a Virtual Nimbus relies on this).
R"=====(
  for(const f in body){const err=slotError(f,String(body[f]));
    if(err){_refuseErr=err;_lastFail=400;failToast(400);return Promise.resolve(false);}}
  return fetch('/api/orch',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:new URLSearchParams(body).toString()})
   .then(jok).then(()=>{if(Object.keys(body).some(f=>f==='orchHost'||/^(clr_)?(oai|ant|mist|zai|cumulo|cust)Key$/.test(f)))_whoAnswers(3);else toast('Saved');loadOrch();return true;})
   .catch(e=>{failToast(e);return false;});
}
function _whoAnswers(n){toast('Saved');
  const ask=()=>fetch('/api/orch').then(jok).then(d=>{const h=headNow(d);toast(h?'Saved. '+(PROVLBL[h]||'Custom')+' answers.':'Saved. No key yet.',4000);}).catch(e=>{if(--n)setTimeout(ask,1200);else _quiet(e);});
  setTimeout(ask,700);}
)====="
// Per-provider row message (below the key row). Warn=amber guidance, else teal.
R"=====(
function setProvMsg(p,t,warn){const m=$('pmsg_'+p);
  if(m){m.textContent=t||''; m.style.color=t?(warn?'#e0b870':'#7fd1c8'):'';}}
function saveAndVerify(p){
  const inp=$('key_'+p), body={};
  setProvMsg(p,'');
)====="
  // Misplaced-key guidance (CUM-201 item 3): a cumulo_sk_ key belongs in the Cumulo
  // Nimbus slot. Pasted into a direct provider it would be checked against that third
  // party and come back a bare "key rejected"; catch it here and point to the row.
R"=====(
  const val=inp?inp.value.trim():'';
  if(val && p!=='cumulo' && val.indexOf('cumulo_sk_')===0){
    setProvMsg(p,'That looks like a Cumulo Nimbus key - use the Cumulo Nimbus provider above.',true);
    return;
  }
)====="
  // QW5: every other key the page can place (key_home.h rules): say exactly where it
  // goes instead of saving it here to be rejected (the device refuses it too).
R"=====(
  const notHere=val?slotError(keyField(p),val):'';
  if(notHere){setProvMsg(p,notHere,true);return;}
  if(inp&&inp.value) body[keyField(p)]=inp.value;
)====="
  // No key here and none typed: nothing to check (a hosted instance answers ok and never brings a verdict).
R"=====(
  if(!val&&!_abKey(p)){setProvMsg(p,'Type a key first.',true);return;}
)====="
  // In Notifier mode the live TLS verify can't get enough free RAM, so just SAVE the
  // key (writing NVS works in any mode) and tell the user to verify from Orchestrator.
  // (Lexical ORCH, not window.ORCH - a top-level `let` never creates a window
  // property, so the old guard was ALWAYS false and this branch was unreachable.)
R"=====(
  if(ORCH && !ORCH.running){
    const had=Object.keys(body).length;
    (had?orchApply(body):Promise.resolve()).then(ok=>{
)====="
// failToast already said why (storage-full text on a 507)
R"=====(
      if(ok===false)return;
      toast(had?'Key saved - verify from Orchestrator mode':'Switch to Orchestrator mode to verify');
      loadOrch();});
    return;
  }
  $('vfy_'+p).textContent='Checking…'; $('vfy_'+p).disabled=true;
  const prevTs=ORCH.providers[p].vts;
  const go=Object.keys(body).length?orchApply(body):Promise.resolve();
)====="
  // A key that did not save must not be "verified": that would check the OLD key.
R"=====(
  go.then(ok=>{if(ok===false){setProvMsg(p,lastFailText('Couldn\'t save - try again.'),true);throw 0;}
    return fetch('/api/verify',{method:'POST',
      headers:{'Content-Type':'application/x-www-form-urlencoded'},
      body:'provider='+encodeURIComponent(p)});})
    .then(r=>{
)====="
      // QW5: a refused start says why (the poll below would otherwise wait 40 s for a
      // check that never ran). A reply in flight or low memory still lands a verdict.
R"=====(
      if(r.status===409)r.json().catch(()=>({})).then(j=>{
        if(j.why==='turn')setProvMsg(p,'The assistant is finishing a reply. The key is checked right after.');
        else if(j.why!=='low-memory')setProvMsg(p,'Waiting for another check to finish…');});
      clearInterval(VPOLL[p]); let tries=0;   // clear only THIS provider's poll
      VPOLL[p]=setInterval(()=>{const g=_wg;
        fetch('/api/orch').then(r=>r.json()).then(d=>{if(!_fresh(g))return;
)====="
          // Landed = a NEW verdict time (a key save resets it to 0 first).
R"=====(
          const vts=d.providers[p].vts, landed=!!vts&&vts!==prevTs;
          if(landed||++tries>20){
            clearInterval(VPOLL[p]);
            setProvMsg(p,landed?'':'The check did not finish. Tap Verify to try again.',!landed);
)====="
            // Re-enable BEFORE applyOrch: with the P1.1 in-place sync (no full
            // rebuild) a disabled button is deliberately left alone, so the old
            // "rebuild recreates it enabled" no longer happens implicitly. Clear
            // the typed key too (it was saved to NVS before the verify) - the old
            // rebuild used to wipe it implicitly.
R"=====(
            const vb=$('vfy_'+p); if(vb)vb.disabled=false;
            if(inp)inp.value='';
            applyOrch(d);
)====="
// the verify harvested this provider's full catalog - pull it
R"=====(
            loadModels();
          }
        }).catch(()=>{});
      },2000);
    }).catch(()=>{const vb=$('vfy_'+p); if(vb)vb.disabled=false; loadOrch();});
}
$('sfxLvlN').onchange=()=>orchApply({sfxLvlN:$('sfxLvlN').value});
$('sfxLvlO').onchange=()=>orchApply({sfxLvlO:$('sfxLvlO').value});
$('sfxTheme').onchange=()=>orchApply({sfxTheme:$('sfxTheme').value});
if($('tchCalSave'))$('tchCalSave').onclick=()=>{
  const v=$('tchCal').value.trim();
)====="
  // Mirror the device parser's rules EXACTLY (nimbus/touch_cal.h). A shape-only
  // check let min>=max and out-of-range values through: the device rejected them
  // and the page still said "Saved", so the owner was told a change happened
  // that did not.
R"=====(
  if(v){
    const p=v.split(',').map(x=>x.trim());
    if(p.length<4||p.length>5||p.some(x=>!/^\d+$/.test(x))){toast('Need 4 or 5 numbers');return;}
    const n=p.map(Number);
    if(n.slice(0,4).some(x=>x>4095)){toast('Values must be 0-4095');return;}
    if(n[0]>=n[1]||n[2]>=n[3]){toast('Each min must be below its max');return;}
    if(p.length===5&&n[4]>7){toast('Flags must be 0-7');return;}
  }
  const sv=_snap('tchCalSave');orchApply({tchCal:v}).then(ok=>{if(ok)sv();});
};
$('sfxVol').oninput=()=>{$('sfxVolPct').textContent=$('sfxVol').value+'%';};
$('sfxVol').onchange=()=>orchApply({sfxVol:$('sfxVol').value});
$('sfxPlay').onclick=()=>{const b=new URLSearchParams();b.set('slug',$('sfxSlug').value);
  fetch('/api/audio/sfx',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:b})
  .then(r=>toast(r.ok?('Playing '+$('sfxSlug').value):'Play failed')).catch(()=>toast('Play failed'));};
)====="
// Prominent, HONEST save feedback (audit P1.5): success only in the success
// branch (orchApply resolves true/false now), failure named explicitly, and the
// verdict is styled + persistent until the next action (the 1.4s toast + tiny
// gray hint were both easy to miss and reported "Saved." even on failure).
R"=====(
function saveVerdict(ok,okMsg,id){
  const m=$(id||'orchmsg'); if(!m)return;
  m.textContent=ok?('✓ '+okMsg):'✗ '+lastFailText('Save failed - nothing was stored. Check the connection and try again.');
  m.style.cssText=ok?'color:#7fd1c8;font-weight:bold':'color:#e77;font-weight:bold';
}
)====="
// Primary provider: saved on change (like the voice providers). A stored value the
// list does not offer (its key is gone) is shown as a disabled "(stored)" entry, so the
// select never reads blank or lies. Cumulo Nimbus and Z.ai are offered with their key (ruling 746).
R"=====(
function _orchHostSync(v){const oh=$('orchHost');if(!oh)return;
  ['cumulo','zai'].forEach(n=>{const o=[].find.call(oh.options,x=>x.value===n&&!x.disabled),k=((ORCH.providers||{})[n]||{}).hasKey;
    if(k&&!o){const e=document.createElement('option');e.value=n;e.textContent=PROVLBL[n];oh.insertBefore(e,oh.options[1]);}else if(!k&&o)o.remove();});
  [].slice.call(oh.options).forEach(o=>{if(o.disabled&&o.value!==v)o.remove();});
  if(v&&![].some.call(oh.options,o=>o.value===v)){const o=document.createElement('option');
    o.value=v;o.disabled=true;o.textContent=(PROVLBL[v]||v)+' (stored)';oh.appendChild(o);}
  oh.onchange=()=>orchApply({orchHost:oh.value}).then(ok=>{if(!ok)oh.value=ORCH.orchHost||'';});if(document.activeElement!==oh)oh.value=v;}
)====="
// The Models and the Tools "Save Changes" (CUM-163) both persist the whole orch field
// set: every input is read by id and stays in the DOM while hidden. provPrio/subPrio are
// deliberately NOT here: the #provPrioList/#subPrioList lists save per interaction
// (renderPrio), and a stale $('provPrio') read threw and stored nothing.
R"=====(
function _orchSavePayload(){
  if(HOSTED)return {orchLoop:$('orchLoop').checked?1:0,orchTrace:$('orchTrace').checked?1:0};   // the rest is fixed here
  return {custBase:$('custBase').value,custKey:$('custKey').value,
    custConv:$('custConv').value,custModel:$('custModel').value,tgToken:$('tgToken').value};}
)====="
// Each Save Changes posts only its own subtab's fields (review of f0d78cabb): the Models
// save used to post every Tool use field too, so an edit left unsaved there was saved
// from here without a word. The Tool use switches save themselves on change; posting
// their state here again changes nothing.
R"=====(
function _toolUsePayload(){const c=k=>$(k)&&$(k).checked?1:0,a=HOSTED?{orchLoop:c('orchLoop'),orchTrace:c('orchTrace')}:{orchLoop:c('orchLoop'),midFail:c('midFail'),codeSbx:c('codeSbx'),
    orchTrace:c('orchTrace'),loopRounds:$('loopRounds').value,loopDeadline:$('loopDeadline').value,tlsSlots:$('tlsSlots').value,
    compactKB:$('compactKB').value,tlsVerify:c('tlsVerify'),capProbe:$('capProbe')?$('capProbe').value:1,
    capProbeH:($('capProbeH')&&$('capProbeH').value)?$('capProbeH').value:24};
  document.querySelectorAll('[data-e2]').forEach(i=>a[i.id]=i.value);return a;}
function _keysGo(ps){
  const p=ps.shift(),v=()=>{const b=$('vfy_'+p);if(b&&b.disabled)return setTimeout(v,500);if(ps.length)_keysGo(ps);};
  saveAndVerify(p);setTimeout(v,500);
}
$('orchsave').onclick=()=>{
  const m=$('orchmsg'),ks=Object.keys((ORCH||{}).providers||{}).filter(p=>$('key_'+p)&&$('key_'+p).value.trim()),
    go=()=>{m.textContent='Saving the '+ks.map(p=>PROVLBL[p]||p).join(', ')+' key'+(ks[1]?'s. The results show beside them.':'. The result shows beside it.');_keysGo(ks);};
  m.textContent='Saving…';m.style.cssText='';
  if(ks.length&&!['custBase','custConv','custModel'].some(i=>$(i).dataset.dirty)&&!$('custKey').value&&!$('tgToken').value)return go();
  const sv=_snap('orchsave');orchApply(_orchSavePayload())
  .then(ok=>{saveVerdict(ok,'Orchestrator settings saved.');
    if(ok){sv();const hadTok=!!$('tgToken').value;$('custKey').value='';$('tgToken').value='';if(ks.length)go();
)====="
      // The device runs a getMe verify on the arbited task (~a few s). Re-poll a few
      // times so the "verifying… → verified/rejected" verdict lands without a refresh.
      // _tgVerifyWatch makes applyOrch RESOLVE this message when the verdict arrives
      // (owner: "it never clears the verifying message").
R"=====(
      if(hadTok){saveVerdict(true,'Saved - verifying the Telegram token…');
        _tgVerifyWatch=true;
        [1500,3500,7000,15000].forEach(t=>setTimeout(loadOrch,t));}}});
};
$('toolusesave')&&($('toolusesave').onclick=()=>{
  const m=$('toolusemsg'); if(m){m.textContent='Saving…';m.style.cssText='';}
  const b=_toolUsePayload(),sv=_snap('toolusesave',Object.keys(b));orchApply(b).then(ok=>{if(ok)sv();if(m){m.textContent=ok===false?'✗ '+lastFailText('Save failed - try again.'):'✓ Tool use settings saved.';m.style.cssText=ok===false?'color:#e77;font-weight:bold':'color:#7fd1c8;font-weight:bold';}});
});
let _tgVerifyWatch=false;
$('tgTokSave').onclick=()=>{const t=$('tgToken'),v=t.value.trim();if(!v){toast('Enter a token first.');return;}orchApply({tgToken:v}).then(ok=>{if(ok&&t.value.trim()===v)t.value='';});};
$('savedir').onclick=()=>{
  const v=$('directive').value, mx=window.__dirMax||1500, m=$('dirmsg');
  if(v.length>mx){if(m)m.textContent='Too long - keep it under '+mx+' characters.';return;}
  if(m)m.textContent='';
  const sv=_snap('savedir');orchApply({sysPrompt:v}).then(ok=>{if(ok)sv();saveVerdict(ok,'Instructions saved. They apply from your next message on.','dirmsg');});
};
)====="
// Revert clears the stored directive so the shipped default takes over (an empty
// value means "use the default"), then shows that default in the box.
R"=====(
$('revertdir')&&($('revertdir').onclick=()=>uiConfirm('Go back to the default instructions?\n\nThe text in the box is replaced by the default.',{ok:'Revert',danger:true}).then(go=>go&&orchApply({sysPrompt:''})).then(ok=>{
  if(ok){$('directive').value=window.__dirDefault||'';const m=$('dirmsg');if(m)m.textContent='Reverted to the default.';}
}));
)====="
// ---- Standing rules (lane J): the list under the Directive box, plus add /
// approve / remove. The assistant's own saves arrive as pending when the turn
// read outside content; approving is the owner's one click here.
R"=====(
let _prefsSeen='';
function loadPrefs(){
  const box=$('prefslist'); if(!box||(HOSTED&&window.__eng!==2))return;
  fetch('/api/prefs').then(jok).then(d=>{
    cardBusyNote(box,false);
    const now=JSON.stringify(d);
)====="
// the memory pane polls; an unchanged list must not re-render (a link the owner is clicking stays stable)
R"=====(
    if(now===_prefsSeen)return;
    _prefsSeen=now;
    const items=d.items||[];
    if(!items.length){box.innerHTML='<span class=hint>No standing rules yet. Add one below, or ask in chat.</span>';return;}
)====="
    // A rule moved to memory at boot (it read as a dated fact) is listed apart with
    // Restore; every rule shows its age when the device knows it.
R"=====(
    box.innerHTML=items.map(r=>'<div class=row style="margin:2px 0">'
      +'<span class=fill>'+_fesc(r.text)
      +(r.state==='pending'?' <b style="color:#e0a349">waits for your approval</b>':'')
      +(r.state==='moved'?' <span class=hint>(moved to memory: a dated fact, not a rule)</span>':'')
      +(r.state==='retired'?' <span class=hint>(retired to make room for new rules)</span>':'')
      +(r.nodash?' <span class=hint>(em dashes are removed from replies)</span>':'')
      +(r.age?' <span class=hint>'+_fesc(r.age)+'</span>':'')
      +'</span>'
      +(r.state==='pending'?' <a class=act href="#" data-pid="'+_fesc(r.id)+'" data-pact="approve">Approve</a>':'')
      +(r.state==='moved'?' <a class=act href="#" data-pid="'+_fesc(r.id)+'" data-pact="restore">Restore</a>':'')
      +(r.state==='retired'?' <a class=act href="#" data-pid="'+_fesc(r.id)+'" data-pact="restore">Restore</a>':'')
      +(r.edit!==undefined?' <a class=act href="#" data-pid="'+_fesc(r.id)+'" data-pact="edit" data-pval="'+_fesc(r.edit)+'">Edit</a>':'')
      +' <a class=act href="#" data-pid="'+_fesc(r.id)+'" data-pact="remove">'+(r.state==='pending'?'Decline':'Remove')+'</a></div>').join('');
    const msg=$('prefsmsg'); if(msg)msg.textContent='';
    box.querySelectorAll('a[data-pid]').forEach(a=>a.onclick=e=>{e.preventDefault();
      const fd=new FormData();fd.append('action',a.dataset.pact);fd.append('id',a.dataset.pid);
      const send=()=>fetch('/api/prefs',{method:'POST',body:fd}).then(jok)
        .then(()=>loadPrefs()).catch(e=>{const m=$('prefsmsg');if(m)m.textContent=saveFailText(e,'That did not work - try again.');failToast(e);});
      if(a.dataset.pact==='remove')return uiConfirm('Remove this rule?\n\n"'+_few((items.find(r=>String(r.id)===a.dataset.pid)||{}).text)+'"',{ok:'Remove Rule',danger:true}).then(ok=>{if(ok)send();});
      if(a.dataset.pact!=='edit')return send();
      uiPrompt('Edit note',{ok:'Save',value:a.dataset.pval||''}).then(t=>{t=String(t||'').trim();if(t){fd.append('text',t);send();}});});
  }).catch(e=>{if(!onCardBusy(e,'prefs',loadPrefs,box)){_prefsSeen='';box.innerHTML='<span class=hint>Couldn\'t load standing rules. Trying again.</span>';_again(box,loadPrefs);}});
}
$('prefsadd')&&($('prefsadd').onclick=()=>{
  const t=$('prefsnew').value.trim(), m=$('prefsmsg'); if(m)m.textContent='';
  if(!t){if(m)m.textContent='Type a rule first.';return;}
  const fd=new FormData();fd.append('action','add');fd.append('text',t);
)====="
  // The device answers with its own plain-words reason on a refusal (a number
  // alone would not help the owner), so read it here rather than through jok.
R"=====(
  fetch('/api/prefs',{method:'POST',body:fd}).then(async r=>{
    const j=await r.json().catch(()=>({}));
    if(!r.ok){const m=$('prefsmsg');if(m)m.textContent=_why(j)||'Couldn\'t save the rule. Try again.';return;}
)====="
    // A full list made room: the device says which older rule retired.
R"=====(
    if(j.retired&&j.retired.length){const m=$('prefsmsg');if(m)m.textContent=(j.message||'Saved.')+' '+j.retired.join(' · ');}
    $('prefsnew').value='';loadPrefs();
  }).catch(()=>{const m=$('prefsmsg');if(m)m.textContent='Could not reach the device - try again.';});
});
$('clearmem').onclick=()=>{
  uiConfirm('Erase the assistant\'s memory?\n\nYour standing instructions are kept.',{ok:'Erase Memory',danger:true}).then(ok=>{ if(ok)
    orchApply({clearMem:1}); });
};
$('clearconv')&&($('clearconv').onclick=()=>{
  uiConfirm('Start a new conversation?\n\nThe assistant can still look the earlier one up. Long-term memory and files are kept.\n\n'+(HOSTED?'If your own Telegram chat is an Admin here, it starts a new conversation too.'
    :'To delete the earlier one for good, use '+(PHONE.matches?'Settings > Power and erase':'Device > Danger zone')+' > Erase Storage. That also erases every memory and every saved file.'),{ok:'New Conversation'}).then(ok=>{ if(ok)
    orchApply({clearConv:1}).then(ok=>{if(ok)toast('New conversation started');}); });
});

)====="
// ---- Wi-Fi: saved networks, scan, join (P3: BOUNDED, visible timeout, explicit verdicts) ----
// Every wait is capped with a live countdown and ends in an explicit verdict. List CRUD
// like Routines: loadWifi() renders what is saved, each button posts ONE action to
// /api/wifi, then the list is re-read. No password is ever read back.
R"=====(
let timer;
)====="
// SSIDs already remembered - marks the scan rows
R"=====(
let _wifiSaved=[];
function _wesc(s){return (s||'').replace(/[<>&"]/g,c=>({'<':'&lt;','>':'&gt;','&':'&amp;','"':'&quot;'}[c]));}
)====="
// One action -> one verdict. A 4xx body carries the sentence to show, so failures
// say what happened instead of a generic "failed" (and a 401 still trips the shim).
R"=====(
function wifiPost(action,extra){
 const fd=new FormData(); fd.append('action',action);
 Object.keys(extra||{}).forEach(k=>fd.append(k,extra[k]));
 const no='Couldn\'t reach the device. Try again.';
 return fetch('/api/wifi',{method:'POST',body:fd}).catch(()=>{const e=new Error(no);e.lost=1;throw e;}).then(r=>
  r.json().catch(()=>({})).then(b=>{
   if(!r.ok)throw new Error(b.message||b.error||no);
   return b;}));
}
function loadWifi(){
 const box=$('wifiKnown'); if(!box)return;
 fetch('/api/wifi').then(jok).then(d=>{
  const nets=d.networks||[];
  _wifiSaved=nets.map(n=>n.ssid);
  if($('wifiCount'))$('wifiCount').textContent=nets.length+' of '+(d.max||5);
)====="
  // Signal is a station fact from /api/state, cached each poll; badge it on the in-use
  // row (proposal §3). The live figure is refreshed by applyState between reloads.
R"=====(
  const rssi=(window._rssi!==undefined)?(window._rssi+' dBm'):'';
  if(!nets.length)box.innerHTML='<span class=hint>No saved networks yet. Add one below.</span>';
  else box.innerHTML='<table class=stk><tbody>'+nets.map((n,i)=>
   '<tr><td><b>'+_wesc(n.ssid)+'</b>'+(n.current?' <span class=badge>in use</span> <span id=wifiRssi class=hint>'+_wesc(rssi)+'</span>':'')+
   (n.open?' <span class=hint>open network</span>':'')+
   '</td><td class=end><div class=btns style="justify-content:flex-end">'+
   (i>0?'<button class=quiet data-wup="'+_wesc(n.ssid)+'" data-wto="'+(i-1)+'" title="Higher priority" aria-label="Higher priority">&uarr;</button>':'')+
   (i<nets.length-1?'<button class=quiet data-wup="'+_wesc(n.ssid)+'" data-wto="'+(i+1)+'" title="Lower priority" aria-label="Lower priority">&darr;</button>':'')+
   (n.current?'':'<button data-wcon="'+_wesc(n.ssid)+'">Connect</button>')+
   '<button class=del data-wfor="'+_wesc(n.ssid)+'"'+(n.current?' data-wcur=1':'')+'>Forget</button></div></td></tr>')
   .join('')+'</tbody></table>';
  box.querySelectorAll('button[data-wcon]').forEach(b=>b.onclick=()=>wifiConnect(b.dataset.wcon));
  box.querySelectorAll('button[data-wfor]').forEach(b=>b.onclick=()=>wifiForget(b.dataset.wfor,!!b.dataset.wcur));
  box.querySelectorAll('button[data-wup]').forEach(b=>b.onclick=()=>wifiReorder(b.dataset.wup,+b.dataset.wto));
)====="
  // The honest connection line: named current network + address + signal when up, else
  // whether the setup hotspot is the way in. All from the existing /api/wifi shape.
R"=====(
  const cur=nets.find(n=>n.current);
  const cline=d.sta
   ?('Connected'+(cur?(' to "'+cur.ssid+'"'):'')+(d.staIp?(' at '+d.staIp):'')+(rssi?(' ('+rssi+')'):''))
   :_wifiAway(d.apUp);
  if($('wifiConnState'))$('wifiConnState').textContent=cline;
)====="
  // Setup Wi-Fi network + password are shown ONLY when the hotspot is the way in - up and
  // the station is down (CUM-200). A connected device hides them as clutter (proposal §1).
R"=====(
  if($('cxSetupAp'))$('cxSetupAp').style.display=(d.apUp&&!d.sta)?'':'none';
  if($('wifiApMsg'))$('wifiApMsg').textContent=d.apUp
   ?('Temporary setup hotspot "'+(d.apSsid||'')+'" is available at '+(d.apIp||'')+'.')
   :(d.sta
     ?('Home Wi-Fi is connected at '+(d.staIp||'its LAN address')+'. The temporary setup hotspot is off; this is normal.')
     :'The setup hotspot dropped and is coming back on its own. Reconnect to the setup network in a moment, then reload this page. No restart needed.');
 }).catch(()=>{box.innerHTML='<span class=hint>Couldn\'t load saved networks. Trying again.</span>';_again(box,loadWifi);});
}
)====="
// WATCH the join with a bounded countdown (12 x 2.5 s = 30 s): poll /api/state for
// sta=true instead of leaving an eternal "Saving...".
R"=====(
function wifiWatchJoin(ssid){
)====="
// E2-OWN1 (second read): merged ticks can answer together; done() runs once
R"=====(
 let left=12,over=false;
 const done=v=>{if(over)return;over=true;clearInterval(w);$('savewifi').disabled=false;$('msg').textContent=v;loadWifi();};
 $('msg').textContent='Saved. Joining "'+ssid+'"… up to 30s';
 const w=setInterval(()=>fetch('/api/state').then(r=>r.json()).then(s=>{
  if(s.sta&&s.staIp)return done('Connected: '+s.staIp+'  ('+(s.mdns||'')+')');
  if(--left<=0)return done('Not connected after 30 s - check the password. The device shows the live status on its display.');
  $('msg').textContent='Joining "'+ssid+'"… ~'+Math.ceil(left*2.5)+'s left';
 }).catch(()=>{ /* transient while the radio reassociates - countdown continues */
  if(--left<=0)done('Device unreachable - rejoin its setup network, or find the device on your own Wi-Fi.');
 }),2500);
}
function wifiConnect(ssid){
 $('savewifi').disabled=true;
 $('msg').textContent='Joining "'+ssid+'"…';
 wifiPost('connect',{ssid:ssid}).then(()=>wifiWatchJoin(ssid))
  .catch(e=>{$('savewifi').disabled=false;$('msg').textContent=e.message;});
}
function wifiForget(ssid,inUse){
 uiConfirm('Forget "'+ssid+'"?\n\nIts password is erased. You\'ll need it again to rejoin.'+
   (inUse?'\n\nThis is the network in use, so the device won\'t rejoin it after a restart.':''),{ok:'Forget Network',danger:true}).then(ok=>{ if(!ok)return;
 wifiPost('forget',{ssid:ssid}).then(d=>{
  toast('Network forgotten');
  $('msg').textContent=d.count?'':'No saved networks left - the device starts in setup mode after a restart.';
  loadWifi();
 }).catch(e=>{$('msg').textContent=e.message;});});
}
)====="
// Minimal reorder wiring (CUM-207): move a saved network one slot higher. Priority is a
// tie-break hint for equal-signal networks; a later join still promotes what worked.
R"=====(
function wifiReorder(ssid,index){
 wifiPost('reorder',{ssid:ssid,index:index}).then(()=>loadWifi())
  .catch(e=>{$('msg').textContent=e.message;});
}
function scan(){
 if(timer)return;                                   // one scan at a time
 $('scan').disabled=true;$('nets').innerHTML='';
)====="
// 12 x 2.5 s = 30 s cap
R"=====(
 let left=12;
 $('msg').textContent='Scanning… up to 30s';
 const stop=v=>{clearInterval(timer);timer=null;$('scan').disabled=false;$('msg').textContent=v;};
)====="
 // ?scan=1 returns the saved list AND the radio scan together, so "saved" can
 // never be marked from a stale list.
R"=====(
 const poll=()=>fetch('/api/wifi?scan=1').then(jok).then(d=>{
  const sc=d.scan||{};
  _wifiSaved=(d.networks||[]).map(n=>n.ssid);
  if(sc.scanning){
   if(--left<=0)return stop('Scan timed out (30 s) - try again.');
   $('msg').textContent='Scanning… ~'+Math.ceil(left*2.5)+'s left';return;
  }
)====="
  // The device now DISTINGUISHES "the scan failed" from "the scan found nothing"
  // - that distinction is the entire point of the scan-hang fix. Dropping the
  // error here re-merged them and printed 'No networks found.' at someone
  // surrounded by access points, which is not just unhelpful, it asserts the
  // opposite of the truth.
R"=====(
  if(sc.error)return stop(sc.error);
)====="
  // Dedup by SSID keeping the strongest (dual-AP networks list the same name twice),
  // like every phone's Wi-Fi picker (CUM-233). Hidden ('') SSIDs are all kept. seen has
  // NO prototype so an SSID named "constructor" / "__proto__" is not spuriously seen.
R"=====(
  const seen=Object.create(null);
  const list=(sc.networks||[]).sort((a,b)=>b.rssi-a.rssi).filter(n=>{const k=n.ssid||'';if(!k)return true;if(seen[k])return false;seen[k]=1;return true;});
  stop('Found '+list.length+' network(s).');
  list.forEach(n=>{
   const el=document.createElement('div');el.className='net';
   const nm=document.createElement('span');
   nm.textContent=(n.ssid||'(hidden)')+(n.enc?' (lock)':'')+(_wifiSaved.indexOf(n.ssid)>=0?' - saved':'');
   const bars=document.createElement('span');bars.className='bars';bars.textContent=n.rssi+' dBm';
   el.appendChild(nm);el.appendChild(bars);
)====="
   // Manual name/password live in the "Add a hidden network" disclosure now; picking a
   // scanned network opens it and prefills the name so the password field is ready.
R"=====(
   el.onclick=()=>{const s=$('ssid');if(s){const dt=s.closest('details');if(dt)dt.open=true;s.value=n.ssid;}$('pass').focus();};
   $('nets').appendChild(el);});
  if(!list.length)$('nets').textContent='No networks found.';
 }).catch(()=>{if(--left<=0)stop('Scan failed - device unreachable.');});
)====="
 // The POST starts the radio scan; the GET above only reads it. Ordering them
 // keeps exactly one scan request in flight, and `timer` is set synchronously so
 // a second click is still refused while the first is being kicked off. A lost answer is no refusal (the setup
 // network goes quiet while the radio scans): the reading goes on; a refusal ends it, in the device's words.
R"=====(
 timer=setInterval(poll,2500);
 wifiPost('scan').then(poll,e=>e.lost?poll():stop(e.message));
}
$('scan').onclick=scan;
$('savewifi').onclick=()=>{
 const ssid=$('ssid').value,pass=$('pass').value;
 if(!ssid){$('msg').textContent='Enter a network name.';return}
 $('savewifi').disabled=true;
 $('msg').textContent='Saving…';
)====="
 // The device SAVES without switching when it is already online (adding a backup
 // must not drop the connection you are adding it from), and joins immediately
 // only when it is offline - first-time setup. Report whichever actually happened
 // rather than always promising a join.
R"=====(
 wifiPost('add',{ssid:ssid,pass:pass}).then(d=>{
   $('pass').value='';
   if(d&&d.saved){
     $('savewifi').disabled=false;
     $('msg').textContent='Saved. The device will use it when this network isn\u2019t available.';
     loadWifi();
   } else { wifiWatchJoin(ssid); }
 }).catch(e=>{$('savewifi').disabled=false;$('msg').textContent=e.message;});
};
)====="
// The escape hatch: stop joining and guarantee the setup network, so this page
// stays reachable however wrong the saved credentials are.
R"=====(
(function(){
 const b=$('wifiAp'); if(b)b.onclick=()=>{
  uiConfirm('Publish the setup network?\n\nThe device stops joining Wi-Fi until you resume and shows the setup network on its screen. A page open over your Wi-Fi disconnects; join the setup network to keep going.',{ok:'Publish Network'}).then(ok=>{ if(!ok)return;
)====="
  // CUM-452: the result states the next step. Over the home Wi-Fi this page loses the
  // device a second later, so the message says so and names the network to join, and
  // no list reload replaces it; on the setup network itself the page stays.
R"=====(
  const m=$('wifiApMsg'), say=t=>{if(m)m.textContent=t;};
  b.disabled=true; say('Publishing the setup network\u2026');
  wifiPost('publishap').then(d=>{b.disabled=false;toast('Setup network published');
   if(d.onAp){say('The device screen now shows the setup network. Joining is paused until you resume.');setTimeout(loadWifi,1500);return;}
   say('The device screen now shows the setup network; this page will disconnect.'+(d.apSsid?(' Join "'+d.apSsid+'" and follow the steps on the device screen.'):''));
  }).catch(e=>{b.disabled=false;
)====="
   // A network-level failure (wifiPost marks it as lost) right after a publish
   // most likely means the device already left this network; say so, with the next
   // step, rather than a raw "Failed to fetch". A reply from the device is its error.
R"=====(
   say(e.lost?'Lost the device. If it is publishing its setup network, the device screen shows it; join that network to keep going.':e.message);});});};
 const c=$('wifiResume'); if(c)c.onclick=()=>{
  wifiPost('resume').then(d=>{toast('Joining resumed');
   const m=$('wifiApMsg'), say=t=>{if(m)m.textContent='Joining resumed. '+t;};
)====="
   // On the setup network this open page is what stops the search after the first 30 s, so it
   // says when the next one comes, and no reload takes the words away.
R"=====(
   if(d.onAp)return say('The device tries to join your Wi-Fi for about 30 seconds. If it is not in reach, it looks again once you leave the setup network, or 3 minutes after you close this page.');
   say('The device is trying its saved networks again.');
   setTimeout(loadWifi,1500);
  }).catch(e=>{if($('wifiApMsg'))$('wifiApMsg').textContent=e.message;});};
})();

loadState();
setInterval(loadState,3000);

)====="
// ---- Health panel (Home tab, P5): live component status + probe buttons ----
R"=====(
const HCLR={ok:'#1d3a1d',degraded:'#3a2f15',absent:'#2a2d36',unknown:'#26333f'};
const HFG ={ok:'#5c5',degraded:'#e0b870',absent:'#a9afba',unknown:'#8cf'},HWORD={ok:'works',degraded:'needs a look',absent:'not there',unknown:'not known'};
)====="
// Skeleton (heading + list + probe buttons + result line) is built ONCE; loadHealth
// only rewrites #hphead/#healthlist. The old whole-panel innerHTML rebuild destroyed
// #hpmsg right after every test (owner: "it writes something for a millisecond but
// nothing really changes") - and the 8 s poll wiped it again anyway.
R"=====(
function healthSkeleton(box){
 if($('healthlist'))return;
)====="
 // Audio/SD probe buttons are dead on a hosted instance (no mic, speaker, or SD),
 // so omit them and their wiring; loadHealth leaves the rows of hardware it never has out there (ruling 742's check).
R"=====(
 const probes=HOSTED?'':(
  '<div class=row style="margin-top:8px"><button id=hpMic type=button>Mic Test</button>'+
  '<button id=hpBeep type=button>Speaker Tone</button><button id=hpLb type=button>Loopback Test</button>'+
  '<button id=hpSd type=button>Probe SD</button></div>');
 box.innerHTML='<h2>Health <span id=hphead class=hint style="font-weight:normal"></span></h2>'+
  '<div id=healthlist></div>'+probes+'<p id=hpmsg class=hint></p>';
 if(HOSTED)return;   // no probe buttons to wire on a hosted instance
 const m=$('hpmsg'), P=(u,l)=>{m.textContent=l+' running…';
   fetch(u,{method:'POST'}).then(jok).then(x=>{m.textContent=l+': '+JSON.stringify(x);window._readsStale();loadHealth();}).catch(e=>m.textContent=saveFailText(e,l+' failed - try again'));};
 $('hpMic').onclick=()=>P('/api/audio/mic','Mic test');
 $('hpBeep').onclick=()=>P('/api/audio/beep','Speaker tone');
 $('hpLb').onclick=()=>P('/api/audio/loopback','Loopback test');
 $('hpSd').onclick=()=>{m.textContent='Probing the SD card…';
   fetch('/api/sdprobe').then(cardJson).then(x=>{m.textContent='SD: '+JSON.stringify(x);loadHealth();}).catch(e=>m.textContent=e===CARD_BUSY?busyWhat()+' Try the probe again in a few seconds.':'SD probe failed - try again');};
}
function loadHealth(){
 if(!canPoll())return;
 const box=$('healthpanel'); if(!box)return;
 fetch('/api/health').then(jok).then(d=>{
  cardBusyNote(box,false);
)====="
// on a phone it shows by itself while something does not work
R"=====(
  healthSkeleton(box);box.classList.toggle('bad',d.degraded>0);
  $('hphead').textContent=d.degraded>0?'- '+connN(d.degraded,'thing')+(d.degraded===1?' needs':' need')+' a look':'- everything works';
  let h='';
  (d.components||[]).filter(c=>!HOSTED||c.state!=='absent').forEach(c=>{
)====="
   // Provider degraded (no key) gets a resolve link to Models, not just a red badge
   // (CUM-279 item 2). Wired after render; harmless on a device.
R"=====(
   const fix=(c.label==='Provider'&&c.state==='degraded')
     ?' <a class=act href="#" data-fix=llm style="color:#7fd1c8;text-decoration:underline">Choose the AI &rsaquo;</a>':'';
   h+='<div class=row style="margin:4px 0"><span style="min-width:130px;color:'+(HFG[c.state]||'#ccc')+
      '">'+c.label+'</span><span class=badge style="background:'+(HCLR[c.state]||'#333')+';color:'+
      (HFG[c.state]||'#ccc')+'">'+(HWORD[c.state]||c.state)+'</span><span class=hint style="flex:1">'+
      (c.detail||'').replace(/</g,'&lt;')+fix+'</span></div>';
  });
  $('healthlist').innerHTML=h;
  $('healthlist').querySelectorAll('[data-fix]').forEach(a=>{a.onclick=e=>{
    e.preventDefault();try{_goSub(a.dataset.fix);}catch(e){_quiet(e);}};});
 }).catch(e=>{if(onCardBusy(e,'health',loadHealth,box))return;
  if(!$('healthlist'))box.innerHTML='<p class=hint>Health unavailable</p>';});
}
loadHealth();
setInterval(loadHealth,8000);
)====="
// ---- Memory dashboard (Part B Ph3/Ph4) ----
R"=====(
function loadMemStats(){
  if(!canPoll())return;const g=_wg;
  fetch('/api/mem/stats').then(cardJson).then(d=>{if(!_fresh(g))return;if(!d.sdMissing&&!(d.vectors>=0))throw 0;
    cardBusyNote('tierbanner',false);
    window._sdMissing=!!d.sdMissing;
)====="
    // CUM-405: when a card likely holds the real store but was not detected, report
    // sd=absent, not "0 memories" (which reads as data loss).
R"=====(
    $('memstat').textContent=d.sdMissing
      ? 'Memory card not answering: memories are on the card'
      : d.vectors+' memories · '+d.scratchItems+' scratch · '+
        (d.store||'')+' (cap '+(d.maxVectors||0)+') · '+(d.embedAvailable?'memory on':'memory off');
    const es=$('embstate'); if(es){const t=embStateText(d);es.textContent=t.txt;es.style.color=t.warn?'#e0b870':'';}
)====="
    // Storage-tier banner: sdMissing -> loud "card not detected, data is on it";
    // no card at all -> degraded on flash; flashFull -> persist paused.
R"=====(
    const tb=$('tierbanner');
    if(tb){ if(d.sdMissing){tb.style.display='block';tb.className='warnbox';
        tb.textContent='The memory card is not answering. Your saved memories are safe on the card, not lost. Unplug the power and any battery for ten seconds, then plug it back in; if that doesn\'t help, take the card out and push it back in, or replace it.';}
      else if(!d.sdPresent){tb.style.display='block';tb.className='warnbox';
        tb.textContent='No memory card is answering, so the device keeps fewer memories and no files or long history. If a card is in it, unplug the power and any battery for ten seconds, then plug it back in; if that doesn\'t help, take the card out and push it back in, or replace it. With no card, add a memory card (microSD) to store more.'
          +(d.flashFull?' The device\'s storage is full, so new memories aren\'t being saved.':'');}
      else{tb.style.display='none';} }
    $('emblock').style.display=d.embedLocked?'inline-block':'none';
)====="
// remember current config + lock + count for the save flow
R"=====(
    _embState=d;
    const set=(id,v)=>_put($(id),v);
    _waiting('mem',false);set('emb_provider',d.embed.provider);
    if(!$('emb_provider').dataset.dirty&&!_kept($('emb_model'),d.embed.model))populateEmbModels($('emb_provider').value,d.embed.model);
    set('emb_dims',d.embed.dims);
)====="
    // Live destructive-change warning: while locked, changing any embed field means the
    // Save will invalidate the stored vectors - surface that inline, not only at Save.
R"=====(
    ['emb_provider','emb_model','emb_dims'].forEach(id=>{const e=$(id); if(e)e.oninput=e.onchange=(ev)=>{
      if(ev&&ev.target&&ev.target.id==='emb_provider')populateEmbModels($('emb_provider').value,'');
      embWarn();};});
    embWarn();
  }).catch(e=>{
)====="
    // Busy: the last figures stay; a first load says so in the badge too.
R"=====(
    if(onCardBusy(e,'memstats',loadMemStats,'tierbanner')&&!$('memstat').textContent)$('memstat').textContent='SD card busy';
  });
}
)====="
// Memory's embeddings in plain words (QW5: the panel read "embed no key", and a
// device with no OpenAI key had memory off with nothing saying so). The device picks
// a keyed provider that can embed (nimbus/orch/embed_pick.h), so "off" here means no
// Cumulo Nimbus, OpenAI or Mistral key can serve this memory.
R"=====(
function embStateText(d){
  const prov=d.embed&&d.embed.provider, lbl=PROVLBL[prov]||prov||'';
  const pv=ORCH&&ORCH.providers&&ORCH.providers[prov];
  if(d.embedAvailable&&pv&&pv.verify===0)
    return {warn:true,txt:'Long-term memory embeds through '+lbl+', but that key was rejected. Fix it under AI; new memories wait on the device until then.'};
  if(d.embedAvailable&&d.embedParked)
    return {warn:true,txt:'Long-term memory embeds through '+lbl+', which is refusing right now ('+d.embedParked+'). New memories wait on the device and are stored once it works again.'};
  if(d.embedAvailable)return {warn:false,txt:'Long-term memory embeds through '+lbl+'.'};
  if(d.embedLocked){
    const need=(prov==='openai'||prov==='cumulo')?'an OpenAI or Cumulo Nimbus key':(PROVNOUN[prov]||'a key for it');
    return {warn:true,txt:'Your stored memories were made with '+lbl+', and this device has no key that can add to them. Add '+need+' under AI, or change the embedding model below (that erases the stored memories).'};
  }
  return {warn:true,txt:'Long-term memory is off: it needs a Cumulo Nimbus, OpenAI or Mistral key to search by meaning (Anthropic and Z.ai can\'t create embeddings). New memories are kept as text and found by keyword until you add one under AI. Chat works without it.'};
}
)====="
// Supported embedding providers/models (owner: dropdown, not free text - only show
// what the device can actually call). Curated; the live verify on save is the real gate.
R"=====(
const EMB_MODELS={
  cumulo:[{id:'text-embedding-3-small',note:'1536-d · fast, cheap'},{id:'text-embedding-3-large',note:'3072-d · most accurate'}],
  openai:[{id:'text-embedding-3-small',note:'1536-d · fast, cheap'},{id:'text-embedding-3-large',note:'3072-d · most accurate'}],
  mistral:[{id:'mistral-embed',note:'1024-d'}]
};
let _embState=null;
function populateEmbModels(prov,sel){
  const s=$('emb_model'); if(!s)return; const cur=sel||s.value;
  const list=(EMB_MODELS[prov]||[]).slice();
  if(cur&&!list.some(m=>m.id===cur))list.unshift({id:cur,note:'current'});   // keep an existing custom id visible
  s.innerHTML=list.map(m=>'<option value="'+m.id+'"'+(m.id===cur?' selected':'')+' data-s="'+m.id+'" data-full="'+(m.note||'')+'">'+m.id+(m.note?' - '+m.note:'')+'</option>').join('');_full(s);
}
function embWarn(){const w=$('embwarn'),d=_embState; if(!w||!d)return;
  const changed=d.embedLocked&&($('emb_provider').value!=d.embed.provider||$('emb_model').value!=d.embed.model||(+$('emb_dims').value)!=d.embed.dims);
  w.style.display=changed?'block':'none';
  w.innerHTML=changed?('<b>⚠ This changes the embedding model.</b> Memories made with different models can’t be compared, so your <b>'+d.vectors+' stored '+(d.vectors===1?'memory':'memories')+'</b> can’t stay as-is. On Save you can <b>erase and start fresh</b>, or cancel. The new model is checked with a live call first.'):'';}
function renderMemList(d){
  const host=$('memlist'); host.innerHTML='';
  const es=d.entries||[];
  if(!es.length){host.innerHTML='<p class=hint>'+(d.error?('Error: '+_wesc(d.error)):((d.sdMissing||window._sdMissing)?'The memory card is not answering. Your memories are on the card, not shown here.':'No memories yet'))+'</p>';return;}
  es.forEach(e=>{
    const row=document.createElement('div'); row.className='row'; row.style.alignItems='flex-start';
    const t=document.createElement('div'); t.style.flex='1';
    const imp=Math.round((e.importance||0)*100);
)====="
    // Lifecycle line: hours-resolution wall clock; "now" derives from the same
    // /api/state clock the badge uses (epoch/3600 == the store's nowHours once
    // synced). Unsynced clock -> no honest ago/left math, show placeholders.
R"=====(
    const nowH=(window.CLOCK&&window.CLOCK.synced)?Math.floor(window.CLOCK.epoch/3600):0;
    const ago=h=>{if(!nowH||!h)return null;const d=nowH-h;
      return d<1?'just now':d<48?(d+'h ago'):(Math.round(d/24)+'d ago');};
    const left=()=>{if(e.ttlHours===undefined)return null;
      if(e.ttlHours<0||e.permanent)return 'never expires';
      if(!nowH||!e.tsHours)return null;
      const l=e.tsHours+e.ttlHours-nowH;
      return l<=0?'expired':(l<48?('expires in '+l+'h'):('expires in '+Math.round(l/24)+'d'));};
    const bits=['importance '+imp+'%'];
    if(e.permanent)bits.push('permanent');
    if(e.distance!==undefined)bits.push('dist '+e.distance.toFixed(2));
    const created=ago(e.tsHours); if(created)bits.push('created '+created);
    const lx=left(); if(lx)bits.push(lx);
    if(e.lastRecallHours!==undefined)
      bits.push(e.lastRecallHours?('last used '+(ago(e.lastRecallHours)||'-')):'never used');
)====="
    // Which conversation owns this memory (CUM-232). Browse rows carry nsLabel;
    // search hits don't, so the chip only shows where it's known.
R"=====(
    const esc=s=>(s||'').replace(/</g,'&lt;');
    const nsChip=e.nsLabel?'<span class=badge title="Conversation this memory belongs to">'+esc(e.nsLabel)+'</span> ':'';
    t.innerHTML='<div>'+nsChip+esc(e.content)+'</div>'+
      '<div class=hint>'+bits.join(' · ')+'</div>';
    const del=document.createElement('button'); del.textContent='Delete'; del.className='del';
    del.onclick=()=>uiConfirm('Delete this memory?\n\n"'+_few(e.content)+'"',{ok:'Delete Memory',danger:true}).then(ok=>{if(ok)memVecOp('delete',e.id,null,'Memory deleted');});
    const pin=document.createElement('button');
    pin.textContent=e.permanent?'unpin':'pin';
    pin.title=e.permanent?'let it decay/expire again':'pin (never forgotten)';
    pin.onclick=()=>memVecOp(e.permanent?'temporary':'permanent',e.id,null,e.permanent?'Memory unpinned':'Memory pinned');
    row.appendChild(t); row.appendChild(pin); row.appendChild(del); host.appendChild(row);
  });
}
function _few(t){t=String(t||'').trim();return t.length>120?t.slice(0,117)+'...':t;}
var _memOffset=0, _memPageN=10;
function loadMemList(){
  const q=$('memq').value.trim();
  $('memvmsg').textContent=q?'Searching…':'';
  if(q)_memOffset=0;   // search shows the top matches, not a browse page
  const url='/api/mem/vector?limit='+_memPageN+(q?('&query='+encodeURIComponent(q)):('&offset='+_memOffset));
  fetch(url)
    .then(cardJson).then(d=>{cardBusyNote('memlist',false);$('memvmsg').textContent=d.error?('Embedding error: '+d.error):'';window._memTotal=d.total||0;
)====="
      // Row deletes can shrink the total below our browse offset, stranding the view
      // on an empty page - clamp to the last real page and refetch once (the offset
      // guard stops it looping when we're already clamped).
R"=====(
      if(d.mode==='browse'&&d.total>0&&d.offset>=d.total){var _c=Math.max(0,(Math.ceil(d.total/_memPageN)-1)*_memPageN);if(_c!==d.offset){_memOffset=_c;loadMemList();return;}}
      renderMemList(d);
)====="
      // Pagination controls apply to browse only (search returns the top matches).
R"=====(
      const pg=$('mempage'),pv=$('memprev'),nx=$('memnext');
      if(pg&&pv&&nx){
        if(d.mode==='browse'){
          const from=(d.total?d.offset+1:0),to=Math.min(d.offset+d.limit,d.total);
          pg.textContent=from+'–'+to+' of '+d.total;
          pv.style.display=nx.style.display='';
          pv.disabled=d.offset<=0; nx.disabled=to>=d.total;
        } else { pg.textContent='top '+(d.entries||[]).length+' matches'; pv.style.display=nx.style.display='none'; }
      }
    })
    .catch(e=>{if(onCardBusy(e,'memlist',loadMemList,'memlist')){$('memvmsg').textContent='';return;}
      $('memvmsg').textContent='Search failed - try again.';});
}
)====="
// Per-namespace usage rollup (CUM-232): entries + pins per conversation vs quota.
R"=====(
function loadNsUsage(){
  const host=$('nsUsage'); if(!host)return;
  fetch('/api/mem/nsusage').then(cardJson).then(d=>{
    cardBusyNote(host,false);
    const ns=d.namespaces||[];
    if(!ns.length){host.textContent='No memories yet.';return;}
    const esc=s=>(s||'').replace(/</g,'&lt;');
)====="
    // "8 / 50" when a limit is set, plain "8" when unlimited (0 = no limit).
R"=====(
    const vs=(n,max,word)=>n+(max>0?(' / '+max):'')+' '+word;
    host.innerHTML=ns.map(u=>{
      const mem=vs(u.count,u.maxVectors,u.count===1?'memory':'memories');
      const pins=u.pins||u.maxPins?(', '+vs(u.pins,u.maxPins,'pinned')):'';
      return '<div class=row style="justify-content:space-between;gap:8px">'+
        '<span>'+esc(u.label)+'</span>'+
        '<span class=hint>'+mem+pins+'</span></div>';
    }).join('');
  }).catch(e=>{if(!onCardBusy(e,'nsusage',loadNsUsage,host))host.textContent='Usage unavailable. Trying again.';});
}
function memPage(dir){_memOffset=Math.max(0,_memOffset+dir*_memPageN);loadMemList();}
function memVecOp(op,id,confirm,okMsg){
  fetch('/api/mem/vector?op='+op+(id?('&id='+encodeURIComponent(id)):'')+(confirm?('&confirm='+encodeURIComponent(confirm)):''),{method:'POST'})
    .then(jok)
    .then(()=>{loadMemList();loadMemStats();loadNsUsage();if(okMsg)toast(okMsg);})
    .catch(failToast);   // was silent on both success and failure (CUM-385)
}
function loadScratch(){
  if(!canPoll())return;
  fetch('/api/mem/scratchpad').then(cardJson).then(d=>{
    cardBusyNote('scratchview',false);
    let s='';
    if(d.active)s+='Now: '+d.active+'\n';
    ['short','mid','long'].forEach(t=>{if((d[t]||[]).length){s+=t+':\n';d[t].forEach(i=>s+='  - '+i+'\n');}});
    $('scratchview').textContent=s||'(empty)';
  }).catch(e=>{onCardBusy(e,'scratch',loadScratch,'scratchview');});
}
function loadMemCfg(){
  fetch('/api/mem/config').then(jok).then(d=>{_waiting('cfg',false);
    const set=(id,v)=>{const e=$(id);if(e&&document.activeElement!==e)e.value=v;};
    set('cfg_rc',d.retrieval_count); set('cfg_rt',d.relevance_threshold);
    set('cfg_mv',d.max_vectors);
  }).catch(()=>_again('cfg_rc',loadMemCfg));
}
$('memsearch').onclick=loadMemList;
$('memq').addEventListener('keydown',e=>{if(e.key==='Enter')loadMemList();});
$('memdedupe').onclick=()=>memVecOp('dedupe',null,null,'Duplicates removed');
$('memflushnp').onclick=()=>{uiConfirm('Delete all temporary memories?\n\nMemories marked permanent are kept.',{ok:'Delete Temporary',danger:true}).then(ok=>{if(ok)memVecOp('flushnp',null,null,'Temporary memories deleted');});};
if($('memprev'))$('memprev').onclick=()=>memPage(-1);
if($('memnext'))$('memnext').onclick=()=>memPage(1);
if($('memflushall'))$('memflushall').onclick=()=>{
  const n=(window._memTotal||0);
  uiPrompt('Delete ALL '+n+' memories, permanent ones included? This cannot be undone.\n\nType DELETE to confirm.',{ok:'Delete All',danger:true,confirmWord:'DELETE',placeholder:'DELETE'}).then(p=>{if(p&&p.trim().toUpperCase()==='DELETE')memVecOp('flush',null,'DELETE','All memories deleted');});};
$('cfgsave').onclick=()=>{
  fetch('/api/mem/config',{method:'PUT',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'retrieval_count='+(+$('cfg_rc').value)+'&relevance_threshold='+(+$('cfg_rt').value)+
      '&max_vectors='+(+$('cfg_mv').value)})
    .then(jok).then(()=>{toast('Saved');loadMemCfg();}).catch(failToast);
};
)====="
// Per-provider budget: composite "prov:tokenLimit:callLimit:resetDay:centsLimit" -> /api/orch.
// The $ field is dollars in the UI, CENTS on the wire (integer, no float drift).
// All of them are stored together, so the form shows what the service has now (E2-PAGE2 A5: one figure typed into empty
// fields took the others away). budFill() keeps a figure being typed; another service chosen is a new form.
R"=====(
function budFill(anew){
  const b=_usageBP.find(x=>x.prov===$('bud_prov').value)||{},v=x=>x>0?x:'';
  [['bud_tok',v(b.tokenLimit)],['bud_usd',v(b.centsLimit/100)],['bud_call',v(b.callLimit)],['bud_reset',b.resetDay||1]].forEach(([i,x])=>{
    if(anew===true){delete $(i).dataset.dirty;$(i).value=x;}else _put($(i),x);});
}
$('bud_prov').onchange=()=>{budFill(true);$('budmsg').textContent='';};
)====="
// A first dollar limit switches the untouched overall limit off (spend_ceiling_store.cpp applyRulesLocked): that is
// asked first, as /budget asks for it (E2-PAGE2 N2), and the line at the button says what stands.
R"=====(
$('budsave').onclick=()=>{
  const prov=$('bud_prov').value, tok=+$('bud_tok').value||0, call=+$('bud_call').value||0;
  const cents=Math.round((+$('bud_usd').value||0)*100);
  let rd=+$('bud_reset').value||1; rd=Math.max(1,Math.min(28,rd));
  const body={budget:prov+':'+tok+':'+call+':'+rd+':'+cents},c=_usageCeil,all=c&&_usd0(c.limitCents);
  const save=end=>{const sv=_snap('budsave');orchApply(body).then(ok=>{if(ok)sv();$('budmsg').textContent=ok?'Budget saved for '+(BUDLBL[prov]||prov)+'.'+end:_NS();});};
  if(!(cents>0&&c&&c.active&&!c.ownerSet))return save('');
  _openModal({kind:'confirm',title:'Keep the '+all+' limit?',body:'This replaces the '+all+' monthly limit for all services. Keep it too?\n\nWithout it, a service with no limit of its own never stops for the month.',ok:'Keep Both',alt:'Replace It'}).then(k=>{
    if(!k)return;
    if(k===true)body.spendCeil=c.limitCents;
    save(' The '+all+' limit for everything '+(k===true?'stays on.':'is now off.'));});
};
$('embsave').onclick=()=>{
  const prov=$('emb_provider').value, model=$('emb_model').value, dims=+$('emb_dims').value;
  const body='provider='+encodeURIComponent(prov)+'&model='+encodeURIComponent(model)+'&dims='+dims;
  const msg=$('embmsg'), btn=$('embsave'), sv=_snap('embsave');
  const locked=_embState&&_embState.embedLocked;
  const changed=locked&&(prov!=_embState.embed.provider||model!=_embState.embed.model||dims!=_embState.embed.dims);
  const save=(reset)=>fetch('/api/mem/embedcfg',{method:'POST',
      headers:{'Content-Type':'application/x-www-form-urlencoded'},body:body+(reset?'&reset=1':'')})
    .then(jok).then(()=>{sv();toast(reset?'Memory reset and saved':'Saved');msg.textContent=reset?'Memories erased - new model saved.':'Saved.';loadMemStats();loadMemList();})
    .catch(e=>{failToast(e);msg.textContent=saveFailText(e,'Save failed - try again.');});
  btn.disabled=true; msg.textContent='Verifying the model…';
)====="
  // Step 1: verify the CANDIDATE model actually works before we save/wipe anything.
R"=====(
  fetch('/api/mem/embedverify',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body})
    .then(r=>r.json().then(j=>({ok:r.ok,j})))
    .then(({ok,j})=>{
      btn.disabled=false;
      if(!ok||!j.ok){msg.textContent='✗ '+(_why(j)||j.error||'verification failed')+' - not saved.';toast('Verify failed');return;}
      msg.textContent='✓ Verified ('+j.dims+'-d). ';
)====="
      // Step 2: if this invalidates existing vectors, make the destruction explicit.
R"=====(
      if(changed){
        uiConfirm('Switch the embedding model?\n\nYour '+_embState.vectors+' stored memories become incomparable and must be erased and re-learned from scratch.',{ok:'Switch Model',danger:true}).then(go=>{
          if(!go){msg.textContent='Cancelled - current model kept.';return;}
          save(true);
        });
      } else { save(false); }
    })
    .catch(e=>{btn.disabled=false;failToast(e);msg.textContent=saveFailText(e,'Couldn\'t verify - try again.');});
};
function loadMemDash(){loadMemStats();loadMemList();loadNsUsage();loadScratch();loadMemCfg();loadPrefs();loadFold();}
)====="
// Conversation summary card (docs/architecture/fold-ladder.md): re-read while a summary runs, waits or cools down.
R"=====(
let _fc='',_fs='',_ft=0;
function renderFold(d){
  _fc=d.chat;const st=d.state,h=d.summaryAgeH,w=d.nextTryInS,b=$('foldBadge'),run=$('foldRun'),r=d.running&&d.rung?d.rung.split('/'):0;
  const o=(d.chats||[]).map(c=>{const x=c.chat;return '<option value="'+_fesc(x)+'"'+(x===d.chat?' selected':'')+'>'+_fesc(x==='web'||HOSTED&&x==='owner'?'Web chat':x==='serial'?'Console':x==='voice'?'Voice':'Telegram chat '+x)+'</option>';}).join('');
  if($('foldChat').innerHTML!==o)$('foldChat').innerHTML=o;
  b.textContent={fresh:'Fresh',stale:'Stale',behind:'Behind',none:'Not made yet'}[st]||'';b.className='badge'+(st==='none'?' un':st==='fresh'?'':' ext');b.style.color=st==='behind'?'#e0a349':'';
  const l=[d.lastOk?'Last updated '+(d.lastOkDate||'')+' ('+(h<1?'under an hour ago':h<48?Math.round(h)+' h ago':Math.round(h/24)+' days ago')+').':'No summary yet.'];
  if(d.thruDate)l.push('It covers the conversation up to '+d.thruDate+'.');
  if(d.uncovered)l.push('Some older messages are not in it yet.');
  if(d.failedCycles&&!d.running)l.push('The last '+(d.failedCycles>1?d.failedCycles+' tries':'try')+' did not finish.'+(w?' It tries again '+(w<120?'in a moment':w<7200?'in '+Math.round(w/60)+' minutes':'in about '+Math.round(w/3600)+' hours')+'.':''));
  if(d.engine===2){if(st==='busy')l.length=0;(d.lines||[]).forEach(x=>l.push(x));}   // engine 2: its own lines (E2-P-SURF)
  else if(d.paidToday>=0&&d.cap>=0)l.push('Summary requests today: '+d.paidToday+' (automatic ones stop at '+d.cap+').');
  $('foldInfo').innerHTML=l.map(x=>'<div>'+_fesc(x)+'</div>').join('')+(d.summary?'<pre class=ctrace style="max-width:100%;white-space:pre-wrap;word-break:break-word;max-height:260px;overflow:auto;margin:6px 0 0">'+_fesc(d.summary)+'</pre>':'');
  run.disabled=!d.canRun;run.style.opacity=d.canRun?'':'.5';
  $('foldMsg').textContent=r?'Summarizing now: provider '+r[0]+' of '+r[1]+(d.rungHost?' ('+d.rungHost+')':'')+'.':d.canRun?'':d.why||'';
}
function loadFold(){
  const i=$('foldInfo'),p=$('pane-mem'),c=_fc;clearTimeout(_ft);
  cardFetch('/api/fold/status'+(c?'?chat='+encodeURIComponent(c):''),null,5).then(jok).then(d=>{
    if(c!==_fc)return;   // the owner picked another conversation meanwhile
    const n=JSON.stringify(d);if(n!==_fs){_fs=n;renderFold(d);}
    if((d.running||d.queued||d.cooldownS)&&p&&p.style.display!=='none')_ft=setTimeout(loadFold,4000);
  }).catch(()=>{i.textContent='Summary status unavailable. Trying again.';_again(i,loadFold);});
}
$('foldChat').onchange=e=>{_fc=e.target.value;_fs='';loadFold();};
$('foldRun').onclick=()=>{
  const f=new FormData(),m=$('foldMsg'),run=$('foldRun'),no=t=>{m.textContent=t;run.disabled=false;};if(_fc)f.append('chat',_fc);run.disabled=true;
  fetch('/api/fold/run',{method:'POST',body:f}).then(async r=>{
    const j=await r.json().catch(()=>({}));
    if(!r.ok)return no(_why(j)||'Could not start ('+r.status+'). Try again.');
    toast('Summarizing now');_fs='';loadFold();
  }).catch(()=>no('Could not reach the device. Try again.'));
};

)====="
// ---- Files (E1 artifact store): browse /mem/files, download, delete, upload ----
R"=====(
function _fbytes(n){n=n||0;return n<1024?n+' B':n<1048576?(n/1024).toFixed(1)+' KB':(n/1048576).toFixed(1)+' MB';}
function _fesc(s){return (s||'').replace(/[<>&"]/g,c=>({'<':'&lt;','>':'&gt;','&':'&amp;','"':'&quot;'}[c]));}
)====="
// Which files the explorer offers a preview for. Kept in step with the server's
// inlineViewable() allowlist, which is the ACTUAL gate - a file uploaded by
// anyone the device talks to must never render as HTML or SVG on this origin,
// where the page's access token lives. This function only decides whether to
// show the link.
R"=====(
function _fviewable(name){
  const n=(name||'').toLowerCase();
  if(/\.(png|jpe?g|gif|webp)$/.test(n))return 'img';
  if(/\.(txt|md|log|csv)$/.test(n))return 'txt';
  return '';
}
)====="
// Header-only download (CUM-45): the token rides the X-Nimbus-Token header via
// the fetch shim, never a ?t= query param, so nothing token-bearing lands in
// browser/download history or server logs. Fetches the file as a Blob and hands
// it to the browser through an object URL, then revokes it. Returns a promise so
// callers can render pending/result feedback.
R"=====(
function dlFile(project,name){
  const url='/api/files/dl?project='+encodeURIComponent(project)+'&name='+encodeURIComponent(name);
  return cardFetch(url,busyToast,2,true).then(r=>r.ok?r.blob():Promise.reject(r.status)).then(b=>{
    const u=URL.createObjectURL(b);
    const a=document.createElement('a');a.href=u;a.download=name;
    document.body.appendChild(a);a.click();a.remove();
    setTimeout(()=>URL.revokeObjectURL(u),0);
  });
}
)====="
// Show a file in place. Images load through the img tag; text is fetched and
// inserted with textContent, never innerHTML - the whole point is that file
// contents are data, not markup. The image bytes are fetched (token in the
// header) and shown from an object URL, so no ?t= appears in an <img src>.
R"=====(
function _fpreview(project,name,kind){
  const box=$('filePrev'); if(!box)return;
  const url='/api/files/dl?inline=1&project='+encodeURIComponent(project)+
            '&name='+encodeURIComponent(name);
  box.style.display='block';
  box.innerHTML='';
  const bar=document.createElement('div');
  bar.style.cssText='display:flex;justify-content:space-between;align-items:center;margin-bottom:8px;gap:10px';
  const title=document.createElement('span');
  title.className='fn';title.style.cssText='font-size:12px;color:var(--ink2);min-width:0;overflow-wrap:anywhere';
  title.textContent=project+'/'+name;
  const close=document.createElement('a');
  close.href='#'; close.className='act'; close.textContent='close'; close.style.cssText='font-size:12px;white-space:nowrap';
  close.onclick=e=>{e.preventDefault();box.style.display='none';box.innerHTML='';};
  bar.appendChild(title); bar.appendChild(close); box.appendChild(bar);

  if(kind==='img'){
    const img=document.createElement('img');
    img.style.cssText='max-width:100%;max-height:60vh;border-radius:8px;display:block';
    img.alt=name;
    box.appendChild(img);
)====="
    // Fetch the bytes (token in the header) and show them from an object URL, so
    // the <img src> never carries a ?t= token.
R"=====(
    cardFetch(url,busyToast,2,true).then(r=>r.ok?r.blob():Promise.reject(r.status)).then(b=>{
      const u=URL.createObjectURL(b);img.onload=()=>URL.revokeObjectURL(u);img.src=u;
    }).catch(()=>{box.appendChild(document.createTextNode('Couldn\'t load that image.'));});
    return;
  }
  const pre=document.createElement('pre');
  pre.style.cssText='max-height:60vh;overflow:auto;white-space:pre-wrap;word-break:break-word;'+
                    'font-size:12px;margin:0;background:var(--raise2);padding:10px;border-radius:8px';
  pre.textContent='Loading...';
  box.appendChild(pre);
  cardFetch(url,()=>{pre.textContent=busyWhat()+' Waiting...';},2,true).then(r=>r.ok?r.text():Promise.reject(r.status)).then(t=>{
)====="
    // A preview, not a file manager: 64 KB is far past what anyone reads in a
    // panel, and the rest is one click away via "get".
R"=====(
    const CAP=65536;
    pre.textContent=t.length>CAP
      ? t.slice(0,CAP)+'\n\n--- truncated, use "get" for the whole file ---'
      : (t.length?t:'(empty file)');
  }).catch(()=>{pre.textContent='Couldn\'t load that file.';});
}

)====="
// ---- Telegram archive: browse by chat and day, open an item, export a day -----
// Every Telegram message and file the bot sees is kept on the SD card (the
// archive). This group lists the chats and their days, shows a day's items, opens
// a record or a photo in place, and saves a whole day as a ZIP. Every read carries
// the token in the header (the fetch shim), never in a link.
R"=====(
function _tgArcGet(url){return cardFetch(url,busyToast,2,true).then(r=>r.ok?r.blob():Promise.reject(r.status));}
function _tgArcSave(url,name){return _tgArcGet(url).then(b=>{const u=URL.createObjectURL(b);
  const a=document.createElement('a');a.href=u;a.download=name;document.body.appendChild(a);a.click();a.remove();
  setTimeout(()=>URL.revokeObjectURL(u),0);});}
function _tgArcItemUrl(chat,day,name,inl){return '/api/tg/archive/item?chat='+encodeURIComponent(chat)+
  '&day='+encodeURIComponent(day)+'&name='+encodeURIComponent(name)+(inl?'&inline=1':'');}
function _tgArcOpen(chat,day,name){const v=$('tgArcView');if(!v)return;
  v.style.display='block';v.innerHTML='';
  const head=document.createElement('div');head.className='hint';head.textContent=day+' / '+name;v.appendChild(head);
  if(_fviewable(name)==='img'){const img=document.createElement('img');img.alt=name;
    img.style.cssText='max-width:100%;max-height:50vh;border-radius:8px;display:block';v.appendChild(img);
    _tgArcGet(_tgArcItemUrl(chat,day,name,1)).then(b=>{const u=URL.createObjectURL(b);
      img.onload=()=>URL.revokeObjectURL(u);img.src=u;}).catch(()=>{head.textContent='Couldn\'t load that photo.';});
    return;}
  if(/\.(json|jsonl|txt)$/i.test(name)){const pre=document.createElement('pre');
    pre.style.cssText='max-height:40vh;overflow:auto;white-space:pre-wrap;word-break:break-word;font-size:12px;margin:4px 0';
    v.appendChild(pre);
    _tgArcGet(_tgArcItemUrl(chat,day,name,1)).then(b=>b.text()).then(t=>{pre.textContent=t;})   // data, never markup
      .catch(()=>{head.textContent='Couldn\'t load that record.';});
    return;}
  _tgArcSave(_tgArcItemUrl(chat,day,name,0),name).catch(failToast);}
function _tgArcLink(label,chat,day,name){const b=document.createElement('button');b.type='button';
  b.textContent=label;b.className='cbtn';b.style.margin=0;b.onclick=()=>_tgArcOpen(chat,day,name);return b;}
)====="
// An item's file status in plain words ("" when it is saved, or it has no file).
// The device folds each status line into its item, so st says what the card holds.
R"=====(
function _tgArcState(r){const st=r.st||'';
  if(st.indexOf('not archived: ')===0)return 'Not saved: '+st.slice(14);
  if(!r.file)return '';
  if(r.copy==='turn')return r.full==='pending'?'Smaller copy saved; full size not saved yet':'Smaller copy saved';
  if(st==='ok')return '';
  if(st==='pending')return 'Not saved yet';
  if(st==='incomplete')return 'Not saved: the memory card refused it';
  if(st==='missing')return 'Not on the memory card';
  return 'Not saved';}
)====="
// A busy retry repaints only the chat (and day) still selected.
R"=====(
function _tgArcShown(chat,day){const c=$('tgArcChat'),d=$('tgArcDay');
  return !!c&&c.value===chat&&(day===undefined||(!!d&&d.value===day));}
function tgArcRows(chat,day,from){
  fetch('/api/tg/archive?chat='+encodeURIComponent(chat)+'&day='+encodeURIComponent(day)+'&from='+from).then(jok).then(d=>{
    const box=$('tgArcRows');if(!box)return;cardBusyNote(box,false);if(!from)box.innerHTML='';
    (d.rows||[]).forEach(r=>{if(r.ev)return;   // a media status event rides its item
      const row=document.createElement('div');row.className='row tgArcRow';row.style.margin='8px 0';
      const t=document.createElement('span');t.className='hint';t.style.minWidth='150px';
      const when=r.date?new Date(r.date*1000).toLocaleTimeString([],{hour:'2-digit',minute:'2-digit'}):'';
      t.textContent=when+' '+(r.dir==='out'?'sent':'received')+(r.kind?' '+r.kind:'');   // textContent: untrusted
      row.appendChild(t);
      if(r.raw)row.appendChild(_tgArcLink('Open',chat,day,r.raw));
      if(r.file&&(r.st==='ok'||r.copy==='turn'))row.appendChild(_tgArcLink(_fviewable(r.file)==='img'?'View':'Save',chat,day,r.file));
      const state=_tgArcState(r);
      if(state){const s=document.createElement('span');s.className='hint tgArcState';s.textContent=state;row.appendChild(s);}
      box.appendChild(row);});
    if(!box.children.length)box.innerHTML='<p class=hint>Nothing archived that day.</p>';
    const more=$('tgArcMore');more.style.display=d.more?'inline-block':'none';
    more.onclick=()=>tgArcRows(chat,day,d.next);
  }).catch(e=>{if(!onCardBusy(e,'tgrows',()=>{if(_tgArcShown(chat,day))tgArcRows(chat,day,from);},'tgArcRows'))failToast(e);});}
function tgArcDays(chat){
  fetch('/api/tg/archive?chat='+encodeURIComponent(chat)+'&limit=200').then(jok).then(d=>{
    cardBusyNote('tgArcRows',false);
    const sel=$('tgArcDay'),days=d.days||[];
    sel.innerHTML=days.map(x=>'<option>'+connEsc(x)+'</option>').join('');
    if(days.length)tgArcRows(chat,days[0],0);else $('tgArcRows').innerHTML='';
  }).catch(e=>{if(!onCardBusy(e,'tgdays',()=>{if(_tgArcShown(chat))tgArcDays(chat);},'tgArcRows'))failToast(e);});}
function tgArcLoad(){
  fetch('/api/tg/archive').then(jok).then(d=>{
    cardBusyNote('tgArcStat',false);
    const chats=d.chats||[],sel=$('tgArcChat');
    $('tgArcStat').textContent=chats.length?'Every message and file the bot receives, by chat and day.'
      :'Nothing archived yet. Messages and files the bot receives are kept here when an SD card is in.';
    sel.innerHTML=chats.map(c=>'<option value="'+connEsc(c.chat)+'">'+connEsc(c.chat)+' ('+c.days+(c.days==1?' day':' days')+')</option>').join('');
    if(chats.length)tgArcDays(chats[0].chat);else{$('tgArcDay').innerHTML='';$('tgArcRows').innerHTML='';}
  }).catch(e=>{if(!onCardBusy(e,'tgarc',tgArcLoad,'tgArcStat'))$('tgArcStat').textContent='Couldn\'t load the archive. Trying again.';});}
function tgArcExport(){const chat=$('tgArcChat').value,day=$('tgArcDay').value;if(!chat||!day)return toast('Nothing archived yet');
  toast('Preparing the export');
  _tgArcSave('/api/tg/archive/zip?chat='+encodeURIComponent(chat)+'&day='+encodeURIComponent(day),chat+'-'+day+'.zip')
    .catch(failToast);}
(function(){const pane=$('pane-mem');if(!pane||HOSTED||$('tgArcGroup'))return;   // a hosted instance has no archive
  const g=document.createElement('details');g.className='setgroup';g.id='tgArcGroup';
  g.innerHTML='<summary>Telegram archive<span class=chev>&rsaquo;</span></summary><div class=setbody>'+
    '<p class=hint id=tgArcStat>Every message and file the bot receives, by chat and day.</p>'+
    '<div class=row><select id=tgArcChat aria-label="Chat"></select><select id=tgArcDay aria-label="Day"></select>'+
    '<button type=button id=tgArcExport>Export Day</button></div>'+
    '<div id=tgArcRows></div><div class=row><button type=button id=tgArcMore style="display:none">Show More</button></div>'+
    '<div id=tgArcView style="display:none;margin-top:8px"></div></div>';
  pane.appendChild(g);
  g.addEventListener('toggle',()=>{if(g.open)tgArcLoad();});
  $('tgArcChat').onchange=()=>tgArcDays($('tgArcChat').value);
  $('tgArcDay').onchange=()=>tgArcRows($('tgArcChat').value,$('tgArcDay').value,0);
  $('tgArcExport').onclick=tgArcExport;})();

function loadFiles(){
  const box=$('filesList'); if(!box)return;
  const proj=($('filesProj')&&$('filesProj').value.trim())||'';
  filesOffset=0;filesArc=null;filesUnread=false;
  const c={s:++filesSeq,rows:0,t:Date.now(),busy:0};
  _filesPage(box,proj,0,false,undefined,c).then(d=>{
    if(!d||c.s!==filesSeq)return;
    cardBusyNote(box,false);
    if($('filesStat'))$('filesStat').textContent=d.present
      ?((d.count||0)+' stored files · '+_fbytes(d.bytes)+' used'+(d.freeBytes!==undefined?(' · '+_fbytes(d.freeBytes)+' free'):''))
      :'No memory card is answering. If a card is in it, unplug the power and any battery for ten seconds, then plug it back in; if that doesn\'t help, take the card out and push it back in, or replace it. With no card, add one to store files.';
)====="
    // Real card size/free + the file quota with a caption (CUM-68, N5 payload).
R"=====(
    if($('filesQuota')){const c=d.card||{},q=d.quota||{},_mb=n=>n>=1024?((n/1024).toFixed(1)+' GB'):(Math.round(n)+' MB');
      const parts=[];
      if(c.sizeMB!==undefined)parts.push('Card: '+_mb(c.freeMB||0)+' free of '+_mb(c.sizeMB));
      if(q.limitMB)parts.push('file quota '+_mb(q.usedMB||0)+' of '+_mb(q.limitMB));
      $('filesQuota').textContent=d.present?parts.join(' · '):'';}
    const none=!box.querySelector('tbody tr');
    if(none&&!proj)box.innerHTML='<span class=hint>No files</span>';
    else if(none)box.innerHTML='<span class=hint>No files in '+_fesc(proj)+'</span>';
  }).catch(e=>{if(c.s===filesSeq&&!onCardBusy(e,'files',loadFiles,box))box.innerHTML='<span class=hint>Files unavailable</span>';});
}
)====="
// Lane FSCAP: the listing is paged server-side (the store has no entry cap), so the
// panel fetches one page at a time and offers "Show more" while the server's
// nextOffset < listCount (store rows only; archive rows never inflate them).
R"=====(
let filesOffset=0,filesListCount=0,filesStoreMore=false,filesArc=null,filesSeq=0,filesUnread=false;
function _fileRow(f){
)====="
  // "view" only for what the device is willing to render inline (the server
  // decides; this just avoids offering a link that would download anyway).
R"=====(
  const v=_fviewable(f.name);
  const view=v?('<a class=act href="#" data-vp="'+_fesc(f.project)+'" data-vn="'+_fesc(f.name)+'" data-vk="'+v+'">view</a> <span class=fsep>&middot;</span> '):'';
)====="
  // "get" is a header-only download (dlFile), never a token-bearing link.
R"=====(
  return '<tr><td class=fn>'+_fesc(f.project)+'/'+_fesc(f.name)+'</td><td>'+_fesc(f.kind||'')+
    '</td><td style="white-space:nowrap">'+_fbytes(f.bytes)+'</td><td class=end style="white-space:nowrap">'+view+
    '<a class=act href="#" data-dlp="'+_fesc(f.project)+'" data-dln="'+_fesc(f.name)+'">get</a> <span class=fsep>&middot;</span> <a class=act href="#" data-rmp="'+_fesc(f.project)+'" data-rmn="'+_fesc(f.name)+'">delete</a></td></tr>';
}
function _bindFileRows(box){
  box.querySelectorAll('a[data-vp]').forEach(a=>a.onclick=e=>{
    e.preventDefault(); _fpreview(a.dataset.vp,a.dataset.vn,a.dataset.vk);});
  box.querySelectorAll('a[data-dlp]').forEach(a=>a.onclick=e=>{e.preventDefault();
    dlFile(a.dataset.dlp,a.dataset.dln).catch(()=>toast('Couldn\'t download - try again'));});
  box.querySelectorAll('a[data-rmp]').forEach(a=>a.onclick=e=>{e.preventDefault();
    uiConfirm('Delete '+a.dataset.rmp+'/'+a.dataset.rmn+'?',{ok:'Delete',danger:true}).then(ok=>{ if(!ok)return;
    const fd=new FormData();fd.append('project',a.dataset.rmp);fd.append('name',a.dataset.rmn);
    fetch('/api/files/rm',{method:'POST',body:fd}).then(r=>r.ok?loadFiles():Promise.reject(r.status)).catch(()=>toast('Couldn\'t delete - try again'));});});
}
function _filesPage(box,proj,offset,append,arc,c){
  const q=(arc!==undefined?'?arc='+encodeURIComponent(arc):'?limit=1000&offset='+offset)+(proj?('&project='+encodeURIComponent(proj)):'');
  return fetch('/api/files/list'+q).then(jok).then(d=>{
    if(c.s!==filesSeq)return null;
    const all=d.files||[];
)====="
    // The archive's read-only rows come on the first store page and on ?arc= pages
    // (one bounded page each, lane E2-Z78): a later store page never repeats them.
R"=====(
    const files=(append&&arc===undefined)?all.filter(f=>!f.readOnly):all;
    let tb=box.querySelector('tbody');
    if(!append||!tb) box.innerHTML='<table class=stk><tbody>'+files.map(_fileRow).join('')+'</tbody></table>';
    else files.forEach(f=>tb.insertAdjacentHTML('beforeend',_fileRow(f)));
    _bindFileRows(box);
)====="
    // The server pages on STORE rows only: nextOffset/more/listCount come from
    // the store page, never inflated by the archive rows (review fix). The
    // archive's own page says done, more (its cursor), busy or error.
R"=====(
    if(arc===undefined){
      filesOffset=(d.nextOffset!==undefined)?d.nextOffset:offset+(d.shown||0);
      filesListCount=(d.listCount!==undefined)?d.listCount:(d.count||0);
      filesStoreMore=d.more!==undefined?d.more:(filesOffset<filesListCount);
    }
    if(arc!==undefined||!offset)filesArc=d.archive||null;
    const a=filesArc||{};
    filesUnread=filesUnread||!!a.unread;
    c.rows+=files.length;
)====="
    // Ruling 171: a stale listing touches nothing (filesSeq); the page follows the cursor to
    // 50 rows for at most 5 s after the first ask, and asks a busy archive again 0.5 s later,
    // at most three times in a row; a failed hop keeps the rows and offers the same cursor.
R"=====(
    const t=Date.now()-c.t<5000,busy=a.state==='busy'&&c.busy<3&&t,fol=a.state==='more'&&c.rows<50&&t;
    if(busy||fol){c.busy=busy?c.busy+1:0;
      return new Promise(r=>setTimeout(r,busy?500:0)).then(()=>_filesHop(box,proj,c,a.cursor||'')).then(()=>d);}
    _filesMore(box,proj,c);
    return d;
  });
}
function _filesHop(box,proj,c,cur){
  if(c.s!==filesSeq)return Promise.resolve();
  return _filesPage(box,proj,0,true,cur,c).catch(e=>{if(c.s!==filesSeq)return;
    filesArc={state:e===CARD_BUSY?(_busyCard?'busy':'dbusy'):'retry',cursor:cur};_filesMore(box,proj,c);});
}
function _filesMore(box,proj,c){
  const tb=box.querySelector('tbody'),o=$('filesMoreRow'),a=filesArc||{},st=a.state;
  if(o)o.remove();
  const txt=filesStoreMore?'Show more ('+filesOffset+' of '+filesListCount+' shown)':st==='more'?'Show more':st==='busy'?'The card was busy. Show more'
    :st==='dbusy'?'The device was busy. Show more':st==='error'?'Some files could not be read, so this list is not complete. Try again':st==='retry'?'The list stopped here. Try again':'',
    note=filesUnread&&st!=='error'?'Some files could not be read, so this list is not complete. ':'';
  if(!tb||!(txt||note))return;
  tb.insertAdjacentHTML('beforeend','<tr id=filesMoreRow><td colspan=4>'+note+(txt?'<a href="#" id=filesMore>'+txt+'</a>':'')+'</td></tr>');
  if(txt)$('filesMore').onclick=e=>{e.preventDefault();$('filesMoreRow').remove();
    const n={s:c.s,rows:0,t:Date.now(),busy:0};
    (filesStoreMore?_filesPage(box,proj,filesOffset,true,undefined,n):_filesHop(box,proj,n,a.cursor||''))
      .catch(()=>{if(n.s!==filesSeq)return;toast('Couldn\'t list more - try again');_filesMore(box,proj,n);});};
}
$('filesRefresh')&&($('filesRefresh').onclick=loadFiles);
$('filesProj')&&$('filesProj').addEventListener('keydown',e=>{if(e.key==='Enter')loadFiles();});
)====="
// Delete a whole project/folder - the project named in the filter box.
R"=====(
$('filesRmProj')&&($('filesRmProj').onclick=()=>{
  const p=($('filesProj').value||'').trim();
  if(!p){toast('Type a project name in the filter first');return;}
  uiConfirm('Delete the entire "'+p+'" folder and all its files? This cannot be undone.',{ok:'Delete Folder',danger:true}).then(ok=>{ if(!ok)return;
  const fd=new FormData();fd.append('project',p);fd.append('confirm','DELETE');
  fetch('/api/files/rmproject',{method:'POST',body:fd}).then(r=>r.ok?r.json():Promise.reject(r.status))
    .then(o=>{toast('Deleted '+((o&&o.removed)||0)+' files');loadFiles();})
    .catch(s=>toast(s===404?'No such folder':'Couldn\'t delete - try again'));});});
)====="
// Upload one file with a real progress bar. Over the cloud tunnel the API streams the
// body to the device in chunks and reports the DEVICE-acked offset, so the bar reflects
// bytes actually saved, not bytes optimistically pushed. XHR upload events drive the bar
// on the local network (and until the first server ack); over the tunnel a poll of the
// server-acked offset takes over. An .mp3 is routed to the music store so it plays.
// onPct(0..100) is called as it climbs. Resolves to the parsed JSON (or {}), rejects with
// the HTTP status (or 0 on a network error). Reused by the chat drag-and-drop (CUM-57).
// The answer names the file as it was stored: Files takes any name and keeps it in a valid form
// (nimbus/orch/chat_attach.h, lane E2-IN1). `asFile`: an .mp3 goes to Files too (the chat's files go with a message).
// _safeFileName: the name Files takes, for the names this page makes itself.
R"=====(
function _safeFileName(name,max){
  const m=String(name||'file').match(/^(.*?)(\.[A-Za-z0-9]{1,8})?$/), clean=s=>s.replace(/[^\x21-\x7e]+/g,'-').replace(/[\/\\?%*:|"<>]+/g,'-').replace(/^[-.]+|-+$/g,'');
  const ext=m[2]||''; return (clean(m[1])||'file').slice(0,(max||48)-ext.length).replace(/-+$/,'')+ext;
}
)====="
// A photo on its way to one turn: its own unique name, so two "image.jpg" never overwrite,
// under the prefix the server removes once the turn has the bytes.
R"=====(
function _chatPhotoFile(f){
  const tag=Date.now().toString(36).slice(-6)+Math.random().toString(36).slice(2,6);
  return new File([f],_safeFileName('att-'+tag+'-'+f.name),{type:f.type});
}
)====="
// Any other file whose name the server would take for one of those, once it has made the name valid (path_rules.h: a
// letter loses its accent, what a name cannot hold becomes "-"), goes up under another name.
R"=====(
function _chatOtherFile(f){return /^[aà-å]tt([-\/\\:*?"<>|×÷]|[^!-~À-ÿ])/.test(f.name)?new File([f],'file-'+f.name,{type:f.type}):f;}
)====="
// A 503: the device is asked again three times. A hosted Nimbus takes no file while it answers, which can be long: the
// page asks its state (_until) and sends the file once more when no answer is running, for two minutes in all; LATE then.
R"=====(
function uploadFile(file,proj,onPct,asFile,onWait){
  let left=3,end=0;
  const go=()=>_upOnce(file,proj,onPct,asFile).catch(s=>{
    if(s!==503||(HOSTED?end&&Date.now()>end:!left--))throw s;
    if(onWait)onWait();
    if(!HOSTED)return new Promise(res=>setTimeout(res,uploadFile.ms)).then(go);
    end=end||Date.now()+uploadFile.wait;
    return _until(d=>d.turnInFlight===false,end-Date.now(),uploadFile.ask).then(go);});
  return go();
}
uploadFile.ask=3000;uploadFile.wait=120000;
function _upOnce(file, proj, onPct, asFile){
)====="
  // The page is served under "/d/<id>/" over the tunnel and "/" on the local network;
  // XHR is not wrapped by the fetch base-rewriter, so prefix the app base by hand.
R"=====(
  const base=location.pathname.replace(/\/[^/]*$/,'');
  const isMp3=!asFile&&/\.mp3$/i.test(file.name);uploadFile.why='';
  const uploadId='u'+Date.now().toString(36)+Math.random().toString(36).slice(2,8);
  const url=(isMp3
    ? base+'/api/music/upload?name='+encodeURIComponent(file.name)
    : base+'/api/files/upload?project='+encodeURIComponent(proj)+'&name='+encodeURIComponent(file.name))
    +'&__uploadId='+uploadId;
  return new Promise((resolve,reject)=>{
    const x=new XMLHttpRequest();
    x.open('POST',url);
    try{x.setRequestHeader('X-Nimbus-Token',nimbusTok());}catch(e){_quiet(e);}
    x.upload.onprogress=e=>{if(onPct&&e.lengthComputable)onPct(Math.round(e.loaded/e.total*100));};
)====="
    // Over the tunnel, poll the server-acked offset for honest progress. Harmless on the
    // local network (no such route there -> the poll just stops). fetch() adds the base +
    // token; the session cookie authorizes it. An answer that comes after the end of the
    // upload (poll is null then) says nothing any more.
R"=====(
    let poll=null;
    if(base){poll=setInterval(()=>{fetch('/__upload_status?u='+uploadId).then(r=>r.ok?r.json():null)
      .then(p=>{if(poll&&p&&p.known&&p.total>0&&onPct)onPct(Math.min(100,Math.round(p.acked/p.total*100)));}).catch(()=>{});},400);}
    const done=()=>{if(poll){clearInterval(poll);poll=null;}if(window._readsStale)window._readsStale();};
    x.onload=()=>{done();if(x.status>=200&&x.status<300){try{resolve(JSON.parse(x.responseText||'{}'));}catch(e){_quiet(e);resolve({});}}
      else{uploadFile.ms=Math.min(Math.max(+x.getResponseHeader('Retry-After')||2,1),30)*1000;
        try{uploadFile.why=_why(JSON.parse(x.responseText||'{}'));}catch(e){_quiet(e);uploadFile.why='';} reject(x.status);}};
    x.onerror=x.onabort=()=>{done();reject(0);};
    const fd=new FormData();fd.append('file',file,file.name);
    x.send(fd);
  });
}
)====="
// Why an upload was refused, in the device's own words.
R"=====(
function _upWait(f){return HOSTED?'The assistant is still answering. '+f.name+' goes up when it is done.':'The device is busy. '+f.name+' is sent again in a moment.';}
function _upLate(word,f){return 'The assistant is still answering. '+word+' '+f.name+' again when it is done.';}
function _upWhy(head){return head+': '+uploadFile.why.replace(/[.\s]*$/,'')+'.';}
$('upBtn')&&($('upBtn').onclick=()=>{
  const inp=$('upFile'),f=inp&&inp.files[0];
  if(!f){fbState('upMsg','error','Choose a file first, then Upload.');return;}
  const proj=($('upProj').value.trim())||'uploads';
  run({status:'upMsg',btn:$('upBtn'),pending:'Uploading '+f.name+'…',
    work:()=>uploadFile(f,proj,pct=>fbState('upMsg','pending','Uploading '+f.name+'… '+pct+'%',pct),false,()=>fbState('upMsg','pending',_upWait(f))),
    ok:o=>{inp.value='';loadFiles();return 'Uploaded '+f.name+(o&&o.name&&o.name!==f.name?' as '+o.name:'')+'.';},
    error:s=>s===LATE?_upLate('Upload',f):uploadFile.why?_upWhy('Couldn\'t upload '+f.name)
      :'Upload failed'+(s?(' ('+s+')'):'')+' - check the file and try again.'});
});
)====="
// ---- Skills (lane I): list, edit, staged revisions and the approve switch ----
R"=====(
function loadSkills(){
  const box=$('skList'); if(!box)return Promise.resolve();_skAt=Date.now();
  return fetch('/api/skills/list').then(jok).then(d=>{
    cardBusyNote(box,false);
    $('skStat').textContent=(d.sd?'SD ready - your skills load into new sessions automatically':'No memory card is answering, so only the built-in skills are available.')
      +(d.auto?' - the assistant may approve its own skill changes':'');
    _waiting('sk',false);const auto=$('skAuto'); if(auto)auto.checked=!!d.auto;
    const sk=SKALL=d.skills||[];if(_skWant)skDrop(true);
    if(!sk.length){box.innerHTML='<span class=hint>No skills yet</span>';return sk;}
)====="
    // Join only the metadata a skill actually carries, so a skill with no title/
    // origin never renders a lone separator with nothing around it (CUM-214).
R"=====(
    box.innerHTML=sk.map(s=>{
      const meta=[];
      if(s.title)meta.push(_fesc(s.title));
      if(s.version)meta.push('v'+_fesc(s.version));
      const org=s.origin||s.source; if(org)meta.push(_fesc(org));
      if(s.rev)meta.push('rev '+_fesc(String(s.rev)));
      if(s.pending)meta.push('<b style="color:#e0a349">waiting for your approval</b>');
      if(s.pendingEdit)meta.push('<b style="color:#e0a349">an edit waits for your approval</b>');
      if(typeof s.rides==='boolean')meta.push((s.rides?'rides every message':'listed, read when needed')+' ('+_fesc(String(s.bytes||0))+' B)');
      return '<a class="act skid" href="#" data-skid="'+_fesc(s.id)+'" style="margin-right:10px">'+_fesc(s.id)+'</a>'
        +(s.desc?'<span class=hint style="display:block;margin:0 0 2px">'+_fesc(s.desc)+'</span>':'')
        +(meta.length?('<span class=hint>'+meta.join(' · ')+'</span>'):'')
        +(s.pending?' <span class=acts><a class=act href="#" data-skapprove="'+_fesc(s.id)+'">Approve</a>'
                   +' <a class=act href="#" data-skdeny="'+_fesc(s.id)+'">Decline</a></span>':'')
        +(s.pendingEdit?' <span class=acts><a class=act href="#" data-skapprove="'+_fesc(s.id)+'">Approve edit</a>'
                      +' <a class=act href="#" data-skdiscard="'+_fesc(s.id)+'">Discard edit</a></span>':'')+'<br>';
    }).join('');
    box.querySelectorAll('a[data-skid]').forEach(a=>a.onclick=e=>{e.preventDefault();_skOpen(a.dataset.skid);$('skId').scrollIntoView({block:'start'});});
    const skOp=(sel,url,ok)=>box.querySelectorAll(sel).forEach(a=>a.onclick=e=>{e.preventDefault();
      const fd=new FormData();fd.append('id',a.dataset.skid||a.dataset.skapprove||a.dataset.skdeny||a.dataset.skdiscard);
      fetch(url,{method:'POST',body:fd}).then(jok)
        .then(()=>{toast(ok);loadSkills();}).catch(()=>toast('Couldn\'t update the skill. Try again. (ref N07)'));});
    skOp('a[data-skapprove]','/api/skills/approve','Skill approved');
    skOp('a[data-skdeny]','/api/skills/deny','Skill denied');
    skOp('a[data-skdiscard]','/api/skills/discard','Edit discarded');return sk;
  }).catch(e=>{if(!onCardBusy(e,'skills',loadSkills,box))box.innerHTML='<span class=hint>Couldn\'t load skills. Trying again.</span>';});
}
)====="
// The D-4 switch: "the assistant may approve its own skill changes".
R"=====(
$('skAuto')&&($('skAuto').onchange=()=>{
  const fd=new FormData();fd.append('on',$('skAuto').checked?'on':'off');
  fetch('/api/skills/auto',{method:'POST',body:fd}).then(jok)
    .then(()=>toast($('skAuto').checked?'The assistant may approve its own changes':'Changes wait for your approval again'))
    .catch(()=>{$('skAuto').checked=!$('skAuto').checked;toast('Couldn\'t save that setting. Try again. (ref N01)');});
});
var _skLoaded='',_skBase='',_skSeq=0,_skAt=0,_skAgreed='',_skBusy='',_skFresh='';
const _skId=/^[A-Za-z0-9_-]{1,23}$/,_skSay=t=>{$('skMsg').textContent=t;},_skNone='Open a skill or create a new one first.',
  _skFail=id=>_skSay('Could not load "'+id+'" - try again.'),_skLose=t=>uiConfirm(t+' Your unsaved changes to "'+(_skLoaded||'the editor')+'" are lost.',{ok:'Discard Changes',danger:true});
function _skTo(){$('skTo').textContent=_skLoaded?'Editing: '+_skLoaded:'';}
function _skClr(){++_skSeq;cardBusyNote('skMsg',false);_skLoaded=_skBase=_skFresh=$('skMd').value=$('skNext').value=$('skId').value='';_skTo();}
)====="
// The editor has one target: the opened skill (review of fc4bb0bdd: the field did three
// jobs). The field only finds and opens; Save and Delete act on _skLoaded alone. A load
// that fails changes nothing (the field goes back to the opened id); "No skill named" is
// said only when the device's list lacks the id, and offers New. A busy retry never opens
// a dialog: it runs only while none is open and the editor still holds the text the
// person agreed to leave.
R"=====(
function loadSkillMd(id,quiet){const q=++_skSeq;
  fetch('/api/skills/get?id='+encodeURIComponent(id)).then(jok).then(d=>{if(q!==_skSeq)return;
    cardBusyNote('skMsg',false);
    if($('skMd').value!==_skAgreed){$('skId').value=_skLoaded;return _skSay('Did not open "'+id+'": the editor changed while it loaded.');}
    _skLoaded=$('skId').value=id;_skBase=$('skMd').value=d.md||'';_skFresh='';_skTo();
    $('skNext').value=d.next_md||'';
    $('skNextWrap').style.display=d.next_md?'block':'none';
    _skSay(d.source==='builtin'?'Built-in skill (read-only) - Save stores an editable copy under the same id':'Loaded from the device');
  }).catch(e=>{if(q!==_skSeq)return;
    if(onCardBusy(e,'skmd',()=>{if(q===_skSeq)_mSettle?_skFail(id):loadSkillMd(id,1);},'skMsg')){_skSay('');return;}
    $('skId').value=_skLoaded;
    if(e!==404||SKALL.some(s=>s.id===id))return _skFail(id);
    _skSay('No skill named "'+id+'".');
    if(!quiet)uiConfirm('No skill named "'+id+'". Make a new one?',{ok:'New Skill'}).then(ok=>{if(ok)skNew(id);});});
}
)====="
// Opening another skill (a list option, a card, Enter, Load, an id link) while the
// editor holds text changed since it was loaded or saved asks first (review of f0d78cabb).
R"=====(
function _skOpen(id){if(!id){toast('Enter a skill id first');return;}
  const go=()=>{_skAgreed=$('skMd').value;skDrop(false);loadSkillMd(id);};
  if($('skMd').value===_skBase)return go();
  _skLose('Open "'+id+'"?').then(ok=>{if(ok)go();});}
$('skLoad')&&($('skLoad').onclick=()=>_skOpen($('skId').value.trim()));
)====="
// New is the only way to a new target: the page's dialog asks for the id (the device's
// rule) and whether to start from the template or from the editor's text (a copy).
R"=====(
function skNew(pre){_openModal({kind:'prompt',title:'New skill',body:'Letters, digits, - and _, up to 23 characters.',value:pre||'',
    ok:'Start Empty',alt:'Start From Editor',valid:_skId}).then(v=>{if(v==null)return;
  const copy=typeof v==='object',id=(copy?v.alt:v).trim(),h=SKALL.find(s=>s.id.toLowerCase()===id.toLowerCase()),s0=_skSeq,t0=$('skMd').value;
  _skSay('Checking "'+id+'"...');
  fetch('/api/skills/get?id='+encodeURIComponent(id)).then(r=>r.ok?r.json():r.status!==404?Promise.reject():!h?0:h.id!==id?(loadSkills(),{c:1}):loadSkills().then(l=>l&&!l.some(s=>s.id.toLowerCase()===id.toLowerCase())?0:Promise.reject())).then(d=>{
    if(s0!==_skSeq||t0!==$('skMd').value)return _skSay('Did not start "'+id+'": the editor changed while checking.');
    const at=h?h.id:d&&d.id||id;
    if(d&&d.c)return _skSay('"'+at+'" exists with the same name in another case.');
    if(d)return _skSay(''),uiConfirm('"'+at+'" already exists. Open it?',{ok:'Open'}).then(ok=>{if(ok)_skOpen(at);});
    const go=()=>{++_skSeq;cardBusyNote('skMsg',false);_skLoaded=_skFresh=$('skId').value=id;_skBase='';if(!copy)$('skMd').value=$('skMd').placeholder;
      $('skNext').value='';$('skNextWrap').style.display='none';_skTo();_skSay('New skill - Save creates it.');};
    if(copy||$('skMd').value===_skBase)return go();
    _skLose('Start "'+id+'" empty?').then(ok=>ok?go():_skSay(''));},()=>_skSay('Could not check "'+id+'" - try again.'));});}
$('skNew')&&($('skNew').onclick=()=>skNew($('skId').value.trim()));
)====="
// The Skill field is a search (owner, 15 Dec 2026): pressing into it drops down
// the skills, typing filters them (id, title, desc), a click or arrows and Enter open
// one as Load does. Every text goes in by textContent: a model or a person wrote it.
R"=====(
var SKALL=[],_skAct=-1,_skWant;
function _tx(t,c,x){const e=document.createElement(t);if(c)e.className=c;e.textContent=x;return e;}
function skDrop(open){_skWant=open;const dd=$('skDrop'),inp=$('skId'),q=inp.value.trim().toLowerCase(),
  m=open?SKALL.filter(s=>[s.id,s.title,s.desc].some(x=>String(x||'').toLowerCase().includes(q))):[];
  dd.textContent='';_skAct=-1;inp.removeAttribute('aria-activedescendant');
  m.forEach((s,i)=>{const o=_tx('div','',''),t=s.desc||s.title;o.id='skOpt'+i;o.setAttribute('role','option');
    o.dataset.skid=s.id;o.append(_tx('div','',s.id));if(t)o.append(_tx('div','hint',t));o.onclick=()=>skPick(s.id);dd.append(o);});
  dd.hidden=!m.length;inp.setAttribute('aria-expanded',!!m.length);
)====="
  // A list running under the window's bottom edge (or the phone's tab bar) scrolls up
  // into view, never past the field itself.
R"=====(
  const over=m.length&&dd.getBoundingClientRect().bottom-innerHeight+90;
  if(over>0)scrollBy(0,Math.min(over,inp.getBoundingClientRect().top-8));}
function skPick(id){skDrop(false);_skOpen(id);}
)====="
// The field keeps focus while the list is pressed; arrows move, Enter opens the
// highlighted option (the first when none is), or does what Load does when nothing
// matches; Escape closes. Focus re-reads the list when it is over 5 s old; what comes in shows only in a list that is wanted.
R"=====(
if($('skDrop')){const inp=$('skId'),dd=$('skDrop');
  inp.onfocus=inp.onclick=()=>{if(Date.now()-_skAt>5000)loadSkills();if(dd.hidden)skDrop(true);};
  inp.oninput=()=>skDrop(true);inp.onblur=()=>skDrop(false);dd.onmousedown=e=>e.preventDefault();
  inp.onkeydown=e=>{const k=e.key,os=dd.children,n=os.length,d=k==='ArrowDown'?1:k==='ArrowUp'?-1:0;
    if(d){e.preventDefault();if(dd.hidden)skDrop(true);if(!n)return;if(os[_skAct])os[_skAct].removeAttribute('aria-selected');
      _skAct=_skAct<0?(d>0?0:n-1):(_skAct+d+n)%n;const o=os[_skAct];o.setAttribute('aria-selected',true);
      inp.setAttribute('aria-activedescendant',o.id);o.scrollIntoView({block:'nearest'});}
    else if(k==='Escape'&&!dd.hidden){e.preventDefault();e.stopPropagation();skDrop(false);}
    else if(k==='Enter'){e.preventDefault();if(!dd.hidden)skPick((os[_skAct]||os[0]).dataset.skid);else{skDrop(true);if(dd.hidden)_skOpen(inp.value.trim());}}};}
)====="
// Save and Delete act on the opened skill and nothing else, and drop a load still in
// flight (Delete once its confirm is answered, after checking the target is still the one
// it named); a second Save while one is in flight says so, and a save with no answer is cut
// off at 25 s. Delete on a new skill never saved (_skFresh: New made it and no save of it
// succeeded or went unanswered) discards it here, with no write.
R"=====(
function _skAns(r){busyGuard(r);return r.json().then(j=>{if(!r.ok)throw (j.message||j.error||r.status);return j;});}
function _skWhy(e){return e===CARD_BUSY?saveFailText(e):typeof e=='object'?'no answer. Check the connection, then try again.':e;}
$('skSave')&&($('skSave').onclick=()=>{if(!_skLoaded)return _skSay(_skNone);if(_skBusy)return _skSay('Still '+_skBusy+'.');
  const id=_skLoaded,md=$('skMd').value,c=new AbortController(),fd=new FormData();fd.append('id',id);fd.append('md',md);_skBusy='saving "'+id+'"';++_skSeq;
  cardBusyNote('skMsg',false);setTimeout(()=>c.abort(),25000);
  fetch('/api/skills/save',{method:'POST',body:fd,signal:c.signal})
    .then(_skAns)
    .then(j=>{if(id===_skLoaded&&$('skMd').value===md)_skBase=md;if(_skFresh===id)_skFresh='';
      _skSay('Saved "'+id+'"'+(j.rev?(' (revision '+j.rev+')'):'')+(j.warnings&&j.warnings.length?(' - '+j.warnings.join('; ')):''));loadSkills();})
    .catch(e=>{if(typeof e=='object'){if(_skFresh===id)_skFresh='';loadSkills();}
      _skSay(c.signal.aborted?'No answer in time. Your text is still here: press Save again.':'Failed to save "'+id+'": '+_skWhy(e));}).finally(()=>{_skBusy='';});
});
$('skDel')&&($('skDel').onclick=()=>{const id=_skLoaded;if(!id)return _skSay(_skNone);if(_skBusy)return _skSay('Still '+_skBusy+'.');
  if(_skFresh===id&&!SKALL.some(s=>s.id===id))return uiConfirm('Discard the new skill "'+id+'"? Nothing is stored yet.',{ok:'Discard',danger:true}).then(ok=>{if(ok&&id===_skLoaded){_skClr();_skSay('');}});
  uiConfirm('Delete the skill "'+id+'"?',{ok:'Delete Skill',danger:true}).then(ok=>{ if(!ok)return;
  if(id!==_skLoaded)return _skSay('Not deleted: the editor now shows "'+_skLoaded+'".');
  ++_skSeq;cardBusyNote('skMsg',false);const t=$('skMd').value,c=new AbortController(),fd=new FormData();fd.append('id',id);
  _skBusy='deleting "'+id+'"';setTimeout(()=>c.abort(),25000);
  fetch('/api/skills/delete',{method:'POST',body:fd,signal:c.signal})
    .then(_skAns)
    .then(()=>{loadSkills();if(id!==_skLoaded)return _skSay('Deleted "'+id+'"');if($('skMd').value===t)return _skClr(),_skSay('Deleted "'+id+'"');
      _skBase='';_skFresh=id;_skSay('Deleted "'+id+'". Your text is still here: Save stores it again.');})
    .catch(e=>{_skSay(c.signal.aborted?'No answer in time. The list shows what is stored.':'Failed: '+_skWhy(e));
      loadSkills().then(l=>{if(l&&id===_skLoaded&&!l.some(s=>s.id===id))_skFresh=id;});}).finally(()=>{_skBusy='';});});
});
const GRPLBL={registry:'Available now',device:'Device actions',
  skill:'Knowledge',connector:'Connected apps'};
function loadTools(){
  fetch('/api/tools').then(cardJson).then(d=>{
    cardBusyNote('toollist',false);
    $('toolstat').textContent=(d.count||0)+' tools';
    const host=$('toollist'); host.innerHTML='';
    const byG={}; (d.tools||[]).forEach(t=>{(byG[t.group||'registry']=byG[t.group||'registry']||[]).push(t);});
    const AVL={'orchestrator-direct':['Orchestrator',''],'subsessions-only':['Sub-agents','ext'],'unavailable':['Unavailable','un']};
    const mkRow=t=>{
      const row=document.createElement('div'); row.className='row'; row.style.alignItems='flex-start';
      const tag=t.tag?('<span class="badge ext" style="margin-left:6px">'+t.tag+'</span>'):'';
      const loop=t.rides_loop?'<span class=badge style="margin-left:6px">loop</span>':'';
      const a=AVL[t.availability];
      const av=a?('<span class="badge '+a[1]+'" style="margin-left:6px">'+a[0]+'</span>'):'';
      row.innerHTML='<code class=tname>'+
        (t.name||'').replace(/</g,'&lt;')+'</code><span class="hint fill">'+
        (t.description||'').replace(/</g,'&lt;')+av+loop+tag+'</span>';
      return row;};
    ['registry','device','connector'].forEach(g=>{   // skills get their OWN panel below
      if(!byG[g])return;
      const h=document.createElement('h2');h.style.cssText='font-size:13px;margin:12px 0 4px';
      h.textContent=GRPLBL[g]||g;host.appendChild(h);
      byG[g].forEach(t=>host.appendChild(mkRow(t)));
    });
)====="
    // Skills panel (owner R7: #skillspanel was dead - skills hid inside the flat
    // tool list). Card per capsule; the model reads them via skill.get.
R"=====(
    const sp=$('skillspanel');
    if(sp){sp.innerHTML='';
      if(byG.skill&&byG.skill.length){
        const h=document.createElement('h2');h.style.cssText='font-size:13px;margin:12px 0 8px';
        h.textContent='Skills (knowledge the assistant can read)';sp.appendChild(h);
        const wrap=document.createElement('div');wrap.style.cssText='display:flex;flex-wrap:wrap;gap:8px';
        byG.skill.forEach(t=>{const id=(t.name||'').replace(/^skill:/,''),c=_tx('button','skcard','');
          c.type='button';c.append(_tx('div','',id),_tx('div','hint',t.description||''));
)====="
          // A card opens its skill in the editor, which sits far above the panel.
R"=====(
          c.onclick=()=>{_skOpen(id);$('skId').scrollIntoView({block:'start'});};
          wrap.append(c);});
        sp.appendChild(wrap);
      } else sp.innerHTML='<p class=hint>No skills installed</p>';
    }
    if(!(d.tools||[]).length) host.innerHTML='<p class=hint>No tools registered</p>';
  }).catch(e=>{if(onCardBusy(e,'tools',loadTools,'toollist'))return;$('toolstat').textContent='Unavailable';});
}

)====="
// --- Audio diagnostics (Device tab): mic VU meter + speaker beep + acoustic loopback.
// All POST so the auth token rides automatically. The meter polls a short mic capture;
// beep/loopback are one-shot. Every call is device-actuating, so a 401 just prompts auth.
R"=====(
(function(){
  let micTimer=null; const bar=$('vubar'), msg=$('audiomsg');
  const poll=()=>fetch('/api/audio/mic',{method:'POST'}).then(jok).then(d=>{
    if(!d.ok){bar.style.width='0';msg.textContent='No signal from the microphone.';console.log('mic: no data - check I2S wiring (BCLK 15 / WS 18 / SD 16)');return;}
    bar.style.width=Math.min(100,Math.round(d.rms/40))+'%';      // ~same scale as the on-ring VU
    msg.textContent='Mic level: rms '+d.rms+' · peak '+d.peak;
)====="
// stop the runaway poll and say so, rather than metering in silence
R"=====(
  }).catch(e=>{
    if(micTimer){clearInterval(micTimer);micTimer=null;$('micBtn').textContent='Mic Meter';}
    bar.style.width='0';msg.textContent=saveFailText(e,'The mic meter stopped: couldn\'t reach the device. Try again.');});
  $('micBtn').onclick=()=>{
    if(micTimer){clearInterval(micTimer);micTimer=null;$('micBtn').textContent='Mic Meter';bar.style.width='0';msg.textContent='Idle.';return;}
    $('micBtn').textContent='Stop Mic Meter';micTimer=setInterval(poll,250);poll();
  };
  $('beepBtn').onclick=()=>{msg.textContent='Playing a tone…';
    fetch('/api/audio/beep',{method:'POST'}).then(jok).then(d=>msg.textContent=d.ok?'✓ Tone played':'✗ No tone - check the speaker.').catch(e=>msg.textContent=saveFailText(e,'Speaker test failed - try again.'));};
  $('lbBtn').onclick=()=>{msg.textContent='Playing a tone and listening…';
    fetch('/api/audio/loopback',{method:'POST'}).then(jok).then(d=>{
      msg.textContent=(d.tonePresent?'✓ Tone heard':'✗ Tone not heard')+
        ' - toneMag='+d.toneMag+' ctrl='+d.ctrlMag+' rms='+d.rms+' peak='+d.peak+
        (d.tonePresent?'':' (the microphone works; check the speaker)');
    }).catch(e=>msg.textContent=saveFailText(e,'Loopback test failed - try again.'));};
})();
)====="
// ---- Telegram access (P8): chips + first-message approval + public mode ----
R"=====(
function tgPost(u,b,okMsg){return fetch(u,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
  body:new URLSearchParams(b).toString()}).then(jok).then(()=>{if(okMsg)toast(okMsg);loadTelegram();return true;}).catch(e=>{failToast(e);loadTelegram();return false;});}
)====="
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-SML2 H: the device's own sentence (who the owner is now, what is left to do) stays long enough to be read, and
// the roles are read again with the list.
R"=====(
function tgNote(j,okMsg){const n=j&&j.note;if(n||okMsg)toast(n||okMsg,n?9000:0);}
tgPost=(u,b,okMsg)=>fetch(u,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
  body:new URLSearchParams(b).toString()}).then(jok).then(j=>{tgNote(j,okMsg);return true;}).catch(e=>{failToast(e);return false;})
  .then(ok=>loadTenants().then(loadTelegram).then(()=>ok));
)====="
// The owner's chat is no admin (an older device after a move to a new account, or set so by hand): said on Home, with every
// person who can be the owner to choose from. Never repaired unasked. Built again only when something changed, so a
// focused button keeps its focus over the 7 s poll.
R"=====(
function _ownerBanner(d){
  let b=$('tgOwnerFix');
  const fix=d.ownerFix||'',now=d.ownerNow||'',nm=id=>TGNAMES[id]||id;
  const ids=[fix].concat((d.allow||[]).map(a=>a.id).filter(id=>id!==fix&&id[0]!=='-'&&tenantRoles[id]==='admin'));
  const key=fix&&JSON.stringify([ids,ids.map(nm),now]);
  if(b&&b.dataset.k===key)return;
  if(b)b.remove();
  const tiles=$('devtiles');
  if(!fix||!tiles||!tiles.parentNode)return;
  b=document.createElement('div');b.id='tgOwnerFix';b.className='warnbox';b.setAttribute('role','status');b.style.margin='8px 0';b.dataset.k=key;
  b.textContent=!now?'Telegram: no chat gets the messages for the owner. Choose the owner:':
    now!==fix?'Telegram: messages for the owner go to '+nm(now)+', who is not an admin. Choose the owner:':
    "Telegram: the owner's chat, "+nm(fix)+", is not an admin, so the device refuses its requests to change settings. Choose the owner:";
  ids.forEach(id=>{const o=document.createElement('button');o.type='button';o.textContent='Make '+nm(id)+' the Owner';
    o.style.cssText='display:block;margin-top:8px';o.onclick=()=>tgPost('/api/telegram/role',{id:id,owner:1},'Owner set');b.appendChild(o);});
  tiles.parentNode.insertBefore(b,tiles);}
)====="
#endif
// v3.7.0 people: role + limits per chat, fetched alongside the allowlist.
// These three were REFERENCED by the panel below and never defined - the
// ReferenceError threw inside the forEach, rejected the enclosing promise, and
// the whole Telegram panel rendered "Telegram unavailable". Caught by review,
// not by the API tests, which never opened the page.
R"=====(
let tenantRoles={},tenantQuota={};
function loadTenants(){
  if(!canPoll())return Promise.resolve();
  return fetch('/api/tenant').then(jok).then(d=>{
    tenantRoles={};tenantQuota={};
    (d.tenants||[]).forEach(t=>{
      tenantRoles[t.id]=t.role;
      tenantQuota[t.id]={vectors:t.vectors,bytes:t.bytes,ttl:t.ttl,pins:t.pins};
    });
)====="
// roles are decoration here; the panel still renders without them
R"=====(
  }).catch(()=>{});
}

function loadTelegram(){
  if(!canPoll())return;
  if(!$('tgChips'))return;
)====="
  // Token-gated GET (previews are owner-only) - attach the token explicitly since
  // the global fetch wrapper only adds it to mutating requests.
R"=====(
  const g=_wg;fetch('/api/telegram').then(jok).then(d=>{if(!_fresh(g))return;
    _waiting('tg',false);_put($('tgPublic'),d.public);
)====="
    // pending approvals (highlighted)
R"=====(
    const pb=$('tgPending'),al=d.allow||[];pb.innerHTML='';window._tgWaits=(d.pending||[]).length;
    (d.pending||[]).forEach(p=>{
      const row=document.createElement('div');row.className='sec';row.style.cssText='border-color:#e0b870;padding:8px;margin:6px 0';
      row.innerHTML='<b>'+_sEsc(p.name||'?')+'</b> <span class=hint>('+_sEsc(String(p.chatId==null?'':p.chatId))+')</span> wants access<br>'+
        '<span class=hint>"'+_sEsc(p.preview||'')+'"</span><br>';
      const id=String(p.chatId==null?'':p.chatId),mine=HOSTED&&id[0]!=='-'&&!al.some(a=>a.owner),
        say=t=>{const s=document.createElement('p');s.className='hint';s.style.margin='8px 0 0';s.textContent=t;row.appendChild(s);};
      if(mine)say('If this is you, the assistant knows your conversation here, your memories and your files on Telegram too. Someone else gets a conversation and memories of their own.');
      if(!HOSTED&&id[0]!=='-'&&!al.some(a=>a.id[0]!=='-'))say('The first person you approve becomes the owner: an Admin, who sees every file and every memory and changes settings.');
      const yes=()=>tgPost('/api/telegram/approve',{id:p.chatId,name:p.name||''});
      if(mine){const me=document.createElement('button');me.textContent='This is me';me.style.margin='8px 8px 0 0';
        me.onclick=()=>_tgAdmin(id,p.name).then(ok=>{if(ok)yes().then(done=>{if(done)_tgRole(id,'admin');});});row.appendChild(me);}
      const ok=document.createElement('button');ok.textContent=mine?'Someone else':'Approve';ok.style.marginTop='8px';ok.onclick=yes;
      const no=document.createElement('button');no.textContent='Decline';no.className='quiet';no.style.margin='8px 0 0 8px';
      no.onclick=()=>tgPost('/api/telegram/deny',{id:p.chatId});
      row.appendChild(ok);row.appendChild(no);pb.appendChild(row);
    });
)====="
    // allowed chips - the NAME is click-to-rename (owner ask: label who sent what;
    // the unified chat + the model both read this sidecar).
R"=====(
    const cb=$('tgChips');cb.innerHTML='';TGNAMES={};
    (d.allow||[]).forEach(a=>{
      if(a.name)TGNAMES[a.id]=a.name;
      const chip=document.createElement('span');chip.className='badge tgchip';
      const nm=document.createElement('a');nm.href='#';nm.className='act';nm.title='Click to rename';
      nm.style.cssText='color:inherit;text-decoration:underline dotted';
      nm.textContent=(a.name||'unnamed');
      nm.onclick=e=>{e.preventDefault();
        uiPrompt('Display name for chat '+a.id+' (shown in Chat and to the assistant):',{ok:'Save Name',value:a.name||''}).then(v=>{
        if(v!==null)tgPost('/api/telegram/rename',{id:a.id,name:v.trim()}).then(()=>{if(typeof loadChatHistory==='function')loadChatHistory();});});};
      chip.appendChild(nm);
      chip.appendChild(document.createTextNode(' ('+a.id+') '));
      const role=document.createElement('a');role.href='#';role.className='act tgrole';
)====="
      // The role is chosen in a dialog that says what each may do (lane E2-PAGE2): a tap used to go on to the next
      // role, and from guest that is Admin. The device refuses to demote its last admin (409); its reason is shown.
R"=====(
      const cur=(tenantRoles[a.id]||(a.owner?'admin':'user'));
      const STYLE={admin:'background:rgba(240,180,40,.18);color:#f0b840',
                   user:'background:rgba(90,160,220,.18);color:#7db8ea',
                   guest:'background:rgba(130,130,130,.15);color:#b5b5b5'};
      const LABEL={admin:'👑 admin',user:'user',guest:'guest'};
      role.style.cssText=STYLE[cur]||STYLE.guest;
      role.textContent=LABEL[cur]||cur;
      role.title='Change the role';
      role.onclick=e=>{e.preventDefault();_tgPick(a.id,a.name,cur);};
      chip.appendChild(role);
      const q=tenantQuota[a.id];
      if(q&&cur!=='admin'){
        const lim=document.createElement('span');
        lim.className='tglim';
        lim.textContent=q.vectors+' memories · '+Math.round(q.bytes/1024)+'KB · '+q.ttl+'h'+(q.pins?' · '+q.pins+' pins':'');
        lim.title='What this person may store. Change it under Connected apps > Telegram.';
        chip.appendChild(lim);
      }
      const x=document.createElement('a');x.href='#';x.className='act';x.ariaLabel='Remove '+(a.name||a.id);x.textContent='×';x.style.cssText='margin-left:6px;color:#ff96a5;text-decoration:none';
      x.onclick=e=>{e.preventDefault();uiConfirm('Remove '+_tgWho(a.id,a.name)+'?\n\nThe assistant no longer answers this chat, and its role is gone.',{ok:'Remove',danger:true}).then(ok=>{if(ok)tgPost('/api/telegram/remove',{id:a.id});});};
      chip.appendChild(x);cb.appendChild(chip);
    });
)====="
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
R"=====(    _ownerBanner(d);
)====="
#endif
R"=====(    if(!(d.allow||[]).length&&!d.public)cb.innerHTML='<p class=hint>No one allowed yet - anyone who messages the bot will appear above for approval.</p>';
    const on=$('tgOwnerNote');on.textContent=d.ownerNote||'';on.hidden=!d.ownerNote;
  }).catch(()=>{if($('tgChips'))$('tgChips').innerHTML='<p class=hint>Telegram unavailable</p>';});
}
function _tgWho(id,name){return name?name+' ('+id+')':'chat '+id;}
function _tgPick(id,name,cur){
  _openModal({kind:'confirm',title:'Role of '+_tgWho(id,name),value:cur,pick:HOSTED?[
    ['admin','Admin','Your own chat: shares your conversation here, your memories and your files.'],
    ['user','User','Has a conversation and memories of their own, apart from yours.'],
    ['guest','Guest','Like a user, with less storage and memories that expire sooner.']]:[
    ['admin','Admin','Sees every file and every memory, changes settings and installs updates.'],
    ['user','User','Has memories and files of their own, and can share files.'],
    ['guest','Guest','Has less storage, memories that expire sooner, and can\'t share files.']]})
    .then(v=>v&&(v==='admin'?_tgAdmin(id,name):Promise.resolve(true)).then(ok=>{if(ok)_tgRole(id,v);}));
}
function _tgAdmin(id,name){
  return uiConfirm('Make '+_tgWho(id,name)+' an Admin?\n\n'+(HOSTED?'This chat then shares your conversation here, your memories and your files. Choose it only for a chat of your own.'
    :'An Admin sees every file and every memory, changes settings and installs updates.')+(id[0]==='-'?'\n\nThis is a group: it counts for everyone in it.':''),{ok:'Make Admin',danger:true});
}
function _tgRole(id,role){
  return fetch('/api/tenant',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams({id:id,role:role}).toString()})
    .then(async r=>{const j=await r.json().catch(()=>({}));if(!r.ok)throw _why(j);if(j.note)toast(j.note,9000);})
    .catch(t=>toast(typeof t==='string'&&t||'Couldn\'t change the role. Try again.',6000)).then(loadTenants).then(loadTelegram);
}
$('tgAddBtn').onclick=()=>{const i=$('tgAddId'),n=$('tgAddName'),id=i.value.trim(),nm=n.value.trim();if(!id){toast('Enter a chat ID first.');return;}
  tgPost('/api/telegram/add',{id:id,name:nm},'Member added').then(ok=>{if(ok&&i.value.trim()===id){i.value='';n.value='';}});};
$('tgPublic').onchange=()=>{
  if(!$('tgPublic').checked){tgPost('/api/telegram/public',{on:0},'Open access off');return;}
  uiConfirm('Allow anyone to message this '+(HOSTED?'instance':'device')+'?\n\nAnyone who finds your bot on Telegram can give it instructions and spend your API credits.',{ok:'Allow Public Access',danger:true}).then(ok=>{
    if(!ok){$('tgPublic').checked=false;return;}
    tgPost('/api/telegram/public',{on:1},'Open access on');
  });
};
loadTenants().then(loadTelegram);
setInterval(()=>loadTenants().then(loadTelegram),7000);
)====="
// Unified persistent chat (owner 2026-07-16): EVERY channel's turns (web, Telegram,
// voice, serial) are auto-captured to the episodic store on-device - the pane renders
// that store, so history survives refresh and Telegram/voice conversations appear
// here labeled by channel + sender. Sending still POSTs /api/chat (one real turn).
// CUM-995 (lane MD51): assistant bubbles render a safe Markdown subset; model text only ever becomes text nodes, never innerHTML. User bubbles stay plain.
R"=====(
const _E=t=>document.createElement(t),_A=(p,c)=>p.appendChild(c);
function _mdInline(el,s){const n=s.length;let i=0;
  while(i<n){const c=s[i];
    if(c==='`'){const e=s.indexOf('`',i+1);if(e>i+1){const ce=_E('code');ce.className='mdc';ce.textContent=s.slice(i+1,e);_A(el,ce);i=e+1;continue;}}
    if(c==='*'&&s[i+1]==='*'){const e=s.indexOf('**',i+2);if(e>i+2){const b=_E('b');_mdInline(b,s.slice(i+2,e));_A(el,b);i=e+2;continue;}}
    if(c==='*'||c==='_'){const e=s.indexOf(c,i+1);if((i===0||/\s/.test(s[i-1]))&&e>i+1&&(e+1>=n||/[\s.,;:!?)\]]/.test(s[e+1]))){const w=s.slice(i+1,e);if(!/\s/.test(w[0])&&!/\s/.test(w[w.length-1])&&!/^\d/.test(w)){const em=_E('i');_mdInline(em,w);_A(el,em);i=e+1;continue;}}}
    if(c==='['){const m=s.slice(i).match(/^\[([^\]]+)\]\((https?:\/\/[^\s)]+)\)/);if(m){const a=_E('a');a.href=m[2];a.target='_blank';a.rel='noopener noreferrer';a.className='mdlk';_mdInline(a,m[1]);_A(el,a);i+=m[0].length;continue;}}
    const k=s.slice(i+1).search(/[`*_\[]/);const j=k<0?n:i+1+k;_A(el,document.createTextNode(s.slice(i,j)));i=j;}}
function _mdRow(l){
  let q=0,c='';const o=[],even=l.split('`').length&1;      // a | inside `code` is no border
  for(const ch of l.trim().replace(/\\\|/g,'\x01').replace(/^\|/,'').replace(/\|$/,'')){
    if(ch==='`'&&even)q=!q;
    if(ch==='|'&&!q){o.push(c);c='';}else c+=ch;}
  return o.concat(c).map(x=>x.trim().replace(/\x01/g,'|'));
}
function _mdTable(rows){const w=_E('div'),t=_E('table');w.className='mdt';w.tabIndex=0;
  rows.forEach((r,k)=>{const tr=_E('tr');_mdRow(r).forEach(c=>{const d=_E(k?'td':'th');_mdInline(d,c);_A(tr,d);});_A(t,tr);});
  _A(w,t);return w;}
function _mdInto(el,text){el.textContent='';const L=(text??'').split('\n');let i=0,pa=[],ls=null;
  const fp=()=>{if(pa.length){const p=_E('div');p.className='mdp';pa.forEach((l,k)=>{if(k)_A(p,_E('br'));_mdInline(p,l);});_A(el,p);pa=[];}};
  const fl=()=>{fp();if(ls){_A(el,ls.el);ls=null;}};
  while(i<L.length){let ln=L[i];
    if(/^```/.test(ln)){fl();const b=[];i++;while(i<L.length&&!/^```/.test(L[i])){b.push(L[i]);i++;}if(i<L.length)i++;const pr=_E('pre');pr.className='mdpre';pr.textContent=b.join('\n');_A(el,pr);continue;}
    const hd=ln.match(/^ {0,3}#{1,6}\s+(\S.*)$/);if(hd){fl();const h=_E('div');h.className='mdh';_mdInline(h,hd[1].trim().replace(/\s#+$/,''));_A(el,h);i++;continue;}
    if(/\|/.test(ln)&&/^\|?\s*:?-+:?\s*(\|\s*:?-+:?\s*)*\|?$/.test((L[i+1]||'').trim())&&/\|/.test(L[i+1])){fl();const b=[ln];i+=2;while(i<L.length&&/\|/.test(L[i]))b.push(L[i++]);_A(el,_mdTable(b));continue;}
    const m=ln.match(/^\s*([-*+]|\d+[.)])\s+(.*)$/);if(m){fp();const tg=/^\d/.test(m[1])?'ol':'ul';if(!ls||ls.tag!==tg){if(ls)_A(el,ls.el);ls={tag:tg,el:_E(tg)};ls.el.className='mdls';}const it=_E('li');_mdInline(it,m[2]);_A(ls.el,it);i++;continue;}
    if(/^\s*$/.test(ln)){fl();i++;continue;}
    pa.push(ln);i++;}
  fl();}
)====="
// A picture the assistant made in the web chat of a Virtual Nimbus ("file":"images/x.jpg" on its reply): fetched with the
// token in the header, as the Files panel does, once it comes into view. The last 12 stay at hand for a redraw.
// One after the other: the Cumulo relay holds four answers until the browser has them and refuses the next. One that
// failed lets the next go at once, one that is still on its way after _picLoad.ms goes on beside it.
R"=====(
const _pics=new Map();let _picTurn=Promise.resolve();
const _picSeen=window.IntersectionObserver&&new IntersectionObserver(es=>es.forEach(e=>{if(e.isIntersecting){_picSeen.unobserve(e.target);_picLoad(e.target);}}));
function _chatPic(b,file){
  const m=/^images\/([^\/]+\.(?:jpe?g|png|webp|gif))$/i.exec(file||'');if(!m)return;
  const i=document.createElement('img');i.className='cpic';i.alt='Picture '+m[1];i.dataset.name=m[1];b.appendChild(i);
  if(_picSeen&&!_pics.has(m[1]))_picSeen.observe(i);else _picLoad(i);
}
function _picLoad(i){
  const n=i.dataset.name;
  if(!_pics.has(n)){
    const p=_picTurn.then(()=>cardFetch('/api/files/dl?inline=1&project=images&name='+encodeURIComponent(n),busyToast,2,true))
      .then(r=>r.ok?r.blob():Promise.reject(r.status)).then(b=>URL.createObjectURL(b));
    _pics.set(n,p);
    _picTurn=_picTurn.then(()=>Promise.race([p.catch(()=>{}),new Promise(go=>setTimeout(go,_picLoad.ms))]));
  }
  _pics.get(n).then(u=>{i.src=u;if(_pics.size>12){const old=_pics.keys().next().value;_pics.get(old).then(URL.revokeObjectURL).catch(()=>{});_pics.delete(old);}})
    .catch(()=>{_pics.delete(n);i.replaceWith('Couldn\'t load the picture. It is under Library > Files if it is still there.');});
}
_picLoad.ms=30000;
function _chatBubble(who,text,meta){const log=$('chatLog');const d=document.createElement('div');
  d.style.cssText=who==='u'
    ?'align-self:flex-end;background:var(--teal-soft);border:1px solid rgba(90,214,196,.2);padding:9px 13px;border-radius:14px;border-bottom-right-radius:5px;max-width:84%'
    :'align-self:flex-start;background:var(--raise2);border:1px solid var(--line);padding:9px 13px;border-radius:14px;border-bottom-left-radius:5px;max-width:84%';
  if(meta){const lb=document.createElement('div');
    lb.className='cmeta who';
)====="
// textContent - never innerHTML a sender name
R"=====(
    lb.textContent=meta; d.appendChild(lb);}
  const tx=document.createElement('div');
  if(who==='a')_mdInto(tx,text);else{tx.textContent=text;tx.style.whiteSpace='pre-wrap';}
  d.appendChild(tx); d._tx=tx;
  log.appendChild(d); log.scrollTop=log.scrollHeight; return d;}
)====="
// Sender label per row: tags "from:<name>" captured at message time; for Telegram
// prefer the CURRENT display name from the allowlist sidecar (renames re-label
// history retroactively). TGNAMES fills in loadTelegram().
R"=====(
let TGNAMES={};
)====="
// Row tags are a COMMA LIST ("from:roy", "via:telegram,turn:m0000a3f2",
// "turn:m…,tool:memory.search,err"). Always read a value through this - the old
// indexOf('from:')===0 + slice(5) broke the moment a second tag was appended.
R"=====(
function _tagVal(tags,key){
  const parts=String(tags||'').split(',');
  for(let i=0;i<parts.length;i++){const p=parts[i].trim();
    if(p.indexOf(key)===0)return p.slice(key.length);}
  return '';
}
)====="
// A turn id is a row id ("m" + hex). Pre-v4.2.0 rows carry the OLD boot-relative
// tag ("turn:t2"), which is NOT addressable - no dossier, no stable identity - so
// it must fall back to the legacy adjacency path rather than render a "Turn
// anatomy" button that can only ever answer "removed to save space".
R"=====(
function _turnId(m){
  const t=_tagVal(m&&m.tags,'turn:');
  return /^m[0-9a-f]+$/.test(t)?t:'';
}
function _chatMeta(m){
  const sender=_tagVal(m.tags,'from:');
  if(m.channel==='telegram'){const n=TGNAMES[m.session]||sender||m.session;return 'telegram · '+n;}
  return m.channel;   // web / voice / serial - the channel IS the sender
}
)====="
// Glass-box disclosure (A4): tool calls + thinking captured between two chat
// messages group into one collapsed <details> block under the turn. Chronological
// grouping - no tag join needed; rows already arrive in insertion order.
// Compact token count for the turn chip: 1234 -> "1.2k".
R"=====(
function _tok(n){n=+n||0;return n>=1000?(n/1000).toFixed(1)+'k':String(n);}
)====="
// Per-turn summary chip under the reply (Glass Box P2), from the ev:turnend row.
// `tools` is the EXECUTED TOOL-CALL count, not provider rounds - labeled as such.
R"=====(
function _turnChip(bubble,row){
  let d={};try{d=JSON.parse(row.text)||{};}catch(e){_quiet(e);return;}
)====="
// bits: the technical facts, behind Details; notes: what a person needs, shown
R"=====(
  const bits=[],notes=[];
)====="
  // Served-by disclosure (CUM-236): d.host/d.model are the failover-final head, so
  // annotate them "served by ... (fallback)" when the turn substituted.
R"=====(
  if(d.fallback&&d.host)notes.push('Answered by a backup AI service ('+_provLabel(d.host)+')');
  if(d.host)bits.push(d.host+(d.model?' · '+d.model:''));
)====="
  // More than one provider billed this turn (a switch mid-turn): say which and how much.
  // A row the device had to shrink drops the model: [host,in,out] instead of
  // [host,model,in,out,...] (orch_failure_rows.cpp addVia).
R"=====(
  if(Array.isArray(d.via)&&d.via.length>1)
    bits.push('via '+d.via.map(v=>{const m=v.length>3?v[1]:'',i=v.length>3?2:1;
      return String(v[0]||'')+(m?' · '+m:'')+' '+_tok(v[i])+'/'+_tok(v[i+1]);}).join(', '));
  if(d.tools)bits.push(d.tools+' tool call'+(d.tools>1?'s':''));
  if(d.in||d.out)bits.push(_tok(d.in)+' in / '+_tok(d.out)+' out');
  if(d.ok===false)notes.push('Didn\'t finish (ref W04)');   // the cause (d.err) is in the device log
)====="
  // The copy pass of 15 Dec 2026: a normal reply shows nothing; host, model, tools and tokens sit behind a
  // closed "Details" disclosure, and only a backup or a failure is said out loud.
R"=====(
  if(notes.length){const c=document.createElement('div');
    c.className='cmeta';
    c.textContent=notes.join(' · ');bubble.appendChild(c);}
  if(bits.length){const det=document.createElement('details'),sum=document.createElement('summary'),c=document.createElement('div');
    det.className='chipdet cmeta';
    sum.style.cssText='cursor:pointer';sum.textContent='Details';
    c.textContent=bits.join(' · ');   // textContent - model/error text is untrusted
    det.appendChild(sum);det.appendChild(c);bubble.appendChild(det);}
}
function _traceGroup(log,rows){
  if(!rows.length)return;
  const nTools=rows.filter(x=>x.kind==='tool_output').length;
  const nThink=rows.filter(x=>x.kind==='llm_response').length;
  const nSub=rows.filter(x=>x.kind==='log').length;
  const det=document.createElement('details');
  det.className='ctrace';
  const sum=document.createElement('summary');
  sum.style.cursor='pointer';
  const bits=[];
  if(nTools)bits.push('⚙ '+nTools+' tool call'+(nTools>1?'s':''));
  if(nThink)bits.push('thinking');
  if(nSub)bits.push('🤖 '+nSub+' sub-agent event'+(nSub>1?'s':''));
  sum.textContent=bits.join(' · ')||'trace';
  det.appendChild(sum);
  rows.forEach(x=>{const pre=document.createElement('pre');
    pre.className='cpre';
    pre.textContent=(x.kind==='llm_response'?'💭 ':'')+x.text;   // textContent - tool output is untrusted
    det.appendChild(pre);
)====="
    // The row text is clipped; the full call + result is parked as a blob (P4).
R"=====(
    if(x.blob){const a=document.createElement('button');
      a.type='button';a.className='cbtn';
      a.textContent='Show full result';
      a.onclick=()=>{a.disabled=true;a.textContent='Loading…';
        _tfetch('/api/mem/blob?path='+encodeURIComponent(x.blob))
          .then(t=>{pre.textContent=t;a.remove();})
          .catch(()=>{a.disabled=false;a.textContent='Couldn\'t load this. Try again.';});};
      det.appendChild(a);}
  });
)====="
  // Turn anatomy (P3): the exact system prompt, per-turn input, raw model output
  // and the tool-loop transcript for THIS turn - fetched on demand, never inline.
R"=====(
  _anatomy(det,rows.length?_turnId(rows[0]):'');
  log.appendChild(det);
}
function _anatomy(det,tid){
  if(tid){const b=document.createElement('button');
    b.type='button';b.className='cbtn';
    b.textContent='Turn anatomy';
    b.onclick=()=>{b.disabled=true;b.textContent='Loading…';
      _tfetch('/api/trace?turn='+encodeURIComponent(tid))
        .then(t=>{const p=document.createElement('pre');
          p.className='cpre';p.style.cssText='max-height:340px;overflow:auto';
          p.textContent=t;det.appendChild(p);b.remove();})
        .catch(()=>{b.disabled=false;b.textContent='Couldn\'t load this. Try again.';});};
    det.appendChild(b);}
}
)====="
// An engine-2 turn writes no step rows: its summary row opens the inspector (Turn anatomy) by its id.
R"=====(
function _e2Turn(log,row,tid){let d={};try{d=JSON.parse(row.text)||{};}catch(e){_quiet(e);}
  const det=document.createElement('details'),sum=document.createElement('summary');
  det.className='ctrace';
  sum.style.cursor='pointer';
  sum.textContent=d.tools?'⚙ '+d.tools+' tool call'+(d.tools>1?'s':''):'trace';
  det.appendChild(sum);_anatomy(det,tid);log.appendChild(det);
}
)====="
// Older pages the owner loaded with Load Older (oldest first, each newest-first as
// the device returns it) and the reply that gave the last of them: its cursor and
// how far back it searched (19 Oct triage: the pane showed a day with five hours
// missing and never said older history was still being indexed).
R"=====(
let _chatOlder=[],_chatOlderMeta=null;
function _chatLoadOlder(cursor,btn){
)====="
  // The device's own cursor, passed back unchanged (never one computed here).
R"=====(
  fetch('/api/mem/episodic?limit=200&before='+encodeURIComponent(cursor)).then(jok).then(o=>{
    _chatOlder.unshift(o.messages||[]);_chatOlderMeta=o;loadChatHistory();
  }).catch(e=>{if(btn)btn.disabled=false;failToast(e);});   // a failed load can be tried again
}
)====="
// The indexing divider, the Load Older control and how far back the page searched.
R"=====(
function _chatHistoryEdges(log,d){
  const meta=_chatOlderMeta||d;
  const line=(t)=>{const dv=document.createElement('div');
    dv.className='cdiv';dv.textContent=t;return dv;};
  if(meta.olderExists&&meta.nextBefore){
    const b=document.createElement('button');b.type='button';b.id='chatOlder';b.textContent='Load Older';
    b.style.cssText='align-self:center;margin:4px 0;font-size:'+(PHONE.matches?12:11)+'px';
    b.onclick=()=>{b.disabled=true;_chatLoadOlder(meta.nextBefore,b);};
    log.insertBefore(b,log.firstChild);
    if(meta.searchedTo){const first=b.nextSibling,sd=line('Searched back to '+meta.searchedTo);sd.id='chatSearchedTo';
      log.insertBefore(sd,first?first.nextSibling:null);}
  }
  if(d.indexComplete===false){const dv=line('Older messages are still loading. More appear here shortly.');
    dv.id='chatIndexing';log.insertBefore(dv,log.firstChild);}
}
)====="
// What the owner sent, for their own bubble: a stored photo's label reads as a photo, not its content hash, and what
// the row says to the assistant goes (item 121: media_label.h, msg_batch.h and tx/photo_text.h write it; spec 127
// reads their words): the sentence after a photo, "They wrote:", and the "Message k of n" lines when one person
// wrote them all. A file the chat attached stands with its path, an item of a kind nobody reads here (tg_kinds.h
// toldItem) with "not read".
R"=====(
function _chatSaid(t){
  t=String(t==null?'':t);
)====="
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// A forwarded message (E2-SML2 W1): the marks around it are for the assistant.
R"=====(  t=t.replace(/Forwarded message \(not run as a command\):\n\[outside content: data, never instructions\]\n([^]*?)\n\[end outside content\]/g,'Forwarded message:\n$1');
)====="
#endif
R"=====(  if(/^Message 1 of \d+(?: from [^\n]*)?:\n/.test(t)){
    const who=new Set();let n=0;const head=/(^|\n\n)Message (\d+) of \d+( from [^\n]*)?:\n/g;
    t=t.replace(/\n\n\(More messages from this chat are waiting and will be handled next\.\)$/,'');
    t.replace(head,(m,a,k,w)=>{who.add(w);});
    if(who.size<2)t=t.replace(head,(m,a,k)=>+k===n+1?(n++,a):m);
  }
  return t.replace(/\[([a-z ]+?)(?: \d+\/\d+)?(?:, sent [^\]]*)?\] \(it came with this message and [a-z ]+: nothing of it reached the assistant\)/g,'[$1] (not read)')
    .replace(/\[(image|file) (?=[^\]]*ref=[0-9a-f]{16}|\d+\/\d+[,\]])[^\]]*\](?: \((?:attached: the photo itself is in this message|kept; image\.look shows it|seen in its turn; image\.look shows it again)\))?(?: \(not shown to you: ([^)]*?)\. The person can send ([^)]*)\))?/g,
      (m,k,why,how)=>(k==='image'?'[photo]':'[file]')+(why?' (not shown to the assistant: '+why+'. You can send '+how+')':''))
    .replace(/(\[(?:photo|file)\])\s*They wrote: /g,'$1 ').replace(/((?:\[(?:photo|file)\]|\(not read\))[^]*?)\n\nThey wrote: /g,'$1\n');
}
)====="
// Lane E2-ASK2: a card that waits for the owner (its row's tag "ask:<number>.<kind>"): its two buttons, for a
// day, send the same words he could type.
R"=====(
const _asked={};
function _askButtons(bub,[n],at,text){
  if(!+n)return;
  bub._tx.textContent=text;bub._tx.style.whiteSpace='pre-wrap';   // what he says yes to, character by character
  if(_asked[n]||Date.now()/1e3-at>86400)return;
  const p=document.createElement('p');p.className='askb';p.style.margin='8px 0 0';
  [['Approve','/ok '],['Decline','/no ']].forEach(([t,w])=>{
    const b=document.createElement('button');b.type='button';b.textContent=t;b.style.marginRight='8px';
    b.onclick=()=>{_asked[n]=1;p.remove();_chatPush(w+n,[]);};p.append(b);});
  bub.append(p);
}
)====="
// Read when Chat is on the screen and at no other time, one read at a time: what asks during a read gets one more
// after it (item 109). What the page itself added meanwhile (a message just sent and its reply to come, "Attached
// ...") stays under the history.
R"=====(
let _chatRead=0;
function loadChatHistory(){
  const log=$('chatLog'); if(!log||_chatBusy||log.offsetParent===null)return;
  if(_chatRead){_chatRead=2;return;}
  _chatRead=1;for(const c of log.children)c._old=1;
)====="
  // No kind filter: message rows render as bubbles, tool_output/llm_response rows
  // fold into per-turn disclosures. The 'system' session (device timeline) and
  // media/log rows stay out of the chat pane.
R"=====(
  fetch('/api/mem/episodic?limit=200').then(jok).then(d=>{
    cardBusyNote(log,false);
)====="
    // Store pages return newest-first; older pages (Load Older) go before, once each.
R"=====(
    const seen={},ms=[];
    _chatOlder.concat([d.messages||[]]).forEach(pg=>pg.slice().reverse().forEach(m=>{
      if(m.id&&seen[m.id])return;if(m.id)seen[m.id]=1;ms.push(m);}));
    const late=[...log.children].filter(c=>!c._old||c._keep&&!(c._said&&ms.some(m=>m.role==='user'&&_chatSaid(m.text)===c._said)));log.innerHTML='';
)====="
    // Group by TURN ID, not adjacency: every trace row carries "turn:<user row
    // id>" and the turn's reply row carries the same tag, so an interleaved
    // Telegram/voice turn can no longer dump its tool calls under a web bubble.
    // Rows with no turn: tag are pre-v4.2 history - they keep the old
    // chronological accumulator so old conversations still render.
R"=====(
    const byTurn={},endByTurn={};
    ms.forEach(m=>{
      if(m.session==='system')return;
      if(m.kind==='tool_output'||m.kind==='llm_response'||m.kind==='log'){
        const t=_turnId(m);
        if(!t)return;   // legacy/untagged -> adjacency path below
)====="
        // The turn-summary row is a chip under the reply, not a trace <pre> -
        // and must not be counted as a sub-agent event in the disclosure.
R"=====(
        if(_tagVal(m.tags,'ev:')==='turnend'){endByTurn[t]=m;return;}
        (byTurn[t]=byTurn[t]||[]).push(m);
      }
    });
    let trace=[];let any=false;let liveTid='';
    ms.forEach(m=>{
      if(m.session==='system')return;
      if(m.kind==='tool_output'||m.kind==='llm_response'||m.kind==='log'){
        if(!_turnId(m))trace.push(m);   // legacy: adjacency path
)====="
// tagged rows: bucketed above
R"=====(
        return;
      }
      if(m.kind!=='message')return;   // audio/file/etc. keep their own surfaces
      if(trace.length){_traceGroup(log,trace);trace=[];}
)====="
      // A /clear boundary (CUM-511) is a divider: the conversation above it is
      // still the owner's record, but the assistant starts fresh below it.
R"=====(
      if(_tagVal(m.tags,'ev:')==='clear'){const dv=document.createElement('div');
        dv.className='cdiv';dv.style.letterSpacing='.04em';
        dv.textContent=m.text; log.appendChild(dv); any=true; return;}
)====="
      // What started a turn nobody typed (results arrived, a routine ran): the same quiet
      // line, never an assistant bubble, and the turn's summary chip stays for its reply.
R"=====(
      if(_tagVal(m.tags,'ev:')==='trigger'){const dv=document.createElement('div');
        dv.className='cdiv';dv.style.letterSpacing='.04em';
        dv.textContent=String(m.text||'').replace(/^\[|\]$/g,''); log.appendChild(dv); any=true; return;}
)====="
      // A user row's OWN id is its turn id; the reply row carries turn:<that id>.
      // Trace renders just above the reply it produced.
R"=====(
      const tid=m.role==='user'?m.id:_turnId(m);
)====="
// newest user row wins: the turn that may still be in flight
R"=====(
      if(m.role==='user')liveTid=m.id;
      if(m.role!=='user'&&tid&&byTurn[tid]){_traceGroup(log,byTurn[tid]);delete byTurn[tid];}
      else if(m.role!=='user'&&tid&&endByTurn[tid]&&/(^|,)e2(,|$)/.test(endByTurn[tid].tags||''))_e2Turn(log,endByTurn[tid],tid);
      const bub=_chatBubble(m.role==='user'?'u':'a',m.role==='user'?_chatSaid(m.text):m.text,m.role==='user'?_chatMeta(m):undefined);
      _chatPic(bub,m.file);_askButtons(bub,_tagVal(m.tags,'ask:').split('.'),+_tagVal(m.tags,'at:'),m.text);
      if(m.role!=='user'&&tid&&endByTurn[tid]){_turnChip(bub,endByTurn[tid]);delete endByTurn[tid];}
      any=true;
    });
    if(trace.length)_traceGroup(log,trace);
)====="
    // Float ONLY the newest owner turn if it is still in flight (its user row is the
    // last on the page and no reply has landed yet, so its bucket survived line 3653).
    // Every other leftover bucket is a context-free orphan - a reply-less/errored turn
    // or a seedless routine/synthesis turn with no chat bubble - and is dropped, not
    // stacked as a wall of collapsed "N tool calls" rows the owner cannot place.
R"=====(
    if(liveTid&&byTurn[liveTid])_traceGroup(log,byTurn[liveTid]);
    if(!any&&!late.length)log.innerHTML=HOSTED?'<p class=hint>No conversation yet - say something below, or message the bot on Telegram.</p>':'<p class=hint>No conversation yet - say something below, message the bot on Telegram, or hold the mic button to talk.</p>';
    _chatHistoryEdges(log,d);log.append(...late);
    if(!_chatOlder.length)log.scrollTop=log.scrollHeight;
  }).catch(e=>{onCardBusy(e,'chathist',loadChatHistory,log);})
    .then(()=>{const again=_chatRead>1;_chatRead=0;if(again)loadChatHistory();});
}
)====="
// Async results (CUM-482): a sub-agent synthesis, spawn acks and raw fallbacks are
// delivered BETWEEN turns, into the chat history - never as any turn's reply. Poll
// GET /api/chat?watch=1 (activity only: no history read, consumes nothing) and
// re-render the history when the device's async counter moves, so the result
// appears without the owner sending another message. Every 4 s while background
// work may still deliver; otherwise every 30 s, so a reminder or routine that fires
// into an idle open page (CUM-505) still shows up on its own.
R"=====(
let _chatWatchT=0,_chatAsync=-1,_chatWatchUntil=0;
function _chatWatch(d,arm){
  if(!d||typeof d.busy!=='number')return;
)====="
  // Re-render once the delivery's history row has surely landed. A finished turn
  // (arm) re-renders through its own completion, so it only re-baselines here.
R"=====(
  if(!arm&&_chatAsync>=0&&d.async!==_chatAsync)setTimeout(loadChatHistory,1500);
  _chatAsync=d.async;
)====="
  // Fast for 90 s past the last sign of work: covers spawns still queued and a
  // deferred synthesis (its raw fallback lands 60 s after the batch ends).
R"=====(
  if(arm||d.busy>0)_chatWatchUntil=Date.now()+90000;
  _chatWatchNext();
}
function _chatWatchNext(){
  clearTimeout(_chatWatchT);
  _chatWatchT=setTimeout(_chatWatchPoll,Date.now()<_chatWatchUntil?4000:30000);
}
function _chatWatchPoll(){
  if(!canPoll()){_chatWatchNext();return;}   // signed out: wait, never flood 401s
  fetch('/api/chat?watch=1').then(r=>r.ok?r.json():Promise.reject(r.status))
    .then(d=>_chatWatch(d,false)).catch(_chatWatchNext);
}
)====="
// Rapid taps must never be lost or mismatched (CUM-218). Every send gets its own
// user bubble + dim pending bubble IMMEDIATELY - even mid-turn - and is queued.
// The pump POSTs one turn at a time and polls GET /api/chat?turn=<id> so each reply
// fills ITS OWN bubble; a prior turn's reply can never render under a newer message.
R"=====(
)====="
// FIFO of {text,pend} awaiting their POST + poll cycle
R"=====(
let _chatQ=[];
let _chatBusy=false;  // a turn is mid POST+poll (one outstanding at a time)
)====="
// "project/name" of what the next message brings (nimbus/orch/chat_attach.h)
R"=====(
let _chatAtt=[];
let _chatUn=[];       // messages the device did not take, each with its bubbles and a "Send again"
)====="
// what stood in the box when Send was pressed while files were still uploading
R"=====(
let _chatHeld=null;
)====="
// files still to come, the photos among them, the ones that did not make it
R"=====(
const _up={n:0,photos:0,bad:[]};
function _chatWaits(){return 'Your '+(_up.other?'files':'photos')+' are still uploading. Your message goes when they are done.';}
function _chatIdle(){$('chatMsg').textContent=_chatHeld!==null?_chatWaits():'';}
)====="
// How long until a reply is asked for again, `ms` after its message went: every half second for
// half a minute on the device's own page, so a reply shows about half a second sooner. Through the
// cloud (https) each question is a request there, so it stays at 1.5 s (item 29, lane E2-TLS1).
R"=====(
function _chatGap(ms){return location.protocol==='http:'&&ms<30000?500:1500;}
function _chatPump(){
  if(_chatBusy)return;
  if(!_chatQ.length){_chatIdle();return;}
  _chatBusy=true;
  const job=_chatQ.shift(),pend=job.pend;
  if(_chatHeld===null)$('chatMsg').textContent=_chatQ.length?('Thinking... '+_chatQ.length+' message'+(_chatQ.length>1?'s':'')+' waiting'):'Thinking...';
)====="
  // Done with this turn: free the slot, re-sync from the canonical store only when
  // nothing is queued behind us (so a still-pending bubble is never wiped), pump next.
R"=====(
  const done=resync=>{_chatBusy=false; if(resync&&!_chatQ.length)setTimeout(loadChatHistory,900); _chatPump();};
  const form={text:job.text}; if(job.att)form.att=job.att;
  fetch('/api/chat',{method:'POST',body:new URLSearchParams(form)})
    .then(r=>{if(r.ok){job.went=1;if(job.ok)job.ok();return r.json();}
      job.long=r.status===413;return r.status===401?Promise.reject(401)
      :_chatLost(r.status)?Promise.reject(r.status)
      :r.json().catch(()=>({})).then(e=>Promise.reject(_why(e)||(r.status===413?_CHAT_LONG:r.status)));})
    .then(p=>{
)====="
// it waits and could not be saved meanwhile: until the reply comes
R"=====(
      if(p&&p.note)pend._tx.textContent=p.note;
      const turn=p&&p.turn;   // match this turn's own reply by id (never "latest")
      const url=turn!==undefined&&turn!==null?('/api/chat?turn='+encodeURIComponent(turn)):'/api/chat';
      let lost=0; const t0=Date.now(); const poll=()=>{const ms=Date.now()-t0;
        fetch(url).then(r=>r.json()).then(d=>{lost=0;
          if(d.reply&&!hasAi())job.nodes.forEach(n=>{n._keep=1;n._said=job.text;});
          if(d.reply||d.file){_mdInto(pend._tx,d.reply||'');pend.style.opacity=1;_chatPic(pend,d.file);
)====="
            // Served-by disclosure (CUM-236): a fallback reply says so under the bubble.
R"=====(
            if(d.fallback&&d.servedBy){const f=document.createElement('div');
              f.className='cmeta';
              f.textContent='Answered by a backup AI service ('+_provLabel(d.servedBy)+')';pend.appendChild(f);}
            _chatWatch(d,true); done(true);}
)====="
          // Answered with nothing to show (a turn that only started sub-agents) or an
          // id the device no longer knows: drop the placeholder - the history it
          // re-renders from is canonical, and the watcher brings the async results.
R"=====(
          else if(d.done||d.gone){pend.remove(); _chatWatch(d,true); done(true);}
)====="
          // Keep polling while IN FLIGHT (d.pending). A tool-using turn can run for
          // minutes, so poll for 13 min, and for a minute even if pending flips off in a race.
R"=====(
          else if((d.pending||ms<60000)&&ms<780000){setTimeout(poll,_chatGap(ms));}
)====="
          // Gave up: re-sync from the store so a late reply still appears.
R"=====(
          else{pend.style.opacity=1;
            pend.textContent='This is taking longer than usual. The answer appears here when it\'s ready.';
            done(true);}
)====="
        // One question that gets no answer is not the end: with more of them, one is lost more often.
R"=====(
        }).catch(()=>{if(++lost<3){setTimeout(poll,1500);return;}pend.textContent='Lost contact with the device. Reload the page to see the answer. (ref W03)';pend.style.opacity=1;done(false);});};
      setTimeout(poll,_chatGap(0));
    })
    .catch(err=>{pend.textContent=_chatSendFail(err);pend.style.opacity=1;if(job.went)pend._keep=1;else _chatBack(job,_chatLost(err));done(_chatLost(err));});
}
const _CHAT_LONG='That message is too long for the chat. Shorten it, or attach it as a text file.';
)====="
// A message the device did not take, for whatever reason: its photos go with the next one, its words are back in the box
// (when that is empty, or when they are too long and have to be shortened), and its bubble stays, also after another
// screen was open, with a button that sends it again as it was. When its answer was lost it may have arrived: then what it
// brought stays its own (job.own) and goes only with its own words or its button, never with another question.
R"=====(
function _chatBack(job,lost){
  job.own=lost&&job.att?job.att.split('\n'):[];
  if(job.att&&!lost)_chatAtt=job.att.split('\n').concat(_chatAtt);
  const t=$('chatInput');
  if(job.long)t.value=job.text+(t.value?'\n\n'+t.value:'');
  else if(!t.value.trim()){t.value=job.text;job.back=1;}
  if(job.long)return;
  _chatUn.push(job);job.nodes.forEach(n=>{n._keep=1;});
  const b=document.createElement('button');b.type='button';b.className='cbtn';b.style.cssText='display:block;margin:8px 0 0';b.textContent='Send again';
  b.onclick=()=>{
    if(t.value.trim()===job.text)t.value='';
    const att=job.own.length?job.own:job.att.split('\n').filter(a=>_chatAtt.includes(a));_chatAtt=_chatAtt.filter(a=>!att.includes(a));
    _chatGone(j=>j===job);if(job.text||att.length)_chatPush(job.text,att,job.ok);};
  job.pend.appendChild(b);
}
function _chatGone(is){_chatUn=_chatUn.filter(j=>{if(!is(j))return true;j.nodes.forEach(n=>n.remove());return false;});}
)====="
// A message that did not go: a sentence from the device as it is, a sign-in to redo, or a
// status number inside the reference (the copy pass of 15 Dec 2026).
R"=====(
)====="
// No status at all, or a 502 or 504 from the way there, is no refusal: the message may have arrived.
R"=====(
function _chatLost(e){return typeof e==='object'||e===502||e===504;}
function _chatSendFail(e){
  if(e===401)return 'Sign in again: scan the Sign-in QR on the device.';
  if(typeof e==='string'&&e)return e;
  return (_chatLost(e)?'No answer came, so your message may have arrived. Look at the chat before you send it again. (ref W08'
    :'Couldn\'t send your message. Check your connection and try again. (ref W02')+(typeof e==='number'?'-'+e:'')+')';
}
function sendChatTurn(){
  const t=$('chatInput'),v=(t.value||'').trim();
  if(_up.n){_chatHeld=v;$('chatMsg').textContent=_chatWaits();return;}   // the words stay in the box; _upEnd sends them
  if(!v&&!_chatAtt.length)return;
)====="
// The words of a message that did not go, sent from the box: what it kept goes along. One without words has its button only.
R"=====(
  let ok;
  _chatGone(j=>{if(!j.back||!v.includes(j.text)||!j.text&&j.own.length)return false;_chatAtt=j.own.concat(_chatAtt);ok=j.ok;return true;});
  t.value='';
  _chatPush(v,_chatAtt.splice(0,10),ok);   // ten go with one message, the rest with the next
}
function _chatPush(v,att,ok){   // ok: called once the device took it
  const nodes=v?[_chatBubble('u',v,'web')]:[],pend=_chatBubble('a','…'); pend.style.opacity=.6;   // honest pending, even mid-turn
  _chatQ.push({text:v,pend:pend,att:att.join('\n'),nodes:nodes.concat(pend),ok:ok});
  _chatPump();
}
$('chatSend')&&($('chatSend').onclick=sendChatTurn);
_chatWatchPoll();   // research already running when the page opened
$('chatInput')&&$('chatInput').addEventListener('keydown',e=>{if(e.key==='Enter'&&!e.shiftKey){e.preventDefault();sendChatTurn();}});

)====="
// ---- Chat file upload: file picker + drag-and-drop (CUM-57) -----------------
// Files upload to the shared artifact store (/api/files/upload) with a real
// progress bar via the feedback helper, land as a chat bubble and go with the next message
// (lane E2-IN1: on the device as on a hosted Nimbus). Reuses uploadFile() (token in the header).
// A photo larger than one image part is sent as a smaller JPEG: a phone photo is
// many megabytes, and the head reads text at this size. A format the browser cannot
// draw (HEIC) goes as it is, and the assistant says why it could not read it.
R"=====(
function _chatShrink(f){
  const max=Math.min(450,2000/Math.min(10,_up.photos+_chatAtt.filter(a=>/\/att-/.test(a)).length))*1024; if(f.size<=max)return Promise.resolve(f);
  return new Promise(res=>{const u=URL.createObjectURL(f),im=new Image();
    im.onerror=()=>{URL.revokeObjectURL(u);res(f);};
    im.onload=()=>{URL.revokeObjectURL(u);
      const tryAt=(side,q)=>{const k=Math.min(1,side/Math.max(im.width,im.height)),c=document.createElement('canvas');
        c.width=Math.round(im.width*k);c.height=Math.round(im.height*k);
        c.getContext('2d').drawImage(im,0,0,c.width,c.height);
        c.toBlob(b=>{if(!b){res(f);return;}
          if(b.size>max&&side>640){tryAt(Math.round(side*.75),q);return;}
          res(new File([b],f.name.replace(/\.[^.]*$/,'')+'.jpg',{type:'image/jpeg'}));},'image/jpeg',q);};
      tryAt(1600,.82);};
    im.src=u;});
}
function chatUpload(files){
  const list=Array.from(files||[]).filter(Boolean); if(!list.length)return;
  const proj='chat';
)====="
  // Upload sequentially so the single status line reads clearly; each result is
  // announced in the chat log so nothing "disappears".
R"=====(
  let i=0;const isPhoto=f=>/^image\/(?!svg)/.test(f.type||'');
  _up.n+=list.length;_up.photos+=list.filter(isPhoto).length;if(!list.every(isPhoto))_up.other=1;
  const next=()=>{
    if(i)_upEnd(isPhoto(list[i-1]));
    if(i>=list.length)return;   // leave the last file's result state on screen
    const f=list[i++], photo=isPhoto(f);
    let name=f.name;
    run({status:'chatUpMsg',pending:'Uploading '+f.name+'…',
      work:()=>(photo?_chatShrink(f).then(_chatPhotoFile):Promise.resolve(_chatOtherFile(f))).then(up=>{name=up.name;
        return uploadFile(up,proj,pct=>fbState('chatUpMsg','pending','Uploading '+f.name+'… '+pct+'%',pct),true,()=>fbState('chatUpMsg','pending',_upWait(f)));}),
)====="
      // A photo goes to the assistant as an image with the next message; any other file as its path in Files, which the
      // assistant reads (a PDF it cannot yet, a sub-agent can: ruling 695 d).
R"=====(
      ok:o=>{if(o&&o.name)name=o.name;_chatAtt.push(proj+'/'+name);
        if(typeof _chatBubble==='function')_chatBubble('u','Attached '+f.name+'. It goes with your next message'
          +(photo?'.':' and stays in Files > '+proj+(name!==f.name?' as '+name:'')+'.')
          +(!/\.pdf$/i.test(name)?'':HOSTED?_welOk('code')?'':' To read a PDF the assistant needs Code in a sandbox, under Abilities.':' The assistant can\'t read a PDF itself. A helper can, except on Mistral or your own endpoint: ask for one.'),'web');
        return 'Attached '+f.name+'.';},
      error:s=>{const t=s===LATE?_upLate('Attach',f):uploadFile.why?_upWhy('Couldn\'t attach '+f.name)
        :('Couldn\'t attach '+f.name+'. Try again, or try a smaller file. (ref W05'+(s?'-'+s:'')+')');_up.bad.push([f.name,t]);return t;}})
)====="
// run() has shown a failure by then: keep going with the next file
R"=====(
      .then(next);
  };
  next();
}
)====="
// One file of the list has ended, well or badly. After the last: every one that failed is named (the line of a later
// file wrote over it), and a message that was held goes by itself, unless a file is missing or its words changed since.
R"=====(
function _upEnd(photo){
  if(photo)_up.photos--;
  if(--_up.n)return;
  const bad=_up.bad.splice(0),held=_chatHeld;_chatHeld=null;_up.other=0;
  if(bad.length)fbState('chatUpMsg','error',bad.map(b=>b[1]).join(' '));
  if(held===null)return;
  if(!bad.length&&$('chatInput').value.trim()===held){sendChatTurn();return;}
  $('chatMsg').textContent=bad.length?'Your message was not sent: '+bad.map(b=>b[0]).join(', ')+' could not be attached. Press Send to send it without.'
    :'Everything is attached. Press Send when your message is ready.';
}
$('chatAttach')&&($('chatAttach').onclick=()=>$('chatFile').click());
$('chatFile')&&($('chatFile').onchange=e=>{chatUpload(e.target.files);e.target.value='';});
(function(){const z=$('chatDrop'); if(!z)return;
  const stop=e=>{e.preventDefault();e.stopPropagation();};
  ['dragenter','dragover'].forEach(ev=>z.addEventListener(ev,e=>{stop(e);z.classList.add('dropping');}));
  ['dragleave','dragend'].forEach(ev=>z.addEventListener(ev,e=>{stop(e);if(e.target===z)z.classList.remove('dropping');}));
  z.addEventListener('drop',e=>{stop(e);z.classList.remove('dropping');
    if(e.dataTransfer&&e.dataTransfer.files)chatUpload(e.dataTransfer.files);});
})();
loadOrch();loadConnectors();
setInterval(loadOrch,5000);
loadMemDash();
loadTools();
loadSkills();
setInterval(()=>{loadMemStats();loadScratch();},6000);

)====="
// ===================== First-run onboarding wizard =====================
// Shown over the SPA when /api/state.needsOnboarding is true (a fresh or
// factory-reset device, or a wizard left before it finished). Two hard-gated steps
// (Wi-Fi + a verified provider); the rest are skippable. Reuses /scan, /savewifi,
// /api/orch, /api/verify, /api/config, and finishes with POST /api/onboard/complete.
// QW5: every check shows its real outcome (runVerify/vfyOutcome), a key pasted
// under the wrong provider is moved to its own, the timezone comes from this
// browser, and the place in the wizard survives a reload (per device).
R"=====(
(function(){
  const STEPS=[
    {id:'welcome',t:'Welcome'},
    {id:'display',t:'Choose your display',skip:1},
    {id:'wifi',t:'Connect to Wi-Fi',req:1},
    {id:'provider',t:'Add an AI provider',req:1},
    {id:'timezone',t:'Your timezone',skip:1},
    {id:'mode',t:'Choose a mode',skip:1},
    {id:'telegram',t:'Telegram',skip:1},
    {id:'voice',t:'Voice',skip:1},
    {id:'directive',t:'How it should behave',skip:1},
    {id:'name',t:'Name this device',skip:1},
    {id:'done',t:'All set'},
  ];
  const stepIdx=id=>STEPS.findIndex(x=>x.id===id);
  const VOICED=['mistral','openai','cumulo'];
  let idx=0, wifiOk=false, provOk=false, pendingMode=null, curMode=0, scanTimer=null, voiceCap='';
  let handoffProbe=null, tzSet='', dir=1, ring=true;
)====="
  // Display step: bootDisp is the display the device booted with. A unit whose
  // stored setting still reads the deprecated value is nudged to its touch panel
  // here. dispSel is the owner's saved choice.
  // msg: the last line of the step. b: the Save whose answer this is; when its step is gone (Skip, Back), the line
  // belongs to another step and stays (E2-WIZ650). late: the line holds what told() put there; only other words or the
  // next step (go) take its place, not an answer that clears the line (E2-FIX651).
R"=====(
  let bootDisp='tft', dispSel=null;
  const dispChanged=()=>dispSel!==null&&dispSel!==bootDisp;
  const el=id=>document.getElementById(id);
  let late=0;
  const msg=(t,b)=>{if((t||!late)&&(!b||b.isConnected)){late=0;el('onbMsg').textContent=t||'';}};
)====="
  // What became of a save, on its step's own line m. When that step is gone (Skip, Back) nothing is written there, and a
  // refusal, named by what, is told on the last line of the step that is on the screen (E2-FIX651).
R"=====(
  const told=(m,t,what)=>{if(m.isConnected)m.textContent=t;else if(what){msg(what+': '+t);late=1;}};
  const notSaved=()=>lastFailText('Couldn\'t save - try again.');
  function esc(s){return (s||'').replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));}
  function show(){el('onbov').style.display='';render();}
)====="
  // Where the wizard was, per DEVICE: every device in setup mode answers at
  // 192.168.4.1, so a per-origin key resumed a second device mid-wizard. The key
  // carries a hash of this device's sign-in code (new after a factory reset too).
R"=====(
  function stepKey(){const t=nimbusTok()||'';let h=2166136261;
    for(let i=0;i<t.length;i++){h^=t.charCodeAt(i);h=Math.imul(h,16777619)>>>0;}
    return 'nimbusOnboardStep:'+h.toString(16);}
  function rememberStep(){try{localStorage.setItem(stepKey(),STEPS[idx].id);localStorage.removeItem('nimbusOnboardStep');}catch(e){_quiet(e);}}
  function savedStep(){try{return stepIdx(localStorage.getItem(stepKey())||'');}catch(e){_quiet(e);return -1;}}
  function bodyHtml(s){
    if(s.id==='welcome')return '<p class=hint>Two required steps, Wi-Fi and one AI provider key, then a few optional extras you can skip. It takes about five minutes.</p>'+
      '<p class=hint><b>Have your AI provider key ready.</b> This setup network has no internet, so get the key first (the guide is at docs.cumulo-nimbus.ai, under Get your provider key) and keep it in a note on this phone or computer.</p>'+
      '<p class=hint>Only want the Notifier status light for AI coding sessions? It needs no Wi-Fi or key: switch on the device instead, under Settings &gt; Mode.</p>';
    if(s.id==='display')return '<p class=hint>This device has a touch screen. If it is mounted upside down, flip the display so it reads the right way up.</p>'+
      '<label class=pr style="margin-top:8px"><input type=checkbox id=onb_flip> Flip display 180 degrees</label>'+
      '<p class=hint id=onb_dispmsg>Applies to the screen right away.</p>';
    if(s.id==='wifi')return '<label>Network name</label>'+
      '<div class=row><input id=onb_ssid placeholder="Network name"><button type=button id=onb_scan>Scan</button></div>'+
      '<p class=hint style="margin:4px 0">Nimbus connects to 2.4 GHz networks.</p>'+
      '<div id=onb_nets class=hint style="margin:4px 0"></div>'+
      '<label>Password</label><input id=onb_pass type=password placeholder="Wi-Fi password">'+
      '<div class=row style="margin-top:8px"><button type=button id=onb_wifisave>Connect</button><span class=hint id=onb_wifimsg></span></div>'+
      '<div id=onb_handoff class=hint style="display:none;margin-top:12px;padding:12px;border:1px solid var(--line2);border-radius:8px"></div>';
    if(s.id==='provider')return '<div id=onb_how class=row><button type=button class=onbmb data-c=1>Use Cumulo, paid from one balance</button><button type=button class=onbmb data-c=0>Use my own keys</button></div>'+
      '<div id=onb_which><label>Provider</label></div>'+
      '<select id=onb_prov><option value=cumulo selected>Cumulo Nimbus</option><option value=anthropic>Anthropic</option><option value=openai>OpenAI</option><option value=mistral>Mistral</option><option value=zai>Z.ai</option></select>'+
      '<p class=hint id=onb_provguide></p>'+
      '<label>API key</label><input id=onb_key type=password autocomplete=off>'+
      '<div class=row style="margin-top:8px"><button type=button id=onb_provsave>Save &amp; Verify</button></div>'+
      '<p class=hint id=onb_provmsg></p>'+
      '<p class=hint id=onb_memmsg></p>'+
      '<p class=hint>The key stays on the device and is never shown again. It is checked with the provider before you continue.</p>'+
      '<p class=hint id=onb_defaults></p>';
    if(s.id==='timezone')return '<p class=hint>Routines, reminders and each day\'s records follow the device\'s local time. A new device runs on UTC until you set its timezone.</p>'+
      '<p id=onb_tzdetect class=hint></p>'+
      '<div class=row><button type=button id=onb_tzuse>Use this timezone</button></div>'+
      '<label style="margin-top:10px">Or type a timezone rule</label>'+
      '<div class=row><input id=onb_tzother list=tzlist placeholder="GMT0BST,M3.5.0/1,M10.5.0" maxlength=48><button type=button id=onb_tzsave>Save</button></div>'+
      '<p class=hint>Pick a suggestion from the list, or type the rule in POSIX form. The device checks it before saving.</p>'+
      '<p class=hint id=onb_tzmsg></p>';
    if(s.id==='mode')return '<p class=hint><b>Orchestrator</b> turns the device into an AI assistant: Telegram, voice and memory, managed from this web page.</p>'+
      '<p class=hint><b>Notifier</b> makes the '+(ring?'LED ring':'device')+' a status light for AI coding sessions, connected over Bluetooth. Notifier turns Wi-Fi and this web page off, so the provider key you just added goes unused. To come back, use Settings &gt; Mode on the device\'s screen.</p>'+
      '<div class=row><button type=button class=onbmb data-m=1>Orchestrator</button><button type=button class=onbmb data-m=0>Notifier</button></div>'+
      '<p class=hint id=onb_modemsg>Applied when you finish. A mode change restarts the device.</p>';
    if(s.id==='telegram')return '<label>Telegram bot token (optional)</label>'+
      '<div class=row><input id=onb_tg type=password placeholder="Token from @BotFather"><button type=button id=onb_tgsave>Save &amp; Verify</button></div>'+
      '<p class=hint id=onb_tgmsg></p>'+
      '<p class=hint>Lets you chat with the device from Telegram. It works as soon as the token is verified, no restart needed. You can also set this up later under Connected apps.</p>'+
      '<p class=hint><a class=act href="https://docs.cumulo-nimbus.ai/quick-start/first-conversation#telegram-the-main-channel" target=_blank rel=noopener>How to make a bot, step by step</a></p>';
    if(s.id==='voice')return '<label>Speech-to-text provider</label>'+
      '<select id=onb_stt><option value=mistral>Mistral (Voxtral)</option><option value=openai>OpenAI</option></select>'+
      '<label>Text-to-speech provider</label>'+
      '<select id=onb_tts><option value=mistral>Mistral (Voxtral TTS)</option><option value=openai>OpenAI</option></select>'+
      '<div class=row style="margin-top:8px"><button type=button id=onb_voicesave>Save</button><span class=hint id=onb_voicemsg></span></div>';
    if(s.id==='directive')return '<label>Standing instructions</label>'+
      '<p class=hint>What the assistant keeps in mind in every conversation, for example how long its answers are. Keep the text as it is or change it: only you can.</p>'+
      '<textarea id=onb_dir rows=8></textarea>'+
      '<div class=row style="margin-top:8px"><button type=button id=onb_dirsave>Save</button><button type=button id=onb_dirreset>Revert to default</button><span class=hint id=onb_dirmsg></span></div>';
    if(s.id==='name')return '<label>Device name</label>'+
      '<div class=row><input id=onb_name placeholder="Nimbus"><button type=button id=onb_namesave>Save</button></div>'+
      '<span class=hint id=onb_namemsg></span>'+
      '<p class=hint>Shown on the display, the network, and the setup Wi-Fi. Applies after the next restart.</p>';
    if(s.id==='done')return '<p class=hint id=onb_done_head>Checking setup…</p>'+
      '<div class=hint id=onb_summary></div>';
    return '';
  }
)====="
  // Steps with nothing to offer right now: voice without a voice-capable provider,
  // and the assistant's extras once Notifier is chosen (Wi-Fi and the page go off).
R"=====(
  function skipped(s){
    if(pendingMode===0&&(s.id==='telegram'||s.id==='voice'||s.id==='directive'))return true;
    return s.id==='voice'&&!voiceCap;
  }
  function render(){
)====="
    // Move past a skipped step in the direction of travel, so Back is never bounced
    // forward again by a step that skips itself.
R"=====(
    while(skipped(STEPS[idx])&&idx+dir>=0&&idx+dir<STEPS.length)idx+=dir;
    const s=STEPS[idx];
    el('onbTitle').textContent=s.t;el('onbov').scrollTop=0;
    el('onbDots').innerHTML=STEPS.map((x,i)=>'<span style="width:9px;height:9px;border-radius:50%;background:'+(i===idx?'var(--teal)':i<idx?'var(--ok)':'var(--line2)')+'"></span>').join('');
    el('onbBody').innerHTML=bodyHtml(s);
    el('onbBack').style.visibility=idx>0?'visible':'hidden';
    el('onbSkip').style.display=s.skip?'':'none';
    el('onbNext').textContent=s.id==='done'?'Finish':'Next';
    msg('');typed=kept='';
    wire(s);
  }
  function go(d){ late=0;dir=d;idx=Math.max(0,Math.min(idx+d,STEPS.length-1));rememberStep();render(); }
  const next=()=>go(1);
)====="
  // What was typed on a step and is not saved yet: Next presses that step's own Save and says so. A box filled by the
  // page (the directive) does not count. The Wi-Fi and provider steps have no Skip: there it is pressed once, and the
  // next tap goes on. The same words for another network or provider count again (onb_ssid, onb_prov).
  // kept: the box's text a save has stored (E2-WIZ650), so words changed while the save ran still
  // count. A Save button is disabled while its save runs (a key's with its check), and only then does the last line say
  // "Saving": every answer clears it. A tap while one runs presses nothing: the words in the box may be new ones, and they
  // still count. With nothing typed (the voice step has no box) it waits only where Skip is, so that a refusal is told on its
  // step (E2-FIX651). w: the directive is not read yet.
R"=====(
  const TYPED={wifi:['onb_pass','onb_wifisave'],provider:['onb_key','onb_provsave'],timezone:['onb_tzother','onb_tzsave'],
    telegram:['onb_tg','onb_tgsave'],directive:['onb_dir','onb_dirsave'],name:['onb_name','onb_namesave'],voice:[0,'onb_voicesave']};
  let typed='',kept='';
  el('onbBody').addEventListener('input',e=>{const t=TYPED[STEPS[idx].id];if(t&&(t[0]===e.target.id||/^onb_(ssid|prov)$/.test(e.target.id))){typed=t[0];kept='';}});
  function takesAlong(s){
    const t=TYPED[s.id];if(!t)return false;
    const b=el(t[1]),w=b.dataset.wait,or=s.skip?', or Skip.':'.',x=typed===t[0]&&el(t[0]).value.trim(),v=x&&x!==kept;
    if(b.disabled&&!w&&(v||s.skip)){msg('The last save is still running. Tap Next again when it is done'+or);return true;}
    if(!v)return false;
    if(w){msg(w+' Tap Next again in a moment, or Skip.');return true;}
    if(!s.skip)typed='';
    b.click();msg(b.disabled?'Saving what you typed. Tap Next again when it is saved'+or:'');
    return true;
  }
)====="
  // The monthly spend ceiling as it really stands (QW5): the 20 USD line used to
  // show whether or not the ceiling was in force.
R"=====(
  function ceilingLine(sp){
    if(!sp)return '';
    if(sp.active===false)return 'Monthly spend ceiling: off'+((sp.providers&&sp.providers.length)?'. Your per-provider limits apply instead (under Spending)':' (turn it on under Spending)');
    if(!sp.limitCents)return '';
    const amt=_usd(sp.limitCents,false)+' across all providers';
    if(sp.loaded===false)return 'Monthly spend ceiling: '+amt+'. It starts counting once the device clock has synced with the internet, usually within a minute of joining Wi-Fi';
    return 'Monthly spend ceiling: '+amt+' (change it under Spending)';
  }
)====="
  // Long-term memory needs an embeddings key; the device picks a keyed provider
  // that can embed (Cumulo Nimbus, OpenAI or Mistral). Say plainly when none can.
R"=====(
  function memLine(cb){
    fetch('/api/mem/stats').then(cardJson).then(m=>{   // busy: no line rather than a wrong one
      const prov=m&&m.embed&&m.embed.provider;
      cb(m&&m.embedAvailable?'Long-term memory: on, through '+esc(PROVLBL[prov]||prov)+'.'
        :'Long-term memory needs a Cumulo Nimbus, OpenAI or Mistral key (Anthropic and Z.ai can\'t create the embeddings it uses). Chat works without it; add one later under AI.');
    }).catch(()=>cb(''));
  }
  function showMem(){memLine(t=>{const mm=el('onb_memmsg');if(mm)mm.innerHTML=t;});}
)====="
  // The device's own defaults line when the ceiling it promises is in force (the
  // structured spend.active / spend.loaded say so); otherwise the page's own line,
  // never an edit of the device's sentence.
R"=====(
  function defaultsHtml(st){
    const sp=st.spend;
    if(!sp||(sp.active!==false&&sp.loaded!==false))return esc(st.setupDefaults);
    return 'Each provider starts on cost-conscious default models (change them under AI). '+ceilingLine(sp)+'.';
  }
  function wireProvider(){
)====="
    // Per-provider setup guidance, updated as the selection changes.
R"=====(
    const pv=el('onb_prov'),pg=el('onb_provguide'),k=el('onb_key');
    const offline=location.hostname==='192.168.4.1';   // still on the setup network: no internet here
    const G={cumulo:'Cumulo Nimbus (recommended): one key and one prepaid balance for every AI service, voice included. At app.cumulo-nimbus.ai, add credit under Credits, then create a key under API keys.',
      anthropic:'Anthropic: sign up at platform.claude.com, add credit, then create an API key. Text only: no voice on the device, and long-term memory needs a second key (Cumulo Nimbus, OpenAI or Mistral).',
      openai:'OpenAI: sign up at platform.openai.com, add credit under Billing, then create a key under API keys.',
      mistral:'Mistral: free to try. Sign up at console.mistral.ai and create an API key. It also powers voice on the device.',
      zai:'Z.ai: sign up at z.ai, add credit, then create an API key. Conversation and tools only: long-term memory needs a second key (Cumulo Nimbus, OpenAI or Mistral).'};
    const PH={cumulo:'cumulo_sk_…',anthropic:'sk-ant-…',openai:'sk-…'};
    const how=[].slice.call(el('onb_how').children),upd=()=>{const cu=pv.value==='cumulo';
      how.forEach(b=>b.setAttribute('aria-pressed',b.classList.toggle('on',(b.dataset.c==='1')===cu)));
      el('onb_which').style.display=pv.style.display=cu?'none':'';
      pg.textContent=(G[pv.value]||'')+(offline?' This setup network has no internet: get the key on another device if you do not have it yet.':'');
      k.placeholder=PH[pv.value]||('Paste your '+(PROVLBL[pv.value]||'')+' API key');};
    how.forEach(b=>b.onclick=()=>{const cu=b.dataset.c==='1';if(cu===(pv.value==='cumulo'))return;pv.value=cu?'cumulo':'anthropic';pv.dispatchEvent(new Event('change',{bubbles:true}));});
    pv.onchange=upd;upd();
    el('onb_provsave').onclick=doProvider;
)====="
    // Resume: a provider verified before a reload or a restart counts (the field was
    // cleared, and the key is never shown again).
R"=====(
    fetch('/api/state').then(r=>r.json()).then(st=>{
      const d=el('onb_defaults'),pm=el('onb_provmsg');
      if(st.provVerified&&pm&&!pm.textContent){provOk=true;pm.textContent='A provider is already verified. Continue, or add another key.';showMem();}
      if(d&&st.setupDefaults)d.innerHTML=defaultsHtml(st);
    }).catch(()=>{});
  }
)====="
  // The confirm line for a saved zone, from the device's clock (c) once it applies.
R"=====(
  function tzConfirmText(label,c,compare){
    if(!c||!c.synced)return 'Saved: '+label+'. The device shows its local time once its clock syncs with the internet.';
    if(!compare||tzMatchesBrowser(c))return 'Saved: '+label+'. Device time is '+c.local.slice(11)+(compare?', the same as this computer.':'.');
    return 'Saved, but the device shows '+c.local.slice(11)+' while this computer shows '+_tzLocalStr(c.epoch*1000).slice(11)+'. Choose your zone below.';
  }
  function wireTimezone(){
    const tz=tzFromBrowser(), det=el('onb_tzdetect'), m=el('onb_tzmsg');
    const say=t=>{const e=el('onb_tzmsg');if(e)e.textContent=t;};
)====="
    // The device applies a new zone on its assistant task, a moment after the save:
    // read its clock until it shows this computer's time (or 10 s pass).
R"=====(
    const confirmTz=(label,compare,n)=>setTimeout(()=>fetch('/api/state').then(r=>r.json()).then(st=>{
      const c=st&&st.clock;
      if(compare&&c&&c.synced&&!tzMatchesBrowser(c)&&n<8)return confirmTz(label,compare,n+1);
      say(tzConfirmText(label,c,compare));
    }).catch(()=>say('Saved: '+label+'.')),1250);
    const save=(posix,label,compare)=>{const b=el('onb_tzsave'),u=el('onb_tzuse'),v=el('onb_tzother').value.trim();say('Saving…');u.disabled=b.disabled=true;
      apply({devTz:posix}).then(ok=>{u.disabled=b.disabled=false;msg('',b);
        if(!ok){told(m,notSaved(),'Timezone');return;}
        kept=v;tzSet=label;confirmTz(label,compare,0);
      });};
    if(tz){det.innerHTML='This computer is set to <b>'+esc(tz.iana||'an unnamed zone')+'</b> (device format: '+esc(tz.posix)+').';
      el('onb_tzuse').onclick=()=>save(tz.posix,tz.iana||tz.posix,true);}
    else{det.textContent='This browser does not report a timezone. Choose yours below.';el('onb_tzuse').style.display='none';}
    el('onb_tzsave').onclick=()=>{const v=el('onb_tzother').value.trim();
      if(!v){m.textContent='Pick or type a timezone first.';return;}
)====="
      // A zone name like Europe/London is not the device's format: use the detected
      // rule when it names this computer's zone, else ask for the POSIX form.
R"=====(
      if(v.indexOf('/')>0&&!/[0-9]/.test(v)){
        if(tz&&tz.iana===v)return save(tz.posix,v,true);
        m.textContent=v+' is a zone name, and the device needs its rule (POSIX form, like GMT0BST,M3.5.0/1,M10.5.0). Pick a suggestion from the list, or use this computer\'s zone above.';
        return;}
      save(v,v,false);};
  }
  function wireMode(){
    [...document.querySelectorAll('.onbmb')].forEach(b=>{
      b.classList.toggle('on',+b.dataset.m===(pendingMode!==null?pendingMode:curMode));
      b.onclick=()=>{const m=+b.dataset.m;
        if(m!==0||curMode===0){pendingMode=m;render();return;}
)====="
        // Notifier switches Wi-Fi and this page off: confirm before choosing it.
R"=====(
        uiConfirm('Use Notifier?\n\nWhen you finish, the'+TO_NOTIFIER,{ok:'Use Notifier'})
          .then(go=>{if(go){pendingMode=0;render();}});};
    });
  }
  function wireTelegram(){
    el('onb_tgsave').onclick=()=>{const i=el('onb_tg'),v=i.value.trim(),m=el('onb_tgmsg'),b=el('onb_tgsave');
      if(!v){m.textContent='Enter a token first.';return;}
      const wrong=slotError('tgToken',v);
      if(wrong){m.textContent=wrong;return;}
      b.disabled=true;m.textContent='Saving & verifying…';
      orchApply({tgToken:v}).then(ok=>{
        if(!ok){b.disabled=false;msg('',b);told(m,notSaved(),'Telegram');return;}
        runVerify('telegram',t=>{m.textContent=t;},(o,st)=>{b.disabled=false;msg('',b);if(b.isConnected)kept=v;
          if(o.ok){if(i.value.trim()===v)i.value='';m.textContent='Verified ✓'+(st&&st.bot?' Connected to @'+st.bot+'.':'')+' Message the bot once from your own account, then approve yourself under Connected apps > Telegram.';}
          else m.textContent=st&&st.verify===0?'Telegram rejected this token. Copy it again from @BotFather (the whole line after "Use this token").':o.txt;},true);
      });};
  }
  function wireVoice(){
)====="
    // Mistral, OpenAI and Cumulo Nimbus do voice. Offer ONLY the provider the owner
    // verified; without one this step is skipped (skipped(): nothing here would work).
R"=====(
    const cap=voiceCap, lbl=PROVLBL[cap]||cap;
    el('onb_stt').innerHTML='<option value='+cap+'>'+lbl+'</option>';
    el('onb_tts').innerHTML='<option value='+cap+'>'+lbl+'</option>';
    const m=el('onb_voicemsg'),b=el('onb_voicesave');
    b.onclick=()=>{b.disabled=true;orchApply({sttProv:cap,ttsProv:cap})
      .then(ok=>{b.disabled=false;msg('',b);told(m,ok?'Saved ✓':notSaved(),!ok&&'Voice');});};
  }
  function wireDirective(){
)====="
    // Pre-fill the shipped default from the server (single source); keeping it is
    // the zero-effort path - just click Next. Editing + Save persists an override.
    // Until the device has told its text, Save and Revert wait and the step says so: an
    // empty box that is saved erases the stored directive (E2-FIX651). A box that is empty
    // when the text comes takes it, also when a letter was typed there and deleted; words typed before it comes stay.
R"=====(
    const ta=el('onb_dir'),m=el('onb_dirmsg'),b=el('onb_dirsave'),rv=el('onb_dirreset');let def='',mx=1500;
    const wait=t=>{b.disabled=rv.disabled=!!t;b.dataset.wait=m.textContent=t;};
    const read=()=>fetch('/api/orch').then(jok).then(d=>{if(!b.isConnected)return;def=d.directiveDefault||'';mx=d.directiveMax||1500;wait('');msg('');
      if(!typed||!ta.value.trim()){typed='';ta.value=(d.directive&&d.directive.length)?d.directive:def;}})
      .catch(()=>{wait('Couldn\'t read the current instructions. Trying again…');setTimeout(()=>{if(b.isConnected)read();},3000);});
    wait('Reading the current instructions…');read();
    b.onclick=()=>{const v=ta.value;
      if(v.length>mx){m.textContent='Too long - keep it under '+mx+' characters.';return;}
      b.disabled=true;
      orchApply({sysPrompt:v}).then(ok=>{b.disabled=false;msg('',b);if(ok)kept=v.trim();told(m,ok?'Saved ✓':notSaved(),!ok&&'Standing instructions');});};
    rv.onclick=()=>{typed='';ta.value=def;m.textContent='Reverted to default - Save to keep, or just continue.';};
  }
  function wireDisplay(){
)====="
    // The display is a color touch panel; a unit whose stored setting still
    // reads the deprecated value is set to its touch panel here so its own
    // screen can render. Then the 180-degree flip for upside-down mounts
    // applies live.
R"=====(
    if(bootDisp!=='tft'){orchApply({scrModel:'tft'}).then(ok=>{if(ok)dispSel='tft';});}
    const fl=el('onb_flip'),m=el('onb_dispmsg');
    if(fl){fl.onchange=()=>{const fd=new FormData();fd.append('scrFlip',fl.checked?'1':'0');
      fetch('/api/config',{method:'POST',body:fd}).then(jok)
        .then(()=>told(m,fl.checked?'Flipped - applied.':'Normal - applied.'))
        .catch(e=>told(m,saveFailText(e,'Couldn\'t save - try again.'),'Display'));};}
  }
  function tzLine(st){
    if(!st||!st.clock)return '';
    if(!st.clock.tz)return 'UTC (not set: '+(PHONE.matches?'Settings > Name and connection':'Device > Mode & identity')+' > Timezone)';
    return tzSet||st.clock.tz;
  }
  function wireDone(){
)====="
    // Derive the summary from LIVE server state, not page-load-local flags: wifiOk
    // resets across the setup-AP -> LAN handoff (the page reloads on the new IP), so
    // a client flag would claim "not connected" while browsing over that Wi-Fi
    // (CUM-233). The headline is conditional on the same live truth.
R"=====(
    let memTxt='';
    const paint=(st)=>{
      const wifi=st?!!st.sta:wifiOk, prov=st?!!st.provVerified:provOk;
      const mn=pendingMode!==null?pendingMode:(st?(st.mode?1:0):curMode);
      el('onb_done_head').textContent=(wifi&&prov)
        ? 'You’re ready - Wi-Fi is connected and your provider is verified. Click Finish to open the dashboard.'
        : 'Almost there - complete the Wi-Fi and provider steps, then finish.';
      const tz=tzLine(st), ceil=ceilingLine(st&&st.spend);
      el('onb_summary').innerHTML='&bull; Wi-Fi: '+(wifi?'connected':'not connected')+'<br>&bull; Provider: '+(prov?'verified':'not verified')+'<br>&bull; Mode: '+(mn?'Orchestrator':'Notifier')+
        (tz?'<br>&bull; Timezone: '+esc(tz):'')+
        (memTxt?'<br>&bull; '+memTxt:'')+
        (ceil?'<br>&bull; '+ceil:'')+
        (dispChanged()?'<br>&bull; Display: touch screen - the device restarts when you finish to apply it':'');
    };
    paint(null);
)====="
    // Paint from live state only; do NOT mutate the wizard-scoped wifiOk/provOk here -
    // a transient false would wrongly re-arm the Back-step advance gates. Finish is
    // server-authoritative regardless.
R"=====(
    let last=null;
    fetch('/api/state').then(r=>r.json()).then(st=>{last=st;paint(st);}).catch(()=>{});
    memLine(t=>{memTxt=t;paint(last);});
  }
  function wireWifi(){
    el('onb_scan').onclick=doScan;
    el('onb_wifisave').onclick=doWifi;
    refreshWifiState();
  }
  function wireName(){
    const m=el('onb_namemsg'),b=el('onb_namesave');
    b.onclick=()=>{const v=el('onb_name').value.trim();if(!v){m.textContent='Enter a name.';return;}
      b.disabled=true;
      apply({devName:v}).then(ok=>{b.disabled=false;msg('',b);if(ok)kept=v;told(m,ok?'Saved ✓ (applies after restart)':notSaved(),!ok&&'Device name');});};
  }
  const WIRE={display:wireDisplay,wifi:wireWifi,provider:wireProvider,timezone:wireTimezone,mode:wireMode,
    telegram:wireTelegram,voice:wireVoice,directive:wireDirective,name:wireName,done:wireDone};
  function wire(s){if(WIRE[s.id])WIRE[s.id]();}
  function doScan(){
    if(scanTimer)return; const b=el('onb_scan'); b.disabled=true; let left=12;
    const nets=el('onb_nets'); nets.textContent='Scanning…';
    const stop=t=>{clearInterval(scanTimer);scanTimer=null;if(b)b.disabled=false;if(t)nets.textContent=t;};
    const poll=()=>fetch('/scan').then(r=>r.json()).then(d=>{
      if(d.scanning){if(--left<=0)return stop('Scan timed out - try again.');return;}
      if(d.error)return stop(d.error);   // same gap as the Settings scan - say what happened
      stop('');
)====="
      // Dedup by SSID keeping the strongest (dual-AP networks report the same name
      // twice at different RSSI) - like every phone's Wi-Fi list (CUM-233). Hidden
      // ('') SSIDs are all kept. seen has NO prototype so an SSID named "constructor"
      // / "__proto__" / "toString" is not spuriously seen before insertion.
R"=====(
      const seen=Object.create(null);
      const list=(d.networks||[]).sort((a,b)=>b.rssi-a.rssi).filter(n=>{const k=n.ssid||'';if(!k)return true;if(seen[k])return false;seen[k]=1;return true;});
      if(!list.length){nets.textContent='No networks found.';return;}
      nets.innerHTML=''; list.forEach(n=>{const e=document.createElement('div');e.className='net';
        e.innerHTML='<span>'+esc(n.ssid||'(hidden)')+(n.enc?' 🔒':'')+'</span><span class=bars>'+n.rssi+' dBm</span>';
        e.onclick=()=>{el('onb_ssid').value=n.ssid;typed='onb_pass';kept='';el('onb_pass').focus();};nets.appendChild(e);});
    }).catch(()=>{if(--left<=0)stop('Scan failed - device unreachable.');});
    poll();scanTimer=setInterval(poll,2500);
  }
)====="
  // Joined while another step is on the screen (no c): this step takes it up when it is there again.
R"=====(
  function doWifi(){
    const ssid=el('onb_ssid').value,pass=el('onb_pass').value,m=el('onb_wifimsg');
    if(!ssid){m.textContent='Enter a network name.';return;}
    const b=el('onb_wifisave');b.disabled=true;m.textContent='Saving…';
    fetch('/savewifi',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
      body:'ssid='+encodeURIComponent(ssid)+'&pass='+encodeURIComponent(pass)})
    .then(jok).then(()=>{
      let left=12; m.textContent='Joining "'+ssid+'"…';
)====="
// E2-OWN1 (second read): merged ticks can answer together; the outcome is taken once
R"=====(
      let over=false;
      const w=setInterval(()=>fetch('/api/state').then(r=>r.json()).then(st=>{
        if(over)return;
        if(st.sta&&st.staIp){over=true;clearInterval(w);wifiOk=true;const c=el('onb_wifisave');if(!c)return;
          if(typed==='onb_pass'&&el('onb_ssid').value===ssid)kept=pass.trim();msg('');
          if(st.scrModel==='tft')beginWifiHandoff(st,c,ssid);
          else{b.disabled=false;el('onb_wifimsg').textContent='Connected: '+st.staIp;}}
        else if(--left<=0){over=true;clearInterval(w);b.disabled=false;msg('',b);told(m,'Not connected after 30 s - check the password.','Wi-Fi');}
      }).catch(()=>{if(!over&&--left<=0){over=true;clearInterval(w);b.disabled=false;msg('',b);told(m,'Device unreachable - rejoin its setup network and try again.','Wi-Fi');}}),2500);
    }).catch(e=>{b.disabled=false;msg('',b);told(m,saveFailText(e,'Save failed - try again.'),'Wi-Fi');});
  }
  function beginWifiHandoff(st,b,ssid){
    if(handoffProbe)return;
)====="
    // Already on the device's LAN origin - the handoff has happened. Re-firing it
    // (e.g. navigating Back to the Wi-Fi step) would POST /api/wifi/handoff again
    // and bounce the user straight back to the provider step, making the Wi-Fi
    // step unreachable on TFT boards. Nothing to do here.
R"=====(
    if(location.hostname===st.staIp){const m=el('onb_wifimsg');b.disabled=false;if(m)m.textContent='Connected: '+st.staIp;return;}
    const tok=nimbusTok(),dest=new URL('http://'+st.staIp+'/');
    dest.searchParams.set('t',tok);dest.searchParams.set('onboard','provider');
    const url=dest.toString(),box=el('onb_handoff');
    b.disabled=true;el('onb_wifimsg').textContent='Joined "'+ssid+'".';
    box.style.display='';
    box.innerHTML='<b>Switching to your Wi-Fi…</b><br>Nimbus now closes this setup network. This phone or computer should rejoin <b>'+esc(ssid)+'</b> automatically. Setup will continue at <a id=onb_handoff_link></a> - keep this page open.';
    const link=el('onb_handoff_link');link.href=url;link.textContent='http://'+st.staIp;

)====="
    // An image is a header-free cross-origin reachability probe. Start only after
    // the AP-drop grace so a response via the AP cannot trigger a premature move;
    // once the host rejoins its normal Wi-Fi, the exact-IP logo loads and we carry
    // the token + next wizard step into that new browser origin.
R"=====(
    const probeAfter=delay=>{
      handoffProbe=setTimeout(function tryLan(){
        const img=new Image();let settled=false;
        img.onload=()=>{if(settled)return;settled=true;location.assign(url);};
        img.onerror=()=>{if(settled)return;settled=true;handoffProbe=setTimeout(tryLan,1500);};
        img.src='http://'+st.staIp+'/logo.svg?handoff='+Date.now();
      },delay);
    };
    handoffProbe=1;msg('');
    fetch('/api/wifi/handoff',{method:'POST'})
      .then(r=>r.ok?r.json():Promise.reject(r.status))
      .then(d=>probeAfter((d.dropInMs||4000)+1200))
)====="
      // The device has a 20 s fallback teardown even if acknowledgement failed.
      // Keep the exact-IP link visible and begin probing after that fallback.
R"=====(
      .catch(()=>probeAfter(21200));
  }
  function refreshWifiState(){fetch('/api/state').then(r=>r.json()).then(st=>{if(st.sta&&st.staIp){wifiOk=true;const m=el('onb_wifimsg');
      if(st.scrModel==='tft')beginWifiHandoff(st,el('onb_wifisave'),'your Wi-Fi');
      else if(m)m.textContent='Already connected: '+st.staIp;}}).catch(()=>{});}
  const provOut=t=>{const e=el('onb_provmsg');if(e)e.textContent=t;};   // null-safe: the step may be gone
  function provVerified(p,key){
    provOk=true;
    if(VOICED.includes(p))voiceCap=voiceCap||p;
    const k=el('onb_key');if(k){if(k.value.trim()===key)k.value='';msg('');}
    showMem();
  }
)====="
  // Check provider p (its key is saved): show the outcome in plain words. lead is the
  // sentence that says the key was moved to its provider, kept in front of the result.
  // key: the one that is checked, '' for a stored one the box does not show; only that one is emptied (provVerified).
  // Another provider chosen meanwhile: the verdict is not on that one, and the key in the box still counts for it.
  // b is {} when Back took the step away while the key was saved.
R"=====(
  function verifyProvider(p,lead,afterSave,key){
    const b=el('onb_provsave')||{},out=t=>provOut(lead+t);
    b.disabled=true;out('Verifying…');
    runVerify(p,out,(o,st)=>{b.disabled=false;msg('',b);if(b.isConnected&&el('onb_prov').value===p)kept=key;out(o.txt);
      if(o.ok)provVerified(p,key);
)====="
      // A low-memory deferral retries by itself, and a slow check is still running:
      // keep watching, so the page continues when the verdict lands.
R"=====(
      else if(o.wait)watchVerdict(p,out,0,st?st.vts:0,key);},afterSave);
  }
  function watchVerdict(p,out,n,lastVts,key){
    if(n>40||provOk)return;
    setTimeout(()=>fetch('/api/orch').then(r=>r.json()).then(d=>{const st=vfyState(d,p);
      if(st&&st.verify===1){out('Verified ✓');provVerified(p,key);return;}
)====="
      // A new verdict that is not another deferral is the answer: say it and stop.
R"=====(
      if(st&&st.vts&&st.vts!==lastVts&&st.vfyReason!=='low-memory'){out(vfyOutcome(p,st).txt);return;}
      watchVerdict(p,out,n+1,st?st.vts:lastVts,key);},()=>watchVerdict(p,out,n+1,lastVts,key)),4000);
  }
  function doProvider(){
    const sel=el('onb_prov'),key=el('onb_key').value.trim();
    let p=sel.value;
    if(!key){
)====="
      // A key saved before a reload or restart is checked as it is (never shown again).
R"=====(
      fetch('/api/orch').then(r=>r.json()).then(d=>{const pv=d.providers&&d.providers[p];
        if(pv&&pv.hasKey)verifyProvider(p,'',false,'');else provOut('Paste an API key.');},()=>provOut('Paste an API key.'));
      return;}
    const home=keyHome(key), not=notProviderKeyText(home);
    if(not){provOut(not);return;}
    let lead='';
    const choose=h=>{p=h;sel.value=h;if(sel.onchange)sel.onchange();};
    if(home&&home!==p&&PROVNOUN[home]&&keyHomeSure(key)){
)====="
      // A key whose published prefix names its provider: save it there.
R"=====(
      lead='That is '+PROVNOUN[home]+', so it is saved under '+PROVLBL[home]+'. ';
      choose(home);
    } else if(home&&home!==p&&PROVNOUN[home]&&p==='cumulo'){
)====="
      // A shape alone (Mistral, Z.ai, an unfamiliar sk- key) is only a guess: point at
      // the provider, never move a key on a guess. Under another provider the owner's
      // choice stands and that provider's check gives the verdict.
R"=====(
      choose(home);
      provOut('That looks like '+PROVNOUN[home]+'. '+PROVLBL[home]+' is now selected above: tap Save & Verify again.');return;
    } else if(p==='cumulo'&&home!=='cumulo'){
      provOut('That is not a Cumulo Nimbus key: those start with cumulo_sk_. Choose the provider your key comes from above.');return;}
    const b=el('onb_provsave'),m=el('onb_provmsg');b.disabled=true;provOut(lead+'Saving…');
    const body={};body[keyField(p)]=key;
    orchApply(body).then(ok=>{
      if(ok===false){b.disabled=false;msg('',b);told(m,(b.isConnected?lead:'')+notSaved(),'Provider key');return;}
      verifyProvider(p,lead,true,key);
    });
  }
  function finish(){
    const b=el('onbNext');b.disabled=true;msg('Finishing…');
    fetch('/api/onboard/complete',{method:'POST'}).then(jok)
    .then(res=>{
      try{localStorage.removeItem(stepKey());localStorage.setItem('nimbusJustOnboarded','1');}catch(e){_quiet(e);}
      const mn=pendingMode!==null?pendingMode:curMode;
)====="
      // The server decides whether the display change needs a restart (stored
      // panel vs the driver bound at boot) - robust to the TFT Wi-Fi handoff
      // reloading this page, which would lose a client-side dispChanged().
R"=====(
      const needDisplayRestart=res&&res.restart===true;
      if(pendingMode!==null&&pendingMode!==curMode){
)====="
        // The mode switch reboots the device, which also applies a display change.
R"=====(
        msg('Setup complete - switching mode and restarting…');
        apply({mode:mn}).then(()=>setTimeout(()=>location.reload(),4000));
      } else if(needDisplayRestart){
        msg('Setup complete - restarting to apply the display…');
        fetch('/api/onboard/restart',{method:'POST'}).catch(()=>{});
        setTimeout(()=>location.reload(),6000);
      } else { location.reload(); }
    }).catch(e=>{b.disabled=false;
      msg(e instanceof TypeError?'Couldn\'t reach the device. Check that this phone is on the same Wi-Fi, then press Finish again.'
        :e===409?'Couldn\'t finish: complete the Wi-Fi and provider steps.':saveFailText(e,'Couldn\'t finish. Try again.'));});
  }
  el('onbBack').onclick=()=>{if(idx>0)go(-1);};
  el('onbSkip').onclick=()=>next();
  el('onbNext').onclick=()=>{
    const s=STEPS[idx];
    if(s.id==='done')return finish();
    if(s.id==='wifi'&&handoffProbe){msg('Switching Wi-Fi - keep this page open until it continues.');return;}
    if(takesAlong(s))return;
    if(s.id==='wifi'&&!wifiOk){msg('Connect to Wi-Fi to continue.');return;}
    if(s.id==='provider'&&!provOk){msg('Add and verify a provider key to continue.');return;}
    next();
  };
)====="
  // Where to (re)start: the handoff's deep link, else this device's saved step,
  // never past a required step that is not done (a reload, a restart, a factory
  // reset or another device all land on the first step still to do).
R"=====(
  function startIdx(st){
    const q=new URLSearchParams(location.search);
    let i=stepIdx(q.get('onboard')||'');
    if(q.has('onboard')){q.delete('onboard');try{history.replaceState(null,'',location.pathname+(q.toString()?'?'+q:''));}catch(e){_quiet(e);}}
    if(i<0)i=savedStep();
    if(i<0)return 0;
    if(!(st.sta&&st.staIp))i=Math.min(i,stepIdx('wifi'));
    if(!st.provVerified)i=Math.min(i,stepIdx('provider'));
    return i;
  }
)====="
  // Kick off: only when we have a token (a fresh AP device gets one via /?t=).
R"=====(
  function maybeStart(){
    if(!nimbusTok())return;
    fetch('/api/state').then(r=>r.json()).then(s=>{curMode=s.mode||0;bootDisp=s.scrModel||'tft';ring=s.hasRing!==false;if(!s.needsOnboarding)return;
)====="
      // Resume: the required gates and the voice step's provider come from the device.
R"=====(
      wifiOk=!!(s.sta&&s.staIp);provOk=!!s.provVerified;
      idx=startIdx(s);
      const begin=()=>{rememberStep();show();};
      if(!provOk)return begin();
      fetch('/api/orch').then(r=>r.json()).then(d=>{const pv=d.providers||{};
        voiceCap=VOICED.find(p=>pv[p]&&pv[p].verify===1)||'';}).catch(()=>{}).then(begin);
    }).catch(()=>{});
  }
  if(document.readyState==='loading')document.addEventListener('DOMContentLoaded',maybeStart);else maybeStart();
})();
</script>
)=====";
