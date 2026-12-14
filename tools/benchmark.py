"""Linux HTTP proxy benchmark. Run from repo root. See docs/ARCHITECTURE.md."""
import argparse
import asyncio
import json
import math
import random
import re
import statistics
import subprocess
import tempfile
import time
from pathlib import Path

PRESETS = ["none", "record", "tcp", "ttl", "aggressive"]


def urls():
    source = Path("ios/App/StrategyTester.swift").read_text()
    block = re.search(r"case \.turkey:\s+return \[(.*?)\]", source, re.S)
    if not block:
        raise ValueError("Missing Turkey list")
    sites = re.findall(r'"(https://[^"]+)"', block[1])
    if len(set(sites)) != 12 or len(sites) != 12:
        raise ValueError("Review Turkey list extraction")
    return sites


def build(root, out):
    # Instrument a temporary copy so older revisions get identical timing probes.
    src = root / "core/src"
    engine = (src / "engine.c").read_text()
    for marker, event in [
        ("rc = dpi_dns_resolve(core->dns,", "start"),
        ("if (err != 0 || addrs == NULL || addrs->count == 0)", "dns"),
        ("static void tunnel_connect_won(struct tunnel *t, int fd) {", "connected"),
    ]:
        if engine.count(marker) != 1:
            raise ValueError(f"Review timing probe {event}")
        probe = f'fprintf(stderr, "{event} %llu\\n", (unsigned long long)dpi_now_ms());\n'
        if event == "start":
            probe += 'fprintf(stderr, "target %s %llu\\n", t->host, (unsigned long long)dpi_now_ms());\n'
        engine = engine.replace(marker, marker + probe if marker.endswith("{") else probe + marker)
    wake = "static void loop_wake(dpi_loop_t *loop) {"
    if engine.count(wake) != 1:
        raise ValueError("Review loop wake counter")
    engine = engine.replace(wake, """
static _Atomic unsigned long wakes;
__attribute__((destructor)) static void report_wakes(void) {
    fprintf(stderr, "wakes %lu\\n", atomic_load(&wakes));
}
""" + wake + "\n    atomic_fetch_add(&wakes, 1);")
    copy = out.with_suffix(".c")
    copy.write_text(engine)
    subprocess.run(["clang", "-O2", "-std=c11", "-D_GNU_SOURCE", "-pthread",
                    "-I", root / "core/include", "-I", src, "tools/proxy_standalone.c",
                    copy, *sorted(p for p in src.glob("*.c") if p.name != "engine.c"),
                    "-o", out], check=True)


async def request(proxy, log, url):
    proc = await asyncio.create_subprocess_exec(
        "curl", "-q", "-s", "--noproxy", "", "-x", proxy, "-m", "15",
        "-o", "/dev/null", "-w", "%{json}", url, stdout=asyncio.subprocess.PIPE)
    data = json.loads((await proc.communicate())[0])
    log.seek(0)
    times = {k: int(v) for k, v in re.findall(
        r"^(start|dns|connected) (\d+)$", log.read(), re.M)}
    row = dict(status=data["http_code"], exit=proc.returncode,
               ok=proc.returncode == 0 and 200 <= data["http_code"] < 400,
               total=data["time_total"] * 1000, ttfb=data["time_starttransfer"] * 1000)
    if "dns" in times:
        row["dns"] = times["dns"] - times["start"]
    if "connected" in times:
        row["connect"] = times["connected"] - times["dns"]
        if data["time_appconnect"]:
            # CONNECT is acknowledged early. TLS setup overlaps DNS and TCP.
            row["tls"] = max(0, 1000 * (data["time_appconnect"] - data["time_connect"])
                             - row["dns"] - row["connect"])
    return row


