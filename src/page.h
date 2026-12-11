// The settings page.
#pragma once

static const char PAGE[] = R"HTML(<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>verpixeld receiver</title><style>
:root{color-scheme:dark}*{box-sizing:border-box}body{margin:0;font:15px system-ui,sans-serif;background:#0e1116;color:#e6e9ef}
main{max-width:760px;margin:0 auto;padding:20px 16px 48px}h1{font-size:22px;margin:0 0 2px}h2{font-size:16px;margin:0 0 12px}
p{margin:0 0 12px;color:#98a2b3}section{background:#171c24;border-radius:12px;padding:16px;margin-top:16px}
dl{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:12px;margin:0}dt{color:#98a2b3;font-size:13px}dd{margin:2px 0 0}
.f{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:12px}label{display:block;font-size:13px;color:#98a2b3}
input,select{display:block;width:100%;margin-top:4px;padding:8px;border:1px solid #2c3442;border-radius:8px;background:#0e1116;color:#e6e9ef;font:inherit}
input[type=range]{padding:0}button{padding:9px 14px;border:0;border-radius:8px;background:#2a3342;color:#e6e9ef;font:inherit;cursor:pointer}
button.p{background:#3b82f6;color:#fff}.b{display:flex;flex-wrap:wrap;gap:8px;margin-top:14px}#m{min-height:20px;margin:10px 0 0}
:focus-visible{outline:2px solid #7cb0ff;outline-offset:2px}</style></head><body><main>
<h1 id="n">verpixeld receiver</h1><p id="s">…</p>
<section><h2>Status</h2><dl id="st"></dl></section>
<section><h2>Brightness</h2><label>Panel brightness <span id="bv"></span><input id="b" type="range" min="1" max="100"></label>
<div class="b"><button data-t="red">Red</button><button data-t="green">Green</button><button data-t="blue">Blue</button>
<button data-t="white">White</button><button data-t="gradient">Gradient</button><button data-t="grid">Grid</button><button data-t="off">End test</button></div></section>
<section id="bt" hidden><h2>Bluetooth controllers</h2><p>Put the controller into pairing mode, search, then pair it. A paired controller
connects again by itself when it is switched on.</p><div class="b"><button id="bs">Search</button></div><p id="bm" role="status"></p><dl id="bl"></dl></section>
<section><h2>Settings</h2><form id="c"><div class="f" id="fs"></div><div class="b"><button class="p">Save and restart</button></div><p id="m" role="status"></p></form></section>
</main><script>
const F=[['name','Name'],['rows','Rows per panel'],['cols','Columns per panel'],['chain','Panels in a chain'],['parallel','Parallel chains'],
['rgb','Colour order',['RGB','RBG','GRB','GBR','BRG','BGR']],['panel_type','Panel type (chip)'],['mapping','Hardware mapping'],['mapper','Pixel mapper'],
['row_addr','Row address type'],['multiplexing','Multiplexing'],['scan','Scan mode'],['slowdown','GPIO slowdown'],['pwm_bits','PWM bits'],['pwm_lsb_ns','PWM LSB (ns)'],
['dither_bits','Dither bits'],['limit_hz','Refresh limit (Hz, 0 = none)'],['idle','Without a signal',['info','black','hold']],['idle_sec','… after seconds'],
['sound','Sound (auto, off, ALSA device)'],['camera','USB camera for the host',[['0','off'],['1','on']]],
['hub75','HUB75 panels',[['1','on'],['0','off']]],['hdmi','HDMI output',[['off','off'],['fit','fit the screen'],['pixel','1:1 (LED sending card)']]],
['hdmi_mode','HDMI mode (auto or e.g. 1920x1080)'],['pads','Game controllers',[['1','on'],['0','off']]]];
const $=i=>document.getElementById(i),post=(u,b)=>fetch(u,{method:'POST',headers:{'X-Receiver':'1','Content-Type':'application/x-www-form-urlencoded'},body:b||''}).then(r=>r.json());
function show(list){const d=$('st');d.textContent='';for(const[k,v]of list){const w=document.createElement('div'),t=document.createElement('dt'),x=document.createElement('dd');t.textContent=k;x.textContent=v;w.append(t,x);d.append(w)}}
async function status(first){if(document.hidden&&!first)return;try{const s=await(await fetch('/status')).json();$('n').textContent=s.name;
$('s').textContent=s.wrong?'verpixeld sends '+s.wrong+', this wall has '+s.w+' x '+s.h:s.from?'Picture from '+s.from:'Waiting for verpixeld';
show([['Size',s.w+' × '+s.h],['Pictures/s',s.fps.toFixed(1)],['Pictures',s.good],['Incomplete',s.drop],['Sound',!s.audio?'off':s.audio.error||(s.audio.live?'playing, ':'ready, ')+(s.audio.mute?'muted':s.audio.vol+' %')],['Camera',!s.cameraName?'none':!s.camera?'off':s.cameraOn?'in use':'ready'],['Controllers',s.pads||'none'],['HDMI',s.hdmi],['Temperature',s.temp.toFixed(1)+' °C'],['Address',s.ip],['Version',s.ver],['Running',Math.floor(s.up/3600)+' h '+Math.floor(s.up/60)%60+' min']]);
$('bt').hidden=!s.bluetooth;}catch(e){$('s').textContent='No answer from the receiver'}}
async function bt(){if(document.hidden||$('bt').hidden)return;try{const b=await(await fetch('/bluetooth')).json();
$('bm').textContent=b.busy?b.busy+' …':b.result;$('bs').disabled=!!b.busy;const l=$('bl');l.textContent='';
for(const d of b.devices){const w=document.createElement('div'),t=document.createElement('dt'),x=document.createElement('dd'),k=document.createElement('button');
t.textContent=(d.name||d.mac)+(d.pad?' 🎮':'');x.textContent=d.connected?'connected ':d.paired?'paired ':'';k.textContent=d.paired?'Forget':'Pair';k.disabled=!!b.busy;
k.onclick=()=>post('/bluetooth/'+(d.paired?'forget':'pair'),'mac='+encodeURIComponent(d.mac)).then(bt);x.append(k);w.append(t,x);l.append(w)}}catch(e){}}
$('bs').onclick=()=>post('/bluetooth/search').then(bt);
async function conf(){const c=await(await fetch('/config')).json();$('b').value=c.brightness;$('bv').textContent=c.brightness+' %';$('fs').textContent='';
for(const[k,l,o]of F){const b=document.createElement('label');b.textContent=l;let e;if(o){e=document.createElement('select');for(const v of o)e.add(Array.isArray(v)?new Option(v[1],v[0]):new Option(v,v))}else e=document.createElement('input');
e.name=k;e.value=c[k];b.append(e);$('fs').append(b)}}
$('b').oninput=e=>{$('bv').textContent=e.target.value+' %'};$('b').onchange=e=>post('/brightness','v='+e.target.value);
document.querySelectorAll('[data-t]').forEach(b=>b.onclick=()=>post('/test','p='+b.dataset.t));
$('c').onsubmit=async e=>{e.preventDefault();const r=await post('/config',new URLSearchParams(new FormData($('c'))).toString());
$('m').textContent=r.ok?'Saved, the receiver restarts.':'Not saved: '+r.error;if(r.ok)setTimeout(()=>{conf();status();$('m').textContent=''},6000)};
conf();status(true).then(bt);setInterval(status,2000);setInterval(bt,3000);
</script></body></html>)HTML";
