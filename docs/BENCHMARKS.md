# Measuring page loads

[Documentation](../README.md) · [Build and test](BUILDING.md) · [Architecture](ARCHITECTURE.md)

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

## Reading the results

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

## Automatic proxy measurements

For the previous PAC script, use commit `ea22006` as the baseline.

```sh
base=$(mktemp -d)
git archive ea22006 core | tar -x -C "$base"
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
