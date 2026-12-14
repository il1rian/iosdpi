<div align="center">

![iosdpi](iosdpi_banner.svg)

**iOS DPI 规避代理**

<p align="center">
  <a href="https://developer.apple.com/ios/"><img src="https://img.shields.io/badge/iOS-16%2B-0080FF?style=for-the-badge&logo=apple&logoColor=white" alt="iOS 16+"></a>
  <a href="https://www.swift.org/"><img src="https://img.shields.io/badge/Swift-5.9-F05138?style=for-the-badge&logo=swift&logoColor=white" alt="Swift 5.9"></a>
  <a href="https://en.wikipedia.org/wiki/C11_(C_standard_revision)"><img src="https://img.shields.io/badge/C11-555555?style=for-the-badge&logo=c&logoColor=white" alt="C11"></a>
  <a href="../LICENSE"><img src="https://img.shields.io/badge/License-Apache%202.0-0047B3?style=for-the-badge&logo=apache&logoColor=white" alt="License: Apache 2.0"></a>
</p>

**其他语言版本：** [English](README.en.md) · [Русский](README.ru.md) · **简体中文** · [Türkçe](README.tr.md)

</div>

一款适用于 iPhone/iPad 的环回（loopback）DPI 规避代理。应用在设备上运行一个小型
本地代理引擎，将每条连接的最初几个字节打乱同步（TLS ClientHello 记录拆分、TCP
分段、低 TTL 诱饵、HTTP `Host:` 混淆），使那些以初始数据包/ClientHello 为依据的
深度包检测中间设备无法识别该流量——因此也不会拦截或重置它。普通应用仍使用其
正常的 TLS；不解密任何内容，也不安装任何证书。

深入内部细节见 [`ARCHITECTURE.md`](ARCHITECTURE.md)；贡献者/代理不变量见
[`AGENTS.md`](../AGENTS.md)。

## 工作原理（概述）

1. 您在应用中点击**启动**。内置的 C 引擎在 `127.0.0.1` 上绑定三个监听套接字：
   HTTP 代理（默认 `8080`）、SOCKS5（默认 `10808`）和 PAC 服务器（默认 `8081`）。
2. 您将 Wi-Fi 指向 PAC URL（见下文）。遵守 iOS 系统代理的应用现在将其连接发送到
   `127.0.0.1:<HTTP 端口>`。
3. 对于每条连接，引擎解析主机名（系统 DNS、自定义 UDP DNS 服务器或 DNS-over-HTTPS），
   打开到目标的自身 TCP 连接，短暂等待客户端的第一个数据块，仅对该第一个数据块
   应用活动策略，然后原样双向转发其余数据流。

由于它依赖 iOS 按网络划分的代理设置，它只影响您配置的 Wi-Fi网络，也只影响遵守
系统代理的应用。蜂窝流量不经过代理。

## 要求与构建

已根据项目配置核实（`ios/project.yml`、CI 工作流程）：

- **iOS 16.0+** 部署目标；支持 iPhone 和 iPad；Swift 5.9 语言模式；直接编译进
  应用目标的 C11 引擎。
- **在 macOS 上使用 Xcode + XcodeGen** 本地构建（`.xcodeproj` 是生成出来的，
  不纳入仓库）。CI 使用 Xcode 27 构建；仓库未固定确切的本地 Xcode 版本。
- **无需付费开发者账号或专用权限（entitlements）。** 应用目标特意配置为未签名
  （`CODE_SIGNING_ALLOWED=NO`），以便使用免费 Apple ID 通过侧载工具（如
  Sideloadly / AltStore / SideStore）安装；这些工具会在您的机器上重新签名 IPA。
  没有 VPN/Network Extension，没有 App Group，后台模式仅有 `audio`（仅供可选的
  保活功能使用）。

构建应用：

```sh
cd ios
brew install xcodegen
xcodegen generate        # creates ios/iosdpi.xcodeproj (gitignored)
# Open iosdpi.xcodeproj in Xcode, select scheme "iosdpi", and run to your device.
```

未签名发布构建（CI 使用的方式）：