async def navigate(browser, proxy, url):
    from playwright.async_api import Error

    context = await browser.new_context(proxy={"server": proxy} if proxy else None)
    try:
        page = await context.new_page()
        done, failed = [], []
        page.on("requestfinished", lambda r: done.append(r.resource_type))
        page.on("requestfailed", lambda r: failed.append(r.resource_type))
        start = time.monotonic()
        try:
            response = await page.goto(url, wait_until="load", timeout=15000)
            status = response.status if response else 0
            row = dict(status=status, ok=200 <= status < 400)
        except Error as exc:
            row = dict(ok=False, error=str(exc).splitlines()[0])
        row.update(total=(time.monotonic() - start) * 1000,
                   finished=len(done), failed=len(failed))
        if not proxy:
            row["start_ms"] = start * 1000
            if row["ok"]:
                # Paint can occur after load. Record load time before waiting.
                try:
                    await page.wait_for_function(
                        "() => performance.getEntriesByName('first-contentful-paint').length",
                        timeout=1500)
                    row["fcp"] = await page.evaluate(
                        "() => performance.getEntriesByName('first-contentful-paint')[0].startTime")
                except Error:
                    pass
        return row
    finally:
        await context.close()


async def sample(binary, preset, browser, url, dns=None, pac_driver=None):
    with tempfile.TemporaryFile(mode="w+") as log:
        proxy = await asyncio.create_subprocess_exec(
            binary, "--benchmark-pac" if pac_driver else "--benchmark",
            str(preset), *([dns] if dns else []),
            stdout=asyncio.subprocess.PIPE, stderr=log)
        try:
            line = await asyncio.wait_for(proxy.stdout.readline(), 5)
            if not line.strip().isdigit():
                raise RuntimeError("Proxy failed to start. Check preset and UDP resolver.")
            port = int(line)
            server = f"http://127.0.0.1:{port}"
            if pac_driver:
                instance = await pac_driver.launch(
                    chromium_sandbox=True,
                    args=["--disable-quic", "--proxy-pac-url=" + server + "/proxy.pac"])
                try:
                    row = await navigate(instance, None, url)
                finally:
                    await instance.close()
            elif browser:
                row = await navigate(browser, server, url)
            else:
                row = await request(server, log, url)
        finally:
            if proxy.returncode is None:
                proxy.terminate()
            await proxy.wait()
        if proxy.returncode:
            raise RuntimeError(f"Proxy exited with status {proxy.returncode}")
        log.seek(0)
        trace = log.read()
        row["wakes"] = int(re.search(r"^wakes (\d+)$", trace, re.M)[1])
        if pac_driver:
            from urllib.parse import urlsplit
            host = re.escape(urlsplit(url).hostname)
            first = re.search(rf"^target {host} (\d+)$", trace, re.M)
            start = row.pop("start_ms")
            if first:
                row["to_proxy"] = max(0, int(first[1]) - start)
            else:
                row.update(ok=False, error="No tunnel to requested host")
        return row


async def check_pac(binary, driver):
    """Execute the generated script in a blank sandboxed page without network DNS."""
    import urllib.request

    proc = await asyncio.create_subprocess_exec(
        binary, "--benchmark-pac", "2", stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.DEVNULL)
    try:
        port = int(await asyncio.wait_for(proc.stdout.readline(), 5))
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        with opener.open(f"http://127.0.0.1:{port}/proxy.pac?v=2", timeout=5) as res:
            script = res.read().decode()
    finally:
        if proc.returncode is None:
            proc.terminate()
        await proc.wait()

    local = ["localhost", "printer", "router.local", "127.0.0.1",
             "10.0.0.0", "10.255.255.255", "192.168.1.1"]
    remote = ["10.example.org", "192.168.a.b", "10.1.2.256", "10.1.2.3.example",
              "192.169.0.1", "110.0.0.1", "public.example"]
    # No DNS helpers are defined. Any attempted resolution must fail this check.
    browser = await driver.launch(chromium_sandbox=True)
    try:
        page = await browser.new_page()
        routes = await page.evaluate("""hosts => {
            const isPlainHostName = h => !h.includes(".");
            const shExpMatch = (h, p) => p === "127.*" ? h.startsWith("127.") :
                p === "*.local" ? h.endsWith(".local") : h === p;
            """ + script + """
            return hosts.map(h => FindProxyForURL("https://" + h + "/", h));
        }""", local + remote)
        for host, route in zip(local + remote, routes):
            if host in local and route != "DIRECT":
                raise ValueError(f"Expected DIRECT for {host}, got {route}")
            if host in remote and not re.fullmatch(r"PROXY 127\.0\.0\.1:\d+; DIRECT", route):
                raise ValueError(f"Expected proxy for {host}, got {route}")
    finally:
        await browser.close()


