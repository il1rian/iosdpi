<div align="center">

![iosdpi](iosdpi_banner.svg)

**Обход DPI на iPhone и iPad**

[English](../README.md) · **Русский** · [Türkçe](README.tr.md) · [简体中文](README.zh-Hans.md)

[**↓ Скачать iosdpi**](https://github.com/il1rian/iosdpi/releases) &nbsp; · &nbsp; [Установка](INSTALL.md) &nbsp; · &nbsp; [Решение проблем](TROUBLESHOOTING.md)

</div>

iosdpi помогает обходить блокировки сайтов, основанные на глубокой проверке пакетов (DPI). Приложение меняет начало соединения прямо на устройстве. Удалённый сервер и корневой сертификат не нужны.

<p align="center">
  <img src="screenshots/dashboard.png" width="31%" alt="Работающий прокси">
  <img src="screenshots/settings.png" width="31%" alt="Настройки стратегии и DNS">
  <img src="screenshots/tester.png" width="31%" alt="Результаты теста стратегий">
</p>

## Перед установкой

Нужна iOS или iPadOS 16 и новее и способ установить IPA-файл. iosdpi работает в Safari и других приложениях, которые используют прокси Wi-Fi. Мобильный трафик через него не идёт. Ваш IP-адрес остаётся видимым.

## Подключение за три шага

1. Откройте iosdpi, нажмите **Старт** и дождитесь статуса **Работает**. Включите фоновую работу перед переходом в Safari. При новом запуске она сбрасывается.
2. Откройте **Настройки → Wi-Fi → ⓘ → Настроить прокси → Вручную**. Введите данные из таблицы и сохраните.

   | Сервер | HTTP-порт | Аутентификация |
   | :--- | :--- | :--- |
   | `127.0.0.1` | `8080` | Выкл. |

   Если вы меняли порт, укажите значение из приложения.

3. Откройте страницу в Safari. Если она не загружается, нажмите **Тест** в iosdpi и сравните пресеты. Начните с **TLS + TCP Split**.

> [!IMPORTANT]
> **Перед остановкой iosdpi**
> Верните прежнюю настройку прокси Wi-Fi, обычно **Выкл.** Иначе Safari может потерять соединение.

**Нужны исключения для локальных сайтов?** Для правил обхода PAC выберите [автоматическую настройку](INSTALL.md#optional-automatic-setup). Если тест проходит, а Safari зависает, вернитесь к ручной настройке.

## Подробнее

[Настройки и пресеты](SETTINGS.md) · [Конфиденциальность](PRIVACY.md) · [Сборка и тесты](BUILDING.md) · [Архитектура](ARCHITECTURE.md) · [Замеры скорости](BENCHMARKS.md) · [Сообщить о проблеме](https://github.com/il1rian/iosdpi/issues)

## Похожие проекты

- [ByeDPI](https://github.com/hufrea/byedpi)
- [GoodbyeDPI](https://github.com/ValdikSS/GoodbyeDPI)
- [ByeByeDPI](https://github.com/romanvht/ByeByeDPI)

---

**Автор [@il1rian](https://github.com/il1rian)**

Я с нуля разработал приложение для iOS и прокси-движок на C. Я не использовал код приложений или движков из других проектов.

[GPL-3.0-only](../LICENSE) · [Авторство](../NOTICE)
