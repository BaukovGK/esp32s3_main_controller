/* Контроллер обратного осмоса — Dashboard */
const POLL = 2000;
let timer = null;
let manualMask = 0;

const DI_NAMES = ['Источ.','Промбак','Пром.полн','Перм.полн','E-STOP','Нас.1','Нас.2','Нас.3'];
const DO_NAMES = ['RO1 Нас.под./мойки','RO2 Нас.1ст.','RO3 Нас.2ст.','RO4 ТЭН','RO5 Дозатор','RO6 Рез.','RO7 Рез.','RO8 Рез.'];
const ILK_NAMES = [
  'Аварийный стоп','Источник пуст','Промбак пуст',
  'P1 высокое','P3 высокое','P4 высокое',
  'Перегрев','dP фильтра',
  'Таймаут нас.1','Таймаут нас.2','Таймаут нас.3',
  'Обрыв датч. P1','Обрыв датч. P3','Обрыв датч. P4','Обрыв датч. T',
  'Рестарт в работе','Таймаут шага АВТО',
  'U сети L1/L2/L3','Перекос фаз','Перегрев KWS-306L'
];
const STATE_CLS = {IDLE:'st-idle',AUTO:'st-auto',WASHING:'st-washing',MANUAL:'st-manual',FAULT:'st-fault'};

function $(id){return document.getElementById(id);}
function v(x){return x===null||x===undefined?'---':(typeof x==='number'?x.toFixed(x<10?2:1):''+x);}

/* Polling */
async function poll(){
  try {
    const r = await fetch('/api/v1/status');
    if(!r.ok) throw r.status;
    const d = await r.json();
    update(d);
    $('conn').className='led on';
  } catch(e){
    $('conn').className='led off';
  }
  /* Аварии и MQTT — параллельно */
  pollAlarms();
  pollMqtt();
}

function start(){poll();timer=setInterval(poll,POLL);}

/* Update UI */
function update(d){
  /* Состояние */
  const se=$('v-state');
  se.textContent=d.state;
  se.className='big '+(STATE_CLS[d.state]||'');
  $('v-sub').textContent=d.auto_sub||d.wash_sub||'—';
  const fe=$('v-fault');
  fe.textContent=d.fault_flags||'Нет';
  if(d.fault_flags) fe.style.color='var(--err)'; else fe.style.color='';

  /* Кнопка подтверждения переключения кранов в ПРОМЫВКЕ */
  const wb=$('btn-wash-ok');
  if(wb){
    const waitWash=(d.state==='WASHING'&&d.wash_sub&&d.wash_sub.indexOf('WAIT_')===0);
    wb.style.display=waitWash?'':'none';
  }

  /* Сетевое имя и IP в шапке */
  if($('v-net')){
    $('v-net').textContent=(d.ip?('['+d.ip+' / '+(d.mdns||'ro-plant.local')+']'):'');
  }

  /* Аналоговые */
  renderAnalog(d.analog||[]);
  renderCommMa(d.ai_ma||[]);
  renderCommDi(d.di||0);
  /* Расход */
  renderFlow(d.flow||[]);
  /* Кондуктометры */
  renderCond(d.cond||[]);
  /* Электросеть 3 фазы */
  renderPower(d.power||{});
  /* Телеметрия */
  renderTelem(d.telemetry||{});
  /* DI/DO */
  renderBits('v-di',d.di||0,DI_NAMES);
  renderBits('v-do',d.do||0,DO_NAMES);
  /* Блокировки */
  renderIlk(d.interlocks||{});
  /* Дозатор */
  $('v-doser-st').textContent=d.doser?d.doser.state:'---';
  const db=$('btn-doser');
  if(d.doser){
    db.textContent=d.doser.enabled?'ВКЛ':'ВЫКЛ';
    db.className='btn small '+(d.doser.enabled?'green':'red');
  }
  /* Ручное */
  const ms=$('sec-manual');
  if(d.state==='MANUAL'){
    ms.style.display='';
    manualMask=d.do||0;
    renderManual();
  } else {
    ms.style.display='none';
  }
  /* Uptime */
  const s=d.uptime_s||0;
  const dd=Math.floor(s/86400),hh=Math.floor(s%86400/3600),mm=Math.floor(s%3600/60);
  $('v-uptime').textContent='Uptime: '+dd+'д '+hh+'ч '+mm+'м';
}