```sh
xcodebuild -project iosdpi.xcodeproj -scheme iosdpi -sdk iphoneos \
  -configuration Release -derivedDataPath build \
  CODE_SIGNING_ALLOWED=NO CODE_SIGN_IDENTITY="" CODE_SIGNING_REQUIRED=NO build
```

Bundle ID 为 `com.iosdpi.app`（`PRODUCT_BUNDLE_IDENTIFIER`）；如需自定义用于侧载，
请在生成前在 `ios/project.yml` 中修改。

在没有 Xcode 的情况下构建/测试 C 核心（Linux 或 macOS，需 `clang`、`make` 和
`python3`）：

```sh
make -C core test     # full C test suite (release, -Werror)
make -C core asan     # same suite under ASan+UBSan
```

可选的 [Linux 页面加载测试](ARCHITECTURE.md#linux-page-benchmark) 使用 curl 和 Playwright Chromium
访问土耳其列表中的全部 12 个网址，其中包含成人网站。

iOS 应用本身需要 macOS 与 Xcode/XcodeGen，或使用 GitHub Actions。

## 在 iOS 上使用

1. **在应用中启动引擎。** 打开 iosdpi，点击底部浮动栏中的**启动**。等待状态显示
   **运行中**。（主界面显示的端口和 PAC URL——默认 HTTP `8080`、SOCKS5 `10808`、
   PAC `8081`——即为下文要使用的值；请从应用中复制 PAC URL。）
2. **配置 Wi-Fi 代理。** 打开**设置 → Wi-Fi**，点击网络旁蓝色的 **(i)**，然后选择
   **配置代理 → 自动**，粘贴第 1 步的 PAC URL（默认：
   `http://127.0.0.1:8081/proxy.pac`）。打开代理设置（在显示该选项的 iOS 版本上
   点击**完成/保存**）。
   - 启用代理浏览时引擎必须运行；若引擎停止，遵守代理的应用将无法连接（PAC
     脚本会回退到 `DIRECT`，但直连正是 DPI 可能拦截的）。请先启动引擎，再启用代理。
   - 您使用的每个 Wi-Fi 网络都必须重新输入相同的 PAC URL。
3. **验证。** 在 Safari 中打开 `https://example.com`。若能加载，说明流量正在通过。
   然后使用应用内**策略测试器**（底部栏**测试**）对比各预设在您的 URL 上的表现——它可以加载预设的土耳其/俄罗斯/中国 URL 列表（各含 2 个对照站点 + 10 个广为人知的被封站点）。
4. **停止/撤销。** 点击应用中的**停止**，和/或在设置中将“配置代理”改回**关**。
   对每个网络重复第 2 步。

PAC 脚本不查询 DNS。直接输入 10.x.x.x 或 192.168.x.x 的 IP 地址时会直连。
使用 `printer.office.example` 等内网域名前，请先将后缀加入 PAC 绕过列表，
避免将查询发给外部 DNS。无点主机名和 `*.local` 已默认直连。
更新后如需刷新旧版 PAC，请在 URL 末尾加上 `?v=2` 并保存。

可选应用功能（按主界面出现顺序）：

- **策略**：五个预设（`None`、`TLS Record Split`、`TLS + TCP Split`、
  `TTL Disorder + Fast Retransmit`、`Aggressive`）。应用启动时默认使用
  `TLS + TCP Split`。切换预设会立即应用于新连接。（预设名称始终以英文显示——它们
  来自 C 核心。）
- **自定义调优**：精细旋钮（TTL 值/延迟、分块延迟、TCP 拆分计数、TLS 记录数、
  拆分偏移——`0` 表示自动/SNI 中点、初始等待、填充目标长度、Host 混淆开关、
  MSG_OOB、详细日志、监听端口、PAC 绕过后缀列表）。保存会将预设标记为自定义，
  并重启引擎使端口变更生效。自定义调优可分享：在“分享配置”下使用**复制分享
  链接 / 复制 JSON**，在另一台设备上用**导入配置…**（粘贴 → 验证 → 应用）。
- **DNS**：系统默认，或 Cloudflare（`https://1.1.1.1/dns-query`）、Google
  （`https://8.8.8.8/dns-query`）、Quad9（`https://9.9.9.9/dns-query`）、AdGuard
  （`https://94.140.14.14/dns-query`）的 DoH 预设，或自定义端点（DoH `https://…`
  URL 或 UDP `IP[:port]` / `[IPv6][:port]`）。切换会立即刷新 DNS 缓存。端口必须
  为 1024–65535 且互不相同。
- **后台保活**（默认关闭）：播放静默音频循环，使 iOS 在您使用其他应用时更不
  可能挂起代理。它与您的音乐混合播放（不会降低音量），可随时关闭。没有它时，
  iOS 可能在后台挂起应用，代理连接会停滞，直到您返回应用。
- **实时统计 / 实时日志**：连接/字节/去同步计数器与引擎日志（详细模式会增加
  TRACE/DEBUG，包括收到服务器首批字节所需的时间）。工具栏的分享按钮会复制诊断包（状态、统计、最近 50 行日志）。

## 架构摘要

- `core/` —— 可移植的 C11 引擎：一个事件循环线程（Apple 平台上用 kqueue，其他
  平台用 `poll`），同时服务 HTTP 代理、SOCKS5 和 PAC 监听器；工作线程上的异步
  DNS（系统/UDP/DoH）；逐连接隧道，它会缓冲第一个数据块，应用阶段 A 改写（TLS
  记录拆分、RFC 7685 填充、HTTP Host 混淆）和阶段 B 分段（TCP 拆分、低 TTL
  诱饵 + 快速重传尾巴、可选 `MSG_OOB`），然后转发。
- `ios/` —— SwiftUI 应用（单一目标/方案 `iosdpi`）：`AppModel` 状态、`CoreBridge`
  作为唯一的 Swift→C 门面（生命周期、日志环、通过 `URLSession` 的 DoH）、预设/
  自定义界面、策略测试器、配置分享、静默音频保活。通过 `Localizable.xcstrings`
  本地化（英文为源语言；另有俄语、简体中文和土耳其语翻译）。不存在
  NetworkExtension/VPN 代码。
- 测试：通过 `make -C core test|asan` 运行 8 个 C 测试套件，另有独立的 Swift
  配置测试以及 CI/QA 脚本中的静态 iOS 验证。

完整的生命周期、数据包层面的细节和已观察到的限制见
[`ARCHITECTURE.md`](ARCHITECTURE.md)；贡献者契约见 [`AGENTS.md`](../AGENTS.md)。

## 已知限制 / 说明

当前实现的实际范围：

- **仅 Wi-Fi 与遵守代理的应用。** 蜂窝流量从不使用 PAC。拥有自有网络栈、证书
  固定（certificate pinning）或忽略系统代理的应用会完全绕过 iosdpi（这是预期
  行为；Safari 和普通应用是代表性测试情形）。
- **不解密/不做 MITM。** 引擎只是转发 TCP 字节流，从不终止 TLS。策略只作用于
  TCP 连接开头的字节（ClientHello / 第一个 HTTP 请求），因此只对以这些初始字节
  为依据的 DPI 有效。
- **仅 TCP。** HTTP 代理（CONNECT 与 `http://` 绝对 URI；发送到 HTTP 监听器的
  origin-form 请求会被拒绝）、SOCKS5 CONNECT（无认证；无 UDP/BIND）以及通过
  环回 HTTP 的 PAC。不转发 QUIC/UDP。
- **iOS 后台限制。** 没有音频保活时，iOS 会在后台挂起应用，代理连接会停滞。
  保活是面向侧载的变通办法，不是 App Store 机制。
- **ClientHello 重组限制。** 如果第一条 TLS 记录包含完整的握手消息头，代理可以合并多条记录。
  对于过大或不完整的消息，代理可能直接转发，不按 SNI 拆分。
- **端口/环回约束。** 应用中监听器绑定 `127.0.0.1`（端口 1024–65535，互不相同）；
  PAC 文件始终返回 `PROXY 127.0.0.1:<HTTP 端口>; DIRECT`。在自定义调优中设置的值
  （调优参数、PAC 绕过、保活）不会跨应用启动保留——仅端口、DNS 选择和测试器
  URL 会保留。
- **未签名/侧载构建。** CI 生成供侧载工具重新签名的未签名 IPA；本仓库没有
  App Store 构建。

## 许可证

Apache License 2.0 版本授权——见 [`LICENSE`](../LICENSE)。
