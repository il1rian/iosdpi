# iosdpi Architecture

Deep technical reference. Companion docs: `AGENTS.md` (agent invariants),
`README.md` (user guide; translations in `docs/README.*.md`). Everything below
is verified against the source at audit time; uncertain/dead areas are called
out explicitly.

## App icon

XcodeGen 2.45.1+ includes `ios/App/AppIcon.icon` through the target's `App`
source directory. Xcode 26+ compiles it as `AppIcon` for the iOS 16+ target.
Keep the name unique across asset catalogs. Edit the 1024-square orbit and
streak SVGs in `Assets/` and their fills in Icon Composer. The mono appearance
drives clear and tinted variants. Preview both on light and dark wallpapers.

## End-to-End Request Lifecycle

```
 USER taps Start in app
        |
 AppModel.buildConfig() --(dpi_config_t by value)--> CoreBridge.startAsync
        |   serial lifecycleQueue (off-main)
 dpicore_create(cfg, dpiLogTrampoline, self)   [config copied + clamped]
 dpicore_set_doh_callback (iff dns_server classifies as DoH)
        |
 dpicore_start: dpi_loop_init + dpi_dns_create (8 worker pthreads)
        + dpi_http_proxy_start / dpi_socks5_start / dpi_pac_start (bind_addr, ports)
        + spawn engine pthread -> dpi_loop_run
        |
        v
 +-------------------------------------------------------------------+
 | iOS Wi-Fi (Configure Proxy > Automatic) fetches PAC URL           |
 |   GET http://127.0.0.1:<pac_port>/proxy.pac  (or "/" )            |
 |   pac.c FindProxyForURL(url, host):                               |
 |     DIRECT  if isPlainHostName / 127.* / localhost /               |
 |             literal 192.168/16 or 10/8 / *.local /                |
 |             cfg.pac_bypass suffix (dnsDomainIs || ==)             |
 |     else "PROXY 127.0.0.1:<http_port>; DIRECT"  (127 hardcoded)   |
 +------------------------------++------------------------------------+
                                |  apps honor system proxy only
        +-----------------------++-----------------------+
        | CONNECT host:443 (HTTPS)                | http://host/path absolute-URI
        | or explicit SOCKS5 CONNECT cfg socks    | (plain HTTP via HTTP proxy)
        v                                               v
 HTTP/SOCKS listener accept (loop thread)      HTTP listener parse_request:
   set NONBLOCK/CLOEXEC/NOSIGPIPE/NODELAY       400 on malformed/oversize (>32 KiB)
   one-shot handshake timer (io_timeout)        CONNECT -> "200 Connection
        |                                        Established / Proxy-Agent: iosdpi"
        | capture prebuf (bytes past headers)  abs-URI -> dpi_http_rewrite_request
        |                                        (origin-form, dedup Host,
        +---- dpi_loop_del(fd) BEFORE handoff --+  strip Proxy-Connection)
                        |
                   dpi_tunnel_start(core, cfd, host, port, prebuf, flags)
                        |  TUNNEL_PLAIN_HTTP iff plain http (rewrite later reqs)
                        v
   T_RESOLVE: dpi_dns_resolve (async, callback via dpi_loop_post, loop thread)
        |   literal IP fast path / cache hit -> posted immediately
        |   miss -> coalesced job on 8 DNS workers: UDP RFC1035 | host DoH | getaddrinfo
        |   result is a candidate list (<=4 addrs, resolver order)
        v
   T_CONNECT: racing connect() attempts to candidates (250 ms stagger,
        10 s overall deadline; immediate loser failure launches next)
        EINPROGRESS -> wait DPI_EV_WRITE per attempt; SO_ERROR check; winner wins
        v
   T_WAIT_INITIAL: both fds READ; client bytes buffered in c2s (<=initial_buf_max,
        default 16384; pipelined flight drained at connect-ready); server
        bytes buffered but NOT forwarded yet; idle timer armed;
        initial timer armed (initial_wait_ms, default 120)
        decide when: first byte != 0x16 | full TLS record buffered+parsed |
                     multi-record handshake completed+defragmented |
                     invalid record header | buffer cap | grace deadline
        v
   tunnel_decide -> dpi_desync_build_plan(cfg, c2s)   [Stage A + Stage B, see below]
        on plan failure (non-ENOMEM transforms degrade silently; ENOMEM or
        invalid plan -> single-segment RAW fallback copy)
        v
   T_STAGED: listeners paused; per-segment: optional timer delay, optional
        low-TTL setsockopt on seg0..., optional 1-byte MSG_OOB before seg0,
        send() app_buf slices (EAGAIN -> wait DPI_EV_WRITE); then free plan,
        consume c2s, restore TTL
        v
   T_RELAY: bidirectional copy, 16 KiB recv chunks, 256 KiB high / 128 KiB low
        water marks pause reading, half-close propagation
        (shutdown(SHUT_WR) each way; close when both done), idle timeout
        (io_timeout_ms, refreshed on recv/send; stats timeouts++)
        response bytes (s2c) are NEVER rewritten/segmented
        v
   tunnel_close: cancel timers, loop_del+close both fds, free plan+bufs,
        connections_active--, flush bytes_up/down into core stats
```

Direct/bypass fallback rules, precisely:

- **Manual Wi-Fi proxy** connects to `127.0.0.1:<http_port>` without
  authentication. It skips PAC evaluation, its bypass rules and its
  DIRECT fallback. Turn the proxy off before stopping the engine.
- **PAC level**: `DIRECT` hosts above never touch the proxy at all. All other
  hosts get `PROXY 127.0.0.1:<http_port>; DIRECT` — if the proxy is
  unreachable, iOS falls back to a direct connection (which DPI may block,
  but the app itself does not retry with a different strategy).
- **Engine level**: there is no automatic retry with another preset. Within
  one resolve result, connect attempts race/fall back across the candidate
  addresses (Happy-Eyeballs-style, under one deadline); if every candidate
  or the resolve itself fails, that one tunnel fails
  (`connections_failed++`); the client sees a closed/reset stream
  (HTTP listener sends `502 Bad Gateway` only when the tunnel cannot start;
  `400/500` for parse failures before handoff).

## C DPI Bypass Engine Internals

