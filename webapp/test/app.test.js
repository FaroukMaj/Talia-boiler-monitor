'use strict';
// Everything runs against a fake broker on 127.0.0.1. No real boiler is contacted.
const { test } = require('node:test');
const assert = require('node:assert/strict');
const net = require('node:net');
const { once } = require('node:events');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { setTimeout: sleep } = require('node:timers/promises');
const { Aedes } = require('aedes');
const WebSocket = require('ws');
const { createApp } = require('../server/app');
const { validValue } = require('../server/boiler');

const ID = 'TEST001';

async function until(check, what) {
  for (let i = 0; i < 200; i++) {
    if (check()) return;
    await sleep(10);
  }
  assert.fail(`timed out waiting for ${what}`);
}

async function setup(t, times = {}, { unlock = true } = {}) {
  const broker = await Aedes.createBroker();
  const sent = []; // everything the web app publishes
  const clientIds = [];
  broker.on('publish', (packet, client) => {
    if (client) sent.push(`${packet.topic} ${packet.payload}`);
  });
  broker.on('client', (client) => clientIds.push(client.id));
  const tcp = net.createServer(broker.handle);
  tcp.listen(0, '127.0.0.1');
  await once(tcp, 'listening');

  const logs = [];
  const folder = fs.mkdtempSync(path.join(os.tmpdir(), '32wbc-'));
  const dataFile = path.join(folder, 'store.json');
  const app = createApp({ dataFile, times, log: (line) => logs.push(line), reconnectPeriod: 50 });
  app.server.listen(0, '127.0.0.1');
  await once(app.server, 'listening');
  const url = `127.0.0.1:${app.server.address().port}`;
  const device = { id: ID, host: '127.0.0.1', port: tcp.address().port, user: 'user-x', pass: 'secret-x' };

  const pages = [];
  async function open() {
    const page = new WebSocket(`ws://${url}/ws`);
    const seen = { state: null, errors: [], messages: [] };
    page.on('message', (data) => {
      const message = JSON.parse(data);
      seen.messages.push(message);
      if (message.type === 'state') seen.state = message.state;
      if (message.type === 'error') seen.errors.push(message.text);
      if (message.type === 'unlocked' || message.type === 'devices') seen.devices = message.devices;
      if (message.type === 'unlocked') seen.token = message.token;
    });
    pages.push(page);
    await once(page, 'open');
    return { seen, say: (message) => page.send(JSON.stringify(message)) };
  }
  const first = await open();
  const { seen } = first;
  if (unlock) {
    first.say({ type: 'setup', passcode: 'pass-123' });
    first.say({ type: 'add', device });
    await until(() => seen.devices?.length === 1, 'device saved');
  }

  t.after(async () => {
    pages.forEach((page) => page.terminate());
    await app.close();
    await new Promise((done) => broker.close(done));
    tcp.close();
    fs.rmSync(folder, { recursive: true, force: true });
  });
  const { say } = first;
  // The fake boiler speaking.
  const boiler = (name, text) => new Promise((done) => {
    broker.publish({ topic: `${ID}/Tx${name ? `/${name}` : ''}`, payload: Buffer.from(text), qos: 0, retain: false }, done);
  });
  const watch = async () => {
    say({ type: 'watch', id: ID });
    await until(() => sent.includes(`${ID}/Rx SYNC`), 'SYNC');
  };
  const online = async (mode = 'winter') => {
    await watch();
    await boiler('Mode', mode);
    await until(() => seen.state?.online && seen.state.values.mode === mode, 'online');
  };
  const command = (setting, value) => say({ type: 'command', setting, value });
  const commands = () => sent.filter((line) => !line.endsWith(' SYNC'));

  return { app, broker, sent, seen, logs, clientIds, url, say, boiler, watch, online, command, commands, open, device, dataFile };
}