function renderAnalog(arr){
  const g=$('g-analog');
  g.innerHTML='';
  arr.forEach(a=>{
    const c=document.createElement('div');
    c.className='card'+(a.fault?' fault':'');
    const maTxt=(a.ma!==null&&a.ma!==undefined)?('<span class="sub">'+Number(a.ma).toFixed(2)+' мА</span>'):'';
    c.innerHTML='<label>'+a.name+'</label><span class="val">'+v(a.value)+'</span><span class="unit">'+a.unit+'</span>'+maTxt;
    g.appendChild(c);
  });
}

const AI_CH_LABELS=['AI1 (P1 0..6 бар)','AI2 (P2 0..6 бар)','AI3 (P3 0..40 бар)','AI4 (P4 0..10 бар)','AI5 (T 0..100°C)','AI6 (резерв)','AI7 (резерв)','AI8 (резерв)'];
function renderCommMa(maArr){
  const g=$('g-comm-ma');
  if(!g) return;
  g.innerHTML='';
  for(let i=0;i<8;i++){
    const ma=(i<maArr.length)?maArr[i]:null;
    const active=(i<5);
    let st='Модуль AI offline', cls=active?' fault':'';
    if(ma!==null&&ma!==undefined){
      if(ma<0.5){st=active?'ОБРЫВ / нет +24В':'Свободен (0 мА)'; cls=active?' fault':'';}
      else if(ma<3.5){st='Ниже 3.5 мА (авария)'; cls=' fault';}
      else if(ma<=20.5){st='Норма петли 4–20 мА'; cls='';}
      else {st='КЗ линии (>20.5 мА)!'; cls=' fault';}
    }
    const c=document.createElement('div');
    c.className='card'+cls;
    c.innerHTML='<label>'+AI_CH_LABELS[i]+'</label><span class="val">'+(ma===null||ma===undefined?'---':Number(ma).toFixed(2)+' мА')+'</span><span class="sub">'+st+'</span>';
    g.appendChild(c);
  }
}

const DI_COMM_META=[
  ['DI1: Уровень исходной','NC',true,'Вода есть (замкнут)','ПУСТО / нет перемычки XT4:1'],
  ['DI2: Уровень промбака','NC',true,'Вода есть (замкнут)','ПУСТО / нет перемычки XT4:2'],
  ['DI3: Промбак полон','NO',false,'Бак ПОЛОН','Норма (не полон)'],
  ['DI4: Бак пермеата полон','NO',false,'Бак ПОЛОН','Норма (не полон)'],
  ['DI5: Грибок E-STOP','NC',true,'НОРМА (цепь замкнута)','АВАРИЙНЫЙ СТОП! Проверьте XT4:5'],
  ['DI6: Контактор насоса 1','NO',false,'Включён (замкнут)','Выключен'],
  ['DI7: Контактор насоса 2','NO',false,'Включён (замкнут)','Выключен'],
  ['DI8: Контактор насоса 3','NO',false,'Включён (замкнут)','Выключен']
];
function renderCommDi(diMask){
  const g=$('g-comm-di');
  if(!g) return;
  g.innerHTML='';
  DI_COMM_META.forEach(([title,type,needClosed,txt1,txt0],idx)=>{
    const bit=(diMask>>idx)&1;
    const warn=(needClosed&&!bit);
    const c=document.createElement('div');
    c.className='card'+(warn?' fault':'');
    c.innerHTML='<label>'+title+' ['+type+']</label><span class="val" style="font-size:14px">'+(bit?'1 (ЗАМКН.)':'0 (РАЗОМКН.)')+'</span><span class="sub">'+(bit?txt1:txt0)+'</span>';
    g.appendChild(c);
  });
}

