#pragma once
#include <Arduino.h>

static const char INDEX_HTML[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="de">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ISDT P30 Monitor</title>
<style>
:root{--bg:#0f1216;--card:#181d24;--line:#262d37;--txt:#e6e9ee;--mut:#8a94a3;
--acc:#3fa7ff;--ok:#36c47a;--warn:#f0b429;--err:#ef5350;--idle:#6b7686}
*{box-sizing:border-box}
body{margin:0;font:14px/1.4 system-ui,-apple-system,Segoe UI,Roboto,sans-serif;background:var(--bg);color:var(--txt)}
header{display:flex;flex-wrap:wrap;align-items:center;gap:12px 20px;padding:14px 18px;border-bottom:1px solid var(--line)}
h1{font-size:18px;margin:0;font-weight:600}
.pill{display:inline-flex;align-items:center;gap:6px;padding:3px 10px;border-radius:999px;background:var(--line);font-size:12px}
.dot{width:8px;height:8px;border-radius:50%;background:var(--idle)}
.meta{color:var(--mut);font-size:12px;display:flex;flex-wrap:wrap;gap:4px 14px}
.meta b{color:var(--txt);font-weight:500}
main{padding:16px;display:grid;gap:16px;grid-template-columns:repeat(auto-fill,minmax(340px,1fr))}
.card{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:16px}
.card.idle{opacity:.75}.card.idle dl{margin:0}
.card h2{margin:0 0 12px;font-size:15px;display:flex;justify-content:space-between;align-items:center}
.big{display:grid;grid-template-columns:repeat(3,1fr);gap:8px;margin-bottom:14px}
.big div{background:#11151b;border-radius:8px;padding:10px}
.big span{display:block;color:var(--mut);font-size:11px;text-transform:uppercase;letter-spacing:.04em}
.big strong{font-size:22px;font-weight:600;font-variant-numeric:tabular-nums}
.big small{color:var(--mut);font-size:12px;margin-left:2px}
.prog{height:8px;background:#11151b;border-radius:4px;overflow:hidden;margin:4px 0 14px}
.prog i{display:block;height:100%;background:var(--acc);transition:width .4s}
dl{display:grid;grid-template-columns:auto 1fr;gap:4px 12px;margin:0 0 12px;font-variant-numeric:tabular-nums}
dt{color:var(--mut)}dd{margin:0;text-align:right}
.cells{display:grid;gap:4px}
.cell{display:grid;grid-template-columns:28px 1fr 64px 64px;gap:8px;align-items:center;font-size:12px;font-variant-numeric:tabular-nums}
.cell .bar{height:10px;background:#11151b;border-radius:3px;overflow:hidden}
.cell .bar i{display:block;height:100%;background:var(--ok)}
.cell .n{color:var(--mut)}.cell .ir{color:var(--mut);text-align:right}
.sub{color:var(--mut);font-size:12px;margin:10px 0 6px;display:flex;justify-content:space-between}
.empty{color:var(--mut);padding:30px;text-align:center;grid-column:1/-1}
details{margin:0 16px 16px}
summary{cursor:pointer;color:var(--mut);padding:6px 0}
pre{background:#0a0c0f;border:1px solid var(--line);border-radius:8px;padding:10px;font-size:11px;overflow:auto;max-height:320px;white-space:pre-wrap;word-break:break-all}
button{background:var(--line);color:var(--txt);border:1px solid #33404f;border-radius:6px;padding:6px 12px;cursor:pointer;font-size:12px}
button:hover{border-color:var(--acc)}
.st-charging{background:var(--acc)}.st-done{background:var(--ok)}.st-error{background:var(--err)}.st-idle{background:var(--idle)}.st-wait{background:var(--warn)}
.wcard{max-width:520px}.wrow{display:flex;gap:8px;align-items:center;margin:8px 0;flex-wrap:wrap}
.wrow input:not([type=checkbox]),.wrow select{flex:1;min-width:180px;background:#11151b;color:var(--txt);border:1px solid #33404f;border-radius:6px;padding:7px 9px;font-size:13px}
.wmut{color:var(--mut);font-size:12px}
.banner{margin:16px 16px 0;padding:12px 14px;border-radius:8px;background:#3a2f10;border:1px solid var(--warn);display:none}
</style>
</head>
<body>
<header>
  <h1>ISDT Monitor</h1>
  <span class="pill"><span class="dot" id="cdot"></span><span id="cstate">–</span></span>
  <div class="meta" id="meta"></div>
</header>
<div class="banner" id="banner"></div>
<main id="channels"><div class="empty">Warte auf Daten …</div></main>
<details id="wifi">
  <summary>WLAN / Heimnetz</summary>
  <div class="card wcard">
    <p id="wstat" class="wmut">–</p>
    <div class="wrow">
      <select id="wlist"><option value="">– Netzwerk wählen –</option></select>
      <button onclick="wscan()" id="wscanbtn">Netzwerke suchen</button>
    </div>
    <div class="wrow"><input id="wssid" placeholder="SSID (Netzwerkname)" maxlength="32" autocomplete="off"></div>
    <div class="wrow"><input id="wpass" type="password" placeholder="Passwort" maxlength="64" autocomplete="new-password">
      <label class="wmut"><input type="checkbox" onchange="$('wpass').type=this.checked?'text':'password'"> anzeigen</label></div>
    <div class="wrow">
      <button onclick="wsave()">Speichern &amp; verbinden</button>
      <button onclick="wreset()">Heimnetz vergessen (Access Point)</button>
    </div>
    <p id="wmsg" class="wmut"></p>
  </div>
</details>
<details id="dbg">
  <summary>Diagnose (Scan, GATT, Rohdaten, Log)</summary>
  <p><button onclick="post('/api/reconnect')">Neu verbinden</button>
     <button onclick="if(confirm('Neue Kopplung erzwingen? Danach muss am Ladegerät bestätigt werden.'))post('/api/rebind')">Neu koppeln</button></p>
  <div class="sub">Gefundene BLE-Geräte</div><pre id="scan"></pre>
  <div class="sub">GATT-Services des verbundenen Geräts</div><pre id="svc"></pre>
  <div class="sub">Rohframes (TX/RX)</div><pre id="raw"></pre>
  <div class="sub">Log</div><pre id="log"></pre>
</details>
<script>
const STATES={start:'Start',scanning:'Suche Ladegerät …',connecting:'Verbinde …',discovering:'Lese Services …',
binding:'Kopple …',press_button:'Bitte am Ladegerät bestätigen',polling:'Verbunden',disconnected:'Getrennt',
unknown_protocol:'Unbekanntes Protokoll',sniffing:'Analyse unbekanntes Protokoll'};
const BAT={
 balance:['LiHV','LiPo','LiIon','LiFe','Pb','NiMH/Cd','ULiHV'],
 round:['LiHV','LiIon','LiFe','NiZn','NiMH/Cd','LiIon 1.5V','Auto'],
 camera:{7:'NP-FZ100',8:'NP-FW50',9:'NP-BX1',10:'LP-E6',11:'LP-E12',12:'LP-E17',100:'leer'}};
function workState(set,s,err){
 if(err) return ['Fehler '+err,'error'];
 if(set==='round') return [['Leerlauf','Vorladen','Laden CC','Laden','Laden CV','Fehler','Fertig'][s]||('Status '+s),
   s==0?'idle':s==5?'error':s==6?'done':'charging'];
 if(set==='camera') return s==0?['Leer','idle']:(s==21||s==22)?['Fertig','done']:['Laden','charging'];
 if(s==0) return ['Leerlauf','idle'];
 if([6,11,13,15].includes(s)) return ['Fertig','done'];
 return ['Laden','charging'];
}
const $=id=>document.getElementById(id);
const f=(v,d)=>(v==null||isNaN(v))?'–':Number(v).toFixed(d);
function hms(s){if(s==null)return'–';const h=Math.floor(s/3600),m=Math.floor(s%3600/60),x=s%60;
 return (h?h+':':'')+String(m).padStart(h?2:1,'0')+':'+String(x).padStart(2,'0')}
function post(u){fetch(u,{method:'POST'})}

function card(c,set){
 const [st,cls]=c.workState!=null?workState(set,c.workState,c.errorCode):['–','idle'];
 const v=c.outputMv/1000, a=c.chargeMa/1000, p=(c.outputMv*c.chargeMa)/1e6;
 const bt=c.batteryType==null?'–':(BAT[set]&&BAT[set][c.batteryType])||('Typ '+c.batteryType);
 let cells=(c.cells||[]).filter(x=>x>0);
 if(c.cellCount>0 && cells.length>c.cellCount) cells=cells.slice(0,c.cellCount);
 const ir=c.ir||[];
 let cellHtml='';
 if(cells.length){
  const mn=Math.min(...cells),mx=Math.max(...cells);
  cellHtml=`<div class="sub"><span>Zellen</span><span>Δ ${mx-mn} mV · Σ ${f(cells.reduce((s,x)=>s+x,0)/1000,3)} V</span></div><div class="cells">`+
  cells.map((mv,i)=>{const pct=Math.max(0,Math.min(100,(mv-3000)/12));const r=ir[i];
   const irs=(r>0&&r<20000)?f(r/10,1)+' mΩ':'';
   return `<div class="cell"><span class="n">${i+1}</span><div class="bar"><i style="width:${pct}%;${mv==mx&&mx-mn>10?'background:var(--warn)':''}"></i></div><span>${mv} mV</span><span class="ir">${irs}</span></div>`}).join('')+'</div>';
 }
 // tempC = Ladertemperatur, temp2C = Akkutemperatur (nur BattGO-Akkus, aeltere P30-Firmware)
 const temps=c.tempC!=null?`Lader ${c.tempC} °C${c.temp2C!=null?' · Akku '+c.temp2C+' °C':''}`:'–';
 // Kanal ohne Akku und ohne Ladevorgang: kompakte Karte mit dem eingestellten Profil
 if(!c.workState && !(c.outputMv>0)){
  return `<section class="card idle"><h2><span>Kanal ${c.ch+1}</span><span class="pill"><span class="dot st-idle"></span>${st}</span></h2>
  <dl><dt>Profil</dt><dd>${bt}${c.cellCount?' · '+c.cellCount+'S':''}${c.fullVoltageMv?' · '+f(c.fullVoltageMv/1000,2)+' V':''}${c.workCurrentMa?' · '+f(c.workCurrentMa/1000,1)+' A':''}</dd>
  <dt>Temperatur</dt><dd>${temps}</dd>
  <dt>Eingang</dt><dd>${f(c.inputMv/1000,2)} V</dd></dl></section>`;
 }
 const age=c.ageMs>5000?` <span style="color:var(--warn);font-size:11px">(${Math.round(c.ageMs/1000)} s alt)</span>`:'';
 return `<section class="card"><h2><span>Kanal ${c.ch+1}${age}</span><span class="pill"><span class="dot st-${cls}"></span>${st}</span></h2>
 <div class="big"><div><span>Spannung</span><strong>${f(v,3)}</strong><small>V</small></div>
 <div><span>Strom</span><strong>${f(a,2)}</strong><small>A</small></div>
 <div><span>Leistung</span><strong>${f(p,1)}</strong><small>W</small></div></div>
 <div class="sub"><span>Fortschritt</span><span>${c.capacityPct??'–'} %</span></div>
 <div class="prog"><i style="width:${c.capacityPct||0}%"></i></div>
 <dl><dt>Geladen</dt><dd>${c.capacityMah??'–'} mAh</dd>
 <dt>Energie</dt><dd>${f(c.energyMwh/1000,2)} Wh</dd>
 <dt>Ladezeit</dt><dd>${hms(c.periodS)}</dd>
 <dt>Akku</dt><dd>${bt}${c.cellCount?' · '+c.cellCount+'S':''}</dd>
 <dt>Soll-Strom</dt><dd>${c.workCurrentMa?f(c.workCurrentMa/1000,2)+' A':'–'}</dd>
 <dt>Ladeschluss</dt><dd>${c.fullVoltageMv?f(c.fullVoltageMv/1000,3)+' V':'–'}</dd>
 ${c.tempC!=null?`<dt>Temperatur</dt><dd>${temps}</dd>`:''}
 ${c.maxOutPowerMw?`<dt>Max. Leistung</dt><dd>${f(c.maxOutPowerMw/1000,0)} W</dd>`:''}
 <dt>Eingang</dt><dd>${f(c.inputMv/1000,2)} V · ${f(c.inputMa/1000,2)} A</dd>
 ${c.errorCode?`<dt>Fehlercode</dt><dd style="color:var(--err)">${c.errorCode}</dd>`:''}</dl>
 ${cellHtml}</section>`;
}

async function refresh(){
 try{
  const d=await (await fetch('/api/data')).json();
  $('cstate').textContent=STATES[d.state]||d.state;
  $('cdot').className='dot '+(d.state==='polling'?'st-done':d.state==='press_button'?'st-wait':d.state==='unknown_protocol'?'st-error':'st-idle');
  const m=[];
  if(d.name)m.push(`<span>Gerät <b>${d.name}</b></span>`);
  if(d.model)m.push(`<span>Modell-ID <b>${d.model}</b></span>`);
  if(d.fw)m.push(`<span>FW <b>${d.fw}</b> HW <b>${d.hw}</b></span>`);
  if(d.serial)m.push(`<span>ID <b>${d.serial}</b></span>`);
  if(d.addr)m.push(`<span>${d.addr}</span>`);
  if(d.state==='polling'){m.push(`<span>BT-Signal <b style="color:${d.rssi<-90?'var(--err)':d.rssi<-80?'var(--warn)':'var(--ok)'}">${d.rssi} dBm</b></span>`);
   m.push(`<span>Frames <b>${d.frames}</b> / Timeouts <b>${d.timeouts}</b></span>`)}
  $('meta').innerHTML=m.join('');
  const b=$('banner');
  if(d.state==='press_button'){b.style.display='block';b.textContent='Kopplung angefordert: Bitte die Taste am Ladegerät drücken / Anfrage bestätigen.'}
  else if(d.state==='unknown_protocol'){b.style.display='block';b.textContent='Das Gerät bietet den erwarteten Service 0xAF00 nicht an. Bitte die GATT-Liste in der Diagnose prüfen.'}
  else b.style.display='none';
  $('channels').innerHTML=d.channels.length?d.channels.map(c=>card(c,d.enumSet)).join(''):
   '<div class="empty">'+(d.state==='polling'?'Verbunden – noch keine Kanaldaten':'Keine Daten')+'</div>';
 }catch(e){$('cstate').textContent='ESP32 nicht erreichbar'}
 // Diagnose nur alle 5 s laden: das Log ist gross und WLAN-Last stoert die BLE-Verbindung
 if($('dbg').open && Date.now()-(window._dbgT||0)>5000){
  window._dbgT=Date.now();
  try{
   const g=await (await fetch('/api/debug')).json();
   $('scan').textContent=g.scan.sort((a,b)=>b.rssi-a.rssi).map(s=>`${s.isdt?'★':' '} ${s.addr}  ${String(s.rssi).padStart(4)} dBm  ${s.name||'-'}  ${s.mfg}  (${s.agoS}s)`).join('\n')||'–';
   $('svc').textContent=g.services||'–';
   $('raw').textContent=g.raw.join('\n')||'–';
   $('log').textContent=g.log.join('\n')||'–';
  }catch(e){}
 }
}
// --- WLAN-Einrichtung ---
async function wload(){
 try{
  const w=await (await fetch('/api/wifi')).json();
  $('wstat').innerHTML=w.mode==='sta'
   ?`Verbunden mit Heimnetz <b>${w.savedSsid}</b> · IP <b>${w.ip}</b> · ${w.rssi} dBm · <b>http://${w.host}.local</b>`
   :`Access-Point-Modus (<b>${w.apSsid}</b>, IP ${w.ip})`+(w.savedSsid?` – Heimnetz <b>${w.savedSsid}</b> war beim Start nicht erreichbar`:' – kein Heimnetz eingerichtet');
  if(w.savedSsid&&!$('wssid').value)$('wssid').value=w.savedSsid;
 }catch(e){}
}
async function wscan(){
 const b=$('wscanbtn');b.disabled=true;b.textContent='Suche …';
 $('wmsg').textContent='Suche läuft (die WLAN-Verbindung kann kurz stocken) …';
 try{
  const l=await (await fetch('/api/wifi/scan')).json();
  l.sort((a,b)=>b.rssi-a.rssi);
  $('wlist').innerHTML='<option value="">– Netzwerk wählen –</option>'+l.map(n=>
   `<option value="${n.ssid.replace(/"/g,'&quot;')}">${n.ssid} (${n.rssi} dBm${n.open?', offen':''})</option>`).join('');
  $('wmsg').textContent=l.length+' Netzwerk(e) gefunden';
 }catch(e){$('wmsg').textContent='Suche fehlgeschlagen'}
 b.disabled=false;b.textContent='Netzwerke suchen';
}
$('wlist').onchange=e=>{if(e.target.value){$('wssid').value=e.target.value;$('wpass').focus()}};
async function wsave(){
 const ssid=$('wssid').value.trim(),pass=$('wpass').value;
 if(!ssid){$('wmsg').textContent='Bitte SSID eingeben';return}
 if(!confirm(`Mit „${ssid}“ verbinden? Der ESP32 startet neu und ist danach im Heimnetz unter http://isdt-p30.local bzw. der IP aus deinem Router erreichbar.`))return;
 try{
  const r=await fetch('/api/wifi',{method:'POST',body:new URLSearchParams({ssid,pass})});
  const j=await r.json();
  $('wmsg').textContent=j.ok?`Gespeichert – Neustart. Verbinde dein Gerät wieder mit „${ssid}“ und öffne http://isdt-p30.local. Klappt die Verbindung nicht, erscheint wieder der Access Point.`:(j.err||'Fehler');
 }catch(e){$('wmsg').textContent='Gespeichert – ESP32 startet neu.'}
}
async function wreset(){
 if(!confirm('Heimnetz-Daten löschen? Der ESP32 startet danach als Access Point „ISDT-P30-Monitor“.'))return;
 try{await fetch('/api/wifi/reset',{method:'POST'})}catch(e){}
 $('wmsg').textContent='Gelöscht – Neustart als Access Point.';
}
$('wifi').addEventListener('toggle',e=>{if(e.target.open)wload()});
refresh();setInterval(refresh,1000);
</script>
</body>
</html>)HTML";
