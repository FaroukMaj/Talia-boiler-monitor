# Contributing

Thank you for helping. Reports from other boilers are as valuable as code.

## Reports

Open an issue and give:

- the boiler model, and the board or display reference if you can read it safely
- what you did, what the display showed, and the frames from the console or `<ID>/Tx/debug`
- the firmware version

Remove passwords, network names, addresses and serial numbers first.

## Pull requests

- Keep each pull request to one change.
- Say how you tested it: real boiler, test bench or not tested.
- Firmware: run `pio run` in `firmware/`.
- Web app: run `npm test` in `webapp/`.
- Never commit `firmware/include/secrets.h` or a compiled `.bin`.

## Terms for contributions

The project is licensed under AGPL-3.0, and Farouk Majdoub may also offer it under commercial
licenses. By submitting a contribution (code, documentation or captures) you agree that:

1. You wrote it, or you have the right to submit it.
2. You keep your copyright.
3. You grant Farouk Majdoub a perpetual, worldwide, irrevocable, royalty-free license to use, copy,
   modify, distribute, sublicense and sell your contribution, under the project license or any other
   license, including commercial ones.
4. Your contribution is also available to others under the project license.
5. It is provided as is, without warranty.

If you do not agree, please do not submit it. Pull requests include a checkbox to confirm.
