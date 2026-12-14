<div align="center">

![iosdpi](iosdpi_banner.svg)

**iOS DPI aşma proxy'si**

<p align="center">
  <a href="https://developer.apple.com/ios/"><img src="https://img.shields.io/badge/iOS-16%2B-0080FF?style=for-the-badge&logo=apple&logoColor=white" alt="iOS 16+"></a>
  <a href="https://www.swift.org/"><img src="https://img.shields.io/badge/Swift-5.9-F05138?style=for-the-badge&logo=swift&logoColor=white" alt="Swift 5.9"></a>
  <a href="https://en.wikipedia.org/wiki/C11_(C_standard_revision)"><img src="https://img.shields.io/badge/C11-555555?style=for-the-badge&logo=c&logoColor=white" alt="C11"></a>
  <a href="../LICENSE"><img src="https://img.shields.io/badge/License-Apache%202.0-0047B3?style=for-the-badge&logo=apache&logoColor=white" alt="License: Apache 2.0"></a>
</p>

**Diğer dil sürümleri:** [English](README.en.md) · [Русский](README.ru.md) · [简体中文](README.zh-Hans.md) · **Türkçe**

</div>

iPhone/iPad için bir loopback DPI aşma proxy'si. Uygulama, cihazınızda küçük bir
yerel proxy motoru çalıştırır ve her bağlantının ilk baytlarını eşzamanlılık dışına
çıkarır (TLS ClientHello kayıt bölme, TCP segmentasyonu, düşük TTL tuzakları,
HTTP `Host:` karıştırma); böylece ilk paket/ClientHello'ya odaklanan derin paket
inceleme ara kutuları akışı tanımaz — dolayısıyla engellemez/sıfırlamaz. Sıradan
uygulamalar normal TLS'lerini kullanmaya devam eder; hiçbir şey çözülmez, hiçbir
sertifika kurulmaz.

Derin iç detaylar [`ARCHITECTURE.md`](ARCHITECTURE.md) içinde; katkıda bulunan/
aracı değişmezleri [`AGENTS.md`](../AGENTS.md) içinde yer alır.

## Nasıl çalışır (genel bakış)

1. Uygulamada **Başlat**'a dokunursunuz. Yerleşik C motoru, `127.0.0.1` üzerinde üç
   dinleyici soketini bağlar: HTTP proxy (varsayılan `8080`), SOCKS5 (varsayılan
   `10808`) ve bir PAC sunucusu (varsayılan `8081`).
2. Wi-Fi'yi PAC URL'sine yönlendirirsiniz (aşağıda). iOS sistem proxy'sine uyan
   uygulamalar artık bağlantılarını `127.0.0.1:<HTTP port>` üzerinden gönderir.
3. Her bağlantı için motor, ana makine adını çözer (sistem DNS'i, özel bir UDP DNS
   sunucusu veya DNS-over-HTTPS), hedefe kendi TCP bağlantısını açar, istemcinin
   ilk yükünü kısaca bekler, etkin stratejiyi yalnızca o ilk yüke uygular ve
   ardından akışın geri kalanını her iki yönde de dokunmadan aktarır.

iOS'un ağ başına proxy ayarına bağlı olduğundan, yalnızca yapılandırdığınız
Wi-Fi ağını ve yalnızca sistem proxy'sine uyan uygulamaları etkiler. Hücresel
trafik proxy üzerinden gönderilmez.

## Gereksinimler ve Derleme

Proje yapılandırmasından doğrulanmıştır (`ios/project.yml`, CI iş akışı):

- **iOS 16.0+** dağıtım hedefi; iPhone ve iPad; Swift 5.9 dil modu; uygulama
  hedefine doğrudan derlenen C11 motoru.
- Yerel derleme için **macOS'ta Xcode + XcodeGen** gerekir (`.xcodeproj` üretilir,
  depoda tutulmaz). CI, Xcode 27 ile derler; depoda kesin bir yerel Xcode sürümü
  sabitlenmemiştir.