test('allowed values', () => {
  for (const v of ['40', '82', '+1', '-1', '+20']) assert.ok(validValue('heater', v), v);
  for (const v of ['39', '83', '+21', '+0', '55.5', ' 55', '']) assert.ok(!validValue('heater', v), v);
  assert.ok(validValue('sanitaire', '36') && validValue('sanitaire', '60'));
  assert.ok(!validValue('sanitaire', '35') && !validValue('sanitaire', '61'));
  assert.ok(validValue('mode', 'off') && !validValue('mode', 'boot'));
});

test('sends SYNC with its own client ID and shows what the boiler reports', async (t) => {
  const x = await setup(t);
  await x.online();
  await x.boiler('Temp', '52');
  await x.boiler('heater', '2');
  await x.boiler('Error', '110');
  await x.boiler('', '{"mode":"winter"}');
  await until(() => x.seen.state.values.error === '110', 'values');
  assert.equal(x.seen.state.values.temp, '52');
  assert.equal(x.seen.state.values.heaterBars, '2');
  assert.equal(x.seen.state.values.heaterTemp, undefined); // nothing worked out
  assert.match(x.clientIds[0], /^32wbc-web-[0-9a-f]{8}$/);
  assert.ok(!x.logs.join('\n').match(/secret-x|user-x|127\.0\.0\.1/));
});

test('repeats SYNC and goes offline when nothing answers, then recovers', async (t) => {
  const x = await setup(t, { silence: 80, syncEvery: 150 });
  await x.watch();
  await until(() => x.seen.state?.online === false, 'offline');
  await until(() => x.sent.filter((l) => l === `${ID}/Rx SYNC`).length >= 3, 'periodic SYNC');
  await x.boiler('', '{}');
  await until(() => x.seen.state.online === true, 'online again');
});

test('one request per setting; only the result decides', async (t) => {
  const x = await setup(t);
  await x.online();
  x.command('heater', '55');
  x.command('heater', '+1');
  await until(() => x.seen.errors.length === 1, 'refusal of the second request');
  assert.deepEqual(x.commands(), [`${ID}/Rx/heater/temp 55`]);

  await x.boiler('heater/temp', '55'); // a new value alone is not a success
  await until(() => x.seen.state.values.heaterTemp === '55', 'setpoint');
  assert.equal(x.seen.state.pending.heater, '55');

  await x.boiler('heater/result', 'done: 55 C');
  await until(() => x.seen.state.results.heater?.ok === true, 'done');
  assert.deepEqual(x.seen.state.pending, {});

  for (const [text, ok] of [['already 55 C', true], ['refused: boiler off', false], ['failed: timeout', false]]) {
    x.command('heater', '55');
    await until(() => x.seen.state.pending.heater, 'pending');
    await x.boiler('heater/result', text);
    await until(() => x.seen.state.results.heater?.text === text, text);
    assert.equal(x.seen.state.results.heater.ok, ok);
  }
});

test('uses the right topics and never touches Rx/debug', async (t) => {
  const x = await setup(t);
  await x.online();
  x.command('mode', 'summer');
  x.command('sanitaire', '-1');
  x.command('debug', 'press 4 01');
  x.command('heater', '200');
  await until(() => x.seen.errors.length === 2, 'two refusals');
  await until(() => x.commands().length === 2, 'two commands');
  assert.deepEqual(x.commands(), [`${ID}/Rx/Mode summer`, `${ID}/Rx/sanitaire/temp -1`]);
});

test('no temperature changes while off or booting', async (t) => {
  const x = await setup(t);
  await x.online('off');
  x.command('heater', '50');
  await x.boiler('Mode', 'boot');
  x.command('sanitaire', '+1');
  await until(() => x.seen.errors.length === 2, 'refusals');
  assert.deepEqual(x.commands(), []);
  x.command('mode', 'winter');
  await until(() => x.commands().length === 1, 'mode command');
});