async function commScanRs485(){
  const msg=$('comm-rs485-msg'), grid=$('g-comm-rs485');
  msg.textContent='Сканирование шины RS-485 (9600 8N2)... подождите ~2–3 с';
  grid.innerHTML='';
  try{
    const r=await fetch('/api/v1/commissioning/rs485/scan',{method:'POST'});
    const d=await r.json();
    if(!d.ok){msg.textContent='Отказ: '+(d.error||'ошибка');return;}
    msg.textContent='Сканирование завершено:';
    (d.devices||[]).forEach(dev=>{
      const row=document.createElement('div');
      const cat=dev.warning?'cat-WARNING':(dev.online?'cat-INFO':(dev.addr===5?'cat-INFO':'cat-ALARM'));
      row.className='alarm-item '+cat;
      row.innerHTML='<span class="alarm-cat">Addr '+dev.addr+'</span>'
        +'<span><b>'+dev.detected+'</b> — '+dev.hint+'</span>';
      grid.appendChild(row);
    });
  }catch(e){msg.textContent='Ошибка связи с контроллером';}
}

async function commAssignKws(){
  if(!confirm('Перепрограммировать новый счётчик KWS-306L с заводского адреса 1 на рабочий адрес 20 (9600 бод)?\nУбедитесь, что клемма A+ модуля Waveshare AI временно отсоединена.')) return;
  const msg=$('comm-rs485-msg');
  msg.textContent='Запись регистра 0x000C = 0x0214 в KWS-306L...';
  try{
    const r=await fetch('/api/v1/commissioning/kws/assign',{method:'POST',headers:{'Content-Type':'application/json'},body:'{"from_addr":1,"to_addr":20}'});
    const d=await r.json();
    if(!d.ok){msg.textContent='Отказ: '+(d.error||'ошибка');alert(d.error||'Ошибка');return;}
    msg.textContent='Успешно! KWS-306L отвечает на адресе '+d.to_addr+(d.verified?(' (Ua='+v(d.ua)+'В, Ub='+v(d.ub)+'В, Uc='+v(d.uc)+'В)'):'')+'. Теперь подключите обратно провод A+ модуля Waveshare AI.';
  }catch(e){msg.textContent='Ошибка связи';}
}

async function commVerifyAll(){
  const msg=$('comm-rs485-msg');
  msg.textContent='Перевод Waveshare AI в режим 4–20 мА и проверка всех 5 приборов...';
  try{
    const r=await fetch('/api/v1/commissioning/verify',{method:'POST'});
    const d=await r.json();
    if(!d.ok){msg.textContent='Отказ: '+(d.error||'ошибка');return;}
    msg.textContent=(d.all_passed?'✅ ':'⚠️ ')+(d.message||'Готово');
    pollDiag();
  }catch(e){msg.textContent='Ошибка связи';}
}

async function commPulseDo(ch){
  const msg=$('comm-pulse-msg');
  msg.textContent='Тестовый импульс на RO'+ch+'...';
  try{
    const r=await fetch('/api/v1/commissioning/pulse_do',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({channel:ch,duration_ms:1200})});
    const d=await r.json();
    if(!d.ok){msg.textContent='Отказ: '+(d.error||'переключите в РУЧНОЙ режим');return;}
    if(d.feedback_di>0){
      msg.textContent=d.confirmed
        ?('✅ RO'+ch+' -> контактор DI'+d.feedback_di+' замкнулся за '+d.latency_ms+' мс (цепь исправна)')
        :('⚠️ RO'+ch+' сработало, но контакт обратной связи DI'+d.feedback_di+' НЕ замкнулся за 1200 мс!');
    } else {
      msg.textContent='✅ Импульс RO'+ch+' выполнен (1.2 с, реле отключено)';
    }
    poll();
  }catch(e){msg.textContent='Ошибка связи';}
}

function renderFlow(arr){
  const g=$('g-flow');
  g.innerHTML='';
  arr.forEach(f=>{
    const c=document.createElement('div');
    c.className='card'+(f.ok?'':' fault');
    c.innerHTML='<label>'+f.name+'</label><span class="val">'+v(f.flow)+'</span><span class="unit">м³/ч</span><span class="sub">V='+v(f.volume)+' м³</span>';
    g.appendChild(c);
  });
}

