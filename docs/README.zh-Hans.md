<div align="center">

![iosdpi](iosdpi_banner.svg)

**在 iPhone 和 iPad 上运行的本地 Wi-Fi 代理**

[English](../README.md) · [Русский](README.ru.md) · [Türkçe](README.tr.md) · **简体中文**

[**↓ 下载 iosdpi**](https://github.com/il1rian/iosdpi/releases) &nbsp; · &nbsp; [安装指南](INSTALL.md) &nbsp; · &nbsp; [故障排查](TROUBLESHOOTING.md)

</div>

如果某个网站在 Wi-Fi 下无法打开，iosdpi 会调整建立连接的方式。代理直接在设备上运行，无需租用服务器或安装证书。

## 安装前须知

需要 iOS 或 iPadOS 16 及以上版本，以及可为 IPA 签名的工具。iosdpi 适用于 Safari 和遵循 Wi-Fi 代理设置的应用，不代理蜂窝数据，也不会隐藏你的 IP 地址。

## 三步开始使用

1. 打开 iosdpi，点击**启动**，等待状态变为**运行中**。切换到 Safari 前请开启**后台保活**。每次重新启动应用时，该选项都会重置。
2. 前往**设置 → Wi-Fi → ⓘ → 配置代理 → 手动**。填入下表中的信息并存储。

   | 服务器 | HTTP 端口 | 鉴定 |
   | :--- | :--- | :--- |
   | `127.0.0.1` | `8080` | 关闭 |

   如果改过端口，请使用应用中显示的值。

3. 在 Safari 打开网页。如果仍无法加载，请在 iosdpi 中点击**测试**，比较不同预设。建议先试 **TLS + TCP Split**。

> [!IMPORTANT]
> **停止 iosdpi 前**
> 请恢复之前的 Wi-Fi 代理设置，通常为**关闭**。否则 Safari 可能会断开连接。

**需要让局域网站点绕过代理？** 请使用[自动配置](INSTALL.md#optional-automatic-setup)启用 PAC 绕过规则。如果测试通过但 Safari 卡住，请改回手动模式。

## 了解更多

[设置与预设](SETTINGS.md) · [隐私](PRIVACY.md) · [构建与测试](BUILDING.md) · [架构](ARCHITECTURE.md) · [性能测试](BENCHMARKS.md) · [报告问题](https://github.com/il1rian/iosdpi/issues)

---

**作者 [@il1rian](https://github.com/il1rian)**

我从零开发了这款 iOS 应用和它的 C 语言代理引擎，没有复用其他项目的应用或引擎代码。

[GPL-3.0-only](../LICENSE) · [署名](../NOTICE)

GPLv3 允许使用、修改和销售副本。分发受此许可证约束的衍生作品时，请保留作者署名，按 GPLv3 授权，并向接收者提供对应的源代码。
