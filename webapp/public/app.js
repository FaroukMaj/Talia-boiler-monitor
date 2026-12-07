'use strict';
const $ = (selector, root = document) => root.querySelector(selector);
const $$ = (selector, root = document) => [...root.querySelectorAll(selector)];

let deviceId = ''; // the boiler on screen
let state = null;
let socket = null;
let screen = null; // lock | list | add | panel
let setup = false;
let devices = [];

// The unlock token lasts as long as the browser tab.
const token = {
  get: () => sessionStorage.getItem('token'),
  set: (value) => (value ? sessionStorage.setItem('token', value) : sessionStorage.removeItem('token')),
};

function show(name) {
  screen = name;
  for (const id of ['lock', 'list', 'add']) $(`#${id}Screen`).hidden = id !== name;
  $('#panel').hidden = name !== 'panel';
  $('#notice').textContent = '';
}

function showLock() {
  deviceId = '';
  state = null;
  devices = [];
  $('#devices').replaceChildren();
  $('#addScreen').reset();
  $('#lockScreen').reset();
  show('lock');
  $('#lockTitle').textContent = setup ? 'Choose a passcode' : 'Enter passcode';
  $('#lockButton').textContent = setup ? 'Save passcode' : 'Unlock';
  $('#repeatRow').hidden = !setup;
  $('#repeat').required = setup;
  $('#passcode').minLength = setup ? 6 : 0;
}

function showList() {
  if (deviceId) send({ type: 'leave' });
  deviceId = '';
  state = null;
  show('list');
  drawList();
}

function openBoiler(id) {
  deviceId = id;
  state = null;
  show('panel');
  $('#boilerName').textContent = id;
  send({ type: 'watch', id });
  render();
}

function drawList() {
  const items = devices.map((device) => {
    const item = document.createElement('li');
    const open = document.createElement('button');
    open.type = 'button';
    open.className = 'device';
    const name = document.createElement('strong');
    name.textContent = device.id;
    const where = document.createElement('small');
    where.textContent = `${device.host}:${device.port}`;
    open.append(name, where);
    open.onclick = () => openBoiler(device.id);
    const remove = document.createElement('button');
    remove.type = 'button';
    remove.className = 'plain';
    remove.textContent = 'Remove';
    remove.onclick = () => {
      if (confirm(`Remove ${device.id} from this app?`)) send({ type: 'remove', id: device.id });
    };
    item.append(open, remove);
    return item;
  });
  if (!items.length) {
    const empty = document.createElement('li');
    empty.textContent = 'No boiler added yet.';
    items.push(empty);
  }
  $('#devices').replaceChildren(...items);
}

// ---- 7-segment digits ----
const SEGMENTS = { // a b c d e f g
  a: '8,0 42,0 36,8 14,8', b: '44,2 44,48 36,42 36,10', c: '44,52 44,98 36,90 36,58',
  d: '14,92 36,92 42,100 8,100', e: '6,52 14,58 14,90 6,98', f: '6,2 14,10 14,42 6,48',
  g: '8,50 14,46 36,46 42,50 36,54 14,54',
};
const GLYPHS = {
  0: 'abcdef', 1: 'bc', 2: 'abdeg', 3: 'abcdg', 4: 'bcfg', 5: 'acdfg', 6: 'acdefg', 7: 'abc',
  8: 'abcdefg', 9: 'abcdfg', '-': 'g', ' ': '',
};

function drawDigits(text) {
  const svg = $('#digits');
  const chars = text.slice(-3).padStart(3, ' ');
  svg.setAttribute('aria-label', text.trim());
  svg.replaceChildren(...[...chars].map((char, i) => {
    const group = document.createElementNS('http://www.w3.org/2000/svg', 'g');
    group.setAttribute('transform', `translate(${i * 56 + 18} 0) skewX(-8)`);
    for (const [name, points] of Object.entries(SEGMENTS)) {
      const polygon = document.createElementNS('http://www.w3.org/2000/svg', 'polygon');
      polygon.setAttribute('points', points);
      if ((GLYPHS[char] ?? 'g').includes(name)) polygon.setAttribute('class', 'lit');
      group.append(polygon);
    }
    return group;
  }));
}

// Bars show only what the boiler reports, never a value worked out from a temperature.
function drawBars(box, value) {
  const known = /^[0-6]$/.test(value ?? '');
  $$('i', box).forEach((bar, i) => bar.classList.toggle('lit', known && i < Number(value)));
  box.classList.toggle('unknown', !known);
  box.setAttribute('aria-label', `${box.id === 'heaterBars' ? 'Heating' : 'Hot water'} bars: ${known ? value : 'unknown'}`);
}

// ---- page ----
const number = (value) => (/^-?\d+(\.\d+)?$/.test(value ?? '') ? value : null);