function renderCond(arr){
  const g=$('g-cond');
  g.innerHTML='';
  arr.forEach(c=>{
    const d=document.createElement('div');
    d.className='card'+(c.ok?'':' fault');
    d.innerHTML='<label>'+c.name+'</label><span class="val">'+v(c.value)+'</span><span class="unit">мкСм/см</span><span class="sub">T='+v(c.temp)+' °C</span>';
    g.appendChild(d);
  });
}

function renderPower(p){
  const g=$('g-power');
  if(!g) return;
  g.innerHTML='';
  const off=!p.online;
  const phases=[
    ['Фаза L1 (A)',p.ua,p.ia,p.pa,p.ea],
    ['Фаза L2 (B)',p.ub,p.ib,p.pb,p.eb],
    ['Фаза L3 (C)',p.uc,p.ic,p.pc,p.ec]
  ];
  phases.forEach(([lbl,u,i,pw,en])=>{
    const c=document.createElement('div');
    c.className='card'+(off?' fault':'');
    const iaStr=(i===null||i===undefined)?'---':Number(i).toFixed(3);
    c.innerHTML='<label>'+lbl+'</label><span class="val">'+v(u)+' В</span>'
      +'<span class="unit">'+iaStr+' А · '+v(pw)+' Вт</span>'
      +'<span class="sub">E='+v(en)+' кВт·ч</span>';
    g.appendChild(c);
  });
  const tot=[
    ['P суммарная',p.p_total,'Вт','cos φ='+v(p.pf)],
    ['Энергия установки',p.energy_total,'кВт·ч',off?'KWS OFFLINE':'Учёт активен'],
    ['Сеть / Счётчик',p.freq,'Гц','T='+v(p.temp)+' °C']
  ];
  tot.forEach(([lbl,val,u,sub])=>{
    const c=document.createElement('div');
    c.className='card'+(off?' fault':'');
    c.innerHTML='<label>'+lbl+'</label><span class="val">'+v(val)+'</span><span class="unit">'+u+'</span><span class="sub">'+sub+'</span>';
    g.appendChild(c);
  });
}

function renderTelem(t){
  const g=$('g-telem');
  const items=[
    ['dP фильтра',t.filter_dp,'бар'],
    ['Подача 1-й',t.stage1_feed,'м³/ч'],
    ['Извлеч. 2-й',t.recovery2,'%'],
    ['Извлеч. общ.',t.recovery_sys,'%'],
    ['Селект. 1-й',t.sel1,'%'],
    ['Селект. 2-й',t.sel2,'%']
  ];
  g.innerHTML='';
  items.forEach(([n,val,u])=>{
    const c=document.createElement('div');
    c.className='card';
    c.innerHTML='<label>'+n+'</label><span class="val">'+v(val)+'</span><span class="unit">'+u+'</span>';
    g.appendChild(c);
  });
}

function renderBits(id,mask,names){
  const el=$(id);
  el.innerHTML='';
  for(let i=0;i<8;i++){
    const b=document.createElement('span');
    b.className='bit '+((mask>>i)&1?'on':'off');
    b.textContent=i+1;
    b.title=names[i]||('DI'+(i+1));
    el.appendChild(b);
  }
}

function renderIlk(ilk){
  const g=$('g-interlocks');
  g.innerHTML='';
  const flags=ilk.flags||0;
  ILK_NAMES.forEach((name,i)=>{
    const active=(flags>>i)&1;
    const d=document.createElement('div');
    d.className='ilk-item';
    d.innerHTML='<span class="dot '+(active?'active':'ok')+'"></span>'+name;
    g.appendChild(d);
  });
}

function renderManual(){
  const g=$('g-manual');
  g.innerHTML='';
  for(let i=0;i<5;i++){
    const on=(manualMask>>i)&1;
    const d=document.createElement('div');
    d.className='manual-item';
    const name=DO_NAMES[i]||('RO'+(i+1));
    d.innerHTML=name+' <button class="toggle'+(on?' on':'')+'" onclick="toggleDO('+i+')"></button>';
    g.appendChild(d);
  }
}

/* Аварии */
async function pollAlarms(){
  try {
    const r=await fetch('/api/v1/alarms');
    if(!r.ok) return;
    const d=await r.json();
    renderAlarms(d.active||[]);
  } catch(e){}
}

