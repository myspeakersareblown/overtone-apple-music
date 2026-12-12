<div align="center">

# Overtone

**Themes and extra features for the Apple Music app on Windows, written from scratch in C++.**

34 live-switching themes · see-through liquid glass · a Themes page inside Apple Music · Smart Shuffle · floating lyrics · genre EQ · sleep timer

</div>

---

Overtone restyles the Microsoft Store version of Apple Music while it runs. Pick a theme from the new
**Themes** row in Apple Music's sidebar and the whole app changes instantly; nothing is installed, patched
or left running in the background, and one click puts Apple Music back exactly as it was.

> Not affiliated with or endorsed by Apple. Apple Music updates can break it; use at your own risk.

## What Overtone offers

### A new look for Apple Music
- **34 themes** that switch instantly, with no restart: palette favourites (Catppuccin Mocha, Nord, Dracula,
  Gruvbox, Tokyo Night, Rosé Pine, Solarized, Kanagawa, One Dark...), originals (Synthwave, Cyberpunk,
  Vaporwave, Matrix, CRT Amber, OLED Black, Sakura...) and a High Contrast theme for readability.
- **Every part of the app is themed**: sidebar, pages, song rows (hover and selection), the player bar, the volume slider, switches and every accent,
  buttons, text, the selection bar and the search box. The player bar floats as a rounded capsule, and the
  lyrics and queue pane sits neatly below it.

### See-through liquid glass
- **Liquid Glass** turns the window itself transparent. The sidebar, the page and a capsule-shaped player
  bar float over your desktop as frosted glass panes with a soft rim of light, tinted by the album cover that
  is playing and changing with every song.
- **Rose, Aqua and Smoked Glass** do the same with their own colour.
- Glass stays see-through even when Apple Music isn't the active window.

### Built into Apple Music
- A **Themes** row in Apple Music's sidebar, with its own icon, sits right under Home and New and looks
  like it was always there.
- It opens an Overtone page inside the app with two tabs:
  - **Themes**: a card for every theme with a live preview. Cards load as you scroll, so the page opens
    instantly.
  - **Settings**: Smart Shuffle, floating lyrics, the genre equalizer, the sleep timer, playback speed, and a
    button to turn Overtone off. Every setting is remembered for next time.

