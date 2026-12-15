#!/usr/bin/env python3
"""Static validation for the iOS app, XcodeGen spec, CI workflow and Swift/C bridge.

This does NOT compile Swift (there is no Xcode on Windows). It checks the
things that can be checked deterministically: YAML/plist/JSON syntax, path
resolution, the absence of entitlements/NetworkExtension from the active
target, workflow contents, LF-only text files, and that every C symbol named
in Swift is declared in the locked contract headers.

Run from anywhere:  python3 tools/validate-ios.py
"""

from __future__ import annotations

import json
import plistlib
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Any

import yaml

ROOT = Path(__file__).resolve().parents[1]
IOS = ROOT / "ios"
WORKFLOW = ROOT / ".github" / "workflows" / "ios-build.yml"
CORE_INCLUDE = ROOT / "core" / "include"

errors: list[str] = []
checks = 0


def ok(message: str) -> None:
    global checks
    checks += 1
    print(f"  PASS  {message}")


def fail(message: str) -> None:
    errors.append(message)
    print(f"  FAIL  {message}")


def require(condition: bool, message: str) -> None:
    if condition:
        ok(message)
    else:
        fail(message)


def load_yaml(path: Path) -> Any:
    with path.open("r", encoding="utf-8") as handle:
        return yaml.safe_load(handle)


def resolve_ios(path_text: str) -> Path:
    return (IOS / path_text).resolve()


def flatten_run_steps(job: dict[str, Any]) -> list[str]:
    runs: list[str] = []
    for step in job.get("steps", []) or []:
        run = step.get("run")
        if isinstance(run, str):
            runs.append(run)
    return runs


# ---------------------------------------------------------------------------
# 1. project.yml
# ---------------------------------------------------------------------------
print("\n[1] ios/project.yml")

project_path = IOS / "project.yml"
if not project_path.exists():
    fail("ios/project.yml is missing")
    project = {}
else:
    try:
        project = load_yaml(project_path)
        ok("project.yml parses as YAML")
    except Exception as exc:  # noqa: BLE001
        fail(f"project.yml does not parse: {exc}")
        project = {}

require(project.get("name") == "iosdpi", "project name is iosdpi")

options = project.get("options", {}) or {}
deployment = (options.get("deploymentTarget", {}) or {}).get("iOS")
require(str(deployment) == "16.0", "deployment target is iOS 16.0")

targets = project.get("targets", {}) or {}
require("iosdpi" in targets, "app target iosdpi exists")
require(len(targets) == 1, "only the app target is active (optional tunnel stays commented out)")

target = targets.get("iosdpi", {}) or {}
require(target.get("type") == "application", "app target type is application")
require(target.get("platform") == "iOS", "app target platform is iOS")
require("info" not in target, "target uses the standalone Info.plist (no info.properties block)")

schemes = project.get("schemes", {}) or {}
require("iosdpi" in schemes, "scheme iosdpi exists")
require(len(schemes) == 1, "only the default scheme is active")

# Sources paths resolve relative to ios/.
sources = target.get("sources", []) or []
source_paths: list[str] = []
for entry in sources:
    if isinstance(entry, str):
        source_paths.append(entry)
    elif isinstance(entry, dict) and "path" in entry:
        source_paths.append(str(entry["path"]))
    else:
        fail(f"unrecognised source entry: {entry!r}")

require(len(source_paths) >= 2, "app target lists core sources and App sources")
for source in source_paths:
    resolved = resolve_ios(source)
    require(resolved.exists(), f"source path exists: {source}")

base = ((target.get("settings", {}) or {}).get("base", {}) or {})

bridging = base.get("SWIFT_OBJC_BRIDGING_HEADER")
if isinstance(bridging, str):
    require(resolve_ios(bridging).is_file(), f"bridging header exists: {bridging}")
else:
    fail("SWIFT_OBJC_BRIDGING_HEADER is not set")

plist_setting = base.get("INFOPLIST_FILE")
if isinstance(plist_setting, str):
    require(resolve_ios(plist_setting).is_file(), f"INFOPLIST_FILE exists: {plist_setting}")
