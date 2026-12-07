'use strict';
// State and rules for one boiler. No networking here: `publish` is passed in.
const { EventEmitter } = require('node:events');

const FIELDS = {
  'Mode': 'mode',
  'Temp': 'temp',
  'heater/temp': 'heaterTemp',
  'sanitaire/temp': 'waterTemp',
  'heater': 'heaterBars',
  'sanitaire': 'waterBars',
  'Error': 'error',
  'Message': 'message',
  'Flame': 'flame',
  'Screen': 'screen',
  'Status': 'status',
};
const RESULTS = { 'Mode/result': 'mode', 'heater/result': 'heater', 'sanitaire/result': 'sanitaire' };
const MODES = ['winter', 'summer', 'antifreeze', 'off'];
const RANGES = { heater: [40, 82], sanitaire: [36, 60] };

const DEFAULT_TIMES = { silence: 30_000, syncEvery: 300_000, command: 120_000 };

function validValue(setting, value) {
  if (setting === 'mode') return MODES.includes(value);
  if (/^[+-]([1-9]|1[0-9]|20)$/.test(value)) return true;
  const [min, max] = RANGES[setting];
  return /^[0-9]{2}$/.test(value) && Number(value) >= min && Number(value) <= max;
}

class Boiler extends EventEmitter {
  constructor(id, publish, times = {}) {
    super();
    this.id = id;
    this.publish = publish;
    this.times = { ...DEFAULT_TIMES, ...times };
    this.connected = false; // to the broker
    this.online = null; // null = not known yet
    this.values = {};
    this.pending = {}; // setting -> { value, timer }
    this.results = {}; // setting -> { ok, text }
  }

  // Call once subscribed, on every (re)connection.
  start() {
    this.stopTimers();
    this.connected = true;
    this.online = null;
    this.sync();
    this.syncTimer = setInterval(() => this.sync(), this.times.syncEvery);
    this.changed();
  }

  // The broker connection was lost.
  stop() {
    this.stopTimers();
    this.connected = false;
    this.online = false;
    for (const setting of Object.keys(this.pending)) {
      this.finish(setting, false, 'failed: connection to the broker lost, result unknown');
    }
    this.changed();
  }

  stopTimers() {
    clearInterval(this.syncTimer);
    clearTimeout(this.silenceTimer);
    this.silenceTimer = undefined;
  }

  close() {
    this.stopTimers();
    for (const { timer } of Object.values(this.pending)) clearTimeout(timer);
    this.pending = {};
  }

  sync() {
    if (!this.connected) return false;
    this.publish(`${this.id}/Rx`, 'SYNC');
    // A second SYNC must not push back the deadline of the first.
    if (!this.silenceTimer) {
      this.silenceTimer = setTimeout(() => {
        this.silenceTimer = undefined;
        this.online = false;
        this.changed();
      }, this.times.silence);
    }
    return true;
  }

  receive(topic, text) {
    const tx = `${this.id}/Tx`;
    if (topic !== tx && !topic.startsWith(`${tx}/`)) return;
    const name = topic.slice(tx.length + 1);

    clearTimeout(this.silenceTimer);
    this.silenceTimer = undefined;
    this.online = true;

    if (Object.hasOwn(FIELDS, name)) {
      this.values[FIELDS[name]] = text;
    } else if (Object.hasOwn(RESULTS, name)) {
      const setting = RESULTS[name];
      const word = /^(done|already|refused|failed)\b/.exec(text);
      if (word && this.pending[setting]) {
        this.finish(setting, word[1] === 'done' || word[1] === 'already', text);
      }
    }
    this.changed();
  }

  // Returns null if the request was sent, otherwise the reason it was not.
  command(setting, value) {
    if (setting !== 'mode' && !Object.hasOwn(RANGES, setting)) return 'unknown setting';
    if (typeof value !== 'string' || !validValue(setting, value)) return 'value not allowed';
    if (!this.connected) return 'not connected to the broker';
    if (!this.online) return 'the boiler is not answering';
    if (this.pending[setting]) return 'still waiting for the previous request';
    if (setting !== 'mode' && !['winter', 'summer', 'antifreeze'].includes(this.values.mode)) {
      return 'temperatures cannot be changed while the boiler is off or booting';
    }
    const timer = setTimeout(() => {
      this.finish(setting, false, 'failed: no result from the boiler');
      this.changed();
    }, this.times.command);
    this.pending[setting] = { value, timer };
    delete this.results[setting];
    this.publish(`${this.id}/Rx/${setting === 'mode' ? 'Mode' : `${setting}/temp`}`, value);
    this.changed();
    return null;
  }

  finish(setting, ok, text) {
    clearTimeout(this.pending[setting].timer);
    delete this.pending[setting];
    this.results[setting] = { ok, text };
  }

  snapshot() {
    const pending = {};
    for (const [setting, { value }] of Object.entries(this.pending)) pending[setting] = value;
    return {
      id: this.id,
      connected: this.connected,
      online: this.online,
      values: { ...this.values },
      pending,
      results: { ...this.results },
    };
  }

  changed() {
    this.emit('change');
  }
}

module.exports = { Boiler, validValue };
