# iosdpi — Agent Onboarding

## Environment & Tooling

- **C core**: Linux or macOS with `clang`, `make`, and `python3` (plus
  `openssl` for the integration tests). Linux uses the `poll` backend;
  macOS uses kqueue. Build/test with `make -C core test|asan|clean`.
- **iOS app**: macOS with Xcode 26+ and XcodeGen 2.45.1+ (`cd ios && xcodegen generate`),
  or GitHub Actions (`.github/workflows/ios-build.yml`: `macos-15` core
  tests, `xcode-27` IPA build). Without Xcode, only the static checks are
  available (`tools/validate-ios.py`, `tools/qa-all.sh`).
- All commands in this repo are repo-relative — run them from the repository
  root. Text files are **LF-only** (`.gitattributes` `eol=lf`); never write CRLF.

## Project Summary

`iosdpi` is a loopback DPI-circumvention proxy for iOS. A portable C11 engine
(`core/`) runs HTTP + SOCKS5 + PAC listeners on one kqueue/`poll` loop thread,
resolves hosts (system/`getaddrinfo`, direct UDP DNS, or host DoH), connects
upstream itself, buffers the first client→server payload, rewrites/segments
only that payload (TLS record split, RFC 7685 padding, TCP segmentation,
low-TTL decoy + fast-retransmit tail, HTTP Host mixing, optional `MSG_OOB`),
then relays both directions untouched. The SwiftUI app (`ios/`, iOS 16+, no
entitlements/NetworkExtension/VPN) owns lifecycle, presets/custom tuning, DNS
selection, logs/stats, a preset tester, config export/import, and opt-in
silent-audio keep-alive. Wi-Fi setup recommends **Configure Proxy → Manual**
(server `127.0.0.1`, live HTTP port, authentication off). Automatic uses the
PAC URL (`http://127.0.0.1:8081/proxy.pac` default). Apps ignoring the system
proxy and all cellular traffic bypass it entirely.

## Repository Map

```
core/include/dpicore_types.h   Locked types: config, presets, flags, stats, callbacks (C11-only)
core/include/dpicore.h         Public API: lifecycle, update/stats, DoH hook, DNS wire + string helpers
core/src/internal.h            Private cross-module contracts + ownership map (edit signatures here first)
core/src/engine.c              Event loop (kqueue __APPLE__/poll), timers/tasks, lifecycle, listeners, tunnel
core/src/http_proxy.c          HTTP listener: CONNECT + absolute-URI parse/rewrite -> tunnel
core/src/socks5.c              SOCKS5 listener + codec (no-auth, CONNECT only)
core/src/pac.c                 PAC listener: FindProxyForURL from pac_bypass + http_port
core/src/tls_parser.c          Bounds-checked single-record ClientHello/SNI parser
core/src/desync.c              Stage A rewrites + Stage B segmentation plan + TTL helpers
core/src/dns.c                 Async resolver: cache (+10s negative), 8 workers, in-flight coalescing, RFC1035 UDP, DoH hook, <=4-candidate lists
core/src/util.c                Log gate, dpi_buf_t, socket helpers, listener factory, host:port
core/Makefile                  lib/test/asan/clean; clang C11 -Wall -Wextra -Werror
tests/test_main.c + test_*.c   8 suites (tls_parser, desync, dns, http_proxy, socks5, pac, engine, integration); --list / <suite>
tests/test_tls_build.h         Synthetic ClientHello builder; tests/mock_server.py = stdlib TLS/HTTP harness (python3+openssl)
ios/project.yml                XcodeGen: target+scheme iosdpi, com.iosdpi.app, iOS 16.0, unsigned, no entitlements
ios/Info.plist                 Standalone plist; UIBackgroundModes=[audio]; ATS local-only
ios/Bridging/iosdpi-Bridging-Header.h   One line: #import "dpicore.h" (no modulemap)
ios/App/iosdpiApp.swift        @main; owns AppModel; forwards scenePhase
ios/App/AppIcon.icon           Icon Composer package, two transparent SVG layers. Keep AppIcon unique.
ios/App/Localizable.xcstrings  String catalog (en source; ru/zh-Hans/tr translations, plural variations for counted strings)
ios/App/AppModel.swift         @MainActor state: persistence, presets, live config, polling, tester
ios/App/CoreBridge.swift       Only C facade: lifecycle queue, log trampoline/ring, DoH trampoline, string helpers
ios/App/DNSSettings.swift      DNSProvider presets, validation (via C classifier), DoHResolver (proxy-bypassed URLSession)
ios/App/ContentView.swift      Main Form: status/ports/stats/strategy/DNS/keep-alive/logs + floating bar
ios/App/CustomTuningView.swift Draft tuning editor + share/import; Save -> commitCustomTuning (restart)
ios/App/ConfigExport.swift     ShareableConfig: iosdpi:// links + JSON, resilient decode, strict validate
ios/App/StrategyTester.swift   Sequential preset tester via live update + URLSession through HTTP proxy; TesterRegionList (TR/RU/CN x12: 2 controls + 10 blocked)
ios/App/SetupGuideView.swift   Manual Wi-Fi setup first, optional Automatic PAC, copyable values
ios/App/BackgroundKeepAlive.swift  Silent AVAudioPlayerNode loop (.playback/.mixWithOthers)
ios/App/LogConsoleView.swift   Monospace log viewer (copy/clear/autoscroll)
ios/App/LiquidGlassStyle.swift Haptics, onChangeCompat, CopyableValueRow, FloatingControlBar (glass iOS26+)
docs/README.*.md               README translations mirroring root README.md (en/ru/zh-Hans/tr); keep in sync; docs/iosdpi_banner.svg = README banner
.github/workflows/ios-build.yml macos-15 ASan + swiftc config tests; xcode-27 xcodegen unsigned IPA (30d artifact)
tools/qa-all.sh                Gate: contracts, LF, mock compile, ASan, release, validate-ios.py
tools/validate-ios.py          Static iOS/project/icon/workflow/bridge checks (PyYAML, never compiles Swift)
tools/check-contracts.sh, check-lf.sh, check-syntax.sh, env-check.sh  Header/LF/syntax/toolchain checks
tools/proxy_standalone.c       Manual Linux runner for the core (build it yourself; the binary is gitignored)
tools/benchmark.py            Linux curl + Playwright Turkey A/B harness; --pac browser timing, --check-pac offline routes
tools/config-export-tests/main.swift  swiftc config tests
```

