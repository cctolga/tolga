// The phone remote's page (see RemoteServer.h): one file, no outside resources. It asks
// ".../state" about once a second and sends what is tapped to ".../cmd". Its words come with
// the state (tx), in the player's language.
const char* const kRemotePage = R"TOLGAPAGE(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover,user-scalable=no">
<meta name="theme-color" content="#0e1114"><meta name="apple-mobile-web-app-capable" content="yes">
<meta name="apple-mobile-web-app-status-bar-style" content="black-translucent">
<meta name="apple-mobile-web-app-title" content="Tolga Remote"><link rel="manifest" href="manifest.webmanifest">
<title>Tolga Player Remote</title>
<style>
:root{--bg:#0e1114;--card:#171c20;--line:#262d33;--ink:#eef3f4;--mist:#8d9ba0;--glow:#22c4ba;--glowdim:#0f5e59}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
html,body{overflow-x:hidden;margin:0;background:var(--bg);color:var(--ink);font:16px/1.4 -apple-system,system-ui,"Segoe UI",Roboto,sans-serif}
body{padding:calc(14px + env(safe-area-inset-top)) 18px calc(24px + env(safe-area-inset-bottom));max-width:520px;margin:0 auto;user-select:none;-webkit-user-select:none}
.top{display:flex;align-items:center;gap:10px}
.where{color:var(--mist);font-size:14px;display:flex;align-items:center;gap:7px;min-height:20px;flex:1;min-width:0}
.where span{overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.hd{flex:1;min-width:0}
.brand{font-size:13px;font-weight:700;letter-spacing:.02em;color:var(--glow);margin-bottom:2px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.ap{width:44px;height:44px;border-radius:50%;background:var(--card);display:grid;place-items:center;flex:none}
.ap svg{width:24px;height:24px}.ap.on{background:#6fa8ff;color:#0e1114}
.row.off{opacity:.4}
.sub{color:var(--mist);font-size:14px;margin:0 6px 12px}
.where i{width:8px;height:8px;border-radius:50%;background:var(--glow);display:inline-block}
.where.tv i{background:#6fa8ff}
h1{overflow-wrap:anywhere;font-size:22px;line-height:1.25;margin:8px 0 18px;font-weight:700;letter-spacing:-.01em;display:-webkit-box;-webkit-line-clamp:2;-webkit-box-orient:vertical;overflow:hidden;min-height:55px}
.times{display:flex;justify-content:space-between;color:var(--mist);font-size:13px;font-variant-numeric:tabular-nums;margin-top:4px}
input[type=range]{-webkit-appearance:none;appearance:none;width:100%;height:36px;background:transparent;margin:0}
input[type=range]::-webkit-slider-runnable-track{height:6px;border-radius:3px;background:linear-gradient(to right,var(--glow) var(--p,0%),var(--line) var(--p,0%))}
input[type=range]::-webkit-slider-thumb{-webkit-appearance:none;width:22px;height:22px;border-radius:50%;background:#fff;margin-top:-8px;box-shadow:0 1px 4px #0008}
input[type=range]::-moz-range-track{height:6px;border-radius:3px;background:var(--line)}
input[type=range]::-moz-range-progress{height:6px;border-radius:3px;background:var(--glow)}
input[type=range]::-moz-range-thumb{width:22px;height:22px;border:0;border-radius:50%;background:#fff}
.transport{display:flex;align-items:center;justify-content:space-between;margin:22px 0 26px}
button{font:inherit;color:inherit;background:none;border:0;padding:0;cursor:pointer}
.t{width:58px;height:58px;border-radius:50%;display:grid;place-items:center}
.t:active,.chip:active,.row:active{background:#ffffff14}
.play{width:84px;height:84px;border-radius:50%;background:var(--ink);color:var(--bg);display:grid;place-items:center}
.play:active{transform:scale(.96)}
svg{display:block}
.t svg{width:30px;height:30px}.play svg{width:38px;height:38px}
.vol{display:flex;align-items:center;gap:10px;background:var(--card);border-radius:16px;padding:6px 14px 6px 6px}
.vol .t{width:46px;height:46px}.vol .t svg{width:24px;height:24px}
.note{color:var(--mist);font-size:14px;padding:14px 8px;text-align:center}
.chips{display:grid;grid-auto-flow:column;grid-auto-columns:minmax(0,1fr);gap:10px;margin:14px 0 22px}
.chips2{margin-top:-12px}
.chip{background:var(--card);border-radius:14px;padding:12px 10px;text-align:left;min-height:64px;min-width:0}
.chip b{display:block;font-size:13px;color:var(--mist);font-weight:500}
.chip span{display:block;font-size:15px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;margin-top:2px}
h2{font-size:14px;color:var(--mist);font-weight:600;margin:6px 4px 8px}
.list{background:var(--card);border-radius:16px;overflow:hidden}
.row{display:flex;align-items:center;gap:12px;width:100%;text-align:left;padding:14px 16px;border-top:1px solid var(--line)}
.row:first-child{border-top:0}
.row span{flex:1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.row span small{display:block;font-size:12px;color:var(--mist);margin-top:1px}
.row.on{color:var(--glow)}
.row.on::after{content:"";width:8px;height:8px;border-radius:50%;background:var(--glow)}
.sheet{position:fixed;inset:0;background:#000a;display:none;align-items:flex-end;z-index:5}
.sheet.open{display:flex}
.sheet .panel{background:#14191d;width:100%;max-width:520px;margin:0 auto;border-radius:20px 20px 0 0;padding:16px 14px calc(18px + env(safe-area-inset-bottom));max-height:75vh;overflow:auto}
.sheet h3{margin:4px 6px 12px;font-size:17px}
.lost{position:fixed;left:14px;right:14px;top:calc(10px + env(safe-area-inset-top));background:#3a2414;color:#ffd9b8;border-radius:12px;padding:11px 14px;font-size:14px;display:none;z-index:6}
.lost.show{display:block}
.idle h1{color:var(--mist)}
.toast{position:fixed;left:14px;right:14px;bottom:calc(16px + env(safe-area-inset-bottom));background:#20343a;color:#e8fbfa;border:1px solid #2f5157;border-radius:14px;padding:13px 16px;font-size:15px;box-shadow:0 8px 24px #000a;z-index:7;transform:translateY(140%);transition:transform .25s ease}
.toast.show{transform:none}
.closed{position:fixed;inset:0;background:var(--bg);z-index:8;display:none;flex-direction:column;justify-content:center;align-items:center;text-align:center;padding:32px;gap:10px}
.closed.show{display:flex}
.closed b{font-size:20px}.closed p{color:var(--mist);margin:0;max-width:300px}
@media (prefers-reduced-motion:reduce){.toast{transition:none}}
[hidden]{display:none!important}
.app{display:block;text-align:center;margin:28px 0 4px;padding:12px;border-radius:14px;background:var(--card);color:var(--glow);font-size:15px;font-weight:600;text-decoration:none}
</style></head><body>
<div class="lost" id="lost"></div>
<div class="toast" id="toast" role="status"></div>
<div class="closed" id="closed"><b id="closedT">Tolga Player was closed.</b><p id="closedP"></p></div>
<div class="top"><div class="hd"><div class="brand" id="brand">Tolga Player Remote</div><div class="where" id="where"><i></i><span></span></div></div>
<button class="ap" id="ap" aria-label="AirPlay"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linejoin="round"><path d="M6 17H4.5A1.5 1.5 0 0 1 3 15.5v-10A1.5 1.5 0 0 1 4.5 4h15A1.5 1.5 0 0 1 21 5.5v10a1.5 1.5 0 0 1-1.5 1.5H18"/><path d="M12 14.5 17 20.5H7z" fill="currentColor"/></svg></button></div>
<h1 id="title">Tolga Player</h1>
<input type="range" id="seek" min="0" max="1000" value="0" aria-label="Position">
<div class="times"><span id="cur">0:00</span><span id="dur">0:00</span></div>
<div class="transport">
 <button class="t" data-c="prev" aria-label="Previous"><svg viewBox="0 0 24 24" fill="currentColor"><path d="M6 5h2v14H6zM9.5 12 19 5v14z"/></svg></button>
 <button class="t" data-c="seek" data-v="-10" aria-label="-10 s"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"><path d="M4 12a8 8 0 1 0 2.4-5.7"/><path d="M4 4v4.5h4.5"/><text x="12" y="15.3" text-anchor="middle" font-size="7.5" font-weight="700" fill="currentColor" stroke="none" font-family="system-ui">10</text></svg></button>
 <button class="play" id="play" data-c="toggle" aria-label="Play or pause"><svg viewBox="0 0 24 24" fill="currentColor"><path id="playIcon" d="M8 5v14l11-7z"/></svg></button>
 <button class="t" data-c="seek" data-v="10" aria-label="+10 s"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"><path d="M20 12a8 8 0 1 1-2.4-5.7"/><path d="M20 4v4.5h-4.5"/><text x="12" y="15.3" text-anchor="middle" font-size="7.5" font-weight="700" fill="currentColor" stroke="none" font-family="system-ui">10</text></svg></button>
 <button class="t" data-c="next" aria-label="Next"><svg viewBox="0 0 24 24" fill="currentColor"><path d="M16 5h2v14h-2zM14.5 12 5 19V5z"/></svg></button>
</div>
<div class="vol" id="vol"><button class="t" data-c="mute" aria-label="Mute"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M4 9.5h3.5L12 5.5v13L7.5 14.5H4z" fill="currentColor"/><path id="volWaves" d="M15.5 9a4 4 0 0 1 0 6M18 6.5a7.5 7.5 0 0 1 0 11"/></svg></button><input type="range" id="volume" min="0" max="100" value="100" aria-label="Volume"></div>
<div class="note" id="tvVol" hidden></div>
<div class="chips">
 <button class="chip" id="audioChip"><b id="audioL">Audio</b><span id="audioV">—</span></button>
 <button class="chip" id="subChip"><b id="subL">Subtitles</b><span id="subV">—</span></button>
 <button class="chip" id="fsChip" data-c="fullscreen"><b id="fsL">Screen</b><span id="fsV">Full screen</span></button>
</div>
<div class="chips chips2">
 <button class="chip" id="speedChip"><b id="speedL">Speed</b><span id="speedV">1x</span></button>
 <button class="chip" id="sleepChip"><b id="sleepL">Sleep Timer</b><span id="sleepV">Off</span></button>
</div>
<h2 id="listL">Playlist</h2>
<div class="list" id="list"></div>
<a class="app" id="app" hidden></a>
<div class="sheet" id="sheet"><div class="panel"><h3 id="sheetTitle"></h3><p class="sub" id="sheetNote" hidden></p><div class="list" id="sheetList"></div></div></div>
<script>
const $=id=>document.getElementById(id);
let S=null,at=0,dragging=false,lastOk=Date.now(),volTouch=0,toastId=null,toastTimer=0,TX={};
const send=(c,v)=>fetch("cmd",{method:"POST",headers:{"Content-Type":"application/x-www-form-urlencoded"},body:new URLSearchParams({c,v:v??""})}).then(()=>setTimeout(poll,150)).catch(()=>{});
const fmt=s=>{s=Math.max(0,Math.floor(s||0));const h=Math.floor(s/3600),m=Math.floor(s/60)%60,x=String(s%60).padStart(2,"0");return h?`${h}:${String(m).padStart(2,"0")}:${x}`:`${m}:${x}`};
const tx=k=>TX[k]||k;
function toast(t){const e=$("toast");if(!t){e.classList.remove("show");return}
  e.textContent=t;e.classList.add("show");clearTimeout(toastTimer);toastTimer=setTimeout(()=>e.classList.remove("show"),Math.min(14000,Math.max(4000,t.length*65)))}
document.querySelectorAll("[data-c]").forEach(b=>b.addEventListener("click",()=>send(b.dataset.c,b.dataset.v)));
function pos(){if(!S)return 0;return Math.min(S.dur||0,S.pos+(S.paused||S.idle?0:(Date.now()-at)/1000))}
function paint(){
  if(!S)return;
  const p=pos(),d=S.dur||0;
  if(!dragging){const v=d>0?p/d*1000:0;$("seek").value=v;$("seek").style.setProperty("--p",v/10+"%");$("cur").textContent=fmt(p)}
  $("dur").textContent=fmt(d);
}
function render(){
  document.body.classList.toggle("idle",S.idle);
  $("title").textContent=S.idle?tx("Nothing is playing"):S.title;
  const w=$("where");w.classList.toggle("tv",!!S.tv);w.querySelector("span").textContent=S.where;
  $("playIcon").setAttribute("d",S.paused||S.idle?"M8 5v14l11-7z":"M7 5h3.5v14H7zM13.5 5H17v14h-3.5z");
  $("vol").hidden=!!S.tv;$("fsChip").hidden=!!S.tv;$("tvVol").hidden=!S.tv;$("tvVol").textContent=tx("The TV's volume is set with its own remote.");
  if(Date.now()-volTouch>1500){$("volume").value=S.muted?0:S.vol;$("volume").style.setProperty("--p",(S.muted?0:S.vol)+"%")}
  $("volWaves").style.opacity=S.muted||!S.vol?0.25:1;
  $("audioL").textContent=tx("Audio");$("subL").textContent=tx("Subtitles");$("listL").textContent=tx("Playlist");
  $("fsL").textContent=tx("Screen");$("fsV").textContent=tx("Full Screen");
  const cur=(a)=>{const o=a.find(x=>x.s);return o?o.t:tx("Off")};
  $("audioV").textContent=S.audio.length?cur(S.audio):"—";$("subV").textContent=cur(S.subs);
  $("audioChip").disabled=!S.audio.length;
  $("speedL").textContent=tx("Speed");$("sleepL").textContent=tx("Sleep Timer");
  if(S.speed)$("speedV").textContent=S.speed.t;$("speedChip").hidden=!!S.tv||S.idle;
  if(S.sleep)$("sleepV").textContent=S.sleep.t;
  const c=S.cast||{};$("ap").hidden=!c.avail;$("ap").classList.toggle("on",!!S.tv);
  const l=$("list");l.innerHTML="";
  S.list.forEach((e,i)=>{const r=document.createElement("button");r.className="row"+(e.c?" on":"");const t=document.createElement("span");t.textContent=e.t;r.append(t);r.onclick=()=>send("play",i);l.append(r)});
  $("listL").hidden=!S.list.length;
  paint();
}
function sheet(title,items,cmd,withOff,note){
  $("sheetTitle").textContent=title;const l=$("sheetList");l.innerHTML="";
  $("sheetNote").hidden=!note;$("sheetNote").textContent=note||"";
  const add=(label,id,on,off,kind)=>{const r=document.createElement("button");r.className="row"+(on?" on":"")+(off?" off":"");r.disabled=!!off;const t=document.createElement("span");t.textContent=label;if(kind){const k=document.createElement("small");k.textContent=kind;t.append(k)}r.append(t);r.onclick=()=>{send(cmd,id);$("sheet").classList.remove("open")};l.append(r)};
  if(withOff)add(tx("Off"),-1,!items.some(x=>x.s));
  items.forEach(x=>add(x.t,x.id,x.s,x.off,x.k));
  $("sheet").classList.add("open");
}
function castSheet(){
  const c=S.cast||{};
  const items=[{t:tx("This Computer"),id:"",s:!S.tv}].concat((c.devices||[]).map(d=>({t:d.n,k:d.k,id:d.id,s:S.tv&&d.id===c.cur,off:!d.v||(!!c.blocked&&d.id!==c.cur)})));
  sheet("AirPlay",items,"cast",false,c.blocked||((c.devices||[]).length?"":tx("Looking for Apple TVs...")));
}
$("audioChip").onclick=()=>S&&S.audio.length&&sheet(tx("Audio"),S.audio,"audio",false);
$("subChip").onclick=()=>S&&sheet(tx("Subtitles"),S.subs,"sub",true);
$("speedChip").onclick=()=>S&&sheet(tx("Speed"),[0.5,0.75,1,1.25,1.5,2].map(v=>({t:v+"x",id:v,s:S.speed&&Math.abs(S.speed.v-v)<0.001})),"speed",false);
$("sleepChip").onclick=()=>S&&S.sleep&&sheet(tx("Sleep Timer"),S.sleep.opts.map((t,i)=>({t,id:i,s:i===S.sleep.c})),"sleep",false);
$("ap").onclick=()=>{if(!S)return;send("castmenu");castSheet();setTimeout(()=>{if($("sheet").classList.contains("open")&&$("sheetTitle").textContent==="AirPlay")castSheet()},1500)};
$("sheet").onclick=e=>{if(e.target.id==="sheet")$("sheet").classList.remove("open")};
const seek=$("seek");
seek.addEventListener("input",()=>{dragging=true;seek.style.setProperty("--p",seek.value/10+"%");$("cur").textContent=fmt(seek.value/1000*(S?S.dur:0))});
seek.addEventListener("change",()=>{if(S&&S.dur){send("seekto",(seek.value/1000*S.dur).toFixed(1));S.pos=seek.value/1000*S.dur;at=Date.now()}dragging=false});
const vol=$("volume");let volTimer=0;
vol.addEventListener("input",()=>{volTouch=Date.now();vol.style.setProperty("--p",vol.value+"%");clearTimeout(volTimer);volTimer=setTimeout(()=>send("volume",vol.value),80)});
async function poll(){
  try{const r=await fetch("state",{cache:"no-store"});
    if(r.status===403){location.reload();return}
    const j=await r.json();lastOk=Date.now();$("lost").classList.remove("show");
    if(j.closed){$("closedT").textContent=tx("Tolga Player was closed.");$("closedP").textContent=tx("This page comes back by itself when Tolga Player opens again.");$("closed").classList.add("show");$("sheet").classList.remove("open");return}
    $("closed").classList.remove("show");
    S=j;at=Date.now();if(S.tx)TX=S.tx;
    if(S.lang&&document.documentElement.lang!==S.lang)document.documentElement.lang=S.lang;
    $("brand").textContent=tx("Tolga Player Remote");document.title=tx("Tolga Player Remote");$("app").textContent=tx("Open in the Tolga Player app");
    if(S.toast&&S.toast.id!==toastId){if(toastId!==null||S.toast.t)toast(S.toast.t);toastId=S.toast.id}
    render()}
  catch(e){if($("closed").classList.contains("show"))return;if(Date.now()-lastOk>3500){$("lost").textContent=tx("Can't reach Tolga Player. Is it open, and is this phone on the same network?");$("lost").classList.add("show")}}
}
// Tolga Player on this iPhone or iPad (docs/ecosystem.md): the link hands it this computer's
// address and secret, so the app finds it from then on (and plays its videos on the phone)
if(/iPhone|iPad|iPod/.test(navigator.userAgent)||(/Macintosh/.test(navigator.userAgent)&&navigator.maxTouchPoints>1)){
  const a=$("app");a.href="tolgaplayer://link?u="+encodeURIComponent(location.origin+location.pathname.replace(/[^/]*$/,""));a.hidden=false;
  a.textContent="Open in the Tolga Player app"}
poll();setInterval(poll,1000);setInterval(paint,250);
document.addEventListener("visibilitychange",()=>{if(!document.hidden)poll()});
</script></body></html>)TOLGAPAGE";
