// Host test of src/kernel/semver.h. cc -I../../src/kernel test_semver.c && ./a.out
#include <stdio.h>
#include "semver.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
int main(void)
{
    CHECK(semver_is("7.0.0") && semver_is("32.0.0-dev.11n+d6c49b8") && semver_is("7.0.0-dev.20261212+948f949"));
    CHECK(!semver_is("2026.12.11n") && !semver_is("7") && !semver_is("7.0") && !semver_is("07.0.0"));
    CHECK(!semver_is("7.0.0-") && !semver_is("7.0.0+") && !semver_is("7.0.0-a..b") && !semver_is(0));
    // the spec's own order
    const char *o[] = { "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta", "1.0.0-beta.2",
                        "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0", "1.0.1", "1.1.0", "2.0.0" };
    for (int i = 0; i + 1 < (int)(sizeof o / sizeof *o); i++) {
        CHECK(semver_cmp(o[i], o[i + 1]) == -1);
        CHECK(semver_cmp(o[i + 1], o[i]) == 1);
        CHECK(semver_cmp(o[i], o[i]) == 0);
    }
    CHECK(semver_cmp("7.0.0-dev.20261212+948f949", "7.0.0") == -1);          // dev before release
    CHECK(semver_cmp("7.0.0-dev.20261212+aaa", "7.0.0-dev.20261212+bbb") == 0);  // build metadata ignored
    CHECK(semver_cmp("7.0.0-dev.20261212", "7.0.0-dev.20261213") == -1);
    CHECK(semver_cmp("32.0.0-dev.11n", "32.0.0-dev.11m") == 1);
    CHECK(semver_cmp("2026.12.11n", "7.0.0") == -2);
    CHECK(semver_newer(8, "8.0.0", 7, "7.0.0"));                           // integers first
    CHECK(!semver_newer(7, "7.0.0", 8, "8.0.0-dev.1"));
    CHECK(semver_newer(7, "7.0.0", 7, "7.0.0-dev.20261212+948f949"));     // same integer: release > dev
    CHECK(!semver_newer(7, "7.0.0-dev.1", 7, "7.0.0"));
    CHECK(!semver_newer(7, "7.0.0", 7, "2026.12.12"));                     // not both semver: the integer only
    CHECK(!semver_newer(7, "7.0.0", 7, "7.0.0"));
    printf(fails ? "semver host: %d FAILED\n" : "semver host: all pass\n", fails);
    return fails != 0;
}