### Playback extras
- **Smart Shuffle**: a sparkle button next to shuffle, like Spotify's. It keeps your queue shuffled; mixing
  in songs from your library is paused in this version (see [Smart Shuffle](#smart-shuffle)).
- **Floating lyrics**: a small window that stays on top of everything and shows the line being sung, with
  the next line dimmed underneath, in the colours of your theme. Like Apple's own lyrics view, each word
  lights up with a soft glow as it's sung (whole lines, for songs timed line by line), and each new line
  glides in. Drag it anywhere. It hides itself when a song has no synced lyrics.
- **Genre equalizer**: every time a new song starts, Apple Music's equalizer switches to its preset for that
  song's genre (Hip-Hop, R&B, Rock, Dance, Electronic, Jazz, Classical, Latin, Acoustic, Pop...). Turning it
  off puts your own equalizer setting back.
- **Discord status** (off by default): shows "Listening to Apple Music" in Discord with the song, "by" the
  artist, its cover and a progress bar, and clears when you pause. It talks to the Discord app on your PC;
  to find each cover it looks the song up by title and artist in Apple's public iTunes Search.
- **Sleep timer**: pause the music after 15, 30, 45, 60 or 120 minutes. The last 30 seconds fade the volume
  out gently, then the volume is put back for next time.
- **Playback speed**: 0.75x, 1x, 1.25x or 1.5x.

### Smart Shuffle
How it's designed to work:
1. Turn it on with the sparkle button next to shuffle. Apple Music's own shuffle stays on, so your queue
   keeps playing in a random order.
2. Overtone reads the songs in your library through Apple Music's own library connection, the same one the
   Songs page uses. Nothing is sent anywhere, and it needs no Apple account access of its own.
3. As songs play, it watches what's coming up next. After every two to five songs (you choose in Settings)
   it slips in a random song from your library that isn't already in the queue and hasn't been mixed in yet.
4. Mixed-in songs are added with Apple Music's own "Play Next" and marked with a dot under the sparkle
   button. They play like any other song: skip, like or add them as usual.
5. Turning it off removes the songs it added that haven't played yet and leaves your queue as it was.

It works whether or not the Up Next panel is open.

**In this version the library mix (steps 2 to 4) is paused.** Apple's library service hands each song's
details to only one reader per connection, so reading the library the way 0.2.0 did could leave Apple
Music's own playlists showing no songs. Until Overtone has a way to read the library that leaves Apple
Music's lists intact, the sparkle button keeps your queue shuffled but doesn't add songs.

### Make it yours
- Themes are plain text files in a small CSS-like language (see [Writing a theme](#writing-a-theme)). Save
  the file and Apple Music updates the moment you do.
- Colours, gradients, frosted glass, the album cover as a background, rounded corners, spacing and fonts
  are all available.

### Safe and clean
- No installer, no startup entry, nothing running in the background.
- Apple Music's own files are never touched; Overtone only changes the app while it's open.
- **Turn off Overtone** (or closing Apple Music) puts back every colour, the sidebar, the buttons, the
  window effects, the queue, the equalizer and the playback speed exactly as they were.
- Theming goes through Windows' own UI diagnostics interface rather than patched code, so most Apple Music
  updates don't break it.

## Install

1. Install [Apple Music](https://apps.microsoft.com/detail/9pfhdd62mxs1) from the Microsoft Store and open it once.
2. Download `overtone-apple-music-v*-win-x64.zip` from [Releases](../../releases) and unzip it anywhere.
3. Run `overtone.exe`. It starts Apple Music if needed and attaches to it.
4. Click **Themes** in Apple Music's sidebar and pick a theme.

To turn it off, click **Turn off Overtone** in the Settings tab of the Themes page. Overtone lives only as long
as that Apple Music window: after closing and reopening Apple Music, run `overtone.exe` again. Windows SmartScreen may warn about the download because the binaries are not
code-signed; the full source is here to read and build yourself.

Your themes, logs and settings live in `Documents\Overtone`.

## How it works

Most app mods inject a DLL with `CreateRemoteThread` and hook functions at fixed memory offsets, which
breaks whenever the app updates. Overtone instead uses **XAML Diagnostics**, the documented Windows
interface behind Visual Studio's *Live Visual Tree*, which every WinUI 3 app (Apple Music included)
supports.

```mermaid
sequenceDiagram
    participant CLI as overtone.exe
    participant Win as Windows (XAML Diagnostics)
    participant AM as Apple Music
    participant Core as overtone_core.dll (inside Apple Music)
    CLI->>AM: start it if needed, wait for WinUI to load
    CLI->>Win: InitializeXamlDiagnosticsEx(pid, overtone_core.dll)
    Win->>AM: load the core on Apple Music's UI thread
    AM-->>Core: every UI element, as it is created and removed
    Core->>AM: set properties that match the theme's rules
    Core->>AM: detach: clear every value, remove its UI, restore the window
```

## Themes

| | | | |
| --- | --- | --- | --- |
| Liquid Glass | Rose Glass | Aqua Glass | Smoked Glass |
| Frost | Aurora | Catppuccin Mocha | Nord |
| Dracula | Gruvbox Dark | Tokyo Night | Rosé Pine |
| Solarized Dark | One Dark | Kanagawa | Ayu Mirage |
| Material Ocean | Everforest Dark | Synthwave | Cyberpunk |
| Vaporwave | Matrix | CRT Amber | Midnight |
| OLED Black | Ember | Sakura | Forest |
| Coffee | Mint | Sunset | Blood Moon |
| Arctic | High Contrast | | |

Themes are `.css` files in `Documents\Overtone\themes`. The bundled ones are copied there on first run and
never overwritten, so edit freely; delete a file to get the bundled version back on the next run. Saving a
theme applies it immediately.

### Writing a theme

```css
@title:    My Theme;                      /* shown on the Themes page */
@desc:     One line about it;
@preview:  #FF101018 #FF202030 #FFFF2D6F; /* three swatch colours for the card */
@backdrop: clear;                         /* window material: clear | acrylic | mica | mica-alt |
                                             acrylic(#tint, tintOpacity, luminosity) */

@accent: #FFFF2D6F;                              /* variables, declared before use */
TextBlock { Foreground: #FFECECF6; }             /* every element of a type */
Grid#TransportBar { Background: #FF12121F; }     /* Type#Name */
#MainSidebar FontIcon { Foreground: @accent; }   /* descendant */
NavigationView > Grid { Background: #00000000; } /* direct child */
Grid#PaneRoot { Background: linear(165, #30FFFFFF, #10FFFFFF); CornerRadius: 24; }
Grid#PageRoot { Background: artwork(0.6); }      /* the playing song's cover */
```

**Values:** `#AARRGGBB` / `#RRGGBB` colours, `transparent`, `linear(angle, c1, c2, ...)` (CSS angles),
`radial(c1, c2, ...)`, `acrylic(#tint, tintOpacity, luminosity, #fallback)` for frosted glass,
`acrylic(artwork, tintOpacity, luminosity)` for glass tinted by the album cover, `artwork(opacity)` for the
cover itself, and anything XAML accepts for that property (`0,0,1,0` thickness, `12` corner radius,
`Collapsed`, font names...). Any property of an element can be set by name; later rules win.

**Useful elements:** `Grid#PageRoot` (the window),
`SplitView#RootSplitView > Grid > Grid#PaneRoot` (sidebar), `Grid#TransportBar` (player bar),
`NowPlayingControl#LCD` (now playing), `Frame#ContentFrame` (pages), `TextBlock#AppName`.

The Themes page previews read `@bg @pane @bar @card @text @accent` (and `@desktop` for glass themes);
`@icon` also tints the Themes row icon.

## Build from source

Needs Visual Studio 2022 (or Build Tools) with the **Desktop development with C++** workload, a Windows
10/11 SDK, and Apple Music installed from the Microsoft Store.

```powershell
.\build.ps1                          # Release build -> build\Release
.\build.ps1 -Run                     # build, then attach
.\build.ps1 -Debug                   # Debug build
.\build.ps1 -Clean                   # wipe build\ first
.\build.ps1 -Package -Version 0.1.0  # build and zip a release into dist\
```

There are no other dependencies. The C++/WinRT headers for WinUI 3 and for Apple Music's player API are
generated from the `.winmd` files inside your installed Apple Music, once per Apple Music version, into
`%LOCALAPPDATA%\OvertoneBuild` (a short path, because the generated paths exceed Windows' 260-character
limit inside deep folders). Windows keeps the loaded core until Apple Music closes, so close and reopen
Apple Music after rebuilding.

### Layout

| Path | What |
| --- | --- |
| `src/cli/main.cpp` | `overtone.exe`: start Apple Music and attach |
| `src/core/tap.cpp` | the core inside Apple Music: tree tracking, applying and clearing values, hot reload, commands |
| `src/core/theme.cpp` | theme parser and selector matching |
| `src/core/ui.cpp` | WinUI layer: brushes, glass, window backdrops, the Themes row and page, album-art brushes |
| `src/core/player.cpp` | Smart Shuffle, sleep timer and playback speed on Apple Music's player |
| `src/core/library.cpp` | reads the songs in your library through Apple Music's own library connection |
| `src/core/extras.cpp` | floating lyrics and the genre equalizer |
| `src/shared/overtone.h` | ids and names shared by both |
| `themes/` | the bundled themes |
| `build.ps1` | the whole build: environment, projection, compile, link, package |

## Troubleshooting

- **A theme looks half applied after an Apple Music update:** Apple may have renamed some elements; pick
  another theme until Overtone is updated. `Documents\Overtone\logs\core.log` lists every value that failed.
- **Apple Music won't open right after closing it (error 9039):** its library agent is still shutting down;
  wait a few seconds and try again.
- **Something looks stuck:** click **Turn off Overtone** in the Settings tab of the Themes page, or close
  Apple Music; Overtone unloads with it.

## Notes from building it

- Apple Music's sidebar is bound to Apple's own data, so nothing is inserted into it: a bottom margin on
  Apple's second row opens a gap and the Themes row is laid into it, copying Home's measured geometry.
- XAML Diagnostics unregisters a value's handle as soon as any `ClearProperty` removes it, even while other
  elements still use it. The core holds every value it creates and re-derives a handle before each set.
- Desktop acrylic turns solid whenever a window loses focus. The glass themes use their own backdrop
  configuration that always reports the window as active, or a fully transparent window (DWM blur-behind
  with an empty region, which gives per-pixel alpha) for `@backdrop: clear`.
- Album covers are addressed internally with an `amp-artwork-id://` scheme WinUI cannot load, so album-art
  brushes go through Apple Music's own image loader.

## License

[GPL-3.0](LICENSE)
