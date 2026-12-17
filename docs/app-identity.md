# First-party app ids and the account-token guard

Code: `src/kernel/appident.h` (pure, host test `python test/appident_host/run.py`),
`loader.c` (`first_party_of`, `loader_first_party`, the refusal in `start`),
`syspolicy.h` (stores.json), `abi.c` (SOC1's app-only entries).

## Reserved ids

Ids under `org.pinstant.` belong to Pinstant's own packages. A program with
such an id is **first-party** when

- it runs from the system drive (`1:`, put there by the OS), or
- its origin record `/pinstant/games/<id>.origin.json` (written by the
  dashboard when it installs from a store) names the default store
  `https://pinstant.ezmuze.co.uk`, or
- developer mode is on (the owner runs their own builds; `pinctl deploy-pkg`
  sideloads keep working there).

Anything else claiming a reserved id (an inbox sideload, a package from
another store) is **refused at launch** with "reserved app id: not a Pinstant
package" in every slot but the shell's (the shell is chosen by sysboot, not
by id). The answer is cached per slot and worked out again at every start
(not kept in `struct prog`: its size is part of every suspend snapshot).

## The account tokens

`stores.json` (system drive, and its `.pin-tmp`) holds every store's account
token. Before: any program with `"net"` could read and write it. Now only
`"system"`, shells (`"saves.all"`) and first-party programs with `"net"`
(the Social microapp, store bridges, savers from the store) may. A
third-party app with `"net"` still reads the root bundle `certs/cacert.pem`.
The card copy (`/pinstant/system/stores.json`) and the legacy
`/pinstant/account.json` need `"storage.all"`, which only shells get.

SOC1's Social-app entries (`publish`, `outgoing_take`, `deliver`,
`taken_take`, `playing`) also need a first-party program now.

## Store side

The store should also keep `org.pinstant.*` for its admins (or the
`pinstant` creator), so another publisher can't get such an id approved:
store branch `id-reserve`.

## Limits

- A player who links a sideloaded `org.pinstant.*` package to the default
  store from the dashboard makes it first-party (their own choice).
- Third-party shells still get the permissions they ask for.
