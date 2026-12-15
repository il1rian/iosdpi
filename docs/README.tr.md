<div align="center">

![iosdpi](iosdpi_banner.svg)

**iPhone ve iPad için DPI engellerini aşma aracı**

[English](../README.md) · [Русский](README.ru.md) · **Türkçe** · [简体中文](README.zh-Hans.md)

[**↓ iosdpi’yi indir**](https://github.com/il1rian/iosdpi/releases) &nbsp; · &nbsp; [Kurulum](INSTALL.md) &nbsp; · &nbsp; [Sorun giderme](TROUBLESHOOTING.md)

</div>

iosdpi, derin paket incelemesi (DPI) ile uygulanan site engellerini aşmaya yardımcı olur. Bağlantının başlangıcını doğrudan cihazınızda değiştirir. Uzak sunucu veya kök sertifika gerekmez.

<p align="center">
  <img src="screenshots/dashboard.png" width="31%" alt="Çalışan proxy">
  <img src="screenshots/settings.png" width="31%" alt="Strateji ve DNS ayarları">
  <img src="screenshots/tester.png" width="31%" alt="Strateji testi sonuçları">
</p>

## Kurulumdan önce

iOS veya iPadOS 16 ya da daha yeni bir sürüm ve IPA dosyasını yükleyecek bir araç gerekir. iosdpi, Safari’de ve Wi-Fi proxy’sini kullanan uygulamalarda çalışır. Hücresel veriyi kapsamaz ve IP adresinizi gizlemez.

## Üç adımda bağlanın

1. iosdpi’yi açın, **Başlat**’a dokunun ve **Çalışıyor** durumunu bekleyin. Safari’ye geçmeden önce arka planda çalışmayı açın. Uygulama her açıldığında bu ayar sıfırlanır.
2. **Ayarlar → Wi-Fi → ⓘ → Proxy’yi Yapılandır → Elle** yolunu izleyin. Aşağıdaki bilgileri girip kaydedin.

   | Sunucu | HTTP portu | Kimlik doğrulama |
   | :--- | :--- | :--- |
   | `127.0.0.1` | `8080` | Kapalı |

   Portu değiştirdiyseniz uygulamada gösterilen değeri kullanın.

3. Safari’de bir sayfa açın. Yüklenmezse iosdpi’de **Test**’e dokunup ön ayarları karşılaştırın. Önce **TLS + TCP Split** seçeneğini deneyin.

> [!IMPORTANT]
> **iosdpi’yi durdurmadan önce**
> Wi-Fi proxy ayarını eski hâline getirin. Bu genellikle **Kapalı** seçeneğidir. Aksi hâlde Safari bağlantıyı kaybedebilir.

**Yerel siteler için istisna mı gerekiyor?** PAC istisnaları için [otomatik kurulumu](INSTALL.md#optional-automatic-setup) seçin. Test başarılı olduğu hâlde Safari takılıyorsa tekrar Elle seçeneğini deneyin.

## Daha fazla bilgi

[Ayarlar ve ön ayarlar](SETTINGS.md) · [Gizlilik](PRIVACY.md) · [Derleme ve test](BUILDING.md) · [Mimari](ARCHITECTURE.md) · [Performans ölçümleri](BENCHMARKS.md) · [Sorun bildir](https://github.com/il1rian/iosdpi/issues)

## Benzer projeler

- [ByeDPI](https://github.com/hufrea/byedpi)
- [GoodbyeDPI](https://github.com/ValdikSS/GoodbyeDPI)
- [ByeByeDPI](https://github.com/romanvht/ByeByeDPI)

---

**Geliştirici [@il1rian](https://github.com/il1rian)**

iOS uygulamasını ve C ile yazılan proxy motorunu sıfırdan geliştirdim. Başka projelerin uygulama veya motor kodunu kullanmadım.

[GPL-3.0-only](../LICENSE) · [Atıf](../NOTICE)
