# Bloodify for Windows

[Русский](README.md) · **English** · [Windows source and setup](https://github.com/yavasilek/Bloodify-Win/blob/windows/README.en.md) · [Releases](https://github.com/yavasilek/Bloodify-Win/releases)

The Windows version is developed on the [windows branch](https://github.com/yavasilek/Bloodify-Win/tree/windows). Download the [Windows x64 preview](https://github.com/yavasilek/Bloodify-Win/releases/download/v0.2.4-win.1/Bloodify-0.2.4-win.1-x64.zip), extract the full ZIP and run `Bloodify.exe` on Windows 11 with AVX2. If VCRUNTIME140.dll is missing, install the [Microsoft Visual C++ x64 runtime](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist?view=msvc-170). Choose **English** on the first screen or in Settings. You can play local files without a Spotify account. Use `Check-Update.cmd` to check for Windows previews manually.

This branch retains the original macOS code. The documentation below describes the [upstream project](https://github.com/awesamarth/bloodify), including its downloads, benchmarks and macOS build instructions.

## Original Bloodify for macOS

A Spotify player for the Mac. It plays your Spotify library and the songs on your Mac, and turns into a full-window visualizer.

It is written in [Blood](https://blood-lang.org), including the Spotify connection and the Ogg Vorbis decoder. The parts only macOS offers (sound output, Keychain, media keys) are C and Objective-C.

![Home](docs/home.jpg)

> **Unofficial.** Bloodify is not made by, for or with Spotify. It talks to Spotify the way its own apps do, not through a public interface for players. That may break Spotify's terms, it can stop working any day, and what Spotify does with an account that uses it is up to them. Use it at your own risk.

## What you need

- A Mac with Apple silicon (M1 or later). It does not run on Intel Macs.
- macOS 15 or later. It has only been tried on macOS 27.
- Spotify Premium for Spotify's songs. Songs on your Mac play without an account.

### Some accounts cannot play

Spotify is closing the way Bloodify gets songs, account by account. Every player built on librespot has [the same problem](https://github.com/librespot-org/librespot/issues/1649). On an account it has reached, you can sign in and see your library, but Spotify's songs don't play, even with Premium. It isn't a ban, and Spotify's own apps keep working.

Bloodify finds out as you sign in, says so, and offers another way: **Settings › Soloist**. Songs then play through [Spotify Soloist](https://developer.spotify.com/documentation/soloist), a small helper from Spotify that runs in the background, while you stay in Bloodify. You set it up once:

1. Make a free key on [Spotify's page](https://developer.spotify.com/dashboard/soloist) and copy it. Bloodify takes it from the clipboard as you come back, or you paste it. It stays in your Keychain.
2. Bloodify downloads Soloist from Spotify.
3. Choose "Bloodify" once among the devices in Spotify, in the app or the web player.
4. Allow System Audio Recording, if you want the visualizers and the equalizer. Only Soloist is heard, and nothing is recorded.

It needs Premium, takes some more memory, and Spotify may refuse single accounts there too.

## Install

1. Download [`Bloodify-0.2.4-arm64.dmg`](https://github.com/awesamarth/bloodify/releases/latest), open it and drag Bloodify to Applications. (There is a zip too.)
2. Open it. macOS says that it could not verify the app: it is not notarized by Apple. Click **Done**.
3. Open **System Settings › Privacy & Security**, scroll down to Security, and click **Open Anyway** next to Bloodify. Confirm with your password or Touch ID.
4. Open Bloodify again and click **Sign in with Spotify**. The sign-in happens in your browser, on Spotify's own page.

From then on it opens like any other app. After an update, macOS will ask for step 3 again, and once whether Bloodify may use its entry in your Keychain. Choose **Always Allow**.

To check the download: `shasum -a 256 -c Bloodify-0.2.4-arm64.dmg.sha256`

## What it does

![A playlist](docs/playlist.jpg)

- Your playlists and folders, Liked Songs, albums, artists and podcasts; Made for you
- Search from every page, with results as you type, narrowed to songs, artists, albums, playlists or podcasts
- Make, rename, reorder and delete playlists; add and remove songs; drag and drop; undo with ⌘Z
- Sort a list by its column titles, and find in it
- A queue you can reorder, repeat, song radio; shuffle for what plays, or set for a single playlist or album
- Lyrics that follow the song, when Spotify has them; scroll through them, click a line to go there
- A ten-band equalizer with presets
- Songs from folders on your Mac: MP3, AAC, ALAC, FLAC, WAV, AIFF
- Media keys and Now Playing in Control Center
- Five visuals that follow the music, and your own: each is one small text file. They contain fast, flashing light

It does not control or play on other devices, and it has no offline downloads. Songs you heard are kept on the disk as Spotify sent them, at most 500 MB, but playing them still needs a connection.

![The visualizer](docs/visualizer.jpg)

![Lyrics](docs/lyrics.jpg)

The library in these pictures is made up.

## Keys

| | |
| --- | --- |
| Space | play and pause |
| ⌘ ← ⌘ → | the song before, the next song |
| ← → | 5 seconds back, 5 on |
| ⌘ ↑ ⌘ ↓ | louder, quieter |
| ⌘ K | every command, every playlist |
| ⌘ L or / | search |
| ⌘ F | find in this list |
| V | the visualizer, and back |
| L Q E P | lyrics, queue, equalizer, now playing |
| S R M | shuffle, repeat, mute |
| A | add the song to a playlist |
| ⌘ N | new playlist |
| ⌘ [ ⌘ ] | back, forward; the side buttons of a mouse too |
| ⌘ Z ⇧ ⌘ Z | undo, redo |
| ⌘ 1 ⌘ 3 ⌘ 4 | Home, Liked Songs, On This Mac |
| ⌘ + ⌘ − ⌘ 0 | larger, smaller, as it was |
| ⌃ ⌘ F | full screen |
| ? | all keys |

## What is kept, and where

- The sign-in is in your Keychain, as "Bloodify". Your password never reaches the app.
- Settings and your library's last state: `~/Library/Application Support/Bloodify`
- Covers and heard songs: `~/Library/Caches/Bloodify`

There are no statistics and no trackers. The app talks to Spotify's servers only.

To remove everything: sign out in Settings, delete the app and those two folders.

## Numbers

Measured on a MacBook Air with an M4 and macOS 27, in a real window that lay hidden behind the desktop, against a pretended Spotify on the same Mac.

| | |
| --- | --- |
| Start until the window is there | 0.1 to 0.2 s |
| Processor while playing, without the visualizer | about 1 % of one core |
| Scrolling 10,000 songs at 120 pictures a second | about a third of one core |
| Sorting 10,000 songs | under 5 ms |
| Memory, window of 1662 × 961 on a screen with one pixel to a point | 50 to 60 MB |
| Memory on a Retina screen, window of 1430 × 860 | about 75 MB |
| Size of the app | 7 MB |

The visualizer needs more of everything; how much depends on the visual and the size of the window.

## Build it

You need Xcode and Blood 0.0.23 ([how to install Blood](https://blood-lang.org)).

    app/bloodify/build.sh          # makes out/Bloodify.app
    app/bloodify/release.sh        # packs it into out/release

[app/bloodify](app/bloodify/README.md) tells how the app is put together. The parts are packages of their own: [librespot](librespot/README.md) (Spotify), [vorbis](vorbis/README.md) (the decoder), [sound](sound/README.md) (speaker, equalizer, files on the Mac) and [visuals](visuals/README.md).

## Licence and thanks

MIT, see [LICENSE](LICENSE). The Spotify part is a rewrite of [librespot](https://github.com/librespot-org/librespot) and learned from [Spotifast](https://github.com/crmne/spotifast), [Psst](https://github.com/jpochyla/psst) and [SpotifyScraper](https://github.com/AliAkhtari78/SpotifyScraper). [NOTICE](NOTICE) names everything it is built from.

Spotify is a trademark of Spotify AB.