### Event loop, timers, tasks (`engine.c`)

- One dedicated engine pthread runs `dpi_loop_run`. All listener/tunnel/DNS
  completion callbacks execute there, serialized — tunnels and listeners keep
  no locks of their own. Cross-thread entry points are: timer add/cancel
  (`timer_lock`, min-heap by deadline), `dpi_loop_post` task queue
  (`task_lock`, FIFO, drained at top of each iteration), `loop_wake`
  (kqueue `EVFILT_USER` ident 0 on `__APPLE__`; self-pipe elsewhere), stats
  (`stats_lock`), and DNS (`dns.c` own locks/queues).
- Backends: **kqueue** when `DPI_HAVE_KQUEUE` is defined — that is,
  `__APPLE__` without `DPI_FORCE_POLL` (`EVFILT_READ/WRITE`, `EV_EOF`/
  `EV_ERROR` expanded to registered interest) — and **`poll`** otherwise
  (rebuilds `pollfd` array each turn, wake-pipe fd first; ready events are
  snapshotted before dispatch so callbacks may add/delete fds safely).
  CI builds the Darwin core twice: kqueue by default, then genuinely poll
  via `EXTRA_DEFS=-DDPI_FORCE_POLL`. All kqueue code sits behind
  `DPI_HAVE_KQUEUE`, never raw `__APPLE__`.
- `dpi_loop_mod(fd, 0)` disables an fd without unregistering (STAGED state
  uses this to pause both sides). Repeating the installed interest mask
  skips the wake. Relay traffic refreshes the existing idle timer on the
  loop thread. A changed deadline moves up or down the heap under
  `timer_lock` (the live timeout can shrink). No wake is needed because
  the loop computes its wait after dispatch. Cross-thread timer additions
  still wake the loop. Loop timeout = next timer deadline
  (capped at 3600000 ms; -1/infinite when no timers). `close()` retries on
  `EINTR`. The engine does not mutate process-wide `SIGPIPE` handling;
  listeners/accepted/upstream sockets use `SO_NOSIGPIPE` where available and
  send paths use `MSG_NOSIGNAL` where available.

### Sockets and listeners (`util.c`, `engine.c`)

- `dpi_make_listener`: `getaddrinfo(AF_UNSPEC, AI_PASSIVE)` over `bind_addr`,
  then the **first** entry that socket+bind+listen succeeds wins (single
  socket; no dual-stack). Sets `SO_REUSEADDR`, `IPV6_V6ONLY=1` for v6,
  `O_NONBLOCK`, `FD_CLOEXEC`, `SO_NOSIGPIPE`. Backlogs: HTTP 128, SOCKS5 128,
  PAC 32. Port 0 auto-assigns; the real port is written back into
  `core->cfg.*_port` from `getsockname`.
- Accepted fds and tunnel fds get `O_NONBLOCK` + `FD_CLOEXEC` +
  `SO_NOSIGPIPE` + `TCP_NODELAY`. Only outbound sockets with an active
  segmentation/TTL strategy request best-effort `TCP_MAXSEG=1200`; the
  kernel may ignore or clamp it.

### HTTP proxy (`http_proxy.c`)

- Parser (`dpi_http_parse_request`, also unit-tested directly): requires
  `CRLF` framing (bare CR/LF and control bytes other than TAB rejected),
  `METHOD SP target SP HTTP/1.x`, and well-formed field lines (a
  non-continuation line without a colon, or with whitespace in the field
  name, is rejected). Header block capped at **32768** bytes in
  the listener (the listener stops reading once the header block is
  complete, so in-flight bodies stay in the kernel buffer for the tunnel
  instead of tripping the cap). Request line/targets: `CONNECT host[:port]`
  (default 443, rejects `/`-targets, `://`, and `@`/`?`/`#` in the
  authority), `http://` absolute-URI (default 80;
  authority `@` userinfo rejected; path capped 1024, host 256), or
  origin-form `/path` resolved via first `Host:` header (default 80).
- Listener behavior: `CONNECT` → replies
  `HTTP/1.1 200 Connection Established\r\nProxy-Agent: iosdpi\r\n\r\n`, then
  tunnels with post-header bytes as `prebuf`. Absolute-URI → rewrites to
  origin-form (`dpi_http_rewrite_request`: forces `HTTP/1.1`; for absolute-form
  requests it discards every client `Host:` field and derives one canonical
  `Host:` from the request-target authority, including `[v6]:port` bracketing;
  drops `Proxy-Connection:`, `Proxy-Authorization:` (proxy credentials must
  not leak to origins), duplicate `Content-Length:` fields (first wins) and
  colon-less field lines, with their folded continuations), appends any already-read
  body bytes, tunnels with
  `DPI_TUNNEL_PLAIN_HTTP`, `http_rewritten++` on success.
  **Origin-form requests are rejected with 400 by the listener** even though
  the parser accepts them. `https://` absolute-URIs are rejected (→400);
  HTTPS must use CONNECT. Failures before handoff: 400/500 via
  `dpi_tunnel_http_error` (minimal `Content-Length: 0` response, then close).
- Handshake timer is an absolute one-shot deadline from accept
  (`io_timeout_ms`, fallback 65535); it is intentionally not extended by
  progress so drip-feed clients cannot hold a parser connection indefinitely.