test('a request without a result times out and is not sent again', async (t) => {
  const x = await setup(t, { command: 80 });
  await x.online();
  x.command('mode', 'summer');
  await until(() => x.seen.state.results.mode?.ok === false, 'timeout');
  assert.match(x.seen.state.results.mode.text, /^failed: no result/);
  await sleep(200);
  assert.equal(x.commands().length, 1);
});

test('after a lost broker connection: subscribes and syncs again, replays nothing', async (t) => {
  const x = await setup(t);
  await x.online();
  x.command('mode', 'summer');
  await until(() => x.commands().length === 1, 'command');
  const syncs = () => x.sent.filter((l) => l === `${ID}/Rx SYNC`).length;
  const before = syncs();
  Object.values(x.broker.clients)[0].close();
  await until(() => x.seen.state.results.mode?.ok === false, 'request marked failed');
  await until(() => syncs() > before, 'SYNC after reconnect');
  assert.equal(x.commands().length, 1);
});

test('rejects wildcard device IDs and other web sites', async (t) => {
  const x = await setup(t);
  x.say({ type: 'watch', id: '#' });
  await until(() => x.seen.errors.length === 1, 'refusal');
  const other = new WebSocket(`ws://${x.url}/ws`, { origin: 'http://elsewhere.example' });
  const [error] = await once(other, 'error');
  assert.match(error.message, /401/);
});

test('serves only the page files', async (t) => {
  const x = await setup(t);
  assert.equal((await fetch(`http://${x.url}/`)).status, 200);
  assert.equal((await fetch(`http://${x.url}/app.js`)).status, 200);
  assert.equal((await fetch(`http://${x.url}/.env`)).status, 404);
  assert.equal((await fetch(`http://${x.url}/server/index.js`)).status, 404);
});

test('nothing works before the passcode', async (t) => {
  const x = await setup(t, {}, { unlock: false });
  await until(() => x.seen.messages[0]?.setup === true, 'asks for a new passcode');
  x.say({ type: 'add', device: x.device });
  x.say({ type: 'watch', id: ID });
  x.say({ type: 'command', setting: 'mode', value: 'off' });
  await until(() => x.seen.messages.length === 4, 'three refusals');
  assert.ok(x.seen.messages.every((m) => m.type === 'locked'));
  assert.deepEqual(x.sent, []);
  x.say({ type: 'setup', passcode: '123' });
  await until(() => x.seen.errors.length === 1, 'short passcode refused');
});

test('boilers are saved encrypted, and the password is never sent to the page', async (t) => {
  const x = await setup(t);
  const file = fs.readFileSync(x.dataFile, 'utf8');
  for (const secret of ['pass-123', 'secret-x', 'user-x', ID]) assert.ok(!file.includes(secret), secret);
  assert.ok(!JSON.stringify(x.seen.messages).includes('secret-x'));
  assert.deepEqual(x.seen.devices, [{ id: ID, host: '127.0.0.1', port: x.device.port, user: 'user-x' }]);

  const store = require('../server/store').createStore(x.dataFile); // as after a restart
  assert.equal(store.open('wrong-one'), false);
  assert.equal(store.open('pass-123'), true);
  assert.equal(store.get(ID).pass, 'secret-x');
});

test('wrong passcodes are limited; lock and remove work', async (t) => {
  const x = await setup(t);
  const other = await x.open();
  other.say({ type: 'setup', passcode: 'takeover1' }); // cannot be replaced
  for (let i = 0; i < 5; i++) other.say({ type: 'login', passcode: 'wrong-one' });
  other.say({ type: 'login', passcode: 'pass-123' });
  await until(() => other.seen.errors.length === 6, 'refusals');
  assert.match(other.seen.errors[5], /Too many/);

  x.say({ type: 'remove', id: ID });
  await until(() => x.seen.devices.length === 0, 'removed');
  const token = x.seen.token;
  x.say({ type: 'lock' });
  const third = await x.open();
  await sleep(50);
  third.say({ type: 'auth', token });
  await until(() => third.seen.messages.length === 2, 'answer');
  assert.equal(third.seen.messages[1].type, 'locked');
});