function renderAlarms(arr){
  const g=$('g-alarms');
  const empty=$('alarm-empty');
  const badge=$('alarm-cnt');
  g.innerHTML='';
  if(!arr.length){
    empty.style.display='';
    badge.style.display='none';
    return;
  }
  empty.style.display='none';
  badge.textContent=arr.length;
  badge.style.display='';
  arr.forEach(a=>{
    const d=document.createElement('div');
    d.className='alarm-item cat-'+a.cat;
    const ts=a.ts?new Date(a.ts/1000).toLocaleTimeString():'';
    d.innerHTML='<span class="alarm-cat">'+a.cat+'</span>'
      +'<span class="alarm-time">'+ts+'</span>'
      +'<span>'+a.code+(a.value?' ('+a.value.toFixed(1)+')':'')+'</span>';
    g.appendChild(d);
  });
}

/* MQTT статус */
async function pollMqtt(){
  try {
    const r=await fetch('/api/v1/mqtt/status');
    if(!r.ok) return;
    const d=await r.json();
    const led=$('mqtt-led');
    if(led) led.className='led '+(d.connected?'on':'off');
  } catch(e){}
}

/* Диагностика (раз в 10с) */
let diagTimer=null;
async function pollDiag(){
  try {
    const r=await fetch('/api/v1/diagnostics');
    if(!r.ok) return;
    const d=await r.json();
    renderDiag(d);
  } catch(e){}
}

function renderDiag(d){
  const g=$('g-diag');
  if(!g) return;
  const items=[
    ['Heap свобод.',fmtBytes(d.heap_free),''],
    ['Heap мин.',fmtBytes(d.heap_min),''],
    ['Uptime',fmtUptime(d.uptime_s),'']
  ];
  /* Стеки задач */
  if(d.stack){
    for(const [name,val] of Object.entries(d.stack)){
      items.push(['Стек '+name,val+' Б','']);
    }
  }
  /* Modbus (массив объектов {addr, errors, online}) */
  if(Array.isArray(d.modbus)){
    d.modbus.forEach(m=>{
      items.push(['MB Sl.'+m.addr,(m.online?'OK':'OFFLINE')+(m.errors?' ('+m.errors+' ош.)':''),'']);
    });
  }
  g.innerHTML='';
  items.forEach(([n,val,u])=>{
    const c=document.createElement('div');
    c.className='card';
    c.innerHTML='<label>'+n+'</label><span class="val" style="font-size:14px">'+val+'</span>';
    g.appendChild(c);
  });
}

function fmtBytes(b){
  if(b>=1024*1024) return (b/1024/1024).toFixed(1)+' МБ';
  if(b>=1024) return (b/1024).toFixed(1)+' КБ';
  return b+' Б';
}
function fmtUptime(s){
  if(!s) return '---';
  const dd=Math.floor(s/86400),hh=Math.floor(s%86400/3600),mm=Math.floor(s%3600/60);
  return dd+'д '+hh+'ч '+mm+'м';
}

/* Команды */
async function sendCmd(cmd){
  try {
    const r=await fetch('/api/v1/command',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({cmd})});
    const d=await r.json();
    if(!d.ok) alert(d.error||'Ошибка');
    poll();
  } catch(e){alert('Нет связи');}
}

async function toggleDoser(){
  const cur=$('btn-doser').textContent==='ВКЛ';
  try {
    await fetch('/api/v1/doser/enable',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({enabled:!cur})});
    poll();
  } catch(e){}
}

async function toggleDO(bit){
  manualMask^=(1<<bit);
  try {
    await fetch('/api/v1/manual/do',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({mask:manualMask})});
    poll();
  } catch(e){}
}

