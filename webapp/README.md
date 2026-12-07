# 32WBC web app

Monitor and control the boiler over MQTT from a browser. A small Node.js server (22 or newer)
talks to the broker; the page talks to the server.

## Run

1. `npm install`
2. `npm start`, then open <http://127.0.0.1:3000>.
3. Choose a passcode (6 characters or more). This must be done on the computer running the app.
4. **Add boiler:** boiler ID, broker computer, port, MQTT login and password.

Saved boilers are stored encrypted with your passcode in `data/store.json`. After a server restart,
enter the passcode to unlock. If you forget it, delete that file and add your boilers again.

## Use it from a phone

Set `HOST=0.0.0.0` in `.env` and open `http://<computer address>:3000` on the same network.
**The page uses plain HTTP, so others on that network could capture your passcode. Use a network you trust.**
Never forward this port to the internet.

## Test without the boiler

- `npm test` runs the tests against a fake broker.
- `npm run demo` starts a demo with a fake boiler on <http://127.0.0.1:3100>. Choose any passcode,
  then add a boiler with any ID, computer `127.0.0.1`, port `18830` and no login.

## Notes

- A request counts as successful only when the boiler answers `done` or `already`.
- The boiler reports one temperature, shown in both round controls.
- The display replica shows the same information as the boiler's screen; its layout is approximate.
- The app never publishes to `Rx/debug`.
