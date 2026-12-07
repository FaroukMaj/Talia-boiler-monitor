'use strict';
// Saved boilers, encrypted with a key made from the passcode. The passcode is not stored.
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');

const derive = (passcode, salt) => crypto.scryptSync(passcode, salt, 32, { N: 2 ** 15, maxmem: 64 * 1024 * 1024 });

function createStore(file) {
  let key = null;
  let salt = null;
  let devices = [];

  function save() {
    const iv = crypto.randomBytes(12);
    const cipher = crypto.createCipheriv('aes-256-gcm', key, iv);
    const data = Buffer.concat([cipher.update(JSON.stringify(devices)), cipher.final()]);
    const content = { salt, iv, tag: cipher.getAuthTag(), data };
    for (const name of Object.keys(content)) content[name] = content[name].toString('base64');
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(`${file}.tmp`, JSON.stringify(content), { mode: 0o600 });
    fs.renameSync(`${file}.tmp`, file);
  }

  return {
    exists: () => fs.existsSync(file),
    create(passcode) {
      salt = crypto.randomBytes(16);
      key = derive(passcode, salt);
      devices = [];
      save();
    },
    // True if the passcode is right.
    open(passcode) {
      const content = JSON.parse(fs.readFileSync(file, 'utf8'));
      const bytes = (name) => Buffer.from(content[name], 'base64');
      const candidate = derive(passcode, bytes('salt'));
      try {
        const decipher = crypto.createDecipheriv('aes-256-gcm', candidate, bytes('iv'), { authTagLength: 16 });
        decipher.setAuthTag(bytes('tag'));
        devices = JSON.parse(Buffer.concat([decipher.update(bytes('data')), decipher.final()]));
      } catch {
        return false;
      }
      key = candidate;
      salt = bytes('salt');
      return true;
    },
    get: (id) => devices.find((d) => d.id === id),
    // Without passwords: this is what the page may see.
    list: () => devices.map(({ id, host, port, user }) => ({ id, host, port, user })),
    add(device) {
      devices.push(device);
      save();
    },
    remove(id) {
      devices = devices.filter((d) => d.id !== id);
      save();
    },
  };
}

module.exports = { createStore };