else:
    fail("INFOPLIST_FILE is not set")

require(base.get("GENERATE_INFOPLIST_FILE") is False, "GENERATE_INFOPLIST_FILE is NO")
require(base.get("PRODUCT_BUNDLE_IDENTIFIER") == "com.iosdpi.app", "bundle id is com.iosdpi.app")
require(str(base.get("IPHONEOS_DEPLOYMENT_TARGET")) == "16.0", "target deployment target is 16.0")
require(base.get("CODE_SIGNING_ALLOWED") is False, "target is configured for unsigned builds")
require(base.get("SUPPORTS_MACCATALYST") is False, "Mac Catalyst is disabled")

search_paths = base.get("HEADER_SEARCH_PATHS", []) or []
joined_paths = " ".join(str(item) for item in search_paths)
require("core/include" in joined_paths, "header search path includes core/include")
require("core/src" in joined_paths, "header search path includes core/src")

# No entitlements / NetworkExtension in the ACTIVE target.
target_text = yaml.safe_dump(target).lower()
for forbidden in ("networkextension", "nepackettunnel", "code_sign_entitlements", ".entitlements", "app-groups"):
    require(forbidden not in target_text, f"active target does not reference {forbidden}")
require("dependencies" not in target, "active target has no extension dependencies")
require("entitlements" not in base, "active target has no entitlements setting")

entitlement_files = list(IOS.rglob("*.entitlements"))
require(not entitlement_files, "no .entitlements files exist under ios/")

# ---------------------------------------------------------------------------
# 2. Info.plist
# ---------------------------------------------------------------------------
print("\n[2] ios/Info.plist")

info_path = IOS / "Info.plist"
info: dict[str, Any] = {}
if not info_path.exists():
    fail("ios/Info.plist is missing")
else:
    try:
        with info_path.open("rb") as handle:
            info = plistlib.load(handle)
        ok("Info.plist parses as a plist")
    except Exception as exc:  # noqa: BLE001
        fail(f"Info.plist does not parse: {exc}")

expected_strings = {
    "CFBundleDisplayName": "iosdpi",
    "CFBundleIdentifier": "$(PRODUCT_BUNDLE_IDENTIFIER)",
    "CFBundleExecutable": "$(EXECUTABLE_NAME)",
    "CFBundlePackageType": "APPL",
    "CFBundleShortVersionString": "$(MARKETING_VERSION)",
    "CFBundleVersion": "$(CURRENT_PROJECT_VERSION)",
    "CFBundleInfoDictionaryVersion": "6.0",
    "MinimumOSVersion": "16.0",
}
for key, expected in expected_strings.items():
    require(info.get(key) == expected, f"Info.plist {key} == {expected!r}")

require(info.get("LSRequiresIPhoneOS") is True, "LSRequiresIPhoneOS is true")
require(info.get("UILaunchScreen") == {}, "UILaunchScreen is an empty dict")
require(
    info.get("UISupportedInterfaceOrientations")
    == ["UIInterfaceOrientationPortrait", "UIInterfaceOrientationLandscapeLeft", "UIInterfaceOrientationLandscapeRight"],
    "supported orientations are portrait + both landscapes",
)
require(info.get("UIBackgroundModes") == ["audio"], "UIBackgroundModes is [audio]")
require(
    info.get("UIApplicationSceneManifest") == {"UIApplicationSupportsMultipleScenes": False},
    "scene manifest disables multiple scenes",
)
require(info.get("ITSAppUsesNonExemptEncryption") is False, "ITSAppUsesNonExemptEncryption is false")

ats = info.get("NSAppTransportSecurity") or {}
require(ats.get("NSAllowsLocalNetworking") is True, "ATS allows local networking")
require("NSAllowsArbitraryLoads" not in ats, "ATS does not allow arbitrary loads")

# ---------------------------------------------------------------------------
# 3. Asset catalogs
# ---------------------------------------------------------------------------
print("\n[3] Asset catalogs")

