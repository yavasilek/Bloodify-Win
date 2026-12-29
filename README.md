# Bloodify для Windows

**Русский** · [English](README.en.md) · [Исходный код Windows](https://github.com/yavasilek/bloodify/tree/windows) · [Сборки и тесты](https://github.com/yavasilek/bloodify/actions/workflows/windows.yml)

Плеер для музыки с компьютера и Spotify Premium. В нём есть эквалайзер, очередь воспроизведения, управление с медиаклавиш и полноэкранные визуализации. Интерфейс и основная логика написаны на [Blood](https://blood-lang.org). Звук и графику в Windows обеспечивают WASAPI и Direct3D через системный код на C.

## Быстрый старт

1. Откройте [выпуски Windows](https://github.com/yavasilek/bloodify/releases) и выберите ZIP с окончанием `-x64.zip` в разделе **Assets**. Для сборки нужна Windows 11 x64 и процессор с AVX2. Проверить сборки до выпуска можно в [GitHub Actions](https://github.com/yavasilek/bloodify/actions/workflows/windows.yml).
2. Распакуйте архив целиком в новую папку. Запустите **Bloodify.exe**. Права администратора не требуются. У предварительной версии нет цифровой подписи Authenticode.
3. Выберите **Слушать музыку с компьютера** и укажите папку с музыкой. Для этого аккаунт не нужен. Чтобы перейти на английский, нажмите **English** на первом экране или откройте настройки через шестерёнку.

Для прослушивания через Spotify нужна подписка Premium. Bloodify — независимый клиент. Spotify может ограничить воспроизведение для отдельных аккаунтов. Подробнее о совместимости и выборе проигрывателя читайте в [инструкции для Windows](https://github.com/yavasilek/bloodify/blob/windows/README.md#spotify).

## Настройки и обновления

Выбор языка и профиль сохраняются в `%LOCALAPPDATA%\Bloodify-Win`. Для проверки предварительных выпусков запустите **Check-Update.cmd**. После вашего подтверждения утилита скачает новый ZIP из этого форка и проверит SHA-256. Затем закройте плеер и распакуйте архив в новую папку. Предыдущую папку можно оставить для отката.

## Где находится код

Разработка для Windows ведётся в [ветке windows](https://github.com/yavasilek/bloodify/tree/windows). В ней доступны [инструкция по сборке, горячие клавиши и описание профиля](https://github.com/yavasilek/bloodify/blob/windows/README.md). Для получения исходников выполните

```powershell
git clone --branch windows https://github.com/yavasilek/bloodify.git
```

Ветка `main` сохраняет исходный код для macOS. Основа Windows-версии — [ветка автора Bloodify и участников проекта](https://github.com/awesamarth/bloodify/tree/efe1bcd318494e476a7a7bdbaf3be1c39fff9d36). В форке добавлены русская локализация, выбор языка, отдельный профиль и проверка обновлений. Условия распространения указаны в [LICENSE](LICENSE) и [NOTICE](NOTICE).