/* Настройки */
async function loadConfig(){
  try {
    const r=await fetch('/api/v1/config');
    const c=await r.json();
    $('c-p1').value=c.pressure.p1_max;
    $('c-p3').value=c.pressure.p3_max;
    $('c-p4').value=c.pressure.p4_max;
    $('c-dp').value=c.pressure.filter_dp_warn;
    $('c-drun').value=c.doser.run_time_min;
    $('c-dcyc').value=c.doser.cycle_time_min;
    $('c-wt').value=c.washing.target_temp_C;
    $('c-wm').value=c.washing.max_temp_C;
    $('c-wo').value=c.washing.t_overshoot_C;
    if($('c-whys')) $('c-whys').value=c.washing.hysteresis_C;
    if($('c-wdos')) $('c-wdos').value=c.washing.doser_time_s;
    if($('c-wheat')) $('c-wheat').value=c.washing.heat_timeout_min;
    if($('c-wsup')) $('c-wsup').value=c.washing.supply_time_min;
    if($('c-wdrn')) $('c-wdrn').value=c.washing.drain_time_min;
    $('c-tconf').value=c.timeouts.pump_confirm_ms;
    $('c-tramp').value=c.timeouts.pump_ramp_ms;
    if($('c-tstep')) $('c-tstep').value=c.timeouts.step_timeout_s;
    if(c.kws){
      if($('c-kvmin')) $('c-kvmin').value=c.kws.voltage_min_V;
      if($('c-kvmax')) $('c-kvmax').value=c.kws.voltage_max_V;
      if($('c-kvimb')) $('c-kvimb').value=c.kws.max_imbalance_V;
      if($('c-ktmax')) $('c-ktmax').value=c.kws.temp_max_C;
    }
    if(c.mqtt){
      $('c-mqtt-uri').value=c.mqtt.broker_uri||'';
      $('c-mqtt-user').value=c.mqtt.username||'';
      $('c-mqtt-pass').value=c.mqtt.password||'';
      $('c-mqtt-id').value=c.mqtt.client_id||'';
      $('c-mqtt-intv').value=c.mqtt.publish_interval_s||5;
      $('c-mqtt-en').checked=!!c.mqtt.enabled;
    }
  } catch(e){}
}

async function saveCfg(section){
  let body={};
  switch(section){
    case 'pressure':
      body={p1_max:+$('c-p1').value,p3_max:+$('c-p3').value,p4_max:+$('c-p4').value,filter_dp_warn:+$('c-dp').value};
      break;
    case 'doser':
      body={run_time_min:+$('c-drun').value,cycle_time_min:+$('c-dcyc').value};
      break;
    case 'washing':
      body={
        target_temp_C:+$('c-wt').value,max_temp_C:+$('c-wm').value,t_overshoot_C:+$('c-wo').value,
        hysteresis_C:+$('c-whys').value,doser_time_s:+$('c-wdos').value,
        heat_timeout_min:+$('c-wheat').value,supply_time_min:+$('c-wsup').value,drain_time_min:+$('c-wdrn').value
      };
      break;
    case 'timeouts':
      body={pump_confirm_ms:+$('c-tconf').value,pump_ramp_ms:+$('c-tramp').value,step_timeout_s:+$('c-tstep').value};
      break;
    case 'kws':
      body={voltage_min_V:+$('c-kvmin').value,voltage_max_V:+$('c-kvmax').value,max_imbalance_V:+$('c-kvimb').value,temp_max_C:+$('c-ktmax').value};
      break;
    case 'mqtt':
      body={broker_uri:$('c-mqtt-uri').value,username:$('c-mqtt-user').value,client_id:$('c-mqtt-id').value,publish_interval_s:+$('c-mqtt-intv').value,enabled:$('c-mqtt-en').checked?1:0};
      if($('c-mqtt-pass').value!=='***') body.password=$('c-mqtt-pass').value;
      break;
  }
  try {
    const r=await fetch('/api/v1/config/'+section,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});
    const d=await r.json();
    if(d.ok) alert('Сохранено!'); else alert(d.error||'Ошибка');
  } catch(e){alert('Нет связи');}
}