for relative in (
    "App/Assets.xcassets/Contents.json",
    "App/Assets.xcassets/AccentColor.colorset/Contents.json",
):
    path = IOS / relative
    if not path.is_file():
        fail(f"asset catalog file missing: {relative}")
        continue
    try:
        json.loads(path.read_text(encoding="utf-8"))
        ok(f"valid JSON: {relative}")
    except Exception as exc:  # noqa: BLE001
        fail(f"invalid JSON in {relative}: {exc}")

icon = IOS / "App/AppIcon.icon"
require(base.get("ASSETCATALOG_COMPILER_APPICON_NAME") == icon.stem,
        "app icon setting matches the Icon Composer package")
require(not (IOS / "App/Assets.xcassets/AppIcon.appiconset").is_dir(),
        "no duplicate AppIcon in the asset catalog")
try:
    document = json.loads((icon / "icon.json").read_text(encoding="utf-8"))
    layers = [layer for group in document["groups"] for layer in group["layers"]]
    require(len(layers) >= 2, "icon has separate orbit and streak layers")
    for layer in layers:
        asset = icon / "Assets" / layer["image-name"]
        svg = ET.parse(asset).getroot()
        require(svg.tag == "{http://www.w3.org/2000/svg}svg"
                and svg.get("viewBox") == "0 0 1024 1024",
                f"1024-square SVG layer: {asset.name}")
except (OSError, ValueError, KeyError, TypeError, ET.ParseError) as exc:
    fail(f"invalid Icon Composer package: {exc}")

# ---------------------------------------------------------------------------
# 4. Workflow
# ---------------------------------------------------------------------------
print("\n[4] .github/workflows/ios-build.yml")

workflow: dict[str, Any] = {}
if not WORKFLOW.exists():
    fail("ios-build.yml is missing")
else:
    raw_workflow = WORKFLOW.read_text(encoding="utf-8")
    try:
        workflow = load_yaml(WORKFLOW)
        ok("workflow parses as YAML")
    except Exception as exc:  # noqa: BLE001
        fail(f"workflow does not parse: {exc}")

require(workflow.get("name") == "ios-build", "workflow name is ios-build")
require("concurrency" in workflow, "workflow has a concurrency group")

jobs = workflow.get("jobs", {}) or {}
require("test-darwin-core" in jobs, "test-darwin-core job exists")
require("build-ios-ipa" in jobs, "build-ios-ipa job exists")

test_job = jobs.get("test-darwin-core", {}) or {}
build_job = jobs.get("build-ios-ipa", {}) or {}
require(test_job.get("runs-on") == "macos-15", "core tests run on macos-15")
require(build_job.get("runs-on") == "xcode-27", "IPA build runs on xcode-27")
require(build_job.get("needs") == "test-darwin-core", "IPA build needs the core tests")

test_runs = "\n".join(flatten_run_steps(test_job))
require("make asan" in test_runs, "core job runs make asan")
require("EXTRA_DEFS=-DDPI_FORCE_POLL" in test_runs, "core job runs the forced poll backend")
require("clang --version" in test_runs, "core job prints the toolchain")

build_runs = "\n".join(flatten_run_steps(build_job))
require("brew install xcodegen" in build_runs, "build job installs XcodeGen")
require("xcodegen generate" in build_runs, "build job generates the project")
require("xcodebuild" in build_runs and "-scheme iosdpi" in build_runs, "build job builds the iosdpi scheme")
require("CODE_SIGNING_ALLOWED=NO" in build_runs, "build job disables signing")
require("zip -qry" in build_runs, "build job zips a Payload directory")
require("shasum -a 256" in build_runs, "build job writes a SHA-256 checksum")
require("Payload" in build_runs, "build job creates Payload/")
require("-archive" not in build_runs and "exportArchive" not in raw_workflow, "build job does not use archive/exportArchive")

