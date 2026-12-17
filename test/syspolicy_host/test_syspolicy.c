// test_syspolicy.c - host test of src/kernel/syspolicy.h: what a program
// without "system" may reach on PIN_ROOT_SYSTEM.
#include <stdio.h>
#include "../../src/kernel/syspolicy.h"

static int fails, checks;
#define CHECK(c, what) do { checks++; if (!(c)) { printf("FAIL: %s (line %d)\n", what, __LINE__); fails++; } } while (0)

int main(void)
{
    const uint64_t NET = PIN_PERM_NET, SAVES = PIN_PERM_SAVES_ALL, SYS = PIN_PERM_SYSTEM, NONE = 0;

    // "system": everything
    CHECK(syspolicy_allowed(SYS, "certs/cacert.pem", 1, 1), "system writes the bundle");
    CHECK(syspolicy_allowed(SYS, "wifi.json", 0, 1), "system reads wifi.json");
    CHECK(syspolicy_allowed(SYS, "", 0, 1), "system lists the folder");

    // store sign-ins: net and saves.all, read and write
    CHECK(syspolicy_allowed(NET, "stores.json", 0, 1), "net reads stores.json");
    CHECK(syspolicy_allowed(NET, "stores.json", 1, 1), "net writes stores.json");
    CHECK(syspolicy_allowed(NET, "stores.json.pin-tmp", 1, 1), "net writes stores.json.pin-tmp");
    CHECK(syspolicy_allowed(SAVES, "stores.json", 1, 1), "saves.all writes stores.json");
    CHECK(!syspolicy_allowed(NONE, "stores.json", 0, 1), "no perms: no stores.json");
    // the token guard: "net" alone is not enough, the program must be first-party (appident.h)
    CHECK(!syspolicy_allowed(NET, "stores.json", 0, 0), "third-party net app: no stores.json (account tokens)");
    CHECK(!syspolicy_allowed(NET, "stores.json", 1, 0), "third-party net app: can't write stores.json");
    CHECK(!syspolicy_allowed(NET, "stores.json.pin-tmp", 1, 0), "third-party net app: not the temp file either");
    CHECK(syspolicy_allowed(SAVES, "stores.json", 0, 0), "shells (saves.all) keep it");
    CHECK(syspolicy_allowed(SYS, "stores.json", 1, 0), "system keeps it");
    CHECK(syspolicy_allowed(NET, "certs/cacert.pem", 0, 0), "third-party net app still reads the root bundle");
    CHECK(syspolicy_allowed(PIN_PERM_MULTIPLAYER, "certs/cacert.pem", 0, 0), "multiplayer games read it (HTTPS to the store)");
    CHECK(!syspolicy_allowed(PIN_PERM_MULTIPLAYER, "certs/cacert.pem", 1, 0), "... never write it");
    CHECK(!syspolicy_allowed(PIN_PERM_MULTIPLAYER, "stores.json", 0, 1), "multiplayer is not net: no tokens");
    CHECK(!syspolicy_allowed(NONE, "stores.json", 0, 1), "first-party without net: no");

    // the root bundle: net, read-only
    CHECK(syspolicy_allowed(NET, "certs/cacert.pem", 0, 1), "net reads the bundle");
    CHECK(syspolicy_allowed(NET | SAVES, "certs/cacert.pem", 0, 1), "net+saves.all reads the bundle");
    CHECK(!syspolicy_allowed(NET, "certs/cacert.pem", 1, 1), "net may not change the bundle");
    CHECK(!syspolicy_allowed(SAVES, "certs/cacert.pem", 0, 1), "saves.all alone: no bundle");
    CHECK(!syspolicy_allowed(NONE, "certs/cacert.pem", 0, 1), "no perms: no bundle");

    // nothing near it
    CHECK(!syspolicy_allowed(NET, "certs", 0, 1), "net: not the certs folder");
    CHECK(!syspolicy_allowed(NET, "certs/", 0, 1), "net: not certs/");
    CHECK(!syspolicy_allowed(NET, "certs/cacert.pem.pin-tmp", 0, 1), "net: not the bundle's temp file");
    CHECK(!syspolicy_allowed(NET, "certs/cacert.pem.pin-tmp", 1, 1), "net: can't write a temp to rename over it");
    CHECK(!syspolicy_allowed(NET, "certs/other.pem", 0, 1), "net: no other cert file");
    CHECK(!syspolicy_allowed(NET, "CERTS/CACERT.PEM", 0, 1), "net: exact case only");
    CHECK(!syspolicy_allowed(NET, "cacert.pem", 0, 1), "net: not a cacert.pem at the top");
    CHECK(!syspolicy_allowed(NET, "", 0, 1), "net: no folder listing");
    CHECK(!syspolicy_allowed(NET, "wifi.json", 0, 1), "net: no wifi.json");
    CHECK(!syspolicy_allowed(NET, "logs/boot.log", 0, 1), "net: no logs");
    CHECK(!syspolicy_allowed(NET, 0, 0, 1), "null path");

    printf("syspolicy: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
