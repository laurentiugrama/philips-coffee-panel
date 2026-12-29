# Contributing

Issues and pull requests are welcome, especially reports for untested machine models and ports to other boards.

## Before a pull request

1. `cd firmware && pio run` builds with no warnings from `main/`.
2. `bash tools/test_host.sh` passes.
3. `python3 tools/scrub_check.py` passes. Use `192.0.2.x` for example addresses.

To run the check before every commit, save this as `.git/hooks/pre-commit` and make it executable:

    #!/bin/sh
    exec python3 tools/scrub_check.py

Set `SCRUB_DENYLIST` to also block your own words; keep that file outside the repository.

## Rules

- English everywhere: code, identifiers, comments, UI and docs.
- Never commit secrets (`panel.conf`, tokens, keys, passwords) or personal network details.
- A drink, power change or Stop is sent only after the on-screen confirmation, and only once.
- The web settings page gets no machine controls.
- Internal RAM is scarce. Say how your change affects free internal RAM.
- Keep demo mode working.

Contributions are licensed under the MIT license of this repository.

## Reporting a model

Give the model number, the ESPHome component version, the machine's entity object ids and what worked. Remove
addresses, names and keys first.
