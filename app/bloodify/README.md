# Bloodify

A Spotify player for the Mac, written in Blood. It needs Spotify Premium for Spotify's songs; songs on the Mac play without.

    app/bloodify/build.sh        builds out/Bloodify.app

Then open `out/Bloodify.app`. **V** turns the window into the visualizer and back, **⌘K** finds and does everything; the other keys are under Settings.

## How it is put together

Five kinds of threads, which talk through channels only:

- the window: `state.blood` is everything it shows, `on.blood` is what happens, `draw/` draws it. It waits for nobody.
- the player (`player.blood`): a song's bytes through the decoder and the equalizer to the speaker, the next song right behind the last frame.
- the library (`spotify.blood`): the only one that talks with Spotify, over `librespot`.
- the visuals (`screen.blood`): draws on textures of its own and hands them to the window; it rests when nobody sees them.
- two workers for covers and files (`workers.blood`).

A change shows at once and is sent after. If Spotify refuses it, it is taken back here too (`model/library.blood`).

`mac/bloodify.m` is what only macOS offers: media keys and Now Playing, the menu bar, choosing a folder, moving the window, textures. `win/bloodify.c` has the same calls for Windows.

`canvas.blood` stands between the visuals' thread and the GPU: Metal on the Mac, Direct3D on Windows. The Mac's window takes each picture as a texture. On Windows the toolkit would take it only as bytes, so there it goes on a layer of its own right under the window, which leaves the place clear.

## Where it keeps things

- `~/Library/Application Support/Bloodify`: `state.json` (where it was), `library.json` (what it showed), `Visuals` (your own `.wgsl` files)
- `~/Library/Caches/Bloodify`: covers, and songs that were heard, as Spotify sends them (at most 500 MB; Settings clears them)
- the Keychain, entry "Bloodify": the sign-in

## Tests

    app/bloodify/check.sh          everything, before a release: about five minutes
    app/bloodify/check.sh mine     and a silent look at the real Spotify, with the sign-in of this Mac
    app/bloodify/check.sh keep     after a release: its pictures are the ones to compare with

It starts the real app in a window nobody sees, with real clicks and keys, against the pretended Spotify of
`librespot/fake`, whose answers are slow and come in pieces. It fails when a start, resting, playing or rolling costs more
than the limits in `realtest/real.blood` (`Run.limits`), when memory or the search's answer do, when a page looks
different, or when the connection doesn't survive drops, refusals and lost answers.

`blood test` has few small tests, about forty in the whole project, and is to stay like that. A new one is for what
people would lose something by, or what can't be seen from outside, and best takes another one's place.

By hand:

    blood run bloodify.shots.main -- OUT                 pictures of every screen, without a window
    blood run bloodify.fake.main -- HOME SCENE MS [PNG]  the whole app without a window or a sound

The last one has a made-up library, or talks to the pretended Spotify of `librespot/fake` (see `pretend/fake.blood`).
