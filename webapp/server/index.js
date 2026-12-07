'use strict';
const path = require('node:path');
const { createApp } = require('./app');

const app = createApp({ dataFile: path.join(__dirname, '..', 'data', 'store.json') });

const host = process.env.HOST || '127.0.0.1';
const port = Number(process.env.PORT || 3000);
app.server.listen(port, host, () => {
  console.log(`Open http://${host === '0.0.0.0' ? 'localhost' : host}:${port}`);
});