- Post-handshake plain-HTTP rewriting: in `T_RELAY`, when
  `DPI_TUNNEL_PLAIN_HTTP` is set and nothing has been sent yet
  (`sent_c2s==0`), `tunnel_http_rewrite_pending` rewrites each subsequent
  buffered absolute-URI request line in place up to its header block
  (`tunnel_rewrite_line`: shrinks only, no `@` authority, path cap enforced,
  authority must match the tunnel's own host:port). Scanning stops at the
  first body-bearing request (`Content-Length > 0` or `Transfer-Encoding`),
  since the rewriter has no body-framing state.

### SOCKS5 (`socks5.c`)

- Greeting: version 5, ≥1 method, no-auth (`0x00`) must be offered or reply
  `05 FF` and close. Request: only `CMD=0x01` CONNECT (else REP `0x07`);
  ATYP `0x01` IPv4 / `0x03` domain (bytes `<=0x20`/`>=0x7f` rejected) /
  `0x04` IPv6 (else REP `0x08`; other parse errors REP `0x01`); port 0
  rejected. Input capped 4096 before tunnel. Success reply is the fixed
  10-byte zero BND form (`05 00 00 01 0.0.0.0:0`) even for IPv6 targets;
  reply bytes are flushed **before** fd handoff (`SOCKS_TUNNEL` stage).
  Leftover bytes after the request become `prebuf`. No UDP ASSOCIATE, BIND,
  or auth (user/pass, GSSAPI).

### PAC (`pac.c`)

- Serves `GET`/`HEAD` only; paths `/` and `/proxy.pac` (query stripped),
  else 404; other methods 405; oversize (>8192) 400; body-build failure 500.
  `Content-Type: application/x-ns-proxy-autoconfig`, `Connection: close`,
  `Cache-Control: no-cache`; HEAD sends headers only. Request cap 8192,
  one-shot timer from accept.
- PAC decisions use only the host string. Calling `isInNet` on a DNS name
  could block browser proxy selection on system DNS before the configured
  resolver saw a request. Match 10/8 and 192.168/16 only for four decimal
  octets in range. Dotted internal names that resolve to LAN IPs need a
  bypass suffix for DIRECT unless another rule already matches. Otherwise
  their names can reach the configured resolver, including external DoH.
- Body (≤8192): `FindProxyForURL` with the fixed DIRECT rules quoted in the
  lifecycle diagram, then for each comma-separated `cfg.pac_bypass` entry
  (trim space/tab, strip one leading `.`, escape `\`/`"`, reject control
  bytes, entries <256 chars; invalid/over-long single entries are skipped
  because they can never match a host, and when the expanded rules exceed
  the body cap the remaining entries are dropped — but the response is
  always a complete valid PAC ending in the PROXY return, never a partial
  line or a 500 from overflow):
  `if (dnsDomainIs(host, ".<entry>") || host == "<entry>") return "DIRECT";`
  Finally `return "PROXY 127.0.0.1:<http_port>; DIRECT";` — loopback is
  hardcoded regardless of `bind_addr`. The listener also stops reading
  once the request header block is complete.

### TLS ClientHello parser (`tls_parser.c`)

- Bounds-checked walk of one TLS record: requires `0x16 0x03 0x00..0x04`;
  record fragment must be ≤18432 (`dpi_tls_record_total_len` returns 0
  otherwise, which the tunnel treats as "not decidable yet"/opaque).
  Parses legacy version, 32-byte random, session-id, cipher suites,
  compression methods, then extensions; finds `server_name` (type `0x0000`,
  name_type 0 only, length 1..255, duplicate extension → `-EPROTO`) and
  records absolute `sni_offset`, `sni_len`, `sni_mid = off + len/2`, and
  `record_len` (the exact first-record boundary). The tunnel stages/desyncs
  only that complete record; bytes coalesced after it remain queued for raw
  relay and are not re-framed with the ClientHello.
  On `-EAGAIN` the tunnel can reassemble records when the first holds
  the complete four-byte handshake header. Extra bytes inside the final
  handshake record prevent reassembly. Separate trailing records remain
  queued for relay.

### Desync pipeline (`desync.c`) — exact Stage A/B contract

Stage A (rewrite, contiguous owned buffer), in order:

1. **TLS padding** (only if flag `DPI_STRAT_TLS_PAD` and first payload is a
   parsed ClientHello): `dpi_tls_pad` appends an RFC 7685 extension
   (type `0x0015`, zero bytes) to reach `pad_target` (0 → 512, aligned to 4,
   capped 4096 total; no-op copy if already ≥ target). Preconditions are
   strict — exactly one record, `hs_len == len-9`, extensions end exactly at
   buffer end, and no existing `0x0015` extension (a duplicate extension
   type would corrupt the handshake; padding is skipped instead) —
   otherwise the transform is skipped silently.
2. **TLS record split** (only if `DPI_STRAT_TLS_REC_SPLIT` and ClientHello):
   first boundary at `cfg.split_offset` if `5 <= off < len`, else SNI
   midpoint, else `len/2`; body `(len-5)` sliced into `tls_record_count`
   (clamped 2..4 by config, 2..8 in the primitive) valid records
   (`0x16`, original version bytes, recomputed lengths; handshake header
   never duplicated). SNI offsets remapped into the new framing. Failure
   (other than ENOMEM) silently keeps the un-split staged buffer.
3. **HTTP Host mix** (only non-TLS, `kind==HTTP`, flag `DPI_STRAT_HTTP_HOST_MIX`,
   and at least one of `http_host_mix_case/space`): first line-initial
   `Host:` (case-insensitive scan, standard methods + Host within first
   4096 bytes qualify as HTTP) becomes `hOsT:` if mix-case, plus one space
   after the colon if mix-space. No Host header → unchanged copy.

Stage B (segmentation of the Stage A buffer; `DPI_MAX_DESYNC_CHUNKS=12` cap):

- Split point: `split_offset` if `1 <= off < len`, else remapped SNI
  midpoint, else SNI offset, else `len/2` (clamped to `[1, len-1]`).
  `<2` bytes → single segment.
- **TCP split only**: `tcp_split_count` slices (clamped 2..8, ≤len), first at
  split point, rest near-even; delay `chunk_delay_ms` (0..10) before each
  segment after the first.
- **TTL disorder only**: 2 segments — first (low-TTL) = up to split point,
  rest after `ttl_delay_ms` (1..20) at restored TTL. If
  `fast_retransmit_tail` and tail ≥6 bytes, tail is further split into 3
  sub-segments with 1 ms delays (`p1=tail/3`, rest halved).
- **Both**: TCP slices, segment 0 low-TTL, segment 1 delayed by
  `ttl_delay_ms`, then the fast-tail expansion applies to the last segment.
- **Low TTL execution**: first low segment calls `dpi_sock_set_low_ttl`
  (family from `getsockname`: `IP_TTL`/`IPV6_UNICAST_HOPS`, saves original,
  clamps config ttl 1..6); restored before the first non-low segment and at
  staged finish. Failure to set TTL just skips disorder for that tunnel.
- **OOB**: `plan.use_oob = cfg.oob_inject` (**bool only — the
  `DPI_STRAT_OOB` flag bit is not consulted here**); before segment 0 the
  engine best-effort sends one zero byte with `MSG_OOB` and ignores the
  result. Off by default.
- Plan allocation is owned by the tunnel (`plan.app_buf`); freed at staged
  finish/close via `dpi_desync_plan_free`. Abort paths: ENOMEM from any
  Stage A primitive aborts the plan → tunnel builds a 1-segment RAW fallback
  copy of the original buffered bytes. Nothing retries.

### Tunnel (`engine.c`)

Verbose logs report `opening` once at the first upstream reply or closure
without a reply. Monotonic intervals cover resolver queue plus DNS, TCP
racing, and time after connect (including client wait and staging). A
phase that never starts contributes zero. Total starts at the resolver
handoff, excluding PAC evaluation. For HTTPS the reply typically starts
with TLS handshake bytes. This cannot measure encrypted HTTP TTFB or paint.

States: `T_RESOLVE → T_CONNECT → T_WAIT_INITIAL → T_STAGED → T_RELAY`
(`T_DRAIN` declared; relay handles both directions until both half-closes
complete). `T_CONNECT` races the resolve candidate list: a new attempt
launches every 250 ms, an immediate attempt failure launches the next at
once, and the whole phase is bounded by a 10 s deadline timer (decoupled
from `io_timeout_ms`, so a filtered first address cannot hang on kernel
SYN retries). `T_WAIT_INITIAL` decision rules: non-`0x16` first byte decides
immediately; `0x16` waits for the full first record
(`dpi_tls_record_total_len`) then parses (parse failure → opaque decide);
a handshake fragmented across multiple TLS records is waited for and
defragmented in place to a single record before parsing, so record-split
still applies; a fully-present but invalid record header decides opaque
immediately. Waiting is also capped by `initial_buf_max` (clamped ≤16384).
The `initial_wait_ms` timer (default 120, clamp 10..5000, 0→120) first
drains the client socket (timers otherwise fire before fd dispatch, and a
pipelined flight may sit in the kernel), then: zero bytes re-arms another
window; a still-incomplete record extends in `initial_wait_ms` windows up
to 2 s after the first byte (concurrent-load/fragmentation grace) and is
then force-decided opaque, so a slow-drip client cannot hold the tunnel
indefinitely. The same drain runs at connect-ready. Zero buffered bytes
at decide → straight to relay. Server EOF during wait enters relay and
flushes buffered bytes (see limitation 6).
Relay flow control: `TUNNEL_HIGH_WATER=256 KiB` pauses reads,
`<128 KiB` resumes; idle timer `io_timeout_ms` (0→65535) refreshed on every
recv/send in relay/staged paths.

### DNS (`dns.c`)

- Classification (`dpi_dns_classify_server`, also used by Swift validation):
  `""`/NULL → SYSTEM; valid `https://…` → DOH; `ip`/`ip:port`/`[v6]`/
  `[v6]:port` → UDP; else INVALID. DoH URL validation rejects userinfo,
  spaces/control/non-ASCII, leading-dot/`..` hosts, malformed ports
  (host chars `[A-Za-z0-9.-]` or bracketed v6 literal).
- `dpi_dns_resolve` (loop thread): literal IP → immediate posted callback;
  cache hit (case-insensitive host key, port-stripped candidate list, port
  overwritten per-request) → posted. Miss → job on a 256-deep queue consumed
  by **8 worker pthreads**; overflow → `-EBUSY` posted result. Identical
  lookups already in flight are **coalesced**: the later caller attaches as
  a waiter to the running job (own port applied at fan-out) instead of
  consuming another worker, and queued jobs re-check the cache before
  paying for a network lookup. Workers snapshot server/DoH/ttl config
  **at execution time** (live switches affect queued jobs; coalescing only
  attaches within the same cache generation). Every callback fires exactly
  once on the loop thread via `dpi_loop_post`; completion carries a copied
  `dpi_addr_list_t` (≤4 candidates in resolver preference order).
- Resolution modes (exclusive, no cross-fallback):
  1. UDP server configured → RFC 1035 exchange(s) to that server only,
     A (type 1) then AAAA (28): transport error fails fast, parse/no-answer
     tries the next type. 1200 ms timeout per exchange with one retransmit
     at 400 ms, xorshift thread-local query ID, compression-pointer-safe
     answer parser (strictly-backwards pointers, ≤128 jumps). A mismatched-ID
     (likely spoofed) datagram gets a 250 ms grace for the real answer, then
     fails the qtype as `-EPROTO` so the next type is tried quickly instead
     of pinning a worker for the full timeout. All A answers (≤4) become
     connect candidates. Failure logs and returns `-EHOSTUNREACH`.
  2. DoH URL and/or hook present → call host hook (128-byte IP buffer,
     single candidate); missing hook → fail. No fallback to UDP/system.
  3. Otherwise system `getaddrinfo(AF_UNSPEC, SOCK_STREAM)`; all v4/v6
     results (deduped, ≤4) become connect candidates.
- Invalid configured server → warn + treated as SYSTEM (in `apply_server_locked`).
- Cache: 256 buckets, max 1024 entries (positive and negative), prune-on-full
  only; positive TTL = `min(answer_ttl if >0, clamp(cache_ttl_sec,30,3600))`,
  default config 300 s. Failures are cached negatively for 10 s so a dead
  domain cannot re-consume a worker at full timeout cost on every retry.
  DoH/system results have answer TTL 0 → cache TTL applies. Flush
  bumps a generation counter so in-flight workers' `cache_put` is discarded.
  Queue/cache flushes happen on server change and on DoH hook change.
- Exposed wire helpers for the Swift DoH transport:
  `dpi_dns_build_query_type(host,id,qtype,…)` (qtype 0 rejected) and
  `dpi_dns_parse_answer_ip(…)` (first A/AAAA only, `-ENOENT` if none).

### Config clamping (`engine.c: clamp_config`)

Applied on create and on every update: strings force-NUL-terminated, empty
`bind_addr`→`127.0.0.1`; unknown flag bits masked out; bad preset→CUSTOM;
ttl 1..6; ttl_delay 0→2, >20→20; chunk_delay >10→10; tcp_split_count 0→3,
2..`DPI_MAX_TCP_SPLIT` (8); tls_record_count 0→2, 2..4; initial_wait 0→120, <10→10, >5000→5000;
initial_buf_max 0→16384, >16384→16384; io_timeout 0→65535; dns_cache_ttl 0→300.
Defaults (`dpi_config_default`): ports 8080/10808/8081, all listeners on,
flags 0 / preset NONE, tcp 3, tls records 2, chunk delay 1 ms, ttl 1 @2 ms,
fast tail on, host-mix/pad/oob off, initial wait 120 ms, verbose off,
dns_server empty, cache 300 s, pac_bypass empty.

### Core lifecycle

- `dpicore_create`: calloc + copy/clamp config + stats lock + atomics.
  `dpicore_start`: refuse if running (returns 0) or `started_once`
  (`-EBUSY`); loop init → DNS create →
  listeners in order HTTP, SOCKS, PAC (any failure tears everything down,
  nothing stays bound) → `stats.start_unix` → spawn engine thread.
  `dpicore_stop`: first caller signals the loop directly; if called from the engine
  thread itself it only requests stop and returns (no self-join, no
  teardown); otherwise joins, tears down listeners→DNS→loop, clears
  `started_once`. `dpicore_destroy` = stop + free (NULL no-op).
- `dpicore_update_config`: copies/clamps, then **restores listener identity
  fields from the live config** (bind/ports/enable_* cannot change);
  DNS server/ttl applied synchronously via `dpi_dns_update` (flushes cache
  on change); the strategy struct itself is assigned either immediately
  (stopped or on engine thread) or via a posted task (loop thread).
- Stats (`dpi_stats_t`, 17 counters): incremented via `DPI_STAT_*` macros
  under `stats_lock`. Semantics notes: `tls_sni_parsed` counts parsed SNIs
  in `tunnel_decide`; `tls_rec_split_applied` counts plans whose staged
  buffer actually contains >1 TLS record (re-counted from the bytes);
  `desync_applied` counts plans where a Stage A rewrite changed bytes
  (`plan.transformed`) or Stage B produced >1 segment — sniffed payload
  kind alone does not count; `tcp_split_applied` counts finished staged
  plans with the TCP-split flag set and >1 segment; `ttl_disorder_applied`
  counts successful low-TTL socket sets (a failed restore is logged and
  retried at later staging boundaries, a failed set is logged and skipped);
  `http_rewritten` counts
  listener-level absolute-URI rewrites only.

## Swift / iOS Layer Internals

### Lifecycle and state (`AppModel.swift`, `iosdpiApp.swift`, `CoreBridge.swift`)

- `@main iosdpiApp` owns one `@StateObject AppModel` and forwards
  `scenePhase` (`onChangeCompat`, iOS 16/17 compatible). `AppModel` is
  `@MainActor`; every `@Published` mutation happens there.
- Start/stop/restart are async (`startAsync/stopAsync/restartAsync` on
  CoreBridge's serial `lifecycleQueue`) so `pthread_join` never blocks UI.
  `isTransitioning` guards re-entry; status text surfaces errno via
  `errnoText` (Darwin-centric: -48/-98 `EADDRINUSE`, -13, -12, -22, -9).
  On successful start the app calls `refreshPorts()` (reads back bound
  ports from the core) and re-pushes live config if its built config drifted
  during the async start. Handles are single-use in Swift: stop = stop +
  destroy + nil; start = fresh `dpicore_create`. Stats and DNS cache reset
  on every restart.
- Failure state is an explicit `hasStatusError` flag (set on failed
  start/stop/restart/update, cleared on transitions/success) driving the
  banner and status dot — the UI never substring-matches localized
  `statusText`. Both start and restart completions re-push the live config
  (`pushConfigIfDiverged`) when preset/DNS changed during the async
  transition. Live-update return codes are honored: DNS switches only
  note a cache flush on success, tester probes are skipped (recorded as
  failed) when a preset update fails, and a failed tester restore sets
  the error flag instead of leaving the engine on a test preset silently.
- `scenePhase`: `.background` stops the 1 s stats poller, `.active` resumes
  it if running. The engine is **never** stopped by scene changes.
- Stats polling: 1 s `Task` loop, uses `statsIfAvailable()` (try-lock;
  skips the tick if a lifecycle op holds `stateLock`), dedupes unchanged
  snapshots, derives uptime from `stats.start_unix`.
- Logs: C callback → `CoreBridge.receiveLog` (own `logLock`, 500-entry ring,
  pending batching, generation counter for clear) → `@MainActor` handler →
  isolated `LogStore` (500 cap) so log bursts don't re-render the whole
  Form. `note(_:)` injects local status lines through the same path.
  UI: `ContentView` shows counters, a shareable diagnostics text (last 50
  log lines), and `LogConsoleView` (copy/clear, auto-scroll).

### Config construction, presets, custom tuning

- `buildConfig()` is the single source of the engine config: starts from
  `dpi_config_default`; for non-custom presets applies the C preset, for
  `.custom` uses the preserved `strategyFlags`; then overlays **all**
  published tuning fields and forces `pad/httpHostMix/oob` flag bits from
  their bools, forces all three listeners on, sets ports, clamps values to
  `UInt8/UInt16`, and sets strings via the C helpers (`bind_addr` is always
  `"127.0.0.1"` — there is no UI for it). `mirror(cfg)` does the reverse
  (preset → published fields), including the
  `padEnabled = cfg.pad_enable || flag` / `oobInject` OR-workarounds for
  `apply_preset` not setting those bools (AGGRESSIVE sets the pad flag only).
- Preset raw values mirror `dpi_preset_t` exactly (0 none … 5 custom) and
  names come from `dpi_preset_name()` at runtime. App launch default preset
  is `.tlsTcpSplit` (not NONE). Changing preset while running pushes a live
  config update. `CustomTuningView` edits a local draft (steppers 1…6 TTL,
  1…20 ms TTL delay, 0…10 chunk, 2…8 TCP, 2…4 TLS records; sliders
  split-offset/pad-target 0…2048; toggles pad/fast-tail/host-mix-case/
  host-mix-space/OOB/verbose; DNS picker; PAC bypass text; ports validated
  1024–65535 distinct); Cancel/swipe discards, Save copies to `AppModel`,
  marks preset Custom, and **restarts** the engine. It has no toggles for
  the three inherited strategy bits (record-split/TCP/TTL) — those persist
  from the last applied preset (see AGENTS.md gotcha) and are now shown
  read-only (On/Off) in the Features section and the import preview so
  inert steppers are visible before saving. The PAC bypass field mirrors
  `ShareableConfig` validation (>511 UTF-8 bytes or control characters
  block Save with an inline error instead of truncating silently in C).
- Persistence (`UserDefaults`, guarded by `isLoadingDefaults`): ports,
  `dnsProvider`, `customDNSServer`, `testerURLs` only. Legacy `UInt16`
  port values are tolerated on read. Invalid/duplicate persisted ports are
  reset to defaults and re-saved.

### DNS in the app (`DNSSettings.swift`)

- `DNSProvider`: system (`""`), Cloudflare `https://1.1.1.1/dns-query`,
  Google `https://8.8.8.8/dns-query`, Quad9 `https://9.9.9.9/dns-query`,
  AdGuard `https://94.140.14.14/dns-query`, custom (string). All presets are
  IP-literal DoH URLs (deliberate: works even if ISP DNS blocks the DoH
  hostname — surfaced as a UI tip).
- Validation (`DNSEndpointParser.validate`): trims, rejects empty/space/
  non-ASCII/>255 chars, rejects `http://`, requires `dpi_dns_classify_server`
  to return DOH (for https) or UDP (for `ip[:port]`/`[v6][:port]`) in C —
  Swift and C must agree. `AppModel.dnsServer` yields the normalized custom
  string or preset endpoint (empty string for system, and empty for an
  invalid custom, which the C side treats as SYSTEM).
- Live switching: picker calls `selectDNSProvider`/`applyCustomDNS` →
  `pushLiveConfig()` (which updates the DoH hook **and** calls
  `dpicore_update_config`); C flushes the DNS cache when server/hook changes.
- `DoHResolver`: ephemeral `URLSession` with
  `connectionProxyDictionary = [:]` (**anti-loop invariant**), 4.5 s request /
  5 s resource timeouts, no cache/cookies. `resolve` (called from the C DNS
  worker thread) POSTs RFC 8484 wire format built by
  `dpi_dns_build_query_type` (query ID 0), semaphore-waits ≤5 s, parses via
  `dpi_dns_parse_answer_ip`. Tries A; only on `-ENOENT` (no records) tries
  AAAA. Errors map to negative errnos; oversize IP → `-ENOSPC` in the bridge.
  Endpoint is set/cleared by `CoreBridge` from the config's dns_server string
  on start/update/stop; Swift installs the C DoH callback only when
  `hasEndpoint`.

### Strategy tester (`StrategyTester.swift`)

- `@MainActor`, fully sequential (no concurrent probes). For each selected
  preset: builds a config (pure C preset defaults on the current ports/DNS/
  PAC — custom tuning values are **not** carried except when the preset is
  `.custom`, which reuses the snapshot `baseConfig` verbatim), calls
  `CoreBridge.update`, sleeps 150 ms, then probes each URL through the HTTP
  listener with an ephemeral `URLSession` (a failed preset update records
  failed results for that preset without probing, so results are never
  attributed to the wrong preset)
  (`connectionProxyDictionary` = HTTP+HTTPS proxy `127.0.0.1:<httpPort>`,
  PAC disabled, 10 s first-byte / 15 s total timeouts, no cache). PASS =
  HTTP 200..<400. The URL section also offers **Load region list** presets
  (`TesterRegionList`): Turkey, Russia, and China lists of 12 URLs each —
  2 non-blocked controls first (`example.com`, `cloudflare.com`; failing
  controls implicate network/DNS, not the preset), then 10 widely reported
  blocked sites per region (Turkey includes discord.com, pornhub.com,
  jav.guru, pastebin.com, roblox.com). Loading a list replaces the
  persisted tester URLs atomically while idle.
  Results stream to the UI with progress; `AppModel` snapshots the pre-test
  config and restores it via `update` at the end unless the run was
  cancelled/superseded (`activeTestID` + `cancelTesterForStateChange`).
  A main-screen DNS switch also cancels the run (otherwise the tester
  restore would overwrite the new DNS with its snapshot), and a new run
  cannot start until a cancelled task has fully unwound
  (`testerTaskActive`, cleared only by the task itself).
  Requires a running engine; tester URLs default to `https://example.com`
  and persist (scheme defaults to https when omitted).

### Config export/import (`ConfigExport.swift`)

- `ShareableConfig` (version 1) is intentionally free of engine/UI types so
  it compiles standalone (`swiftc` tests in CI). Fields: all tuning ints/
  bools, the three inherited strategy bits, `dnsProvider` raw string,
  `customDNSServer`, `pacBypass`, three ports. Encodings: pretty/compact
  JSON, and `iosdpi://config?v=1&data=<base64url(compact-json)>` share links
  (parser also accepts `iosdpi://v1/<data>` and `iosdpi://config/<data>`).
- Decoding is resilient (missing keys → the same defaults as the app,
  unknown keys ignored; wrong types fail). `validated()` is strict: every
  range matches the Custom tuning controls (TTL 1–6, delays, splits
  2–8/2–4, offsets 0–2048, ports 1024–65535 distinct, PAC ≤511 chars no
  controls, provider in the known set, custom DNS via the injected
  validator — the app passes `DNSEndpointParser`). Errors are typed
  (`ShareableConfigError`) with user-facing messages; nothing mutates on
  failure. Applying goes through `AppModel.applyShareableConfig` →
  sets fields/strategyFlags → `commitCustomTuning()` (Custom preset +
  restart-if-running path). Export in `CustomTuningView` uses **draft**
  values and disables itself while ports/DNS are invalid.

### Background keep-alive (`BackgroundKeepAlive.swift`, `Info.plist`)

- `UIBackgroundModes = [audio]` is the only background mode. When enabled,
  `AVAudioSession` category `.playback` with `.mixWithOthers`, and an
  `AVAudioEngine`/`AVAudioPlayerNode` loops a 1 s, 44.1 kHz mono buffer of
  zeros with native `.loops` scheduling (no per-second wakeups). Opt-in
  toggle, default off; started only while the engine is running (toggle-on
  while running, engine start, or restart) and stopped on engine stop —
  toggling on while stopped does not start audio. Interruption `.began`
  pauses engine/player and reports inactive; `.ended` resumes only with
  `.shouldResume` (otherwise it also reports inactive, so the UI never
  claims playback while paused and a later start can recover), restarting
  session/engine/loop. Cleanup deactivates the session with
  `.notifyOthersOnDeactivation` and clears `isActive`. The file's own header
  notes App Store review would reject silent-audio keep-alive — this targets
  sideloaded/development builds.
- State propagation: `AppModel` subscribes to `BackgroundKeepAlive.$isActive`
  and `.$errorText` via Combine (stored in `keepAliveCancellables`), hopping
  to `@MainActor` to update `keepAliveActive`/`keepAliveError`, so
  interruption and session-failure changes always reach the UI.

### UI structure

- `ContentView`: failure banner (`hasStatusError && !isRunning`), header
  (status dot/text/uptime, version·preset·DNS summary), Ports (copyable PAC
  URL, HTTP, SOCKS5), Live stats (4 primary + expandable 9 secondary),
  Strategy (preset list w/ checkmark + Custom tuning sheet), DNS (picker +
  custom field w/ live validation), keep-alive toggle, live log section.
  Floating bottom bar (`FloatingControlBar`): Start/Stop (prominent) +
  Test + Guide sheets. Diagnostics `ShareLink` in the toolbar.
  `LiquidGlassStyle` uses `.glass`/`.glassProminent` + `GlassEffectContainer`
  only under `#available(iOS 26.0,*)`, `.ultraThinMaterial`/bordered fallbacks
  below; `onChangeCompat` bridges the iOS 17 `onChange` signature.
  `SetupGuideView` recommends Manual with the loopback server and current
  HTTP port. Automatic with the PAC URL is optional for bypass rules.
  The app cannot change the Wi-Fi configuration. The tester explicitly
  selects the HTTP proxy independently of the Wi-Fi mode.

## Memory, Concurrency & Error Handling Across C/Swift

**Ownership.** C owns: the `dpicore` handle (calloc), its copied config,
loop entries/timers/task nodes, listener structs/fds, per-connection structs
(HTTP/SOCKS/PAC) and their `dpi_buf_t`/prebuf allocations, tunnel structs +
desync plan buffers, DNS jobs/cache entries/completions. Buffers are
NUL-terminated by construction (`dpi_buf` keeps `p[len]==0`) and freed via
`dpi_buf_free`/`free`; listener handoff transfers the client fd to the
tunnel — after a successful `dpi_tunnel_start` the caller must not touch or
close it (`c->fd = -1` pattern); on failure the caller still owns it and
closes/reports. Swift owns: `dpi_config_t` values (copied into C), Swift
strings copied across hooks, the `LogEntry` ring (C log text copied with
`String(cString:)`), and `Data`/`[UInt8]` copies for DoH wire queries.

**Calls and threads.** Swift→C lifecycle calls are serialized by
`CoreBridge.stateLock` and dispatched on `lifecycleQueue` for start/stop/
restart; `update` and `flushDNSCache` also take `stateLock`;
`statsIfAvailable` uses `try()` to avoid stalling the UI poll. C→Swift
callbacks: log (engine or DNS worker thread → lock + copy + hop to
`@MainActor`); DoH (DNS worker thread → blocking `URLSession` semaphore wait,
returns errno-style codes; timeout 5 s). Neither callback calls back into the
engine — the DoH path's only engine-adjacent action is `receiveLog` on
failure (`logLock` only). `dpicore_set_doh_callback` holds
`callback_lock` while updating the hook and forwarding it to the resolver.
Workers use a snapshot taken under the resolver lock.

**Config update race shape.** While running, `dpicore_update_config` posts
the new struct to the loop thread (`apply_cfg_update`) so tunnel code reading
`core->cfg` on the loop thread never races the writer — except DNS fields,
applied immediately under the DNS lock. The logging gate reads an atomic
copy of `verbose` updated alongside the configuration.

**Error handling.** C returns negative errno-style ints (`-EINVAL`,
`-ENOMEM`, `-EADDRINUSE` from bind, `-EHOSTUNREACH`, `-EPROTO`, `-EAGAIN`
internal). Listener start failure tears down all listeners (nothing stays
bound). Transform failures degrade silently (pad/split/Host-mix skipped,
opaque payload) except ENOMEM, which aborts to the RAW fallback plan.
Swift maps start/stop return codes to status text + haptics + notes, and
treats `core == nil` guards as `-EINVAL` returns. Teardown order is fixed:
listeners → DNS workers joined → loop freed; Swift always destroys the
handle after stop, so a hung join would hang `lifecycleQueue` operations
(queued, off-main) rather than the UI.

**Shutdown safety.** `dpicore_stop` signals the loop directly (no heap allocation
that can fail) and joins it before teardown. It first closes listeners, stops
and joins DNS workers, then closes every core-registered accepted connection
and tunnel (cancelling timers, unregistering fds, freeing buffers/plans) before
freeing the loop. Pending queued tasks run their cleanup callbacks even when
their user callbacks are cancelled by shutdown. `dpicore_stop` from the engine
thread remains request-only (no join/teardown); the app never does this.

## Observed Limitations & Technical Debt

Verified in source (not speculative):

1. **16-bit idle timeout.** The default and maximum are 65535 ms. The idle
   tunnel timeout therefore maxes at ~65.5 s. Listener handshake timers are
   one-shot from accept and never refreshed (slow clients die even while
   dripping bytes), unlike tunnel idle timers.
2. **Bounded ClientHello reassembly.** The initial buffer holds at most
   16384 bytes. A handshake header split across records cannot be rebuilt
   and may wait for the grace deadline before opaque forwarding.
3. **Silent desync degradation is mostly invisible.** Pad/record-split
   precondition failures are still swallowed (now including the
   already-padded ClientHello case, which skips padding rather than
   emitting a duplicate extension), but TTL set/restore failures and
   MSG_OOB failures are logged, and `desync_applied` only counts plans
   that actually transformed bytes or segmented (see stats semantics).
   Users still cannot distinguish "strategy ran" from "strategy was
   attempted" for Stage A precondition failures from the UI alone.
4. **Single-address listeners.** First successful `getaddrinfo` entry only;
   `bind_addr=0.0.0.0` yields one (v4) socket, `::` yields v6-only
   (`IPV6_V6ONLY`). The PAC fallback still hardcodes `127.0.0.1`, so LAN
   binding via the C API produces a PAC that points at loopback.
5. **HTTP listener surface is narrow.** Origin-form requests → 400;
   `https://` absolute-URIs → 400; no chunked-request handling (framing is
   header-scan only; bodies are opaque tunnel bytes). SOCKS5 is no-auth
   CONNECT-only (the `0x07`/`0x08` replies exist; UDP/BIND/auth do not).
6. **Initial-wait grace is bounded.** The initial timer drains the client
   socket before deciding (timers fire before fd dispatch); an incomplete
   first record is then extended in `initial_wait_ms` windows up to 2 s
   after the first byte — covering fragmentation and single-loop-thread
   load — and force-decided (opaque) at that bound, so a slow-drip client
   cannot hold the tunnel in `T_WAIT_INITIAL` indefinitely. A handshake
   fragmented across TLS records is defragmented in place before parsing.
   With zero bytes buffered the window re-arms (bounded by the idle timer)
   so a briefly idle client still gets its first payload staged.
   Separately, a server EOF during the wait force-decides and flushes
   buffered banner bytes through relay instead of discarding them.
7. **DNS is exclusive-mode with no fallback.** Configured UDP failure does
   not fall back to system/DoH and vice versa. DoH is POST-only RFC 8484
   (no GET), A-then-AAAA only on `ENOENT`, and returns a single candidate
   (the public hook writes one IP); UDP/system results carry up to 4
   candidates for connect racing. UDP DNS has no TCP fallback for
   truncated (TC-bit) answers — the parser ignores TC entirely. Stray
   wrong-ID datagrams are dropped with a 250 ms grace for the real answer,
   then the qtype fails fast. Failures are negatively cached for 10 s.
8. **Sorted fd array.** Binary search gives O(log n) dispatch lookup.
   Insertions and deletions may still move O(n) entries.
9. **Swift-side persistence quirk.** Tuning/PAC/keep-alive choices do not
   persist across launches (only ports, DNS choice, and tester URLs do);
   the launch preset is always TLS + TCP Split.
10. **TCP split cap is 8 by design.** `DPI_MAX_TCP_SPLIT` bounds the slicer,
    `clamp_config`, the Custom stepper, and `ShareableConfig` validation;
    plans exceed 8 segments only via the TTL fast-retransmit tail
    (storage cap `DPI_MAX_DESYNC_CHUNKS` = 12).
11. **Shutdown from the engine thread** requests stop only. A host thread
    must subsequently join and tear down the engine via stop or destroy.
12. **No packet-level coverage on iOS.** There is no NetworkExtension/VPN
    target (the `project.yml` block is a comment requiring a paid developer
    account, App Groups, and tunnel sources that do not exist). Cellular
    traffic and apps ignoring the Wi-Fi proxy are entirely out of scope —
    by construction, not by omission in the engine.

## Linux page benchmark

Run from the checkout root with Clang, curl (JSON write-out), Python 3,
Playwright for Python and its sandboxed Chromium headless shell. These are
developer tools only. The benchmark visits all Turkey URLs, including adult
sites, and their subresources. Keep the JSONL local if browsing data is private.

```sh
# In a Python virtual environment with Playwright installed
python3 -m playwright install chromium --only-shell
base=$(mktemp -d)
git archive 8faefab core | tar -x -C "$base"
python3 tools/benchmark.py --baseline "$base" --rounds 3 --jobs 6 > ~/paired.jsonl
python3 tools/benchmark.py --summary ~/paired.jsonl
```

The script reads the 12 URLs from StrategyTester.swift. It builds the current
standalone runner against both cores with temporary timing probes. Each
sample starts a new loopback proxy on an ephemeral HTTP port. The two arms
run consecutively per site, preset and mode, alternating order across rounds.
Pairs are shuffled with seed 42. Concurrent jobs share bandwidth. Use
`--jobs 1` to isolate pairs, `--presets 2` for the launch preset or
`--dns IP` to test custom UDP DNS on the current arm. Both arms otherwise
use system DNS. Custom has no fixed preset values.

- curl measures one HTTPS GET through CONNECT without following redirects.
  DNS includes worker queue time through the resolver callback. Connect
  runs from there to the winning upstream connection. TLS is an estimate
  of the remaining time to curl's appconnect after loopback connect, DNS
  and upstream TCP. Local TLS setup can overlap resolution. TTFB and total
  are cumulative milliseconds from curl start.
- Chromium follows redirects in a fresh context with QUIC disabled. Page
  time ends at load, including blocking subresources. Finished and failed
  network request counts cover that window. A loaded page can still have
  failed assets, a challenge or a block notice. Later lazy content is excluded.
- Both modes allow 15 s and count completed HTTP 200–399 as success.
  Summaries show median / nearest-rank p90 on successes, plus success
  counts over all attempts. Wakes count loop_wake calls over proxy lifetime,
  including teardown. The OS resolver cache and remote caches can stay warm.
  WSL2 NAT adds a hop that affects TTL tests. Linux poll, curl and Chromium
  cannot predict iOS kqueue, URLSession, Safari or background suspension.

For Automatic proxy comparisons use a baseline core from `ea22006` and:
```sh
python3 tools/benchmark.py --check-pac
python3 tools/benchmark.py --baseline "$base" --pac --presets 2 --rounds 4 --jobs 2 > ~/pac.jsonl
python3 tools/benchmark.py --summary ~/pac.jsonl
```
The offline check runs the generated PAC in a blank browser page with
local and public names, LAN addresses and similar-looking DNS names.
The PAC benchmark runs that check first, then launches a fresh browser
per navigation with the engine's PAC URL. It counts missing tunnels to
the original hostname as failures. `to_proxy` measures navigation start
to the first matching proxy DNS handoff, including browser scheduling.
`fcp` is first contentful paint from the document performance timeline
when available within 1.5 s after load. Paint can follow load. Neither
metric isolates the cost of DNS or emulates Safari's resolver.
