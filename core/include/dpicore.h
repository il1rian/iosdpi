/*
 * dpicore.h - public C API for the dpicore DPI-bypass proxy engine.
 *
 * Typical host lifecycle:
 *
 *   dpi_config_t cfg;
 *   dpi_config_default(&cfg);
 *   dpi_config_apply_preset(&cfg, DPI_PRESET_TLS_TCP_SPLIT);
 *   dpicore_t *core = dpicore_create(&cfg, my_log, NULL);
 *   dpicore_set_doh_callback(core, my_doh, NULL);   // optional, before start
 *   dpicore_start(core);                            // spawns engine thread
 *   ...
 *   dpi_stats_t st; dpicore_get_stats(core, &st);
 *   dpicore_update_config(core, &new_cfg);          // live strategy changes
 *   dpicore_stop(core);
 *   dpicore_destroy(core);
 *
 * Threading contract:
 *   - create/destroy: any thread, not concurrently.
 *   - start/stop: any thread; stop is idempotent and joins the engine.
 *   - update_config/get_stats: any thread, safe while running.
 *   - set_doh_callback: before start (or while stopped).
 *   - the log callback runs on the engine or DNS worker thread.
 */
#ifndef DPICORE_H
#define DPICORE_H

#include "dpicore_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dpicore dpicore_t;

/* Fill cfg with safe defaults (loopback listeners, no desync). */
void dpi_config_default(dpi_config_t *cfg);

/* Apply a named preset to cfg. Returns 0, or -1 for an unknown preset. */
int dpi_config_apply_preset(dpi_config_t *cfg, dpi_preset_t preset);

/* Human-readable preset name ("TLS Record Split", ...). Never NULL. */
const char *dpi_preset_name(dpi_preset_t preset);

/* "1.0.0" */
const char *dpi_version_string(void);

/*
 * Create an engine instance. Returns NULL on allocation failure.
 * log_fn may be NULL. The config is copied.
 */
dpicore_t *dpicore_create(const dpi_config_t *cfg, dpi_log_fn log_fn, void *log_user);

/*
 * Bind listeners and spawn the engine thread.
 * Returns 0 on success, negative errno-style value on failure
 * (-EADDRINUSE, -EACCES, ...). On failure nothing stays bound.
 */
int dpicore_start(dpicore_t *core);

/*
 * Signal the engine to shut down and join its thread.
 * Idempotent. Returns 0 on success, -EINVAL if core is NULL.
 */
int dpicore_stop(dpicore_t *core);

/*
 * Replace the live configuration. Listener ports/addresses cannot change
 * while running; they are ignored and require stop/start. Strategy, TTL,
 * timing, DNS and PAC fields apply to new connections immediately.
 * Returns 0, or -EINVAL.
 */
int dpicore_update_config(dpicore_t *core, const dpi_config_t *cfg);

/* Copy a consistent statistics snapshot. Returns 0, or -EINVAL. */
int dpicore_get_stats(dpicore_t *core, dpi_stats_t *out);

/* Free the engine. Stops it first if still running. NULL is a no-op. */
void dpicore_destroy(dpicore_t *core);

/*
 * Install the host DoH resolver. Must be called before dpicore_start().
 * Passing fn == NULL disables the hook.
 */
void dpicore_set_doh_callback(dpicore_t *core, dpi_doh_fn fn, void *user);

/* Introspection helpers (cheap, thread-safe reads of immutable fields). */
uint16_t dpicore_http_port(const dpicore_t *core);
uint16_t dpicore_socks_port(const dpicore_t *core);
uint16_t dpicore_pac_port(const dpicore_t *core);

/*
 * Fixed-size string field helpers. These exist so Swift (where a C char[64]
 * imports as a tuple) can set/read config strings without pointer games.
 * Setters always NUL-terminate and truncate to the field capacity.
 */
void dpi_config_set_bind_addr(dpi_config_t *cfg, const char *value);
void dpi_config_set_dns_server(dpi_config_t *cfg, const char *value);
void dpi_config_set_pac_bypass(dpi_config_t *cfg, const char *value);
const char *dpi_config_get_bind_addr(const dpi_config_t *cfg);
const char *dpi_config_get_dns_server(const dpi_config_t *cfg);
const char *dpi_config_get_pac_bypass(const dpi_config_t *cfg);

#ifdef __cplusplus
}
#endif

#endif /* DPICORE_H */
