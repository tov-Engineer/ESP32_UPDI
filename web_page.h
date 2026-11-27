#pragma once
#include <Arduino.h>

// Веб-интерфейс. HEX разбирается прямо в браузере, на ESP32 уходит готовый двоичный образ.
static const char PAGE_HTML[] PROGMEM = R"html(<!doctype html>
<html lang="ru"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32 UPDI</title>
<style>
:root{--bg:#f4f5f7;--card:#fff;--fg:#1d2330;--mut:#6b7280;--acc:#2563eb;--bad:#dc2626;--ok:#16a34a;--chg:#fde68a;--bd:#d6d9e0}
@media(prefers-color-scheme:dark){:root{--bg:#14161b;--card:#1d2027;--fg:#e6e8ec;--mut:#9aa1ad;--acc:#3b82f6;--bad:#ef4444;--ok:#4ade80;--chg:#854d0e;--bd:#343844}}
body{margin:0;background:var(--bg);color:var(--fg);font:15px/1.45 system-ui,sans-serif}
main{max-width:780px;margin:0 auto;padding:16px}
h1{font-size:20px;margin:4px 0 14px}
h2{font-size:16px;margin:0 0 10px}
section{background:var(--card);border:1px solid var(--bd);border-radius:10px;padding:14px 16px;margin-bottom:14px}
.row{display:flex;flex-wrap:wrap;gap:10px;align-items:center}
[hidden]{display:none!important}
.row+.row{margin-top:10px}
button{background:var(--acc);color:#fff;border:0;border-radius:6px;padding:7px 14px;font:inherit;cursor:pointer}
button.danger{background:var(--bad)}
button:disabled{opacity:.5;cursor:default}
.hint{color:var(--mut);font-size:13px;margin-top:8px}
.chip{font-size:20px;font-weight:600;margin:0 0 12px}
pre{background:var(--bg);padding:8px 10px;border-radius:6px;white-space:pre-wrap;margin:10px 0 0;font:13px/1.5 ui-monospace,Consolas,monospace;max-height:260px;overflow:auto}
.wrap{overflow-x:auto}
#ee{display:grid;grid-template-columns:auto repeat(16,minmax(24px,1fr));gap:2px;font:13px ui-monospace,Consolas,monospace;margin-top:10px;min-width:440px}
#ee input{width:100%;box-sizing:border-box;text-align:center;font:inherit;padding:3px 0;border:1px solid var(--bd);background:var(--bg);color:var(--fg);border-radius:3px;text-transform:uppercase}
#ee input.chg{background:var(--chg)}
#ee .a{color:var(--mut);padding-right:6px;text-align:center;align-self:center}
.fz{display:grid;grid-template-columns:auto auto 56px 1fr;gap:4px 12px;align-items:center;margin-top:10px;font:13px ui-monospace,Consolas,monospace}
.fz input{width:100%;box-sizing:border-box;text-align:center;font:inherit;padding:3px 0;border:1px solid var(--bd);background:var(--bg);color:var(--fg);border-radius:3px;text-transform:uppercase}
.fz input.chg{background:var(--chg)}
.fz .m{color:var(--mut)}.fz .w{color:var(--bad)}
.ok{color:var(--ok)}.bad{color:var(--bad)}
</style></head><body><main>
<h1>ESP32 UPDI программатор</h1>

<section><h2>Устройство</h2>
<div id="chip" class="chip">не определён</div>
<div class="row"><button onclick="info()">Прочитать</button>
<button class="danger" onclick="erase()">Chip Erase</button>
<label><input type="checkbox" id="hvm" onchange="hvChanged()"> Высоковольтный вход (12 В)</label></div>
<div class="row" id="pwrrow" hidden><span>Питание ATtiny: <b id="pwr">?</b></span>
<button onclick="power(1)">Питание: вкл</button>
<button class="danger" onclick="power(0)">Питание: выкл</button></div>
<div class="hint">Для чипа, у которого PA0 переведён фьюзом в GPIO или RESET. Каждая операция начинается со
сброса по питанию и импульса 12 В и заканчивается ещё одним сбросом по питанию. Нужен HV-модуль.</div>
<pre id="inf">—</pre></section>

<section><h2>Фьюзы</h2>
<div class="row"><button onclick="info()">Прочитать</button>
<button onclick="fuseFromHex()">Взять из HEX</button>
<button class="danger" onclick="fuseWrite()">Записать изменённые</button>
<button class="danger" onclick="recoverUpdi()">Вернуть UPDI</button></div>
<div id="fz" class="fz"><span class="m">Нажмите «Прочитать».</span></div>
<div class="hint">LOCKBIT не записывается. Перевести PA0 в GPIO или RESET (RSTPINCFG) можно только во включённом
режиме «Высоковольтный вход». Новые значения начинают действовать после сброса — он выполняется сразу после записи.</div></section>

<section><h2>Flash</h2>
<div class="row"><input type="file" id="hex" accept=".hex">
<label><input type="checkbox" id="er"> Chip Erase перед записью</label>
<label><input type="checkbox" id="vf" checked> Проверка</label>
<label><input type="checkbox" id="eh"> EEPROM из HEX</label>
<button onclick="flash()">Записать</button></div>
<div class="hint">Без Chip Erase страницы стираются по одной, и EEPROM не трогается.
Фьюзы из HEX здесь не записываются — для них раздел «Фьюзы» → «Взять из HEX».</div></section>

<section><h2>EEPROM</h2>
<div class="row"><button onclick="eeRead()">Прочитать</button>
<button onclick="eeWrite()">Записать изменённые</button><span id="eeinfo" class="hint"></span></div>
<div class="wrap"><div id="ee"></div></div></section>

<section><h2>Журнал</h2><pre id="log"></pre></section>
</main>
<script>
const $=id=>document.getElementById(id);
const hx=v=>v.toString(16).toUpperCase().padStart(2,'0');
const bytes=h=>{const a=[];for(let i=0;i<h.length;i+=2)a.push(parseInt(h.substr(i,2),16));return a;};
function log(t,cls){const d=document.createElement('div');d.textContent=new Date().toLocaleTimeString()+'  '+t;if(cls)d.className=cls;$('log').prepend(d);}

// Режим высоковольтного входа: запоминается в браузере и добавляется к каждому запросу
const hvOn=()=>$('hvm').checked;
try{$('hvm').checked=localStorage.getItem('hv')==='1';}catch(e){}
function hvChanged(){
  try{localStorage.setItem('hv',hvOn()?'1':'0');}catch(e){}
  document.querySelectorAll('#fz input').forEach(e=>e.oninput());
  log(hvOn()?'Высоковольтный вход включён: операции начнутся со сброса по питанию и импульса 12 В':'Высоковольтный вход выключен');
}

// Питание ATtiny (ключ Q3/Q4). Строка с кнопками видна, только если ключ настроен.
function showPower(j){
  if(!j||!j.present)return;
  $('pwrrow').hidden=false;
  $('pwr').textContent=j.on?'включено':'выключено';
  $('pwr').className=j.on?'ok':'bad';
}
async function power(on){
  const j=await api('/power',{method:'POST',body:new URLSearchParams({on:on?'1':'0'})});
  if(j&&j.ok){showPower(j);log(on?'Питание ATtiny включено':'Питание ATtiny выключено, линия UPDI в нуле');}
}
fetch('/power').then(r=>r.json()).then(showPower).catch(()=>{});

let busy=false;
async function api(url,opt){
  if(busy){log('Подождите, идёт операция','bad');return null;}
  busy=true;document.querySelectorAll('button').forEach(b=>b.disabled=true);
  url+=(url.includes('?')?'&':'?')+'hv='+(hvOn()?1:0);
  try{const r=await fetch(url,opt);const j=await r.json();
    if(!j.ok)log('Ошибка: '+j.err+(j.tries>1?' (попыток: '+j.tries+')':''),'bad');
    else if(j.tries>1)log('Удалось с попытки '+j.tries+' — проверьте контакты линии UPDI');
    return j;}
  catch(e){log('Ошибка связи с ESP32: '+e,'bad');return null;}
  finally{busy=false;document.querySelectorAll('button').forEach(b=>b.disabled=false);}
}

const FUSES=['WDTCFG','BODCFG','OSCCFG','','TCD0CFG','SYSCFG0','SYSCFG1','APPEND','BOOTEND','','LOCKBIT'];
let chipFuses=null,chipSeries=-1;
async function info(){
  const j=await api('/info');if(!j)return;
  let t='';
  if(j.ok){
    const f=bytes(j.fuses);chipFuses=f;chipSeries=j.series;
    $('chip').textContent=j.name+(j.series>=0?' · tinyAVR '+j.series+'-series':'')+' · ревизия '+j.rev;
    t='SIB: '+j.sib+'\nСигнатура: '+j.sig+'\nFlash: '+j.flash+' Б, страница '+j.page+' Б, EEPROM: '+j.eeprom+' Б';
    t+='\nLOCKBIT: '+(f[10]==0xC5?'не заблокирован':'ЗАБЛОКИРОВАН');
    fuseTable();
    log('Найден '+j.name+(j.t1!==undefined?' (высоковольтный вход, пауза t₁ = '+j.t1+' мс)':''),'ok');
  }else{
    $('chip').textContent='не определён';
    t='SIB: '+(j.sib||'?');
  }
  $('inf').textContent=t;
}

// ---- Фьюзы. Номер = смещение от 0x1280; 3 и 9 — резерв, 10 — LOCKBIT
const writable=()=>[0,1,2,...(chipSeries===1?[4]:[]),5,6,7,8];
const BODLVL={0:'1.8 В',2:'2.6 В',7:'4.3 В'},SUT=[0,1,2,4,8,16,32,64];
function fuseNote(i,v){
  switch(i){
    case 0:return (v&15)?'WDT включён фьюзом':'WDT выключен';
    case 1:return ((v>>2)&3)?'BOD включён, порог '+(BODLVL[v>>5]||'?'):'BOD выключен';
    case 2:return ['?','16 МГц','20 МГц','?'][v&3]+(v&0x80?', OSCLOCK':'');
    case 5:return 'вывод '+['GPIO','UPDI','RESET','?'][(v>>2)&3]+', EESAVE '+(v&1)+', CRC '+(((v>>6)&3)===3?'выкл':'ВКЛЮЧЕНА');
    case 6:return 'старт SUT '+SUT[v&7]+' мс';
    case 7:case 8:return v*256+' Б';
    default:return '';
  }
}
// Последствия изменения: показываются рядом с полем и в подтверждении
const pinLeavesUpdi=(i,v)=>i===5&&((v>>2)&3)!==1;
function fuseWarn(i,v){
  if(i===5&&((v>>2)&3)===3)return 'запрещено: RSTPINCFG = 3 — резервное значение';
  if(pinLeavesUpdi(i,v)&&!hvOn())return 'запрещено: перевести PA0 в GPIO/RESET можно только в режиме «Высоковольтный вход»';
  if(pinLeavesUpdi(i,v))return 'PA0 станет '+['GPIO','UPDI','RESET'][(v>>2)&3]+': дальше прошивать этот чип можно только высоковольтным входом';
  if(i===1&&((v>>2)&3)&&(v>>5)===7)return 'BOD 4.3 В: при питании 3.3 В чип будет постоянно в сбросе';
  if(i===5&&((v>>6)&3)!==3)return 'проверка CRC при старте: без верной CRC во Flash программа не запустится';
  if(i===0&&(v&15))return 'программа должна сбрасывать сторожевой таймер';
  if(i===7||i===8)return 'меняется разметка Flash (загрузчик / приложение)';
  return '';
}
function fuseTable(){
  const g=$('fz');g.innerHTML='';
  for(const i of writable()){
    const name=document.createElement('span');name.textContent=FUSES[i];
    const cur=document.createElement('span');cur.className='m';cur.textContent='0x'+hx(chipFuses[i]);
    const e=document.createElement('input');e.maxLength=2;e.value=hx(chipFuses[i]);e.dataset.i=i;
    const note=document.createElement('span');
    e.oninput=()=>{
      const okv=/^[0-9a-fA-F]{1,2}$/.test(e.value),v=parseInt(e.value,16),changed=!okv||v!==chipFuses[i];
      const w=okv&&changed?fuseWarn(i,v):'';
      e.classList.toggle('chg',changed);
      note.textContent=okv?fuseNote(i,v)+(w?' — '+w:''):'неверное значение';
      note.className=(w||!okv)?'w':'m';
    };
    e.oninput();
    g.append(name,cur,e,note);
  }
}
async function fuseFromHex(){
  if(!chipFuses){log('Сначала прочитайте фьюзы чипа','bad');return;}
  const f=$('hex').files[0];if(!f){log('Выберите .hex файл в разделе Flash','bad');return;}
  let h;try{h=parseHex(await f.text());}catch(e){log('HEX: '+e,'bad');return;}
  if(!h.fuses.size){log('В HEX нет фьюзов','bad');return;}
  let n=0;
  for(const e of document.querySelectorAll('#fz input')){
    const i=+e.dataset.i;
    if(h.fuses.has(i)){e.value=hx(h.fuses.get(i));e.oninput();n++;}
  }
  const skip=[...h.fuses.keys()].filter(i=>!writable().includes(i)&&FUSES[i]).map(i=>FUSES[i]);
  log('Из HEX подставлено фьюзов: '+n+(skip.length?' (не редактируются: '+skip.join(', ')+')':'')+'. Проверьте и нажмите «Записать изменённые»');
}
// Аварийное восстановление: Chip Erase + SYSCFG0 = C4 (заводское: PA0 = UPDI, EESAVE 0, CRC выкл).
// Не требует чтения фьюзов, поэтому работает и для чипа, который выглядит заблокированным.
async function recoverUpdi(){
  if(!hvOn()){log('Включите «Высоковольтный вход»: без него к чипу с PA0 = GPIO/RESET не подключиться','bad');return;}
  if(!confirm('Вернуть PA0 роль UPDI?\n\nБудет выполнен Chip Erase (Flash и EEPROM стираются), затем записан SYSCFG0 = C4 — заводское значение.'))return;
  const j=await api('/fuses',{method:'POST',body:new URLSearchParams({w:'05=C4',erase:'1'})});
  if(j&&j.ok){log('UPDI возвращён: чип стёрт, SYSCFG0 = C4. Теперь он доступен без высоковольтного входа','ok');}
}
async function fuseWrite(){
  if(!chipFuses){log('Сначала прочитайте фьюзы чипа','bad');return;}
  const ch=[],lines=[];let pin=false,crc=false;
  for(const e of document.querySelectorAll('#fz input')){
    const i=+e.dataset.i;
    if(!/^[0-9a-fA-F]{1,2}$/.test(e.value)){log('Неверное значение '+FUSES[i],'bad');e.focus();return;}
    const v=parseInt(e.value,16);if(v===chipFuses[i])continue;
    const w=fuseWarn(i,v);
    if(w.startsWith('запрещено')){log(FUSES[i]+': '+w,'bad');e.focus();return;}
    if(pinLeavesUpdi(i,v))pin=true;
    if(i===5&&((v>>6)&3)!==3&&((chipFuses[5]>>6)&3)===3)crc=true;
    ch.push(hx(i)+'='+hx(v));
    lines.push(FUSES[i]+': 0x'+hx(chipFuses[i])+' → 0x'+hx(v)+'  '+fuseNote(i,v)+(w?'\n    ! '+w:''));
  }
  if(!ch.length){log('Нет изменений');return;}
  if(!confirm('Записать фьюзы?\n\n'+lines.join('\n')))return;
  // Отдельное подтверждение для CRC: биты 7:6 SYSCFG0 легко изменить случайно вместе с RSTPINCFG
  if(crc&&!confirm('Включается проверка CRC Flash при каждом старте (биты 7:6 SYSCFG0 ≠ 11).\n\n'+
     'Если во Flash нет верной контрольной суммы, программа не запустится, а для UPDI чип будет выглядеть '+
     'заблокированным. Вернуть его можно только через Chip Erase (кнопка «Вернуть UPDI»).\n\n'+
     'Обычно это не нужно. Включить проверку CRC?'))return;
  // Отдельное подтверждение: после этой записи обычный UPDI перестанет работать.
  // Высоковольтный вход надёжен только при SUT = 0: при долгом старте импульс попадает
  // в стартовый сброс, и чип выглядит заблокированным (проверено на макете).
  const sutAfter=ch.find(s=>s.startsWith('06='));
  const sut=(sutAfter?parseInt(sutAfter.slice(3),16):chipFuses[6])&7;
  if(pin&&!confirm('PA0 перестанет быть выводом UPDI.\n\nПрошивать, читать и стирать этот чип можно будет только '+
     'с включённым «Высоковольтным входом» и подключённым HV-модулем. Вернуть UPDI — кнопка «Вернуть UPDI».'+
     (sut?'\n\n! Время старта SUT = '+SUT[sut]+' мс. Высоковольтный вход надёжно работает только при SUT = 0 '+
      '(SYSCFG1, биты 2:0 = 000). Лучше записать SYSCFG1 в этой же операции.':'')+
     '\n\nПродолжить?'))return;
  const body={w:ch.join(',')};if(pin)body.rst='1';
  let j=await api('/fuses',{method:'POST',body:new URLSearchParams(body)});
  // Заблокированный чип: фьюзы можно записать только вместе с Chip Erase
  if(j&&!j.ok&&/заблокирован/.test(j.err||'')&&
     confirm('Чип заблокирован. Записать фьюзы вместе с Chip Erase?\n\nFlash будет стёрта, EEPROM — тоже, если EESAVE = 0.')){
    body.erase='1';
    j=await api('/fuses',{method:'POST',body:new URLSearchParams(body)});
  }
  if(j&&j.ok){log(j.msg,'ok');await info();}
}

// Области памяти в HEX от avr-gcc/XC8 (MPLAB): Flash с адреса 0, остальное — по «виртуальным» адресам
const REGIONS=[[0x810000,'eeprom'],[0x820000,'fuses'],[0x830000,'lock'],[0x840000,'sig'],[0x850000,'user']];

// Intel HEX -> образ Flash с адреса 0 (пустоты 0xFF) + прочие области как карты смещение -> байт
function parseHex(text){
  const flash=new Uint8Array(32768).fill(0xFF);let base=0,top=0,n=0;
  const h={eeprom:new Map(),fuses:new Map(),lock:new Map(),sig:new Map(),user:new Map()};
  for(const raw of text.split(/\r?\n/)){
    n++;const l=raw.trim();if(!l)continue;
    if(l[0]!==':')throw 'строка '+n+': нет ":"';
    const b=bytes(l.slice(1));
    if(b.length<5||b.length!==b[0]+5)throw 'строка '+n+': неверная длина';
    if(b.reduce((s,x)=>(s+x)&0xFF,0)!==0)throw 'строка '+n+': ошибка контрольной суммы';
    const len=b[0],addr=(b[1]<<8)|b[2],type=b[3];
    if(type===0){
      for(let i=0;i<len;i++){
        const a=base+addr+i,v=b[4+i];
        if(a<0x800000){
          if(a>=flash.length)throw 'адрес Flash 0x'+a.toString(16)+' больше 32 КБ';
          flash[a]=v;if(a+1>top)top=a+1;continue;
        }
        const r=REGIONS.find(([s])=>a>=s&&a<s+0x10000);
        if(!r)throw 'неизвестная область памяти, адрес 0x'+a.toString(16);
        h[r[1]].set(a-r[0],v);
      }
    }else if(type===1)break;
    else if(type===2)base=((b[4]<<8)|b[5])<<4;
    else if(type===4)base=((b[4]<<8)|b[5])<<16;
  }
  h.flash=flash.slice(0,top);
  return h;
}

// Рассказать, что в HEX есть кроме Flash. Фьюзы сравниваются с последним чтением чипа.
function reportExtra(h){
  if(h.fuses.size){
    const p=[...h.fuses].sort((x,y)=>x[0]-y[0]).map(([i,v])=>{
      const cur=chipFuses?chipFuses[i]:undefined;
      return (FUSES[i]||'0x'+hx(i))+'=0x'+hx(v)+(cur!==undefined&&cur!==v?' (на чипе 0x'+hx(cur)+')':'');
    });
    log('Фьюзы в HEX (с Flash не пишутся, см. «Фьюзы» → «Взять из HEX»): '+p.join(', ')+(chipFuses?'':'. Нажмите «Прочитать», чтобы сравнить с чипом'));
  }
  if(h.eeprom.size)log('В HEX есть EEPROM: '+h.eeprom.size+' Б — '+($('eh').checked?'будет записана':'пропущена (включите «EEPROM из HEX»)'));
  for(const [k,name] of [['lock','LOCKBIT'],['sig','сигнатура'],['user','USERROW']])
    if(h[k].size)log('В HEX есть '+name+' ('+h[k].size+' Б) — пропущено');
}

async function flash(){
  const f=$('hex').files[0];if(!f){log('Выберите .hex файл','bad');return;}
  let h;try{h=parseHex(await f.text());}catch(e){log('HEX: '+e,'bad');return;}
  if(!h.flash.length){log('HEX: в файле нет данных для Flash','bad');return;}
  reportExtra(h);
  log(f.name+': Flash '+h.flash.length+' байт, запись...');
  const fd=new FormData();fd.append('file',new Blob([h.flash]),'fw.bin');
  const j=await api('/flash?erase='+($('er').checked?1:0)+'&verify='+($('vf').checked?1:0),{method:'POST',body:fd});
  if(!j||!j.ok)return;
  log(j.msg,'ok');
  if($('eh').checked&&h.eeprom.size){
    const w=[...h.eeprom].map(([a,v])=>hx(a)+'='+hx(v)).join(',');
    const k=await api('/eeprom',{method:'POST',body:new URLSearchParams({w})});
    if(k&&k.ok)log('EEPROM из HEX: '+k.msg,'ok');
  }
}

async function erase(){
  if(!confirm('Стереть Flash (и EEPROM, если EESAVE=0)?'))return;
  const j=await api('/erase',{method:'POST'});if(j&&j.ok)log('Chip Erase выполнен','ok');
}

let eeOrig=[];
const cell=t=>{const d=document.createElement('div');d.className='a';d.textContent=t;return d;};
async function eeRead(){
  const j=await api('/eeprom');if(!j||!j.ok)return;
  eeOrig=bytes(j.data);const g=$('ee');g.innerHTML='';
  g.append(cell(''));for(let c=0;c<16;c++)g.append(cell(hx(c)));
  eeOrig.forEach((v,i)=>{
    if(i%16===0)g.append(cell(hx(i)));
    const e=document.createElement('input');e.maxLength=2;e.value=hx(v);e.dataset.i=i;
    e.oninput=()=>e.classList.toggle('chg',parseInt(e.value,16)!==eeOrig[i]);
    g.append(e);
  });
  $('eeinfo').textContent=eeOrig.length+' байт';log('EEPROM прочитана','ok');
}
async function eeWrite(){
  if(!eeOrig.length){log('Сначала прочитайте EEPROM','bad');return;}
  const ch=[];
  for(const e of document.querySelectorAll('#ee input')){
    const i=+e.dataset.i;
    if(!/^[0-9a-fA-F]{1,2}$/.test(e.value)){log('Неверное значение в ячейке 0x'+hx(i),'bad');e.focus();return;}
    const v=parseInt(e.value,16);if(v!==eeOrig[i])ch.push(hx(i)+'='+hx(v));
  }
  if(!ch.length){log('Нет изменений');return;}
  const j=await api('/eeprom',{method:'POST',body:new URLSearchParams({w:ch.join(',')})});
  if(j&&j.ok){log(j.msg,'ok');await eeRead();}
}
</script></body></html>)html";
