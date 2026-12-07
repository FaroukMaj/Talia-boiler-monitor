'use strict';
// Demo without hardware: a fake broker and a fake boiler on this computer.
// Run `node test/fake-boiler.js`, then open http://127.0.0.1:3100
// Add a boiler with any ID, computer 127.0.0.1, port 18830, no login.
const net = require('node:net');
const { once } = require('node:events');

async function main() {
  if (process.env.NODE_TEST_CONTEXT) return; // not a test file
  const { Aedes } = require('aedes');
  const { createApp } = require('../server/app');

  const broker = await Aedes.createBroker();
  const tcp = net.createServer(broker.handle);
  tcp.listen(18830, '127.0.0.1');
  await once(tcp, 'listening');

  const values = {
    'Mode': 'winter', 'Temp': '52', 'heater/temp': '54', 'sanitaire/temp': '44', 'heater': '2',
    'sanitaire': '3', 'Error': 'none', 'Message': 'none', 'Flame': '3', 'Screen': 'state: chauffage',
  };
  const say = (id, name, text) => broker.publish(
    { topic: `${id}/Tx/${name}`, payload: Buffer.from(text), qos: 0, retain: false }, () => {});

  broker.on('publish', (packet, client) => {
    const match = client && /^([^/]+)\/Rx(?:\/(.*))?$/.exec(packet.topic);
    if (!match) return;
    const [, id, name] = match;
    const text = packet.payload.toString();
    if (!name && text === 'SYNC') {
      for (const [field, value] of Object.entries(values)) say(id, field, value);
      return;
    }
    setTimeout(() => {
      if (name === 'Mode') {
        values.Mode = text;
        say(id, 'Mode', text);
        say(id, 'Mode/result', `done: ${text}`);
        return;
      }
      const setting = name.split('/')[0];
      const key = `${setting}/temp`;
      values[key] = String(/^[+-]/.test(text) ? Number(values[key]) + Number(text) : Number(text));
      say(id, key, values[key]);
      say(id, `${setting}/result`, `done: ${values[key]} C`);
    }, 1500);
  });

  // A throw-away data file, so the demo never touches your saved boilers.
  const folder = require('node:fs').mkdtempSync(require('node:path').join(require('node:os').tmpdir(), '32wbc-demo-'));
  const app = createApp({ dataFile: require('node:path').join(folder, 'store.json') });
  app.server.listen(3100, '127.0.0.1', () => console.log('Demo: http://127.0.0.1:3100  (add a boiler with computer 127.0.0.1, port 18830)'));
}

main();