upload_steps = [
    step for step in (build_job.get("steps", []) or [])
    if str(step.get("uses", "")).startswith("actions/upload-artifact")
]
require(bool(upload_steps), "build job uploads an artifact")
if upload_steps:
    with_block = upload_steps[0].get("with", {}) or {}
    require(with_block.get("name") == "iosdpi-unsigned", "artifact name is iosdpi-unsigned")
    require(with_block.get("if-no-files-found") == "error", "artifact upload fails when empty")
    artifact_paths = str(with_block.get("path", ""))
    require("ios/iosdpi-unsigned.ipa" in artifact_paths, "artifact includes the IPA")
    require("ios/iosdpi-unsigned.ipa.sha256" in artifact_paths, "artifact includes the checksum")

# ---------------------------------------------------------------------------
# 5. Swift -> C symbol check
# ---------------------------------------------------------------------------
print("\n[5] Swift uses only symbols from the locked C headers")


def contract_text(path: Path, seen: set[Path] | None = None) -> str:
    """Read a header and recursively inline its local quoted includes."""
    if seen is None:
        seen = set()
    if path in seen:
        return ""
    seen.add(path)
    text = path.read_text(encoding="utf-8")
    for include in re.findall(r'#\s*include\s+"([^"]+)"', text):
        included = path.parent / include
        if included.exists():
            text += "\n" + contract_text(included, seen)
    return text


contract = contract_text(CORE_INCLUDE / "dpicore.h")
symbol_re = re.compile(r"\b(dpicore_[a-z0-9_]+|dpi_[a-z0-9_]+|DPI_[A-Z0-9_]+)\b")
swift_files = sorted(IOS.rglob("*.swift"))
require(bool(swift_files), "Swift sources exist")

used_symbols: dict[str, set[str]] = {}
for swift_file in swift_files:
    text = swift_file.read_text(encoding="utf-8")
    for symbol in symbol_re.findall(text):
        used_symbols.setdefault(symbol, set()).add(swift_file.name)

missing = sorted(symbol for symbol in used_symbols if not re.search(rf"\b{re.escape(symbol)}\b", contract))
if missing:
    for symbol in missing:
        fail(f"C symbol not found in dpicore.h contract: {symbol} (used by {', '.join(sorted(used_symbols[symbol]))})")
else:
    ok(f"all {len(used_symbols)} C symbols used by Swift are declared in dpicore.h (+ included headers)")

for required_symbol in (
    "dpicore_create",
    "dpicore_start",
    "dpicore_stop",
    "dpicore_destroy",
    "dpicore_update_config",
    "dpicore_get_stats",
    "dpicore_http_port",
    "dpicore_socks_port",
    "dpicore_pac_port",
    "dpi_config_default",
    "dpi_config_apply_preset",
    "dpi_config_set_bind_addr",
    "dpi_config_set_dns_server",
    "dpi_config_set_pac_bypass",
):
    require(required_symbol in used_symbols, f"Swift calls {required_symbol}")

# ---------------------------------------------------------------------------
# 6. LF-only
# ---------------------------------------------------------------------------
print("\n[6] LF-only line endings")

crlf_files: list[Path] = []
text_files = 0
BINARY_EXTS = {".png", ".jpg", ".jpeg", ".gif", ".ico", ".ipa", ".zip", ".dylib", ".so", ".a", ".o", ".pyc", ".bin"}
for base_dir in (IOS, ROOT / ".github"):
    for path in sorted(base_dir.rglob("*")):
        if not path.is_file():
            continue
        if path.suffix.lower() in BINARY_EXTS:
            continue
        text_files += 1
        data = path.read_bytes()
        if b"\r" in data:
            crlf_files.append(path)
        if data.startswith(b"\xef\xbb\xbf"):
            fail(f"UTF-8 BOM in {path.relative_to(ROOT)}")

if crlf_files:
    for path in crlf_files:
        fail(f"CR byte found (must be LF-only): {path.relative_to(ROOT)}")
else:
    ok(f"all {text_files} files under ios/ and .github/ are LF-only")

# ---------------------------------------------------------------------------
# 7. Load-bearing Swift invariants (static, no Xcode needed)
# ---------------------------------------------------------------------------
print("\n[7] Swift/C contract invariants")


def swift_text(name: str) -> str:
    path = IOS / "App" / name
    return path.read_text(encoding="utf-8") if path.exists() else ""


