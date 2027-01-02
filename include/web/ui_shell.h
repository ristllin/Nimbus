#pragma once
#include <Arduino.h>

// ui_shell - page head, the Command Center design system, and the sidebar shell
// (Phase 3 C1: the mockup design - scratchpad/mock_v2.html / docs/webui-prd.md -
// applied to the REAL wired page). Desktop: fixed left sidebar (brand + mode
// switch + 8-area nav). Phone: the same nav docks as a bottom tab bar. Every
// legacy class the JS builds against (.sec .info .badge .vfy .provrow .net .bars
// .memv .warnbox .tiles/.tile .modeswitch …) is restyled here, not renamed, so
// ui_js.h keeps working unchanged. Fragment order lives in web_pages.h;
// tools/webui_concat_check.py guards the concatenation.

static const char UI_SHELL[] PROGMEM = R"=====(<!doctype html>
<html class=authlock>
<meta name=viewport content="width=device-width,initial-scale=1">
<meta charset=utf-8>
<title>Nimbus</title>
<link rel=icon type="image/svg+xml" href=/logo.svg>
<style>
:root{color-scheme:dark;
--bg:#141518;--raise:#1c1e23;--raise2:#232630;--raise3:#2a2e37;
--line:#2a2d36;--line2:#363b46;
--ink:#eceef2;--ink2:#a7adba;--ink3:#8790a0;
--teal:#5ad6c4;--teal-d:#2ea394;--teal-soft:rgba(90,214,196,.12);
--amber:#f0b45a;--amber-soft:rgba(240,180,90,.13);
--warm:#f0947a;--warm-soft:rgba(240,148,122,.12);
--ok:#63d19a;--warn:#eab54a;--crit:#f0687a;--info:#6cb8ff;
--mono:ui-monospace,"SF Mono",Menlo,Consolas,monospace;
--shadow:0 1px 0 rgba(255,255,255,.02),0 10px 34px rgba(0,0,0,.30);
}
*{box-sizing:border-box}
html,body{overflow-x:hidden}
/* Fluid, centered content column that caps at 1,280 px (CUM-25). The fixed
   sidebar sits at the viewport's left edge; the content box centers in the space
   beside it and stops growing at 1,280 px on wide screens. */
body{font-family:system-ui,-apple-system,"Segoe UI",Roboto,Arial,sans-serif;background:var(--bg);color:var(--ink);
margin:0 auto;padding:20px 30px 40px 254px;max-width:1280px;font-size:14.5px;line-height:1.55;-webkit-font-smoothing:antialiased}
/* Robust anti-overflow: long URLs/JSON/code + wide content can never push the page
   sideways. Break within any element; scroll wide code/tables inside their own box. */
code,.memv,#idToken,#cxToken,#btMac{overflow-wrap:anywhere;word-break:break-word}
pre{max-width:100%;white-space:pre-wrap;overflow-wrap:anywhere}
.sec,.provrow,.setbody,.tile,.info{min-width:0;overflow-wrap:anywhere}
.sec table,.setbody table{table-layout:fixed;width:100%}
.sec td,.setbody td{overflow-wrap:anywhere}
.sec pre,.setbody pre{overflow-x:auto}
/* Flex rows: children default to min-width:auto and REFUSE to shrink below their
   content, which is what shoves a long <code>/<textarea> past the border. Letting
   every flex child shrink to 0 makes the wrap rules above actually take effect -
   the structural guarantee so no single component can ever push the page sideways. */
.row{min-width:0;flex-wrap:wrap}.row>*{min-width:0;max-width:100%}
p code{overflow-wrap:anywhere;word-break:break-word}
/* Pane entry: a subtle rise on tab switch (mock parity) - panes toggle display in JS,
   so the animation re-fires each time one is shown. Respects reduced-motion. */
@keyframes rise{from{opacity:0;transform:translateY(6px)}to{opacity:1;transform:none}}
.pane{animation:rise .24s ease}
@media(prefers-reduced-motion:reduce){.pane{animation:none}}
h1{color:var(--teal);font-size:18px}
h2{color:var(--ink);font-size:14.5px;margin:0 0 8px;font-weight:650}
a{color:var(--teal);text-decoration:none}
label{font-size:12px;color:var(--ink3);display:block;margin-top:12px;font-weight:600;text-transform:uppercase;letter-spacing:.04em}
input,select,textarea{width:100%;box-sizing:border-box;padding:9px 11px;margin:4px 0;border-radius:10px;border:1px solid var(--line2);background:var(--raise2);color:var(--ink);font-size:14px;font-family:inherit}
/* Checkboxes and radios are controls, not fields: keep them at their natural size
   so the box sits left of its label. A full-width checkbox centers its glyph and
   drops the label to the next line, which looked broken on the Safety tab (CUM-214). */
