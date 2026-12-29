# Bloodify для Windows

**Русский** · [English](README.en.md) · [Исходный код Windows](https://github.com/yavasilek/bloodify/tree/windows) · [Сборки и тесты](https://github.com/yavasilek/bloodify/actions/workflows/windows.yml)

Плеер для музыки с компьютера и Spotify Premium. В нём есть эквалайзер, очередь воспроизведения, управление с медиаклавиш и полноэкранные визуализации. Интерфейс и основная логика написаны на [Blood](https://blood-lang.org). Звук и графику в Windows обеспечивают WASAPI и Direct3D через системный код на C.

## Быстрый старт

1. На Windows 11 x64 с поддержкой AVX2 откройте [проверенную сборку 0.2.3-win.1](https://github.com/yavasilek/bloodify/actions/runs/52596314828). Войдите в GitHub и в разделе **Artifacts** скачайте **Bloodify-0.2.3-win.1-x64.zip**. GitHub хранит такие файлы ограниченное время. Опубликованные версии можно искать в [Releases](https://github.com/yavasilek/bloodify/releases).
2. Распакуйте архив GitHub Actions. Внутри лежат ZIP программы и файл SHA-256. Распакуйте внутренний ZIP целиком в новую папку и запустите **Bloodify.exe**. Цифровой подписи Authenticode у сборки нет.
3. Выберите **Слушать музыку с компьютера** и укажите папку с музыкой. Для этого аккаунт не нужен. Чтобы перейти на английский, нажмите **English** на первом экране или откройте настройки через шестерёнку.

Если Windows сообщает об отсутствии `VCRUNTIME140.dll`, установите [распространяемый пакет Visual C++ x64 от Microsoft](https://learn.microsoft.com/ru-ru/cpp/windows/latest-supported-vc-redist?view=msvc-170). Сам плеер запускается без установки.

Проверить ZIP программы из сборки [`34cdcbf`](https://github.com/yavasilek/bloodify/commit/34cdcbf3f776c8b7ce92d7d65e63d9131de5faf7) можно в PowerShell из папки с архивом. Команда выводит `True`, если SHA-256 совпадает.

```powershell
(Get-FileHash .\Bloodify-0.2.3-win.1-x64.zip -Algorithm SHA256).Hash -eq '08ecf6935705324d7360388558fce1a55528569cd83e37a98c868a2bed0a8b5f'
```

Для прослушивания через Spotify нужна подписка Premium. Bloodify — независимый клиент. Spotify может ограничить воспроизведение для отдельных аккаунтов. Подробнее о совместимости и выборе проигрывателя читайте в [инструкции для Windows](https://github.com/yavasilek/bloodify/blob/windows/README.md#spotify).

## Настройки и обновления

Выбор языка и профиль сохраняются в `%LOCALAPPDATA%\Bloodify-Win`. Для проверки предварительных выпусков запустите **Check-Update.cmd**. После вашего подтверждения утилита скачает новый ZIP из этого форка и проверит SHA-256. Затем закройте плеер и распакуйте архив в новую папку. Предыдущую папку можно оставить для отката.

## Где находится код

Разработка для Windows ведётся в [ветке windows](https://github.com/yavasilek/bloodify/tree/windows). В ней доступны [инструкция по сборке, горячие клавиши и описание профиля](https://github.com/yavasilek/bloodify/blob/windows/README.md). Для получения исходников выполните

```powershell
git clone --branch windows https://github.com/yavasilek/bloodify.git
```

Ветка `main` сохраняет исходный код для macOS. Основа Windows-версии — [ветка автора Bloodify и участников проекта](https://github.com/awesamarth/bloodify/tree/efe1bcd318494e476a7a7bdbaf3be1c39fff9d36). В форке добавлены русская локализация, выбор языка, отдельный профиль и проверка обновлений. Условия распространения указаны в [LICENSE](LICENSE) и [NOTICE](NOTICE).