def segment_after(text: str, marker: str, span: int = 700) -> str:
    idx = text.find(marker)
    return text[idx:idx + span] if idx >= 0 else ""


dns_swift = swift_text("DNSSettings.swift")
require("connectionProxyDictionary = [:]" in dns_swift,
        "DoH anti-loop: URLSession must bypass the system proxy")

for swift_file in swift_files:
    require("import NetworkExtension" not in swift_file.read_text(encoding="utf-8"),
            f"no NetworkExtension import in {swift_file.name}")

appmodel = swift_text("AppModel.swift")
contentview = swift_text("ContentView.swift")
keepalive = swift_text("BackgroundKeepAlive.swift")
customtuning = swift_text("CustomTuningView.swift")

require("cancelTesterForStateChange()" in segment_after(appmodel, "func applyLiveDNSUpdate"),
        "DNS live update cancels an in-flight strategy tester run")
require("isActive = false" in segment_after(keepalive, "case .began:", 600),
        "keep-alive reports inactive when interrupted")
require("isActive = false" in segment_after(keepalive, "guard options.contains(.shouldResume)", 200),
        "keep-alive reports inactive when interruption has no shouldResume")
require("var hasStatusError" in appmodel and "model.hasStatusError" in contentview,
        "failure banner/dot driven by hasStatusError flag")
require('localizedCaseInsensitiveContains("failed")' not in contentview,
        "status UI must not match English substrings in localized text")
require(appmodel.count("pushConfigIfDiverged(from: config)") >= 2,
        "start and restart both push config edits made during the transition")
require("testerTaskActive = true" in appmodel
        and appmodel.count("testerTaskActive = false") >= 2
        and "testerTaskActive = false" not in segment_after(appmodel, "func cancelTesterForStateChange", 400),
        "cancelled tester task cannot be overlapped by a new run")
require("pacValidationError" in customtuning,
        "Custom tuning validates PAC bypass length/characters before Save")

# Locked raw-value parity: Swift Preset/StrategyFlag vs C enums.
types_header = (CORE_INCLUDE / "dpicore_types.h").read_text(encoding="utf-8")


def section_between(text: str, start_marker: str, end_marker: str) -> str:
    start = text.find(start_marker)
    end = text.find(end_marker, start + 1) if start >= 0 else -1
    if start < 0 or end < 0:
        fail(f"validator markers present ({start_marker!r} .. {end_marker!r})")
        return ""
    return text[start:end]


preset_section = section_between(types_header, "typedef enum dpi_preset", "} dpi_preset_t;")
c_preset_count = len(re.findall(r"DPI_PRESET_[A-Z_]+", preset_section)) - 1  # minus _COUNT
swift_preset_section = section_between(appmodel, "enum Preset", "var id")
swift_preset_vals = [int(v) for v in re.findall(r"case \w+ = (\d+)", swift_preset_section)]
require(swift_preset_vals == list(range(c_preset_count)),
        f"Swift Preset raw values mirror dpi_preset_t (0..{c_preset_count - 1})")

strat_section = section_between(types_header, "typedef enum dpi_strategy", "} dpi_strategy_t;")
c_strat_bits = [int(v) for v in re.findall(r"1u << (\d+)", strat_section)]
swift_strat_bits = [int(v) for v in re.findall(r"static let \w+: UInt32 = 1 << (\d+)", appmodel)]
require(swift_strat_bits == c_strat_bits,
        "Swift StrategyFlag bits mirror DPI_STRAT_* exactly")

# Preset display names: derive from dpi_preset_name() in engine.c, then
# require the Swift literals and the catalog (all locales) to match them.
engine_text = (ROOT / "core" / "src" / "engine.c").read_text(encoding="utf-8")
name_section = section_between(engine_text, "dpi_preset_name(dpi_preset_t", "dpi_version_string")
c_preset_names = re.findall(r'return "([^"]+)";', name_section)
swift_name_section = section_between(appmodel, "var displayName", "/// Isolated log store")
swift_preset_names = re.findall(r'String\(localized: "([^"]+)"\)', swift_name_section)
require(bool(c_preset_names) and swift_preset_names == c_preset_names,
        "Swift preset name literals match dpi_preset_name() in engine.c")