async def run(args, bins):
    from playwright.async_api import async_playwright

    sites = urls()
    gate = asyncio.Semaphore(args.jobs)
    rng = random.Random(42)
    async with async_playwright() as pw:
        browser = None
        if args.pac or args.check_pac:
            await check_pac(bins["current"], pw.chromium)
            if args.check_pac:
                return
        if not args.pac:
            browser = await pw.chromium.launch(chromium_sandbox=True, args=["--disable-quic"])

        async def pair(i, p, site, mode):
            async with gate:
                order = list(bins)
                if (i + p + site) % 2:
                    order.reverse()
                for label in order:
                    dns = args.dns if label == "current" else None
                    row = await sample(bins[label], p, browser if mode == "page" else None,
                                       sites[site], dns, pw.chromium if args.pac else None)
                    print(json.dumps(dict(row, arm=label, preset=PRESETS[p], site=site,
                                          resolver=dns or "system", url=sites[site],
                                          mode=mode, repeat=i)), flush=True)

        for i in range(args.rounds):
            tasks = [pair(i, p, site, mode) for p in args.presets for site in range(12)
                     for mode in (("pac",) if args.pac else ("request", "page"))]
            rng.shuffle(tasks)
            await asyncio.gather(*tasks)
        if browser:
            await browser.close()


def summary(rows):
    for mode, preset, arm in sorted({(r["mode"], r["preset"], r["arm"]) for r in rows}):
        group = [r for r in rows if (r["mode"], r["preset"], r["arm"]) == (mode, preset, arm)]
        good = [r for r in group if r["ok"]]
        print(mode, preset, arm, f"{len(good)}/{len(group)}", end=" ")
        for key in ("dns", "connect", "tls", "ttfb", "to_proxy", "fcp", "total", "wakes"):
            vals = sorted(r[key] for r in good if key in r)
            if vals:
                print(f"{key}={statistics.median(vals):.1f}/{vals[math.ceil(.9*len(vals))-1]:.1f}",
                      end=" ")
        print()
    for preset in PRESETS:
        for mode in ("request", "page", "pac"):
            arms = {arm: {(r["site"], r["repeat"]): r for r in rows
                          if r["mode"] == mode and r["preset"] == preset and r["arm"] == arm}
                    for arm in ("base", "current")}
            a, b = arms["base"], arms["current"]
            pairs = a.keys() & b.keys()
            if pairs:
                changes = [b[k]["total"] - a[k]["total"] for k in pairs
                           if a[k]["ok"] and b[k]["ok"]]
                delta = f"{statistics.median(changes):+.1f} ms" if changes else "n/a"
                print(mode, preset, "paired median change", delta,
                      "both passed", len(changes), "of", len(pairs),
                      "lost", sum(a[k]["ok"] and not b[k]["ok"] for k in pairs),
                      "gained", sum(b[k]["ok"] and not a[k]["ok"] for k in pairs))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, help="root of a second checkout")
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--presets", nargs="+", type=int, choices=range(5), default=range(5))
    parser.add_argument("--check-pac", action="store_true", help="only test PAC routes offline")
    parser.add_argument("--pac", action="store_true", help="measure browser navigation via real PAC")
    parser.add_argument("--dns", help="custom UDP resolver for current arm only")
    parser.add_argument("--summary", type=Path)
    args = parser.parse_args()
    if args.summary:
        summary([json.loads(line) for line in args.summary.read_text().splitlines()])
    else:
        if min(args.jobs, args.rounds) < 1:
            parser.error("jobs and rounds must be positive")
        with tempfile.TemporaryDirectory() as tmp:
            bins = {"current": Path(tmp) / "current"}
            build(Path("."), bins["current"])
            if args.baseline:
                bins["base"] = Path(tmp) / "base"
                build(args.baseline, bins["base"])
            asyncio.run(run(args, bins))
