# Protected local store migration checkpoint

> **Retired.** The automatic move of the old default store to the public address
> has been removed from the kernel updater (after OS 4) and from the SDK system
> library: a store entry's address is used as configured. What follows describes
> the mechanism as it was, for consoles and shells built before that change.

The console preserves opaque store/account bytes before the first relevant
store-file mutation on a mounted system drive. This is an on-device checkpoint,
not an agent download. It does not establish what URL existed before installation.
If the list already migrated, the checkpoint is the **current pre-manual-change
state**, not a historical NAS configuration.

## Protection and format

The kernel's `store_backup_before_store_mutation` runs before writable open/
truncate, restored-handle write/extension, rename (both paths) and unlink of the system/card store list and legacy
card account aliases. It uses the existing filesystem ABI, with no new endpoint
or ABI slot. Other file writes do not trigger it. Card-only ordinary sign-in is
unchanged; automatic NAS migration defers until a system drive is reachable.

`1:/system/store-migration-backup/` is available only to programs with `system`
permission under existing system-root policy. Normal store-client net/saves.all
access to stores.json does not extend to this directory. Remote tools refuse
store, account, remote and Wi-Fi credential names and dotted aliases on either
volume, plus the checkpoint directory. Path components are checked case
insensitively with FAT trailing-dot/space rules and resolved 8.3 aliases, including
intermediate directories. Listings hide protected names. No agent should fetch
any original, backup or temporary credential file.

The fixed directory contains up to six exact opaque copies:

| Copy | Original source |
|---|---|
| system-stores.bin | 1:/system/stores.json |
| system-temp.bin | 1:/system/stores.json.pin-tmp |
| card-stores.bin | 0:/pinstant/system/stores.json |
| card-temp.bin | 0:/pinstant/system/stores.json.pin-tmp |
| legacy-account.bin | 0:/pinstant/account.json |
| legacy-temp.bin | 0:/pinstant/account.json.pin-tmp |

`complete.bin` is an internal version1 binary record with magic0x314b4253,
six state/size/CRC32 entries and its own CRC32. State0 means absent,1 copied,
2 card unavailable (unknown, not absent). Each input is bounded at256KiB; copies
use2048-byte chunks. CRC/readback detects accidental damage; this is not encryption
or protection against a privileged/physical attacker. FAT has no Unix file modes;
protection here is kernel system-root permission and remote refusal.

Copies are created exclusively and never overwritten. A matching completed
checkpoint is verified then reused, cached only for the current drive generation.
An interrupted matching copy can be reused; a conflicting/partial file fails
closed for local recovery instead of being clobbered. Completion is published
only after copies and metadata sync/flush, with a final readback. A pending marker
is never completion. Read/write/sync/close/flush/rename errors block the target
store mutation. Drive-generation and lost-write changes refuse the operation.
Only sanitized `stores: protected local pre-write snapshot created/verified` or
an error code enters logs; no content/account/token bytes are logged.

## SDK behavior

Normal migration still matches only the old exact normalized NAS URL with the
same or blank default-store identity. It preserves accounts and unknown members,
merges duplicate public URLs and leaves a different explicit store identity alone.
The original raw list stays in memory until persistence succeeds. Failure reloads
those original bytes without another write/rewrite attempt, so even a failed
replacement that leaves only the new .pin-tmp does not select its URL in memory.
The protected checkpoint remains the durable recovery source if replacement
itself failed after unlinking the destination.

**Deployment order:** deploy the kernel protection first, then rebuild/install the
dashboard with this libpinsys revision. An old dashboard lacks the RAM rollback;
an old kernel does not implement the checkpoint. There is no new ABI capability
probe: this operation requires the paired, reviewed kernel/dashboard deployment.
Do not claim safety merely from table-size compatibility on an older kernel.

## Approved verification plan (coordinator performs)

1. Keep the NAS running and preserve the working SD OS/shell fallback. In a named,
bounded Pi slot deploy the reviewed integrated kernel, then the rebuilt shell.
Use the Stores UI and sanitized logs to identify selected/public/default state;
never retrieve credential files.
2. If a matching NAS entry still needs migration, initializing the updated shell
attempts its normal rewrite, guarded before persistence. If already public, an
approved no-op save of the same store display name triggers the checkpoint before
any manual change; do not claim it captured historical NAS bytes. A successful
save plus the sanitized checkpoint log establishes the backup gate. Failure means
stop the change and keep/recover the original state; do not delete partial backups.
3. Verify public HTTPS store identity, browse, account indicator/authenticated
operation, release/dev visibility and a safe small install/update path. Preserved
local token bytes do not prove that a NAS-only or revoked token works on the VPS;
reauthenticate through the normal UI if necessary. Check remote hello/status/view,
then unlock. No NAS stop or publication follows implicitly.

## Local rollback plan

Do not restore an old NAS URL while a normal current libpinsys immediately reloads
it: that would migrate it again. A recovery-only shell/build can compile
`runtime/libpinsys/pinsys_stores.c` with `PINSYS_DEFER_STORE_MIGRATION=1`; normal
builds default0. The synthetic recovery test proves the restored NAS URL, account
and exact raw JSON are retained under this build.

Use an explicitly privileged local recovery tool or user-controlled offline SD
mount to verify complete.bin and all state1 CRCs, then copy bytes on-device/from
the mounted card without displaying, parsing or sending them to an agent. Restore
the state1 sources above via synchronized temporary files and rename. State0
represents an originally absent file: removal of a newly created counterpart is
an explicit part of a reviewed full rollback, not a blind restore loop. State2
must remain untouched because its original state is unknown. Keep a separate
protected checkpoint of current state before recovery; never overwrite the first
checkpoint. The host tests prove exact-copy/immutability and deferred-migration
selection, not a physical filesystem power-cut recovery guarantee.

Run the recovery build until the coordinator/user intentionally re-enables the
public migration. Confirm old store browse/auth and remote health locally. Restoring
only an old kernel does not change the migration code embedded in an installed
shell. Do not spoof another store identity to bypass migration. No restore tool or
remote backup/download endpoint is introduced by this change.

## Host verification

Console: `python test/store_backup_host/test_abi.py` compiles actual mutation guards
and remote path mapping against synthetic files plus the real snapshot engine.
It covers write/sync/close/flush/rename failure, immutable/corrupt/partial copies,
absent/unavailable sources, exact opaque copy, direct open/truncate/rename/unlink
ordering, remote card paths/8.3 directories/traversal and system-root permission.
The same test passes Ubuntu ASan+UBSan with non-PIE flags.

SDK: `python tests/host/run_https_tests.py moved` covers exact/blank/nonmatching
identity, duplicate/account/unknown-member preservation, failed backup/write,
failed replacement and card-only deferral. `python tests/host/run_store_recovery.py`
builds the recovery-only variant against synthetic inputs. No test reads a real
configuration file or uses a real token.