## System Overview & Data Flow

Deep internals: `docs/ARCHITECTURE.md`. Compact flow:

1. **Start** → `AppModel.buildConfig()` → `CoreBridge.startAsync` (serial
   `lifecycleQueue`, off-main) → `dpicore_create/start` spawns engine thread:
   HTTP 8080 / SOCKS5 10808 / PAC 8081 on `bind_addr`.
2. Manual connects directly to the HTTP listener. Only Automatic fetches PAC.
   `pac.c` returns `DIRECT` for plain hosts, `127.*`,
   `localhost`, literal `10/8` and `192.168/16` IPv4 addresses, `*.local`, configured bypass suffixes;
   else `PROXY 127.0.0.1:<http_port>; DIRECT`.
3. Apps CONNECT (HTTPS) or send `http://` absolute-URI via HTTP listener, or
   SOCKS5 CONNECT. Listener `loop_del`s fd, captures post-header `prebuf`,
   hands fd to `dpi_tunnel_start`.
4. Tunnel: async DNS (<=4 candidates) → racing non-blocking upstream
   connect (250 ms stagger, 10 s deadline) → buffer first payload
   (`initial_wait_ms` default 120 ms + 2 s grace, cap 16384 B) → desync plan
   (Stage A/B) → staged send → bidirectional relay (256 KiB/128 KiB
   watermarks, idle timer). Responses are never desynced. No retry/second
   preset on total failure.
5. **Stop**: `dpicore_stop` directly wakes/stops the loop and joins its thread;
   teardown stops listeners, joins DNS workers, closes all core-registered
   accepted connections/tunnels, then frees the loop. Swift destroys handle.
   Next start uses a **fresh** handle (stats/DNS cache reset).

## C ↔ Swift Interface Contract

- **Mechanism**: bridging header `#import "dpicore.h"`, set via
  `SWIFT_OBJC_BRIDGING_HEADER`; `core/src/*.c` compiled into app target,
  `HEADER_SEARCH_PATHS` = `core/include` + `core/src`. No modulemap/ObjC layer.
- **Entry points** (call only via `CoreBridge.swift`): `dpi_config_default`,
  `dpi_config_apply_preset`, `dpi_preset_name`, `dpi_version_string`,
  `dpicore_create/start/stop/destroy/update_config/get_stats`,
  `dpicore_set_doh_callback`, `dpicore_flush_dns_cache`,
  `dpicore_http_port/socks_port/pac_port`, `dpi_config_set/get_{bind_addr,dns_server,pac_bypass}`,
  `dpi_dns_classify_server`, `dpi_dns_build_query_type`, `dpi_dns_parse_answer_ip`.
- **Copying**: `dpi_config_t` by value; create/update copy + `clamp_config()`.
  `char[N]` fields import as Swift tuples — hence the set/get string helpers;
  all string handling stays in `CoreBridge`.
