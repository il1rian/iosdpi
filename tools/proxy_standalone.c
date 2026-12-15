#include "dpicore.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <string.h>

static volatile sig_atomic_t keep_running = 1;

void handle_sig(int sig) {
    (void)sig;
    keep_running = 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    
    dpi_config_t cfg;
    dpi_config_default(&cfg);
    cfg.enable_http = true;
    cfg.enable_socks = true;
    cfg.enable_pac = false;
    cfg.http_port = 8080;
    cfg.socks_port = 10808;
    cfg.verbose = true;

    int pac = argc > 1 && strcmp(argv[1], "--benchmark-pac") == 0;
    int benchmark = pac || (argc > 1 && strcmp(argv[1], "--benchmark") == 0);
    if (benchmark) {
        if ((argc != 3 && argc != 4) ||
            strlen(argv[2]) != 1 || argv[2][0] < '0' || argv[2][0] > '4' ||
            dpi_config_apply_preset(&cfg, (dpi_preset_t)(argv[2][0] - '0')) != 0) {
            return 2;
        }
        if (argc == 4) {
            if (dpi_dns_classify_server(argv[3]) != DPI_DNS_UDP) {
                return 2;
            }
            dpi_config_set_dns_server(&cfg, argv[3]);
        }
        cfg.http_port = 0;
        cfg.enable_pac = pac;
        cfg.pac_port = 0;
        cfg.enable_socks = false;
        cfg.verbose = false;
    }

    // Parse strategy flags from command line
    for (int i = 1; !benchmark && i < argc; i++) {
        if (strcmp(argv[i], "tls_rec_split") == 0) {
            cfg.flags |= DPI_STRAT_TLS_REC_SPLIT;
        } else if (strcmp(argv[i], "tcp_split") == 0) {
            cfg.flags |= DPI_STRAT_TCP_SPLIT;
        } else if (strcmp(argv[i], "ttl_disorder") == 0) {
            cfg.flags |= DPI_STRAT_TTL_DISORDER;
        }
    }

    dpicore_t *core = dpicore_create(&cfg, NULL, NULL);
    if (!core) {
        fprintf(stderr, "dpicore_create failed\n");
        return 1;
    }

    int rc = dpicore_start(core);
    if (rc != 0) {
        fprintf(stderr, "dpicore_start failed: %d\n", rc);
        dpicore_destroy(core);
        return 1;
    }

    fprintf(stderr, "Proxy running: HTTP=%u, SOCKS=%u, flags=0x%x\n", 
            dpicore_http_port(core), dpicore_socks_port(core), cfg.flags);

    signal(SIGINT, handle_sig);
    signal(SIGTERM, handle_sig);

    if (benchmark) {
        printf("%u\n", (unsigned)(pac ? dpicore_pac_port(core) : dpicore_http_port(core)));
    }
    while (keep_running) {
        sleep(1);
    }

    fprintf(stderr, "Stopping proxy...\n");
    dpicore_stop(core);
    dpicore_destroy(core);
    return 0;
}