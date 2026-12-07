'use strict';
// Web server + WebSocket on one side, one MQTT connection per boiler on the other.
const http = require('node:http');
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const mqtt = require('mqtt');
const { WebSocketServer } = require('ws');
const { Boiler } = require('./boiler');
const { createStore } = require('./store');

const PUBLIC = path.join(__dirname, '..', 'public');
const FILES = {
  '/': ['index.html', 'text/html'],
  '/app.js': ['app.js', 'text/javascript'],
  '/style.css': ['style.css', 'text/css'],
};
// No MQTT wildcards or slashes: the ID is used to build topics.
const DEVICE_ID = /^[A-Za-z0-9_-]{1,32}$/;
const HOSTNAME = /^[A-Za-z0-9.:-]{1,253}$/;
const MIN_PASSCODE = 6;
const MAX_TRIES = 5;

function checkDevice(input) {
  const text = (value) => (typeof value === 'string' ? value : '');
  const device = {
    id: text(input?.id).trim(),
    host: text(input?.host).trim(),
    port: Number(input?.port),
    user: text(input?.user),
    pass: text(input?.pass),
  };
  if (!DEVICE_ID.test(device.id)) return { error: 'The boiler ID may only contain letters, digits, - and _' };
  if (!HOSTNAME.test(device.host)) return { error: 'Enter the broker computer as a name or IP address' };
  if (!Number.isInteger(device.port) || device.port < 1 || device.port > 65535) return { error: 'The port must be 1 to 65535' };
  if (device.user.length > 200 || device.pass.length > 200) return { error: 'Login or password is too long' };
  return { device };
}