- **Callbacks** (top-level, captureless; `user=passUnretained(CoreBridge.shared)`):
  log — copy `msg` (valid only during call) → 500-ring → `@MainActor` batch;
  runs on engine/DNS threads; TRACE/DEBUG gated by `verbose`. DoH — runs on
  C DNS worker, must block, write IP+NUL into caller-owned 128 B `ip_out`,
  return 0/negative errno. Neither may call back into the engine.
- **Ownership**: singleton bridge is process-lifetime (unretained `self` safe
  only for that reason). C owns handle/config/listeners/tunnels/plans/DNS;
  Swift owns only the opaque handle between start/destroy.
- **Threads**: `AppModel` `@MainActor`; `CoreBridge` `stateLock` +
  `lifecycleQueue` (joins off-main); UI poll uses `statsIfAvailable()` try-lock.
  C: create/destroy not concurrent; start/stop any thread (stop idempotent,
  never self-joins); update/stats/flush safe running — but `bind_addr`, ports,
  `enable_*` are immutable while running (ignored by `update_config`).
- **Flag/field duality**: bits `TLS_REC_SPLIT=1<<0, TCP_SPLIT=1<<1,
  TTL_DISORDER=1<<2, HTTP_HOST_MIX=1<<3, TLS_PAD=1<<4, OOB=1<<5` in `cfg.flags`
  gate pad/split/host-mix (bools `pad_enable`, `http_host_mix_*` also consulted);
  `oob_inject` **bool alone** arms `MSG_OOB` (bit ignored in `desync.c`).
  `buildConfig()` syncs both sides — preserve when adding toggles.
- **Presets** (Swift `Preset` raw values must mirror): NONE=0 flags 0;
  TLS_REC_SPLIT=1 (2 rec); TLS_TCP_SPLIT=2 (rec+TCP, 2 rec/3 TCP);
  TTL_DISORDER_FAST=3 (ttl1/2 ms/fast tail); AGGRESSIVE=4 (rec+TCP+TTL+pad,
  3/4, pad 512); CUSTOM=5 apply is no-op (caller fields kept).

## Critical Invariants & "Do Not Break" Gotchas

- **Handoff**: HTTP/SOCKS must `dpi_loop_del` fd **before** `dpi_tunnel_start`
  and capture `prebuf`; otherwise freed conn structs get dispatched.
- **DoH anti-loop**: `DoHResolver` session must keep
  `connectionProxyDictionary = [:]`, else DoH loops through the Wi-Fi proxy.
- **PAC must not resolve names.** Never call `isInNet` or `dnsResolve`
  on a hostname. Dotted intranet names outside `*.local` need explicit
  bypass suffixes for DIRECT. Preserve the numeric LAN checks.
- **PAC hardcodes loopback**: fallback is `PROXY 127.0.0.1:<http_port>; DIRECT`
  regardless of `bind_addr`. App always binds `127.0.0.1`, forces all listeners
  on; LAN bind is C-API/test-only.
- **Custom inherits bits**: Custom tuning has no record-split/TCP/TTL toggles
  (the inherited bits are shown read-only On/Off in Features + import preview);
  Custom uses `strategyFlags` left by last preset/`mirror()`.
  `ShareableConfig` carries those 3 bits explicitly — keep in sync.
- **Persistence**: only ports (1024–65535, distinct), DNS provider/custom,
  tester URLs persist. Preset (launch default always `.tlsTcpSplit`), tuning,
  PAC bypass, keep-alive reset per launch. `isLoadingDefaults` guard prevents
  `didSet` clobbering keys on load.
- **Live vs restart**: preset/DNS = live `update_config` (new conns; DNS flush).
  Custom Save = restart (ports may change). `set_doh_callback`/`dns_update`
  flush cache on change.
- **Background**: `scenePhase` only pauses stats polling; engine never stops on
  background (iOS may suspend anyway). Keep-alive = silent looped buffer,
  `.playback+.mixWithOthers`, resume only on `.shouldResume`; opt-in. Toggling
  it on while the engine is stopped does **not** start audio — it activates at
  engine start (and restart) and stops at engine stop. `AppModel` subscribes to
  `BackgroundKeepAlive.$isActive/$errorText` (Combine, `@MainActor` sink) so
  interruption/session-failure state always reaches the UI.
- **`io_timeout_ms`**: `uint16_t`, default/max **65535 ms** (0→65535).
  Listener handshake timers are absolute one-shot deadlines from accept;
  tunnel idle timers refresh in place on the loop thread under timer_lock.
  Preserve heap ordering in both directions when live timeouts change.
  Unchanged fd interest masks need no loop wake.
- **Event-loop backends**: `DPI_HAVE_KQUEUE` is defined only when
  `__APPLE__ && !DPI_FORCE_POLL`; CI's second Darwin run
  (`EXTRA_DEFS=-DDPI_FORCE_POLL`) genuinely exercises the poll backend on
  macOS. Keep all kqueue code behind that macro, never raw `__APPLE__`.
