/* test_main.c - suite runner. Owned by the orchestrator; suites are
 * implemented in their own translation units and must match test_util.h. */
#include "test_util.h"

_Atomic int g_checks = 0;
_Atomic int g_failures = 0;

typedef int (*suite_fn)(void);

static const struct {
    const char *name;
    suite_fn fn;
} k_suites[] = {
    {"tls_parser", test_tls_parser_suite},
    {"desync", test_desync_suite},
    {"dns", test_dns_suite},
    {"http_proxy", test_http_proxy_suite},
    {"socks5", test_socks5_suite},
    {"pac", test_pac_suite},
    {"engine", test_engine_suite},
    {"integration", test_integration_suite},
};

int main(int argc, char **argv) {
    size_t i;
    int failures = 0;
    const char *only = NULL;

    if (argc > 1 && strcmp(argv[1], "--list") == 0) {
        for (i = 0; i < sizeof(k_suites) / sizeof(k_suites[0]); i++) {
            printf("%s\n", k_suites[i].name);
        }
        return 0;
    }
    if (argc > 1) {
        only = argv[1];
    }

    printf("dpicore test suite\n");
    printf("==================\n");

    for (i = 0; i < sizeof(k_suites) / sizeof(k_suites[0]); i++) {
        int before;
        if (only && strcmp(only, k_suites[i].name) != 0) {
            continue;
        }
        before = g_failures;
        /* Suite return values are historically inconsistent (some return
         * cumulative g_failures); the atomic counters are the truth. */
        (void)k_suites[i].fn();
        if (g_failures == before) {
            printf("  ok   %s\n", k_suites[i].name);
        } else {
            printf("  FAIL %s (%d)\n", k_suites[i].name, g_failures - before);
        }
    }

    if (only != NULL && g_checks == 0) {
        fprintf(stderr, "unknown suite '%s' (try --list)\n", only);
        return 2;
    }
    failures = g_failures;

    printf("==================\n");
    printf("checks: %d, failures: %d\n", g_checks, failures);
    if (failures != 0) {
        printf("RESULT: FAIL\n");
        return 1;
    }
    printf("RESULT: PASS\n");
    return 0;
}
