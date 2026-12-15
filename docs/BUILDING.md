# Build and test

[Home](../README.md) · [Architecture](ARCHITECTURE.md) · [Benchmarks](BENCHMARKS.md)

Run commands from the repository root. Keep text files LF-only.

## iPhone and iPad

Use macOS with Xcode 26 or later and XcodeGen 2.45.1 or later for the layered app icon. The project targets iOS 16, Swift 5.9 language mode and C11. CI uses the Xcode 27 runner.

```sh
brew install xcodegen
(cd ios && xcodegen generate)
xcodebuild -project ios/iosdpi.xcodeproj -scheme iosdpi -sdk iphoneos \
  -configuration Release -derivedDataPath ios/build \
  CODE_SIGNING_ALLOWED=NO CODE_SIGN_IDENTITY="" CODE_SIGNING_REQUIRED=NO build
```

The unsigned app is at `ios/build/Build/Products/Release-iphoneos/iosdpi.app`. For device signing, open the generated project and use your own signing identity. Make permanent changes in [project.yml](../ios/project.yml). The generated Xcode project is ignored by Git.

The app target includes the C sources directly. Its bridging header imports `dpicore.h`. There is no VPN extension or App Group. The optional background audio mode is declared in Info.plist. Keep the icon name unique. The Split Orbit SVG layers and appearance settings live in [AppIcon.icon](../ios/App/AppIcon.icon).

## Portable tests

Linux or macOS needs a C compiler, Make, Python 3 and OpenSSL. For complete QA add Bash, Clang and PyYAML. On WSL, use the Linux filesystem.

```sh
make -C core test
make -C core asan
python3 tools/validate-ios.py
bash tools/qa-all.sh
```

The full gate checks header contracts, line endings, mock server syntax, sanitizer and release suites, and the iOS project. The static checker cannot compile Swift. After a release test build, list or run individual suites with `./core/build/dpicore_tests --list` or `./core/build/dpicore_tests pac`.

## CI and packaging

[The workflow](../.github/workflows/ios-build.yml) runs on pull requests, pushes to main and manual dispatch. macOS tests exercise kqueue and forced poll and compile the Swift configuration tests. A separate job builds the app, packages it under `Payload/`, and uploads an unsigned IPA with a SHA-256 checksum for 30 days. A successful build does not publish a release.

Before distribution, verify the app version, build number, icon, license and attribution files in the IPA. Provide corresponding source and build instructions for the exact binary. Check Manual and Automatic separately on a device, including a restart with the Wi-Fi setting still enabled.