- **TCP segmentation is best-effort**: split writes plus `TCP_MAXSEG` do not
  guarantee matching wire-level TCP packet boundaries; the kernel and
  offload paths may resegment or coalesce data.
- **TCP split cap**: `DPI_MAX_TCP_SPLIT` (8) is the single cap shared by the C
  slicer (`slice_lengths`), `clamp_config`, the Custom tuning stepper, and
  `ShareableConfig` validation. Plans may still exceed 8 segments only via
  the TTL fast-retransmit tail (storage cap `DPI_MAX_DESYNC_CHUNKS` = 12).
- **Origin-form rejected**: parser accepts origin-form via `Host:`, listener
  400s it. Only CONNECT + absolute-URI tunnel. `https://` absolute-URI → 400.
- **Verbose timing**: a tunnel logs one opening summary on first server
  bytes or close without a reply. This excludes browser PAC time and does
  not measure HTTP TTFB inside TLS.
- **Stats approximate**: `tls_rec_split_applied` = staged buffer actually
  contains >1 TLS record, `desync_applied` = Stage A transform or >1 segment
  (sniffed kind alone does not count), bytes flushed to core stats at close.
- **Single-socket listeners**: first bindable `getaddrinfo` entry only
  (`IPV6_V6ONLY` for v6); no dual-stack.
- **Connect racing**: resolve returns <=4 candidates (`dpi_addr_list_t`,
  internal only; public single-IP types unchanged); `T_CONNECT` races them
  at 250 ms stagger under a 10 s deadline (never `io_timeout_ms`), winner
  takes the tunnel, losers del+close. DoH stays single-candidate.
- **Initial-wait grace**: timer/connect-ready drain the client socket before
  deciding; incomplete records extend in `initial_wait_ms` windows to 2 s
  after first byte; multi-record handshakes defragment in place to one
  record before parse/split. Within the grace window, never force-decide
  a partial flight opaque.
- **DNS burst**: 8 workers + in-flight coalescing (same generation only,
  per-waiter port) + queued cache recheck + 10 s negative cache. UDP:
  1200 ms exchange, one retransmit at 400 ms, wrong-ID grace 250 ms ->
  `-EPROTO` next qtype. PAC: half-closed complete requests still answered;
  close drains queued input (FIN not RST).
- **Locked contracts**: never reorder preset/strategy raw values, no OS headers
  in `dpicore_types.h`, `internal.h` changes update all call sites same commit.
- **Tester restore**: per-preset live update + 150 ms settle; original config
  restored after run unless cancelled/superseded (`activeTestID` guard).
  Probe bounds 10 s first-byte / 15 s total (identical all presets/URLs).
  Region lists (`TesterRegionList`): 12 URLs = 2 controls first +
  10 blocked (TR includes discord/pornhub/jav.guru/pastebin/roblox);
  loading replaces persisted tester URLs atomically while idle.

## Build, Run & Verification

iOS (macOS/Xcode or CI):

```bash
cd ios && brew install xcodegen && xcodegen generate   # -> ios/iosdpi.xcodeproj (gitignored)
xcodebuild -project iosdpi.xcodeproj -scheme iosdpi -sdk iphoneos \
  -configuration Release -derivedDataPath build \
  CODE_SIGNING_ALLOWED=NO CODE_SIGN_IDENTITY="" CODE_SIGNING_REQUIRED=NO build
```

- Target/scheme `iosdpi`; bundle `com.iosdpi.app`; iOS **16.0**; Swift 5.9;
  C11; unsigned by default (free-ID sideloading intended). Commented-out
  NetworkExtension target in `project.yml` is not built; no sources exist.
  CI also runs Darwin ASan suite + `swiftc` ConfigExport tests, packages
  unsigned IPA + SHA-256 (30-day artifact).

C core (Linux/macOS):

```bash
make -C core test
make -C core asan
bash tools/qa-all.sh
# single suite: ./core/build/dpicore_tests <name>   (--list lists suites)
```

- Defaults in `dpi_config_default()`: 127.0.0.1, HTTP 8080/SOCKS 10808/PAC 8081,
  all on. Version `"1.0.0"`. No `Package.swift`/CMake/`xcodebuild` wrappers.

## Documentation Maintenance Rule

Whenever file structure, C↔Swift interfaces (headers/callbacks/flags/presets),
proxy/PAC/DNS behavior, or build config changes, update **both** `AGENTS.md`
(map/invariants/build) and `docs/ARCHITECTURE.md` (internals) in the same
commit, plus `README.md` for user-visible changes. Never document behavior
not present in the code.
