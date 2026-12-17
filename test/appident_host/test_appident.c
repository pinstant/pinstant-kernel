// test_appident.c - host test of src/kernel/appident.h (reserved org.pinstant.* ids).
//   python test/appident_host/run.py
#include <stdio.h>
#include "../../src/kernel/appident.h"

static int fails, checks;
#define CHECK(c, what) do { checks++; if (!(c)) { printf("FAIL: %s (line %d)\n", what, __LINE__); fails++; } } while (0)

int main(void)
{
    const char *S = "https://pinstant.ezmuze.co.uk";
    CHECK(appident_reserved("org.pinstant.micro.social"), "org.pinstant.* is reserved");
    CHECK(!appident_reserved("org.pinstantx.foo") && !appident_reserved("org.pinstan") && !appident_reserved("com.example.game"), "others are not");
    CHECK(!appident_reserved(0), "null");

    CHECK(appident_default_store(S) && appident_default_store("https://pinstant.ezmuze.co.uk/") &&
          appident_default_store("https://PINSTANT.ezmuze.co.uk"), "the default store, any trailing slash / case");
    CHECK(!appident_default_store("http://pinstant.ezmuze.co.uk") && !appident_default_store("https://pinstant.ezmuze.co.uk.evil.example") &&
          !appident_default_store("https://evil.example/pinstant.ezmuze.co.uk") && !appident_default_store("") &&
          !appident_default_store(0) && !appident_default_store("https://pinstant.ezmuze.co.uk:444"), "nothing else");

    // first-party: system drive, the default store's origin record, or developer mode
    CHECK(appident_first_party("org.pinstant.dashboard", 1, "", 0), "from the system drive");
    CHECK(appident_first_party("org.pinstant.micro.social", 0, S, 0), "installed from the default store");
    CHECK(appident_first_party("org.pinstant.micro.social", 0, "", 1), "developer mode: own builds");
    CHECK(!appident_first_party("org.pinstant.micro.social", 0, "", 0), "sideloaded: no");
    CHECK(!appident_first_party("org.pinstant.micro.social", 0, "https://other-store.example", 0), "another store: no");
    CHECK(!appident_first_party("com.example.app", 1, S, 1), "a third-party id is never first-party");

    // refusing to run
    CHECK(appident_refuse("org.pinstant.micro.social", 0, 0), "a sideload claiming a reserved id is refused");
    CHECK(!appident_refuse("org.pinstant.micro.social", 0, 1), "the real one runs");
    CHECK(!appident_refuse("org.pinstant.dashboard", 1, 0), "shells are not refused (chosen by sysboot)");
    CHECK(!appident_refuse("com.example.game", 0, 0), "third-party ids run as before");
    printf("appident: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