input[type=checkbox],input[type=radio]{width:auto;margin:0;accent-color:var(--teal)}
input:focus,select:focus,textarea:focus{outline:2px solid var(--teal-soft);border-color:var(--teal)}
button{padding:8px 14px;border:0;border-radius:10px;background:var(--teal);color:#052420;font-weight:650;font-size:13.5px;cursor:pointer}
button:hover{filter:brightness(1.06)}
.memv{background:var(--raise2);border:1px solid var(--line);border-radius:10px;padding:10px;font-size:12px;white-space:pre-wrap;word-break:break-word;color:var(--ink2);min-height:2em;font-family:var(--mono)}
.vfy{margin-left:8px}.vfy.ok{background:rgba(99,209,154,.14);color:var(--ok)}.vfy.bad{background:rgba(240,104,122,.14);color:var(--crit)}.vfy.unk{background:var(--raise3);color:var(--ink2)}.vfy.warn{background:rgba(224,184,112,.14);color:#e0b870}
.provrow{border-top:1px solid var(--line);padding-top:12px;margin-top:12px}
.provhead{display:flex;align-items:center;gap:8px}
table{width:100%;border-collapse:collapse;font-size:12.5px}td,th{text-align:left;padding:6px 8px;border-bottom:1px solid var(--line);color:var(--ink2)}th{color:var(--ink3);font-size:10.5px;text-transform:uppercase;letter-spacing:.06em}
.info{font-size:13px;color:var(--ink2);border:1px solid var(--line);background:var(--raise);border-radius:14px;padding:14px;margin:10px 0;line-height:1.65}
.sec{border:1px solid var(--line);background:var(--raise);border-radius:16px;padding:16px;margin:14px 0;box-shadow:var(--shadow)}
.badge{display:inline-block;padding:1px 8px;border-radius:11px;font-size:11px;background:rgba(99,209,154,.14);color:var(--ok)}
.badge.ext{background:rgba(108,184,255,.13);color:var(--info)}
.badge.un{background:rgba(150,160,170,.14);color:var(--ink2)}
.hint{font-size:12px;color:var(--ink3);margin:2px 0 0}
.row,.btns{display:flex;align-items:center;gap:8px}.btns{flex-wrap:wrap}
:not(label,.tip)+.row:has(>button),:not(.row)>:is(input,select,textarea,p,.hint,.row)+button,#memlist{margin-top:8px}
::placeholder{color:var(--ink3);opacity:1}
button.quiet,button.del{background:var(--raise3);color:var(--ink2)}button.del{color:var(--crit)}
.row input{flex:1}
.row button{background:var(--raise3);color:var(--ink2);font-weight:550;padding:8px 11px}
.eff{font-size:12px;color:var(--ok)}
.ovr{color:var(--amber)}
.pr{display:inline-flex;align-items:center;gap:6px;margin-right:14px;font-size:14px;color:var(--ink)}
.pr input{width:auto}
details.setgroup{scroll-margin-top:62px}
.net>:first-child{min-width:0;overflow-wrap:anywhere}
.net{display:flex;justify-content:space-between;gap:10px;padding:10px;border:1px solid var(--line);border-radius:10px;margin:6px 0;cursor:pointer;background:var(--raise2)}
.net:hover{background:var(--raise3)}.bars{color:var(--ink3);font-size:13px;white-space:nowrap}#nets{margin:8px 0}
#msg{font-size:13px;color:var(--ok)}
.okbox{background:var(--teal-soft);border:1px solid var(--line2);border-radius:10px;padding:10px;font-size:13px}.warnbox{background:var(--amber-soft);border:1px solid rgba(240,180,90,.3);border-radius:10px;padding:10px;color:var(--amber);font-size:13px}
/* ---- Feedback-state system (CUM-31): pending -> result for every async action.
   One status element renders exactly one of pending/ok/none/error; nothing ever
   just disappears, and an error always names the next step. ---- */
[data-fb]{font-size:12.5px;margin:6px 0;line-height:1.5}
.fb-line{display:flex;align-items:center;gap:8px}
.fb-dot{width:8px;height:8px;border-radius:50%;flex:none;background:var(--ink3)}
.fb-pending .fb-dot{background:var(--info)}
.fb-ok .fb-dot{background:var(--ok)}
.fb-none .fb-dot{background:var(--ink3)}
.fb-error .fb-dot{background:var(--crit)}
.fb-pending .fb-msg{color:var(--ink2)}
.fb-ok .fb-msg{color:var(--ok)}
.fb-none .fb-msg{color:var(--ink2)}
.fb-error .fb-msg{color:var(--crit)}
.fb-bar{height:5px;border-radius:4px;background:var(--line);margin-top:7px;overflow:hidden}
.fb-bar>i{display:block;height:100%;border-radius:4px;background:var(--teal);transition:width .25s ease}
.fb-error .fb-bar>i{background:var(--crit)}
.fb-bar.fb-indet>i{width:35%;background:var(--info);animation:fbslide 1.1s ease-in-out infinite}
@keyframes fbslide{0%{margin-left:-35%}100%{margin-left:100%}}
@media(prefers-reduced-motion:reduce){.fb-bar.fb-indet>i{animation:none;width:100%;opacity:.4}}
/* Busy, retrying: the SD card (or the device) answered busy; the last view stays. */
.cardbusy{font-size:12.5px;margin:6px 0;line-height:1.5}
.cardbusy .fb-msg{color:var(--ink2)}
.cardbusy .fb-dot{background:var(--amber);animation:cbpulse 1.4s ease-in-out infinite}
@keyframes cbpulse{50%{opacity:.3}}
@media(prefers-reduced-motion:reduce){.cardbusy .fb-dot{animation:none}}
/* Chat file drop zone (CUM-57): highlight while a file is dragged over it. */
#chatDrop.dropping{outline:2px dashed var(--teal);outline-offset:-6px;background:var(--teal-soft)}
/* ---- Global search (CUM-62): sidebar trigger + command palette ---- */
.searchbtn{display:flex;align-items:center;gap:9px;margin:0 4px 10px;padding:8px 11px;border-radius:11px;border:1px solid var(--line2);background:var(--raise2);color:var(--ink3);font-size:13px;font-weight:550;cursor:pointer;width:calc(100% - 8px)}
.searchbtn:hover{color:var(--ink);filter:none}
.searchbtn svg{width:16px;height:16px;stroke:currentColor;fill:none;stroke-width:1.8;flex:none}
.searchbtn kbd{margin-left:auto;font-size:10.5px;background:var(--raise3);border:1px solid var(--line2);border-radius:5px;padding:1px 5px;color:var(--ink3);font-family:var(--mono)}
#searchOverlay{position:fixed;inset:0;z-index:300;background:rgba(0,0,0,.45);display:flex;align-items:flex-start;justify-content:center;padding:12vh 16px 16px}
#searchBox{width:100%;max-width:640px;background:var(--raise);border:1px solid var(--line2);border-radius:16px;box-shadow:var(--shadow);overflow:hidden;display:flex;flex-direction:column;max-height:70vh}
#searchInput{border:0;border-bottom:1px solid var(--line);border-radius:0;background:transparent;color:var(--ink);font-size:16px;padding:15px 16px;margin:0}
#searchInput:focus{outline:none;border-color:var(--line)}
#searchResults{overflow-y:auto;padding:6px}
.skbox{position:relative;flex:1;max-width:200px}
#skDrop{position:absolute;top:100%;z-index:30;width:min(360px,calc(100vw - 56px));max-height:min(320px,50vh);overflow-y:auto;background:var(--raise3);border:1px solid var(--line2);border-radius:10px;box-shadow:var(--shadow);padding:4px}
#skDrop>div{padding:7px 9px;border-radius:8px;cursor:pointer}
#skDrop>:hover,#skDrop>[aria-selected=true]{background:var(--teal-soft);outline:1px solid var(--teal-d)}
#skDrop .hint{color:var(--ink2);display:-webkit-box;-webkit-line-clamp:2;-webkit-box-orient:vertical;overflow:hidden}
.skcard{background:#181c20;border:1px solid #2a3138;border-radius:8px;max-width:260px;text-align:left;font-weight:400}
.skcard div:first-child{color:#7fd1c8;font-size:13px}.skcard:focus-visible{outline:2px solid var(--teal);outline-offset:2px}
.sgroup{font-size:10.5px;text-transform:uppercase;letter-spacing:.08em;color:var(--ink3);font-weight:700;padding:10px 10px 4px}
.sresult{display:block;width:100%;text-align:left;border:0;background:transparent;color:var(--ink);padding:8px 10px;border-radius:9px;cursor:pointer;font-size:13.5px;font-weight:500}
.sresult:hover,.sresult.sel{background:var(--teal-soft);color:var(--teal);filter:none}
.sresult .scx{display:block;font-size:11.5px;color:var(--ink3);margin-top:1px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.sresult.sel .scx{color:var(--teal-d)}
.sempty{padding:18px 12px;color:var(--ink3);font-size:13px}
.tiles{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,10.5em),1fr));gap:10px;margin:10px 0}
.tile{background:var(--raise);border:1px solid var(--line);border-radius:14px;padding:14px 15px;box-shadow:var(--shadow)}
.tile .k{font-size:10.5px;text-transform:uppercase;letter-spacing:.1em;color:var(--ink3);font-weight:650}
.tile .v{font-size:24px;font-weight:730;margin-top:3px;color:var(--ink);letter-spacing:-.01em;font-variant-numeric:tabular-nums}
.tile .v small{font-size:12px;color:var(--ink3);font-weight:400}
.tile .cx{font-size:11.5px;color:var(--ink2);margin-top:2px}
.tile .g{height:5px;border-radius:4px;background:var(--line);margin-top:8px;position:relative;overflow:hidden}
.tile .g i{display:block;height:100%;border-radius:4px}
.tile .g .mk{position:absolute;top:-1px;bottom:-1px;width:2px;background:var(--warn);opacity:.85}
/* Usage: the Prices grid (rows stack on a phone) and the By model list. */
.ptab{display:grid;grid-template-columns:minmax(0,1.7fr) repeat(5,minmax(64px,.7fr)) minmax(92px,auto) auto;gap:6px 8px;align-items:center;margin-top:10px}
.ptab .ph,.bym .bh{font-size:10.5px;text-transform:uppercase;letter-spacing:.06em;color:var(--ink3);font-weight:650}
.ptab .pm{color:var(--ink);font-size:13px;overflow-wrap:anywhere}
.ptab small{display:block;color:var(--ink3);font-size:11px}
.ptab input{padding:6px 8px;font-size:13px}.ptab .pi{margin:0;min-width:0}.ptab .pi span{display:none}
.ptab .pa{display:flex;gap:8px}.ptab .pa button{padding:6px 10px;font-size:12.5px}.ptab .clr{background:var(--raise3);color:var(--ink2)}
.ptab .sep{grid-column:1/-1;border-top:1px solid var(--line)}
.provrow .g{height:5px;border-radius:4px;background:var(--line);overflow:hidden}.provrow .g i{display:block;height:100%}
.bym .bp,.bym .br{display:flex;justify-content:space-between;gap:8px;flex-wrap:wrap}
.bym .bp{margin-top:10px;font-weight:650;font-size:13px;color:var(--ink)}
.bym .br{padding:3px 0 3px 12px;font-size:12.5px;color:var(--ink2);border-bottom:1px solid var(--line)}
.bym .bn{overflow-wrap:anywhere;min-width:0}.bym .bv{font-variant-numeric:tabular-nums;white-space:nowrap;margin-left:auto}
.lchip{display:inline-flex;align-items:center;gap:5px;padding:3px 8px;border:1px solid var(--line2);border-radius:11px;background:var(--raise2);color:var(--ink2);font-size:11.5px;font-weight:550;overflow-wrap:anywhere}
.lchip i{width:9px;height:9px;border-radius:2px;flex:none}.lchip.off{opacity:.45;text-decoration:line-through}
@media(max-width:860px),(pointer:coarse) and (max-width:1080px){.ptab{grid-template-columns:minmax(0,1fr) minmax(0,1fr)}.ptab .ph{display:none}.ptab .pi span{display:block;margin-bottom:2px}.ptab .pm{grid-column:1/-1;margin-top:4px}.ptab .pa{justify-content:flex-end}}
.subtabs{display:flex;gap:5px;flex-wrap:wrap;margin:2px 0 14px;padding:5px;background:var(--raise2);border:1px solid var(--line);border-radius:12px}
.subtab{flex:1 1 auto;display:inline-flex;align-items:center;justify-content:center;gap:6px;padding:8px 12px;border:0;border-radius:9px;font-size:13.5px;font-weight:600;color:var(--ink2);cursor:pointer;background:transparent;transition:.15s}
.subtab:hover{color:var(--ink);background:var(--raise3)}
.subtab.on{color:var(--ink);background:var(--raise);box-shadow:var(--shadow)}
.onbmb{flex:1;background:var(--raise2);color:var(--ink2);border:1px solid var(--line2)}
.onbmb.on{background:var(--teal);color:#00201c;border-color:var(--teal)}#homeAi.on{order:-1;background:var(--teal);color:#00201c}
.setgroup{border:1px solid var(--line);background:var(--raise);border-radius:16px;margin:12px 0;box-shadow:var(--shadow)}
.setgroup>summary{list-style:none;cursor:pointer;padding:14px 16px;font-weight:650;font-size:14.5px;display:flex;align-items:center;gap:10px}
.setgroup>summary::-webkit-details-marker{display:none}
.setgroup>summary .chev{margin-left:auto;color:var(--ink3);transition:.2s}
.setgroup[open]>summary .chev{transform:rotate(90deg)}
.setgroup .setbody{padding:2px 16px 16px;border-top:1px solid var(--line)}
.fill{flex:1}.mnote{display:none}.bf{flex:1 1 110px;margin:0}.fn{word-break:break-all}.tname{min-width:150px;display:inline-block}
.ord{flex:1;margin:0;font-size:14.5px;font-weight:400;color:var(--ink);text-transform:none;letter-spacing:0}.row .ord input{margin-right:8px;vertical-align:middle}
.tgchip{margin:3px 4px 3px 0;padding:4px 8px;font-size:12px}.tgrole{margin-left:2px;font-size:11px;padding:1px 6px;border-radius:3px}.tglim{margin-left:6px;font-size:10px;color:var(--ink2)}
.eyebrow{font-size:11px;text-transform:uppercase;letter-spacing:.12em;color:var(--teal);font-weight:700;margin:4px 0 2px}
.ptitle{font-size:21px;font-weight:700;margin:0 0 2px;letter-spacing:-.01em}
.plede{color:var(--ink2);font-size:13.5px;margin:0 0 14px;max-width:62ch}
/* ---- tap-? help: button.qh toggles the adjacent .hint.tip (AGENTS.md copy style guide) ---- */
/* vertical-align:middle (not a fixed px offset) so the icon centers correctly
   next to text at every font-size/line-height it's reused against - labels
   (12px), headers, and table cells all differ, and one fixed offset can't be
   right for all of them. */
button.qh{display:inline-flex;align-items:center;justify-content:center;width:18px;height:18px;padding:0;margin-left:6px;border-radius:50%;border:1px solid var(--line2);background:var(--raise2);color:var(--ink3);font-size:11px;font-weight:650;line-height:1;vertical-align:middle;flex:none;cursor:pointer}
button.qh:hover{color:var(--ink);border-color:var(--ink3);filter:none}
button.qh[aria-expanded=true]{background:var(--teal-soft);color:var(--teal);border-color:var(--teal)}
.hint.tip{display:none}
.hint.tip.open{display:block;margin:6px 0 8px}
/* ---- sidebar / bottom-nav shell ---- */
.side{position:fixed;top:0;left:0;bottom:0;width:224px;background:var(--raise);border-right:1px solid var(--line);
padding:16px 12px;display:flex;flex-direction:column;gap:3px;z-index:50}
.brand{display:flex;align-items:center;gap:10px;padding:4px 8px 12px}
.orb{width:34px;height:34px;border-radius:50%;flex:none;box-shadow:0 0 0 4px var(--teal-soft),0 0 16px -3px var(--teal);background:#fff}
.brand b{font-size:15px}
.brand .fw{font-size:10.5px;color:var(--ink3);font-weight:400;display:block;line-height:1.2}
.modeswitch{display:flex;background:var(--raise2);border:1px solid var(--line);border-radius:11px;padding:3px;gap:2px;margin:0 4px 10px}
.modeswitch button{flex:1;border:0;background:transparent;color:var(--ink3);font-size:11.5px;font-weight:650;padding:6px 4px;border-radius:8px}
.modeswitch button.on{background:var(--teal);color:#052420}
.modeswitch button.on.nf{background:var(--amber);color:#241500}
.tabs{display:flex;flex-direction:column;gap:2px}
.tab{display:flex;align-items:center;gap:11px;padding:9px 11px;border-radius:11px;border:0;background:transparent;color:var(--ink2);font-size:13.5px;font-weight:550;cursor:pointer;width:100%;text-align:left}
.tab svg{width:17px;height:17px;stroke:currentColor;fill:none;stroke-width:1.7;flex:none}
.tab:hover{background:var(--raise2);color:var(--ink);filter:none}
.tab.on{background:var(--teal-soft);color:var(--teal)}
.tab .tl{flex:1}
.tab.mset,#topicHead,#aiKeys,#abTech,#homeToday,#homeSys{display:none}#spTop{font-size:18px;font-weight:650;margin:0 0 12px}#spTop:empty{display:none}
/* Phone Settings: one list, a row per topic (ui_device.h #pane-settings); a topic shows its part of a page alone. */
.slab{font-size:12px;color:var(--ink3);font-weight:650;margin:18px 8px 6px}
.sgrp{background:var(--raise);border:1px solid var(--line);border-radius:16px;overflow:hidden}
.sgrp>button{display:flex;align-items:center;gap:10px;width:100%;min-height:56px;padding:9px 14px;border:0;border-top:1px solid var(--line);border-radius:0;background:transparent;color:var(--ink);text-align:left;font-size:15px}
.sgrp>button:first-child{border-top:0}.sgrp>button>span{flex:1;min-width:0}
.sgrp>button small{display:block;font-weight:400;font-size:13px;color:var(--ink2);overflow-wrap:anywhere}
.sgrp>button::after{content:"\203A";color:var(--ink3);font-size:20px}
#topicBack{background:transparent;color:var(--teal);padding:0;font-size:15px}
.app{margin:8px 0;padding:0}.app>summary{list-style:none;display:flex;align-items:center;gap:10px;min-height:52px;padding:9px 14px;cursor:pointer}.app>summary::-webkit-details-marker{display:none}
.app>summary>span{flex:1;min-width:0}.app>summary small{display:block;font-size:13px;color:var(--ink2)}.app small.on{color:var(--ok)}.app small.bad,.bad.hint{color:var(--crit)}
.app>summary::after{content:"\203A";color:var(--ink3);font-size:20px;transition:.2s}.app[open]>summary::after{transform:rotate(90deg)}.app>div{padding:0 14px 14px}
#welSteps>*{display:block;width:100%;text-align:left;margin:8px 0 0}#welSteps button{white-space:normal}#welSteps summary{background:var(--raise3);color:var(--ink2);border-radius:10px;padding:11px 14px;font-weight:600;font-size:13.5px}#welSteps ol{margin:8px 0;padding-left:22px}
#toast{position:fixed;left:50%;bottom:22px;transform:translateX(-50%) translateY(20px);background:var(--teal);color:#052420;font-weight:650;padding:9px 18px;border-radius:20px;opacity:0;transition:opacity .2s,transform .2s;pointer-events:none;z-index:99}
#away{position:fixed;top:0;left:224px;right:0;z-index:98;padding:9px 14px;text-align:center;font-size:13px;color:var(--amber);background:var(--raise);border-bottom:1px solid var(--amber)}
body:has(#away:not([hidden])){padding-top:62px}
#toast.show{opacity:1;transform:translateX(-50%) translateY(0)}
/* Shared confirm/prompt modal (CUM-266): replaces the native browser popups so
   every destructive step gets the app's own styled dialog. One element, reused;
   ui_js.h drives it through uiConfirm/uiPrompt/uiAlert. */
#modalOv{position:fixed;inset:0;z-index:400;background:rgba(0,0,0,.5);display:none;align-items:center;justify-content:center;padding:16px}
#modalOv.show{display:flex}
#modalOv .modal{overflow-wrap:anywhere;background:var(--raise);border:1px solid var(--line2);border-radius:14px;box-shadow:var(--shadow);width:min(440px,100%);max-height:90vh;overflow:auto;padding:20px 20px 18px}
#modalOv h3{margin:0 0 10px;font-size:16px;font-weight:650;color:var(--ink)}
#modalOv .mbody{color:var(--ink2);font-size:13.5px;line-height:1.5}
#modalOv .mbody p{margin:0 0 9px}
#modalOv .mbody p:last-child{margin:0}
#modalOv .mpick{display:block;width:100%;text-align:left;margin:0 0 8px;padding:10px 12px;background:var(--raise3);color:var(--ink);white-space:normal}
#modalOv .mpick span{display:block;margin-top:3px;font-weight:400;font-size:12.5px;line-height:1.4;color:var(--ink2)}
#modalOv .mpick[disabled]{opacity:1;border:1px solid var(--teal);cursor:default}
#modalOv input.minput{width:100%;margin-top:13px;padding:9px 11px;border-radius:10px;border:1px solid var(--line2);background:var(--raise2);color:var(--ink);font-size:13.5px;font-family:inherit}
#modalOv input.minput:focus{outline:0;border-color:var(--teal)}
#modalOv .mact{display:flex;flex-wrap:wrap;justify-content:flex-end;gap:8px;margin-top:18px}
#modalOv .mact button.ghost{background:var(--raise3);color:var(--ink2);font-weight:550}
#modalOv .mact button.danger{background:var(--crit);color:#2a0710}
#modalOv .mact button[disabled]{opacity:.45;cursor:not-allowed;filter:none}
/* Abilities: a card's name with its switch at the right, and what it needs only now and then behind a line. Until the
   device answers GET /api/abilities (never on an earlier version: 404) only what it always had is shown. */
.abh{display:flex;align-items:center;gap:10px}
.abh label{margin:0 0 0 auto;display:inline-flex;align-items:center;gap:6px;font-size:13px;font-weight:400;color:var(--ink);text-transform:none;letter-spacing:0;white-space:nowrap}
#subpane-tools:not(.ab) .abx,#subpane-tools .hint:empty{display:none!important}
.wait,.wait::placeholder{color:transparent!important}.wait:is([type=checkbox],[type=range]),.abh label:has(>.wait){visibility:hidden}
.abst.warn{color:#e0b870}.abst a{padding:6px 0}
.abmore{margin-top:8px}.abmore>summary{cursor:pointer;color:var(--ink2);font-size:13px;display:list-item}
.cpic{display:block;max-width:min(100%,420px);min-height:80px;margin-top:8px;border-radius:10px}
button:disabled,select:disabled,input:disabled{opacity:.5;cursor:default}
/* Icon rail (CUM-25): on narrower desktops/tablets the sidebar collapses to
   icons only, reclaiming width for the content. Labels return above 1080 px.
   The full nav is still keyboard-reachable; each button keeps its title tooltip. */
@media(min-width:861px) and (max-width:1080px) and (pointer:fine){
.tabs{align-self:stretch}
.side{width:66px;padding:14px 8px;align-items:center}
.brand{justify-content:center;padding:4px 0 12px}
.brand b,.brand .fw{display:none}
.modeswitch{display:none}
.tabs .tl{display:none}
.searchbtn{justify-content:center;width:auto;margin:0 auto 10px;padding:9px}
.searchbtn .tl,.searchbtn kbd{display:none}
.tab{justify-content:center;padding:10px 0}
.tab svg{width:19px;height:19px}
body{padding-left:92px}#away{left:66px}
}
/* Lane E2-PAGE1: the quiet lines around a reply (the script set each as its own inline style). */
.cmeta{font-size:9.5px;color:var(--ink3);margin-top:4px}.cmeta.who{color:var(--ink2);margin:0 0 3px;letter-spacing:.06em;text-transform:uppercase;font-weight:650}
.cdiv{align-self:center;font-size:10.5px;color:var(--ink3);padding:6px 0}
.ctrace{align-self:flex-start;max-width:92%;font-size:11px;color:var(--ink3)}
.cpre{white-space:pre-wrap;word-break:break-word;background:var(--raise2);border:1px solid var(--line);border-radius:8px;padding:7px 9px;margin:5px 0;font-size:10.5px}
.cbtn{background:var(--raise3);color:var(--ink2);font-weight:550;font-size:11px;padding:4px 10px;margin:0 8px 8px 0}
@media(max-width:860px),(pointer:coarse) and (max-width:1080px){
body{padding:16px 12px calc(84px + env(safe-area-inset-bottom))}
.side{top:auto;right:0;bottom:0;left:0;width:auto;height:auto;border-right:0;border-top:1px solid var(--line);
flex-direction:row;align-items:center;padding:6px 4px calc(6px + env(safe-area-inset-bottom));gap:0;overflow-x:auto}
.brand{display:none}#away{left:0}
.modeswitch{display:none}
.searchbtn{display:none}
.tabs{flex-direction:row;flex:1;justify-content:space-around;gap:0}
.tab{flex-direction:column;gap:3px;font-size:9.5px;padding:5px 7px;border-radius:9px;text-align:center;width:auto}
.tab svg{width:19px;height:19px}
.mobmode{display:flex !important}
.tab[data-p=assistant],.tab[data-p=device]{display:none}.tab.mset{display:flex}
#homeToday,#homeSys{display:block}#homeToday{margin:12px 0}#setSearch{width:100%;text-align:left}#chatTypes{display:none}
body:not([data-topic]) #nameSec,#pane-dash>:is(.eyebrow,.plede),#pane-dash:not(.sys)>:is(#devtiles,#info,#homeJobs,#healthpanel:not(.bad)){display:none}
.tcut{display:none!important}
.skbox{flex:1 1 148px!important;max-width:none}.two>.bf{flex-basis:100%!important}
body[data-topic] #topicHead{display:block}body[data-topic] .tdup{display:none}
body[data-topic=ai] :is(.provrow:not(.now,.ask),.provrow:not(.ask)>:not(.provhead,.mdls),#keyGroup>summary,#keyGroup .setbody>.hint,#orchsave,#keyGroup:not(:has(.now,.ask))){display:none}body[data-topic=ai] .provrow{border:0;margin:0;padding-top:0}body[data-topic=ai] #keyGroup .setbody{border:0;padding-top:12px}body[data-topic=ai] .ask :is(.mdls,.row>button+button){display:none}body[data-topic=ai] #aiKeys,body[data-topic=abil] #abTech{display:block;width:100%;margin-top:16px}
body[data-topic] :is(.subtabs,#pane-set>.eyebrow,#pane-set>.ptitle,#pane-set>.plede,#pane-dash>.eyebrow,#pane-dash>.ptitle,#pane-dash>.plede){display:none}
/* A phone screen can be read and hit (lane E2-PAGE1; measured by tools/webui_harness/tests/121_phone.spec.mjs):
   text 12 px or more, fields 16 px or more (iOS zooms in below), 44 px or more to a finger, and no word of the
   page's own text broken inside. Every rule stands in this block: the desktop page keeps its look. */
.sec,.provrow,.setbody,.tile,.info{overflow-wrap:break-word}
input,select,textarea,.ptab input,#modalOv input.minput{font-size:16px}
button,select,summary,input:not([type=checkbox]):not([type=radio]),a.act{min-height:44px;min-width:44px}
input,select,textarea{margin:2px 0;padding:9px 8px}
.two>*{flex:1 1 calc(50% - 8px)!important}
button{overflow-wrap:normal}
.row>button:not(.onbmb,.qh){flex:none;min-width:44px}
.row>input:where(:not([type=checkbox],[type=radio],[type=range])){flex:1 1 148px}
.row>.wide,.row>.fill{flex:1 1 100%!important;max-width:100%!important}
input[type=checkbox],input[type=radio]{width:20px;height:20px;flex:none}
label.pr{min-height:44px}
label:not(.pr):has(>input[type=checkbox]){min-height:44px;padding:11px 0;margin-top:0;box-sizing:border-box}
label:has(>input[type=checkbox])>input{vertical-align:middle}
.abh label{min-width:44px}.abmore{margin-top:0}.abmore>summary{padding:12px 0;min-height:0}
a.act{display:inline-flex;align-items:center;justify-content:center;padding:0 8px}
button.qh{width:22px;height:22px;min-height:0;min-width:0;font-size:12px;position:relative}
button.qh::after{content:"";position:absolute;inset:-12px}
.badge,.eyebrow,.lchip,table th,.tile .k,.tile .cx,.sgroup,.sresult .scx,.bym .bh,.ptab .ph,.ptab small,.cmeta,.cdiv,.ctrace,.cpre,.cbtn,.tgrole,.tglim{font-size:12px}
.badge{overflow-wrap:normal;min-width:min-content}
.provhead{flex-wrap:wrap;gap:4px 8px}.vfy{margin-left:0}
.sec{padding:14px 12px}.setgroup .setbody{padding:2px 12px 12px}.setgroup>summary{padding:10px 12px}
.tab{flex:1 1 0;min-width:0;min-height:48px;font-size:12px;padding:5px 0}
.subtab{padding:4px 10px}
.sresult .scx{white-space:normal}
[data-fb]{scroll-margin-bottom:calc(80px + env(safe-area-inset-bottom))}
#searchOverlay{padding:12px 12px 16px}
.mnote{display:block}.mnote:empty{display:none}
#toast{width:max-content;max-width:calc(100vw - 24px);bottom:calc(78px + env(safe-area-inset-bottom));text-align:center}
/* A table becomes stacked rows: its first cell on a line of its own (.kv: beside its value while both fit). */
.stk,.stk tbody{display:block}
.stk tr{display:flex;flex-wrap:wrap;align-items:center;gap:0 10px;padding:8px 0;border-bottom:1px solid var(--line)}
.stk td{border:0;padding:0;max-width:100%}
.stk td:first-child{flex:1 1 100%;color:var(--ink)}.stk.kv td:first-child{flex:1 1 40%}
.stk td.end{margin:8px 0 0 auto}
.jobt tr:first-child{display:none}.jobt td:first-child{flex:1 1 60%;font-weight:600}
.jobt td:nth-child(5),.jobt tr::after{order:1}.jobt tr::after{content:"";flex:1 1 100%}
.jobt td:nth-child(n+2):nth-child(-n+4){order:2}
.loopt td:nth-child(2){flex:0 1 40%}.loopt td:nth-child(3){flex:1 1 40%}
#idToken{min-height:44px}#cxToken{word-break:normal!important}
details>summary.hint,.ctrace>summary,.chipdet>summary{padding:12px 0}
.skid{padding-left:0!important}.acts{display:flex}.acts a:first-child{padding-left:0}
.tgchip{display:flex;flex-wrap:wrap;align-items:center;width:fit-content}.tgchip .act:first-child{padding-left:2px}
.tglim{order:1;flex:1 1 100%;margin:0 0 4px 2px}
.fn{word-break:normal}.fsep{display:none}
}
/* A phone (lane E2-PAGE2): the message box and Send stand above the bar when Chat opens, and a line about an upload takes
   its room from the conversation. On its side the heading goes too. */
@media(max-width:860px),(pointer:coarse) and (max-width:1080px){
#chatBox{--top:200px;display:flex;flex-direction:column;max-height:calc(100vh - var(--top));max-height:calc(100dvh - var(--top) - env(safe-area-inset-bottom))}
#chatBox>*{flex:none}
#chatBox>#chatLog{flex:0 1 auto;max-height:none!important}
}
@media(max-height:500px) and (max-width:860px),(max-height:500px) and (pointer:coarse) and (max-width:1080px){
#pane-chat>:is(.eyebrow,.ptitle,.plede){display:none}
#chatBox{--top:120px}
#chatBox>#chatLog{min-height:60px!important}
}
.mobmode{display:none;position:fixed;top:10px;right:12px;z-index:60}
/* Sign-in gate up (CUM-454, set by showAuth in ui_js.h): the page must not scroll under
   it and nothing of the app may show through, so the shell, the panes and the mobile
   mode switch are hidden outright, not merely covered. Removed on sign-in. The page starts
   this way too: until its script runs only #boot shows, and nothing takes a tap. */
html.authlock,html.authlock body{overflow:hidden;overscroll-behavior:none}
#boot{position:fixed;inset:45% 0 auto;text-align:center;color:var(--ink2)}
html.authlock aside.side,html.authlock .pane,html.authlock .mobmode{visibility:hidden}
/* CUM-995 (lane MD51): chat markdown render classes, used by _mdInto/_mdInline in ui_js.h.
   They live here, not as inline cssText in the script, so app.js stays under the loopback
   response cap (test_loopback_capacity). */
code.mdc{background:var(--raise);border:1px solid var(--line);border-radius:4px;padding:0 4px;font-family:var(--mono);font-size:.92em}
pre.mdpre{white-space:pre-wrap;word-break:break-word;background:var(--raise);border:1px solid var(--line);border-radius:8px;padding:7px 9px;margin:5px 0;font-size:12px;font-family:var(--mono)}
div.mdp{margin:2px 0}
ul.mdls,ol.mdls{margin:3px 0;padding-left:20px}
a.mdlk{color:var(--teal)}
.mdh{font-weight:650;margin:8px 0 3px}
.mdt{overflow-x:auto;margin:6px 0}.sec .mdt table{table-layout:auto;width:max-content}
.sec .mdt :is(td,th){max-width:240px;font-size:13px;text-align:left;vertical-align:top;text-transform:none;letter-spacing:0;overflow-wrap:break-word;padding:5px 12px 5px 0}
</style>

<p id=boot role=status>Loading...</p>
<aside class=side>
<div class=brand><img class=orb src=/logo.svg alt=""><span><b id=brandName>Nimbus</b><span class=fw id=fwver></span></span></div>
<div class=modeswitch id=modehdr title="Switching modes restarts the device">
<button data-m=0 type=button>Notifier</button>
<button data-m=1 type=button>Orchestrator</button>
</div>
<button class=searchbtn id=globalSearchBtn type=button aria-label="Search (Control K)"><svg viewBox="0 0 24 24"><circle cx="11" cy="11" r="7"/><path d="M21 21l-4-4"/></svg><span class=tl>Search</span><kbd>Ctrl K</kbd></button>
<nav class=tabs>
<button class=tab data-p=home title=Home><svg viewBox="0 0 24 24"><path d="M4 13h6V4H4zM14 20h6v-9h-6zM14 8h6V4h-6zM4 20h6v-4H4z"/></svg><span class=tl>Home</span></button>
<button class=tab data-p=chat title=Chat><svg viewBox="0 0 24 24"><path d="M21 15a2 2 0 0 1-2 2H8l-4 4V5a2 2 0 0 1 2-2h13a2 2 0 0 1 2 2z"/></svg><span class=tl>Chat</span></button>
<button class=tab data-p=memory title=Library><svg viewBox="0 0 24 24"><path d="M4 7c0-1.7 3.6-3 8-3s8 1.3 8 3-3.6 3-8 3-8-1.3-8-3zM4 7v10c0 1.7 3.6 3 8 3s8-1.3 8-3V7"/></svg><span class=tl>Library</span></button>
<button class=tab data-p=assistant title=Assistant><svg viewBox="0 0 24 24"><circle cx="6" cy="12" r="3"/><circle cx="18" cy="12" r="3"/><path d="M9 12h6"/></svg><span class=tl>Assistant</span></button>
<button class=tab data-p=device title=Device><svg viewBox="0 0 24 24"><circle cx="12" cy="12" r="3"/><path d="M19.4 15a7 7 0 0 0 0-6l1.6-1.3-2-3.4-2 .8a7 7 0 0 0-1.7-1L15 2H9l-.3 2.1a7 7 0 0 0-1.7 1l-2-.8-2 3.4L4.6 9a7 7 0 0 0 0 6l-1.6 1.3 2 3.4 2-.8a7 7 0 0 0 1.7 1L9 22h6l.3-2.1a7 7 0 0 0 1.7-1l2 .8 2-3.4z"/></svg><span class=tl>Device</span></button>
<button class="tab mset" data-p=settings title=Settings><svg viewBox="0 0 24 24"><path d="M4 6h16M4 12h16M4 18h16"/></svg><span class=tl>Settings</span></button>
</nav>
</aside>
<div id=toast></div>
<div id=away role=status hidden></div>
<div id=modalOv><div class=modal role=dialog aria-modal=true aria-labelledby=modalTitle>
<h3 id=modalTitle></h3>
<div class=mbody id=modalBody></div>
<input class=minput id=modalInput type=text autocomplete=off autocapitalize=off spellcheck=false style="display:none">
<div class=mact><button class=ghost id=modalAlt type=button hidden></button><button class=ghost id=modalCancel type=button>Cancel</button><button id=modalOk type=button>Confirm</button></div>
</div></div>

)=====";