function render() {
  const v = state?.values ?? {};
  const live = Boolean(state?.connected && state.online);

  const link = !socket || socket.readyState !== WebSocket.OPEN ? ['No connection to the web server', 'bad']
    : !state || (state.connected && state.online === null) ? ['Waiting for the boiler', '']
    : !state.connected ? ['No connection to the MQTT broker', 'bad']
    : state.online ? ['Online', 'good'] : ['Boiler offline', 'bad'];
  $('#link').textContent = link[0];
  $('#link').className = link[1];
  $('#lcd').classList.toggle('stale', !live);

  const error = v.error && v.error !== 'none' ? v.error : null;
  $$('[data-lcd]').forEach((el) => el.classList.toggle('lit', el.dataset.lcd === v.mode));
  drawDigits(error ?? number(v.temp) ?? '--');
  $('#digitsLabel').textContent = error ? 'ERROR' : '°C';
  drawBars($('#heaterBars'), v.heaterBars);
  drawBars($('#waterBars'), v.waterBars);

  const flame = v.flame;
  const burning = flame === 'on' || /^[1-6]$/.test(flame ?? '');
  $('#flameIcon').classList.toggle('lit', burning);
  $$('#flameBars i').forEach((bar, i) => bar.classList.toggle('lit', i < Number(flame)));
  $('#flameText').textContent = `Flame ${flame ?? '--'}`;
  $('#screenText').textContent = v.screen && v.screen !== 'none' ? v.screen : '';
  const message = v.message && v.message !== 'none' ? v.message : '';
  $('#errorText').textContent = error ? `Error ${error}${message ? `: ${message}` : ''}` : message;

  const adjustable = live && ['winter', 'summer', 'antifreeze'].includes(v.mode);
  for (const control of $$('.control')) {
    const { setting, min, max } = control.dataset;
    const setpoint = number(setting === 'heater' ? v.heaterTemp : v.waterTemp);
    const pending = state?.pending[setting];
    $('.now', control).textContent = number(v.temp) ? `${v.temp}°` : '--';
    $('.set', control).textContent = setpoint ? `${setpoint}°C` : 'unknown';
    const share = setpoint ? Math.min(1, Math.max(0, (setpoint - min) / (max - min))) : 0;
    $('.arc', control).style.strokeDasharray = `${share * 100} 100`;
    $('.arc', control).style.opacity = setpoint ? 1 : 0;
    $$('button, input', control).forEach((el) => { el.disabled = !adjustable || pending !== undefined; });
    showResult($('.result', control), setting, adjustable || !live ? '' : 'Temperatures cannot be changed while the boiler is off or booting.');
  }

  $$('[data-mode]').forEach((button) => {
    button.setAttribute('aria-pressed', String(button.dataset.mode === v.mode));
    button.disabled = !live || state.pending.mode !== undefined;
  });
  showResult($('#modeResult'), 'mode', '');
  $('#refresh').disabled = !state?.connected;
  $('#status').textContent = v.status ?? '';
}

function showResult(el, setting, hint) {
  const pending = state?.pending[setting];
  const result = state?.results[setting];
  el.textContent = pending !== undefined ? `Sent ${pending}, waiting for the boiler…` : result?.text ?? hint;
  el.className = `result ${pending === undefined && result ? (result.ok ? 'good' : 'bad') : ''}`;
}

function send(message) {
  $('#notice').textContent = '';
  if (socket?.readyState === WebSocket.OPEN) socket.send(JSON.stringify(message));
  else $('#notice').textContent = 'Not sent: no connection to the web server';
}

// Buttons are disabled at once, so a double tap cannot send twice.
function command(setting, value, buttons) {
  buttons.forEach((el) => { el.disabled = true; });
  send({ type: 'command', setting, value });
}

function connect() {
  socket = new WebSocket(`ws://${location.host}/ws`);
  let greeted = false;
  socket.onmessage = ({ data }) => {
    const message = JSON.parse(data);
    if (message.type === 'locked') {
      // The first message of a connection: try the token before asking again.
      setup = message.setup;
      if (!greeted && token.get()) send({ type: 'auth', token: token.get() });
      else {
        token.set(null);
        showLock();
      }
      greeted = true;
    } else if (message.type === 'unlocked') {
      token.set(message.token);
      devices = message.devices;
      if (devices.some((d) => d.id === deviceId)) openBoiler(deviceId);
      else showList();
    } else if (message.type === 'devices') {
      devices = message.devices;
      if (deviceId && !devices.some((d) => d.id === deviceId)) showList();
      else drawList();
    } else if (message.type === 'added') {
      $('#addScreen').reset();
      showList();
    } else if (message.type === 'error') {
      $('#notice').textContent = message.text;
    } else if (message.state.id === deviceId) {
      state = message.state;
    }
    render();
  };
  socket.onclose = () => {
    state = null;
    $('#notice').textContent = 'No connection to the web server';
    render();
    setTimeout(connect, 3000);
  };
}

// ---- setup ----
for (const box of $$('.bars > div, #flameBars')) {
  for (let i = 0; i < 6; i++) box.append(document.createElement('i'));
}

for (const control of $$('.control')) {
  const { setting, min, max } = control.dataset;
  control.append($('#dialTemplate').content.cloneNode(true));
  const input = $('input', control);
  input.min = min;
  input.max = max;
  input.placeholder = `${min}–${max}`;
  const buttons = $$('button', control);
  $$('.step', control).forEach((button) => {
    button.onclick = () => command(setting, button.dataset.step, buttons);
  });
  $('.exact', control).onsubmit = (event) => {
    event.preventDefault();
    command(setting, input.value, buttons);
    input.value = '';
  };
}

$$('[data-mode]').forEach((button) => {
  button.onclick = () => command('mode', button.dataset.mode, $$('[data-mode]'));
});
$('#refresh').onclick = () => send({ type: 'refresh' });
$('#back').onclick = showList;
$('#showAdd').onclick = () => show('add');
$('#cancelAdd').onclick = () => {
  $('#addScreen').reset();
  showList();
};
$('#lockApp').onclick = () => send({ type: 'lock' });
$('#lockScreen').onsubmit = (event) => {
  event.preventDefault();
  const passcode = $('#passcode').value;
  if (setup && passcode !== $('#repeat').value) {
    $('#notice').textContent = 'The two passcodes are different';
    return;
  }
  send({ type: setup ? 'setup' : 'login', passcode });
};
$('#addScreen').onsubmit = (event) => {
  event.preventDefault();
  send({ type: 'add', device: Object.fromEntries(new FormData(event.target)) });
};

connect();
render();