- **Ücretli geliştirici hesabı veya entitlement gerekmez.** Uygulama hedefi,
  ücretsiz bir Apple ID ile yandan yüklenebilmesi (ör. Sideloadly / AltStore /
  SideStore) için bilerek imzasız (`CODE_SIGNING_ALLOWED=NO`) yapılandırılmıştır;
  bu araçlar IPA'yı makinenizde yeniden imzalar. VPN/Network Extension yoktur, App
  Group yoktur ve `audio` dışında arka plan modu yoktur (yalnızca isteğe bağlı
  canlı tutma tarafından kullanılır).

Uygulamayı derleyin:

```sh
cd ios
brew install xcodegen
xcodegen generate        # creates ios/iosdpi.xcodeproj (gitignored)
# Open iosdpi.xcodeproj in Xcode, select scheme "iosdpi", and run to your device.
```

İmzasız sürüm derlemesi (CI'ın yaptığı):

```sh
xcodebuild -project iosdpi.xcodeproj -scheme iosdpi -sdk iphoneos \
  -configuration Release -derivedDataPath build \
  CODE_SIGNING_ALLOWED=NO CODE_SIGN_IDENTITY="" CODE_SIGNING_REQUIRED=NO build
```

Bundle ID `com.iosdpi.app`'dir (`PRODUCT_BUNDLE_IDENTIFIER`); yandan yükleme
için kendi kimliğiniz gerekiyorsa üretmeden önce `ios/project.yml` içinde
değiştirin.

C çekirdeğini Xcode olmadan derleyin/test edin (Linux veya macOS; `clang`, `make`
ve `python3` gerekir):

```sh
make -C core test     # full C test suite (release, -Werror)
make -C core asan     # same suite under ASan+UBSan
```

Linux için isteğe bağlı [sayfa yükleme testi](ARCHITECTURE.md#linux-page-benchmark), curl ve Playwright
Chromium ile yetişkin siteleri dahil Türkiye listesindeki 12 adresi açar.

iOS uygulamasının kendisi, Xcode/XcodeGen'li macOS veya GitHub Actions gerektirir.

## iOS'ta Kullanım

1. **Motoru uygulamada başlatın.** iosdpi'yi açın ve yüzen alt çubuktaki
   **Başlat**'a dokunun. Durum **Çalışıyor** gösterene kadar bekleyin. (Ana ekranda
   gösterilen portlar ve PAC URL'si — varsayılanlar HTTP `8080`, SOCKS5 `10808`,
   PAC `8081` — aşağıda kullanılacak değerlerdir; PAC URL'sini uygulamadan kopyalayın.)
2. **Wi-Fi proxy'sini yapılandırın.** **Ayarlar → Wi-Fi**'yi açın, ağınızın yanındaki
   mavi **(i)**'ye dokunun, ardından **'Proxy'yi Yapılandır → Otomatik**'i seçin ve
   adım 1'deki PAC URL'sini yapıştırın (varsayılan:
   `http://127.0.0.1:8081/proxy.pac`). Proxy ayarını açın (gösteren iOS sürümlerinde
   **Bitti/Kaydet**).
   - Proxy etkinken gezinirken motor çalışıyor olmalıdır; durdurulursa proxy'ye
     uyan uygulamalar bağlanamaz (PAC betiği `DIRECT`'e döner, ancak doğrudan
     bağlantı DPI'ın engelleyebileceği şeyin ta kendisidir). Önce motoru başlatın,
     sonra proxy'yi etkinleştirin.
   - Aynı PAC URL'si kullandığınız her Wi-Fi ağı için yeniden girilmelidir.
3. **Doğrulayın.** Safari'de `https://example.com` adresini açın. Yüklenirse trafik
   akıyor demektir. Ardından, ön ayarları URL'lerinize karşı karşılaştırmak için
   uygulama içi **Strateji Test Edici**'yi (alt çubuk **Test**) kullanın —
   önceden hazırlanmış Türkiye / Rusya / Çin URL listelerini (2 kontrol
   sitesi + 10 yaygın engelli site) yükleyebilir.
4. **Durdurun / geri alın.** Uygulamada **Durdur**'a dokunun ve/veya Ayarlar'da
   'Proxy'yi Yapılandır'ı **Kapalı**'ya geri alın. Her ağ için adım 2'yi tekrarlayın.

PAC betiği DNS sorgusu yapmaz. 10.x.x.x ve 192.168.x.x IP adreslerine
doğrudan bağlanır. `printer.office.example` gibi iç ağ adlarının harici DNS
sunucularına gönderilmemesi için önce ilgili son eki PAC istisnalarına
ekleyin. Noktasız adlar ve `*.local` zaten doğrudan bağlanır. Eski PAC
betiğini yenilemek için URL sonuna `?v=2` ekleyip kaydedin.

Ana ekranda göründükleri sırada isteğe bağlı uygulama özellikleri:

- **Strateji**: beş ön ayar (`None`, `TLS Record Split`, `TLS + TCP Split`,
  `TTL Disorder + Fast Retransmit`, `Aggressive`). Uygulama `TLS + TCP Split` ile
  başlar. Ön ayar değiştirmek yeni bağlantılara hemen uygulanır. (Ön ayar adları
  her zaman İngilizce gösterilir; C çekirdeğinden gelirler.)
- **Özel ayar**: ince taneli düğmeler (TTL değeri/gecikmesi, parça gecikmesi, TCP
  bölme sayısı, TLS kayıt sayısı, bölme ofseti — `0` = otomatik/SNI orta noktası,
  ilk-bekleme süresi, dolgu hedefi, Host-karıştırma anahtarları, MSG_OOB, ayrıntılı
  günlük kaydı, dinleyici portları, PAC atlama sonek listesi). Kaydetmek ön ayarı
  Custom olarak işaretler ve port değişikliklerinin bağlanması için motoru yeniden
  başlatır. Özel ayar paylaşılabilir: "Yapılandırmayı paylaş" altında **Paylaşım
  Bağlantısını Kopyala / JSON'u Kopyala** ve başka bir cihazda **Yapılandırmayı İçe
  Al…** (yapıştır → Doğrula → Uygula).
- **DNS**: Sistem Varsayılanı veya Cloudflare (`https://1.1.1.1/dns-query`), Google
  (`https://8.8.8.8/dns-query`), Quad9 (`https://9.9.9.9/dns-query`), AdGuard
  (`https://94.140.14.14/dns-query`) için DoH ön ayarları ya da özel bir uç nokta
  (DoH `https://…` URL'si veya UDP `IP[:port]` / `[IPv6][:port]`). Değiştirme DNS
  önbelleğini hemen temizler. Portlar 1024–65535 arasında ve tümü birbirinden
  farklı olmalıdır.
- **Arka plan canlı tutma** (varsayılan olarak kapalı): diğer uygulamaları
  kullanırken iOS'un proxy'yi askıya alma olasılığını azaltmak için sessiz bir ses
  döngüsü çalar. Müziğinizle karışır (sesini kısmaz) ve istediğiniz zaman
  kapatılabilir. Olmadan, iOS uygulamayı arka planda askıya alabilir ve bağlantılar
  siz dönene kadar takılı kalır.
- **Canlı istatistikler / Canlı günlük**: bağlantı/bayt/eşzamanlılık dışı bırakma
  sayaçları ve motor günlüğü (ayrıntılı mod TRACE/DEBUG ekler, sunucudan ilk baytların geliş süresi dahil). Araç çubuğundaki
  paylaş düğmesi bir tanılama paketi kopyalar (durum, istatistikler, son 50 günlük
  satırı).

## Mimari özeti

- `core/` — taşınabilir C11 motoru: HTTP-proxy, SOCKS5 ve PAC dinleyicilerine
  hizmet veren tek bir olay döngüsü iş parçacığı (Apple platformlarında kqueue,
  diğer yerlerde `poll`); işçi iş parçacıklarında asenkron DNS (sistem/UDP/DoH);
  ilk yükü arabelleğe alan, Aşama A yeniden yazmalarını (TLS kayıt bölme, RFC 7685
  dolgusu, HTTP Host karıştırma) ve Aşama B segmentasyonunu (TCP bölme, düşük TTL
  tuzağı + hızlı yeniden iletim kuyruğu, isteğe bağlı `MSG_OOB`) uygulayan ve
  ardından aktaran bağlantı başına bir tünel.
- `ios/` — SwiftUI uygulaması (tek hedef/şema `iosdpi`): `AppModel` durumu,
  tek Swift→C arayüzü olarak `CoreBridge` (yaşam döngüsü, günlük halkası,
  `URLSession` üzerinden DoH), ön ayar/özel ayar arayüzü, strateji test edici,
  yapılandırma paylaşımı, sessiz sesli canlı tutma. `Localizable.xcstrings` ile
  yerelleştirilmiştir (İngilizce kaynak; Rusça, Basitleştirilmiş Çince ve Türkçe
  çeviriler). NetworkExtension/VPN kodu yoktur.
- Testler: `make -C core test|asan` ile 8 C paketi, ayrıca bağımsız Swift
  yapılandırma testleri ve CI/QA betiklerinde statik iOS doğrulaması.

Tam yaşam döngüsü, paket düzeyinde ayrıntılar ve gözlemlenen sınırlamalar için
[`ARCHITECTURE.md`](ARCHITECTURE.md)'ye; katkıda bulunan sözleşmesi için
[`AGENTS.md`](../AGENTS.md)'ye bakın.

## Bilinen sınırlamalar / notlar

Geçerli uygulamanın gerçek kapsamı:

- **Yalnızca Wi-Fi + proxy'ye uyan uygulamalar.** Hücresel trafik PAC'yi asla
  kullanmaz. Kendi ağ yığınına sahip, sertifika sabitlemesi (certificate pinning)
  kullanan veya sistem proxy'sini yok sayan uygulamalar iosdpi'yi tamamen bypass
  eder (beklenen davranış; Safari ve sıradan uygulamalar temsilî testtir).
- **Çözme/MITM yok.** Motor TCP bayt akışlarını iletir; TLS'i asla sonlandırmaz.
  Stratejiler bir TCP bağlantısının açılış baytlarına (ClientHello / ilk HTTP
  isteği) etki eder; bu nedenle yalnızca bu ilk baytlara odaklanan DPI'a karşı
  yardımcı olurlar.
- **Yalnızca TCP.** HTTP proxy (CONNECT ve `http://` mutlak URI; HTTP dinleyicisine
  gelen origin-form istekleri reddedilir), SOCKS5 CONNECT (kimlik doğrulamasız;
  UDP/BIND yok) ve loopback HTTP üzerinden PAC. QUIC/UDP iletimi yoktur.
- **iOS arka plan sınırlamaları.** Sesli canlı tutma olmadan iOS, uygulamayı arka
  planda askıya alır ve proxy'li bağlantılar takılır. Canlı tutma, App Store
  mekanizması değil, yandan yüklemeye yönelik bir geçici çözümdür.
- **ClientHello birleştirme sınırları.** İlk TLS kaydı el sıkışma başlığını
  içeriyorsa vekil sunucu birden fazla kaydı birleştirebilir. Çok büyük
  veya eksik iletiler SNI dikkate alınarak bölünmeden aktarılabilir.
- **Port/loopback kısıtlamaları.** Dinleyiciler uygulamada `127.0.0.1`'e bağlanır
  (portlar 1024–65535, birbirinden farklı); PAC dosyası her zaman
  `PROXY 127.0.0.1:<HTTP port>; DIRECT` döndürür. Özel ayarda yapılan ayarlar
  (ayar değerleri, PAC atlama, canlı tutma) uygulama başlatmaları arasında
  kalıcı değildir — yalnızca portlar, DNS seçimi ve test URL'leri kalıcıdır.
- **İmzasız/yan yüklemeli derleme.** CI, yandan yükleme araçlarıyla yeniden
  imzalanması amaçlanan imzasız bir IPA üretir; bu depoda App Store derlemesi
  yoktur.

## Lisans

Apache License, Sürüm 2.0 altında lisanslanmıştır — bkz. [`LICENSE`](../LICENSE).
