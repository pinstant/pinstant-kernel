# Host updater checks

From a local console checkout on Linux/WSL:

```sh
bash test/sysupdate_host/run.sh
python3 test/sysupdate_host/test_cleanup.py
```

The default store is `https://pinstant.ezmuze.co.uk`; an optional first argument
selects another store. Requests are read-only. Required existing tools: GCC,
Python3 with standard SSL, Bash and OpenSSL (only to generate a disposable
untrusted certificate for the rejection check). No package installation is done.

The runner copies current source files and all kernel/lib headers into a unique
temporary child, normalizes source line endings, compiles the real updater,
FatFs, unpack/hash/zstd and HTTP code under ASan/UBSan, and links production
ktls.c plus the existing mbedTLS kernel configuration. Vendored crypto objects
are compiled at O2; the harness, ktls and updater/storage/HTTP code are sanitized.
Host platform providers use POSIX sockets, the host wall clock, /dev/urandom,
built-in ISRG roots and the public system CA bundle. Certificate chain, hostname
and dates are verified; there is no insecure mode. A local self-signed server
must fail with HTTP_ERR_TLS/KTLS_F_UNTRUSTED before the public HTTPS probe runs.

Fixtures are downloaded through Python's verified system SSL. The latest full
package must match the update feed's size/SHA256. An advertised delta base is
selected from at most16 historical versions, rather than assuming latest-1
exists. The historical full package is fetched from its public package URL and
then checked by the real manifest/file-verifying unpacker. If the store offers
no delta, that part is explicitly reported skipped. A changing feed fails the
fixture run instead of mixing latest versions.

The suite retains store migration/default selection, good/wrong-id/truncated
unpack, offline/DNS/refused connections, full install/reinstall and cleanup,
background delta download/apply/trial, confirmation, bad/failed version markers
and pinned-version behavior. All drive operations use a FatFs RAM disk.

`W` optionally specifies a **parent** directory; only a fresh mktemp child is
removed at exit. Existing caller data is never erased. The standalone cleanup
test verifies this on a failed source preparation. Public and OS runs use
different private workspaces and can run concurrently.

OS/root-bundle package fixtures also use the same source/header preparation and
verified host transport build:

```sh
PINSTANT_SDK=/path/to/PinstantSDK python3 test/sysupdate_host/run_os.py
```

On Windows use `python`; it runs GCC through WSL Ubuntu (override WSL_DISTRO if
needed). These fixtures need the SDK package generator's existing zstd/Pillow
dependencies. They check OS staging/file hashes and certificate bundle dates,
upgrades, absence and no-downgrade behavior without contacting the store.

Proof boundary: this exercises updater logic and production TLS crypto on a
host with host networking/clock/random/trust providers. It does not establish
the Pi's lwIP, hardware clock/RNG, SD writes or kernel TLS path. Separately
observed Pi dashboard HTTPS HTTP200 evidence must remain separate. No Pi is
accessed, deployed or rebooted by these scripts.
