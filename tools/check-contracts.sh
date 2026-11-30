#!/usr/bin/env bash
# Compile-check the locked headers in isolation. LF only.
set -eu
cd "$(dirname "$0")/.."
cat > /tmp/dpi_contract_check.c <<'EOF'
#include "internal.h"
int main(void) {
    dpi_config_t cfg;
    dpi_stats_t st;
    dpi_tls_info_t tls;
    dpi_desync_plan_t plan;
    dpi_http_request_t req;
    (void)cfg; (void)st; (void)tls; (void)plan; (void)req;
    return (int)DPI_PRESET_COUNT + (int)DPI_MAX_DESYNC_CHUNKS;
}
EOF
clang -std=c11 -Wall -Wextra -Werror -Icore/include -Icore/src \
      -fsyntax-only /tmp/dpi_contract_check.c
echo "contracts: OK"