catalog_path = IOS / "App" / "Localizable.xcstrings"
try:
    catalog = json.loads(catalog_path.read_text(encoding="utf-8"))
    strings = catalog.get("strings", {})
except Exception as exc:  # noqa: BLE001 - validator should report, not crash
    strings = {}
    fail(f"Localizable.xcstrings is valid JSON ({exc})")

release = project.get("settings", {}).get("base", {})
version = release.get("MARKETING_VERSION")
build = release.get("CURRENT_PROJECT_VERSION")
require({"../LICENSE", "../NOTICE"}.issubset(
    entry.get("path") for entry in sources
    if isinstance(entry, dict) and entry.get("buildPhase") == "resources"
), "App includes license and attribution resources")
require(f'return "{version}";' in engine_text and f'?? "{version}"' in appmodel
        and f'?? "{build}"' in appmodel, "Core version and Swift fallbacks match XcodeGen")
help_keys = ["Help and links", "Releases", "Report an issue", "Developer on GitHub"]
require(all(f'"{key}"' in contentview for key in help_keys)
        and "questionmark.circle" in contentview and "diagnosticsText" not in contentview,
        "Toolbar provides help without sharing recent logs")
for path in ("", "/iosdpi/releases", "/iosdpi/issues"):
    require(f'"https://github.com/il1rian{path}"' in contentview, f"GitHub destination {path or 'profile'}")

for catalog_key in [*help_keys, *c_preset_names, "TLS record split", "TCP split",
                    "TTL disorder", "On", "Off", "Custom (invalid)"]:
    entry = strings.get(catalog_key, {})
    locs = entry.get("localizations", {})
    ok_preset = all(
        locs.get(locale, {}).get("stringUnit", {}).get("value")
        for locale in ("en", "ru", "zh-Hans", "tr")
    )
    require(bool(ok_preset), f"catalog has '{catalog_key}' in en/ru/zh-Hans/tr")

guide = (IOS / "App" / "SetupGuideView.swift").read_text(encoding="utf-8")
manual = guide.partition('Section("Manual proxy")')[2].partition("Section {")[0]
require('value: "127.0.0.1"' in manual and r'value: "\(model.httpPort)"' in manual
        and "model.pacURL" not in manual and "model.socksPort" not in manual,
        "Manual Wi-Fi setup uses loopback and the live HTTP port only")
require("Configure Proxy → Manual" in guide and "Authentication off" in guide
        and "model.pacURL" in guide and guide.index("Configure Proxy → Manual") < guide.index("model.pacURL"),
        "Guide presents Manual before optional PAC setup")
guide_keys = re.findall(r'(?:String\(localized: |Text\(|Section\(|DisclosureGroup\(|Label\()"([^"]+)"', guide)
missing = [(key, language) for key in guide_keys if key != r"\(number)" for language in ("en", "ru", "zh-Hans", "tr")
           if not strings.get(key, {}).get("localizations", {}).get(language, {}).get("stringUnit", {}).get("value")]
require(bool(guide_keys) and not missing, f"Guide translations are complete (missing {missing})")

# Workflow guards: PR trigger present, swiftc config tests run, no soft-fail.
workflow_text = (ROOT / ".github" / "workflows" / "ios-build.yml").read_text(encoding="utf-8")
require("pull_request" in workflow_text, "workflow runs on pull_request")
require("swiftc" in workflow_text and "ConfigExport" in workflow_text,
        "workflow runs the swiftc ConfigExport tests")
require("continue-on-error" not in workflow_text,
        "workflow steps must not soft-fail")

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
print("\n" + "=" * 68)
if errors:
    print(f"FAILED: {len(errors)} error(s), {checks} checks run")
    for message in errors:
        print(f"  - {message}")
    sys.exit(1)

print(f"OK: {checks} checks passed")
print("Note: Swift was NOT compiled; this is static validation only.")