/* OTA обновление прошивки */
async function pollOta(){
  try {
    const r=await fetch('/api/v1/ota/status');
    if(!r.ok) return;
    const d=await r.json();
    if($('ota-ver')) $('ota-ver').textContent=(d.version||'---')+(d.pending_verify?' (тест 10с)':'');
    if($('ota-part')) $('ota-part').textContent=(d.partition||'---')+' → '+(d.next_partition||'---');
    if($('ota-st')){
      $('ota-st').textContent=d.allowed?('Готов ('+d.state+')'):(d.state!=='idle'?d.state+' '+d.progress+'%':(d.block_reason||'Заблокировано'));
      $('ota-st').style.color=d.allowed?'var(--ok, #22c55e)':'var(--err, #ef4444)';
    }
    if($('btn-ota-rb')) $('btn-ota-rb').style.display=(d.rollback_available&&d.allowed)?'':'none';
    if(d.state==='pulling'||d.state==='receiving'||d.state==='rebooting'){
      $('ota-prog-wrap').style.display='';
      $('ota-prog').value=d.progress||0;
      $('ota-msg').textContent='Статус OTA: '+d.state+' ('+(d.progress||0)+'%)';
    } else if(d.state==='error'&&d.error){
      $('ota-prog-wrap').style.display='';
      $('ota-msg').textContent='Ошибка OTA: '+d.error;
    }
  } catch(e){}
}

function uploadOtaFile(){
  const fi=$('ota-file');
  if(!fi||!fi.files.length){alert('Выберите файл прошивки .bin');return;}
  const file=fi.files[0];
  if(!confirm('Прошить контроллер файлом '+file.name+' ('+fmtBytes(file.size)+')? Установка должна быть в режиме IDLE.')) return;
  $('ota-prog-wrap').style.display='';
  $('ota-prog').value=0;
  $('ota-msg').textContent='Передача прошивки...';
  $('btn-ota-up').disabled=true;

  const xhr=new XMLHttpRequest();
  xhr.open('POST','/api/v1/ota/upload',true);
  xhr.setRequestHeader('Content-Type','application/octet-stream');
  xhr.upload.onprogress=function(e){
    if(e.lengthComputable){
      const pct=Math.round((e.loaded*100)/e.total);
      $('ota-prog').value=pct;
      $('ota-msg').textContent='Загружено '+pct+'% ('+fmtBytes(e.loaded)+' / '+fmtBytes(e.total)+')';
    }
  };
  xhr.onload=function(){
    $('btn-ota-up').disabled=false;
    let resp={};
    try{resp=JSON.parse(xhr.responseText);}catch(e){}
    if(xhr.status===200&&resp.ok){
      $('ota-prog').value=100;
      $('ota-msg').textContent='Прошивка записана в '+resp.partition+' (версия '+resp.version+'). Перезагрузка МК...';
      setTimeout(()=>{location.reload();},6000);
    } else {
      $('ota-msg').textContent='Ошибка: '+(resp.error||('HTTP '+xhr.status));
    }
  };
  xhr.onerror=function(){
    $('btn-ota-up').disabled=false;
    $('ota-msg').textContent='Ошибка сети при загрузке прошивки';
  };
  xhr.send(file);
}

async function pullOtaUrl(){
  const url=($('ota-url').value||'').trim();
  if(!url){alert('Укажите http:// URL файла .bin');return;}
  if(!confirm('Скачать и установить прошивку с '+url+'?')) return;
  try {
    const r=await fetch('/api/v1/ota/pull',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({url})});
    const d=await r.json();
    $('ota-prog-wrap').style.display='';
    if(d.ok){
      $('ota-msg').textContent='Запущено фоновое скачивание прошивки...';
      pollOta();
    } else {
      $('ota-msg').textContent='Ошибка: '+(d.error||'отказ');
    }
  } catch(e){alert('Нет связи');}
}

async function rollbackOta(){
  if(!confirm('Выполнить откат на предыдущий раздел прошивки и перезагрузить контроллер?')) return;
  try {
    const r=await fetch('/api/v1/ota/rollback',{method:'POST'});
    const d=await r.json();
    if(d.ok){
      alert('Контроллер перезагружается в предыдущий слот...');
      setTimeout(()=>{location.reload();},5000);
    } else {
      alert(d.error||'Откат недоступен');
    }
  } catch(e){}
}

/* Запуск */
loadConfig();
start();
pollDiag();
pollOta();
diagTimer=setInterval(()=>{pollDiag();pollOta();},5000);
