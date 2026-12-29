# Bloodify для Windows

**Русский** · [English](README.en.md) · [Исходный код Windows](https://github.com/yavasilek/Bloodify-Win/tree/windows) · [Сборки и тесты](https://github.com/yavasilek/Bloodify-Win/actions/workflows/windows.yml)

Плеер для музыки с компьютера и Spotify Premium. В нём есть эквалайзер, очередь воспроизведения, управление с медиаклавиш и полноэкранные визуализации. Интерфейс и основная логика написаны на [Blood](https://blood-lang.org). Звук и графику в Windows обеспечивают WASAPI и Direct3D через системный код на C.

## Быстрый старт

1. Для Windows 11 x64 с поддержкой AVX2 скачайте [Bloodify-0.2.4-win.1-x64.zip](https://github.com/yavasilek/Bloodify-Win/releases/download/v0.2.4-win.1/Bloodify-0.2.4-win.1-x64.zip). В [описании выпуска](https://github.com/yavasilek/Bloodify-Win/releases/tag/v0.2.4-win.1) опубликована контрольная сумма SHA-256.
2. Распакуйте архив целиком в новую папку и запустите **Bloodify.exe**. У предварительной сборки нет цифровой подписи Authenticode.
3. Выберите **Слушать музыку с компьютера** и укажите папку с музыкой. Для этого аккаунт не нужен. Чтобы перейти на английский, нажмите **English** на первом экране или откройте настройки через шестерёнку.

Если Windows сообщает об отсутствии `VCRUNTIME140.dll`, установите [распространяемый пакет Visual C++ x64 от Microsoft](https://learn.microsoft.com/ru-ru/cpp/windows/latest-supported-vc-redist?view=msvc-170). Сам плеер запускается без установки.

Для прослушивания через Spotify нужна подписка Premium. Bloodify — независимый клиент. Spotify может ограничить воспроизведение для отдельных аккаунтов. Подробнее о совместимости и выборе проигрывателя читайте в [инструкции для Windows](https://github.com/yavasilek/Bloodify-Win/blob/windows/README.md#spotify).

## Настройки и обновления

Выбор языка и профиль сохраняются в `%LOCALAPPDATA%\Bloodify-Win`. Для проверки предварительных выпусков запустите **Check-Update.cmd**. После вашего подтверждения утилита скачает новый ZIP из этого форка и проверит SHA-256. Затем закройте плеер и распакуйте архив в новую папку. Предыдущую папку можно оставить для отката.

## Где находится код

Разработка для Windows ведётся в [ветке windows](https://github.com/yavasilek/Bloodify-Win/tree/windows). В ней доступны [инструкция по сборке, горячие клавиши и описание профиля](https://github.com/yavasilek/Bloodify-Win/blob/windows/README.md). Для получения исходников выполните

```powershell
git clone --branch windows https://github.com/yavasilek/Bloodify-Win.git
```

Ветка `main` сохраняет исходный код для macOS. Основа Windows-версии — [ветка автора Bloodify и участников проекта](https://github.com/awesamarth/bloodify/tree/03c0e58fcd24b3549749cedb34d5161f44ed84a9). В форке добавлены русская локализация, выбор языка, отдельный профиль и проверка обновлений. Условия распространения указаны в [LICENSE](LICENSE) и [NOTICE](NOTICE).
