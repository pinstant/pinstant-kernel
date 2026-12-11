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
    CHECK(syspolicy_allowed(SYS, "certs/cacert.pem", 1), "system writes the bundle");
    CHECK(syspolicy_allowed(SYS, "wifi.json", 0), "system reads wifi.json");
    CHECK(syspolicy_allowed(SYS, "", 0), "system lists the folder");

    // store sign-ins: net and saves.all, read and write
    CHECK(syspolicy_allowed(NET, "stores.json", 0), "net reads stores.json");
    CHECK(syspolicy_allowed(NET, "stores.json", 1), "net writes stores.json");
    CHECK(syspolicy_allowed(NET, "stores.json.pin-tmp", 1), "net writes stores.json.pin-tmp");
    CHECK(syspolicy_allowed(SAVES, "stores.json", 1), "saves.all writes stores.json");
    CHECK(!syspolicy_allowed(NONE, "stores.json", 0), "no perms: no stores.json");

    // the root bundle: net, read-only
    CHECK(syspolicy_allowed(NET, "certs/cacert.pem", 0), "net reads the bundle");
    CHECK(syspolicy_allowed(NET | SAVES, "certs/cacert.pem", 0), "net+saves.all reads the bundle");
    CHECK(!syspolicy_allowed(NET, "certs/cacert.pem", 1), "net may not change the bundle");
    CHECK(!syspolicy_allowed(SAVES, "certs/cacert.pem", 0), "saves.all alone: no bundle");
    CHECK(!syspolicy_allowed(NONE, "certs/cacert.pem", 0), "no perms: no bundle");

    // nothing near it
    CHECK(!syspolicy_allowed(NET, "certs", 0), "net: not the certs folder");
    CHECK(!syspolicy_allowed(NET, "certs/", 0), "net: not certs/");
    CHECK(!syspolicy_allowed(NET, "certs/cacert.pem.pin-tmp", 0), "net: not the bundle's temp file");
    CHECK(!syspolicy_allowed(NET, "certs/cacert.pem.pin-tmp", 1), "net: can't write a temp to rename over it");
    CHECK(!syspolicy_allowed(NET, "certs/other.pem", 0), "net: no other cert file");
    CHECK(!syspolicy_allowed(NET, "CERTS/CACERT.PEM", 0), "net: exact case only");
    CHECK(!syspolicy_allowed(NET, "cacert.pem", 0), "net: not a cacert.pem at the top");
    CHECK(!syspolicy_allowed(NET, "", 0), "net: no folder listing");
    CHECK(!syspolicy_allowed(NET, "wifi.json", 0), "net: no wifi.json");
    CHECK(!syspolicy_allowed(NET, "logs/boot.log", 0), "net: no logs");
    CHECK(!syspolicy_allowed(NET, 0, 0), "null path");

    printf("syspolicy: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