function createApp({ dataFile, times, log = console.log, reconnectPeriod = 5000, lockMs = 60_000 }) {
  const store = createStore(dataFile);
  const links = new Map(); // id -> { boiler, client, watchers:Set }
  const tokens = new Set(); // unlocked browsers, until the server restarts
  let tries = 0;
  let lockedUntil = 0;

  function connect(device) {
    const watchers = new Set();
    const client = mqtt.connect({
      protocol: 'mqtt',
      host: device.host,
      port: device.port,
      username: device.user || undefined,
      password: device.user ? device.pass : undefined,
      clientId: `32wbc-web-${crypto.randomBytes(4).toString('hex')}`,
      reconnectPeriod,
      resubscribe: false, // done below, so SYNC follows the subscription
      queueQoSZero: false, // never deliver an old command after a reconnect
    });
    const boiler = new Boiler(device.id, (topic, text) => {
      if (client.connected) client.publish(topic, text, { qos: 0, retain: false });
    }, times);

    client.on('connect', () => {
      client.subscribe([`${device.id}/Tx`, `${device.id}/Tx/#`], (err, granted) => {
        if (err || granted?.some((g) => g.qos === 128)) {
          log(`The broker refused the subscription for ${device.id}`);
          return;
        }
        if (client.connected) boiler.start();
      });
    });
    client.on('close', () => {
      if (boiler.connected) boiler.stop();
    });
    // Only the error code: messages can contain the broker address.
    client.on('error', (err) => log(`MQTT error for ${device.id}: ${err.code ?? 'connection failed'}`));
    client.on('message', (topic, payload, packet) => {
      if (packet.retain) return; // the device never retains; an old message is not a sign of life
      boiler.receive(topic, payload.toString().slice(0, 500));
    });
    boiler.on('change', () => {
      const message = JSON.stringify({ type: 'state', state: boiler.snapshot() });
      for (const socket of watchers) socket.send(message);
    });

    const link = { boiler, client, watchers };
    links.set(device.id, link);
    return link;
  }

  async function disconnect(id) {
    const link = links.get(id);
    if (!link) return;
    links.delete(id);
    link.boiler.close();
    await link.client.endAsync(true);
  }

  const server = http.createServer((req, res) => {
    const file = FILES[req.url.split('?')[0]];
    if (!file || req.method !== 'GET') {
      res.writeHead(404).end('Not found');
      return;
    }
    res.writeHead(200, {
      'Content-Type': `${file[1]}; charset=utf-8`,
      'Content-Security-Policy': "default-src 'self'; frame-ancestors 'none'",
      'X-Content-Type-Options': 'nosniff',
      'Cache-Control': 'no-cache',
    });
    fs.createReadStream(path.join(PUBLIC, file[0])).pipe(res);
  });

  const sockets = new WebSocketServer({
    server,
    path: '/ws',
    maxPayload: 2048,
    // Stops other web sites open in the same browser from controlling the boiler.
    verifyClient: ({ origin, req }) => !origin || origin === `http://${req.headers.host}`,
  });

  sockets.on('connection', (socket, req) => {
    // Only someone at the server's own computer may choose the first passcode.
    const local = ['127.0.0.1', '::1', '::ffff:127.0.0.1'].includes(req.socket.remoteAddress);
    let token = null;
    let watching = null;

    const send = (message) => socket.send(JSON.stringify(message));
    const fail = (text) => send({ type: 'error', text });
    const leave = () => {
      links.get(watching)?.watchers.delete(socket);
      watching = null;
    };
    const unlocked = () => token !== null && tokens.has(token);
    const unlock = (value) => {
      token = value;
      socket.token = value;
      tokens.add(token);
      send({ type: 'unlocked', token, devices: store.list() });
    };
    const locked = () => send({ type: 'locked', setup: !store.exists() });
    const broadcastDevices = () => {
      const message = JSON.stringify({ type: 'devices', devices: store.list() });
      for (const other of sockets.clients) if (other.isUnlocked?.()) other.send(message);
    };
    socket.isUnlocked = unlocked;

    const handlers = {
      auth(msg) {
        if (tokens.has(msg.token)) unlock(msg.token);
        else locked();
      },
      setup({ passcode }) {
        if (store.exists()) return locked();
        if (!local) return fail('Choose the first passcode on the computer that runs the app');
        if (typeof passcode !== 'string' || passcode.length < MIN_PASSCODE) {
          return fail(`The passcode needs at least ${MIN_PASSCODE} characters`);
        }
        store.create(passcode);
        unlock(crypto.randomBytes(24).toString('hex'));
      },
      login({ passcode }) {
        if (!store.exists()) return locked();
        if (Date.now() < lockedUntil) return fail('Too many wrong passcodes. Wait a minute.');
        if (typeof passcode !== 'string' || !store.open(passcode)) {
          if (++tries >= MAX_TRIES) {
            tries = 0;
            lockedUntil = Date.now() + lockMs;
          }
          return fail('Wrong passcode');
        }
        tries = 0;
        unlock(crypto.randomBytes(24).toString('hex'));
      },
    };

    // Everything below needs the passcode first.
    const privateHandlers = {
      add(msg) {
        const { device, error } = checkDevice(msg.device);
        if (error) return fail(error);
        if (store.get(device.id)) return fail('That boiler is already in the list');
        store.add(device);
        broadcastDevices();
        send({ type: 'added' });
      },
      remove({ id }) {
        if (!store.get(id)) return;
        store.remove(id);
        disconnect(id);
        broadcastDevices();
      },
      watch({ id }) {
        leave();
        const device = store.get(id);
        if (!device) return fail('Unknown boiler');
        const link = links.get(id) ?? connect(device);
        watching = id;
        link.watchers.add(socket);
        send({ type: 'state', state: link.boiler.snapshot() });
      },
      leave,
      command(msg) {
        const reason = links.get(watching)?.boiler.command(msg.setting, msg.value);
        if (reason) fail(`Not sent: ${reason}`);
      },
      refresh() {
        if (!links.get(watching)?.boiler.sync()) fail('Not sent: not connected to the broker');
      },
      lock() {
        // Forget this browser, in all its tabs.
        tokens.delete(token);
        for (const other of sockets.clients) {
          if (other !== socket && other.token === token) other.close();
        }
        leave();
        locked();
      },
    };

    socket.on('error', () => socket.terminate());
    socket.on('close', leave);
    socket.on('message', (data) => {
      let msg;
      try {
        msg = JSON.parse(data);
      } catch {
        return;
      }
      const type = msg?.type;
      try {
        if (Object.hasOwn(handlers, type)) handlers[type](msg);
        else if (Object.hasOwn(privateHandlers, type)) {
          if (unlocked()) privateHandlers[type](msg);
          else locked();
        }
      } catch (err) {
        log(`Request failed: ${err.code ?? err.name}`);
        fail('That did not work. Check the server window.');
      }
    });
    locked();
  });

  async function close() {
    for (const socket of sockets.clients) socket.terminate();
    sockets.close();
    server.closeAllConnections();
    await new Promise((done) => server.close(done));
    await Promise.all([...links.keys()].map(disconnect));
  }

  return { server, close };
}

module.exports = { createApp };
