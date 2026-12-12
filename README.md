<div align="center">

# Overtone

**Themes and extras for the Apple Music app on Windows.**

34 themes · see-through glass · floating lyrics · Discord status · genre EQ · sleep timer

</div>

Overtone restyles the Microsoft Store version of Apple Music while it runs. Pick a theme from the new
**Themes** row in Apple Music's sidebar and the whole app changes instantly. Nothing is installed or patched,
and one click puts Apple Music back exactly as it was.

> Not affiliated with or endorsed by Apple. Apple Music updates can break it; use at your own risk.

## Install

1. Install [Apple Music](https://apps.microsoft.com/detail/9pfhdd62mxs1) from the Microsoft Store and open it once.
2. Download the zip from [Releases](../../releases) and unzip it anywhere.
3. Run `overtone.exe`. It opens Apple Music if needed.
4. Click **Themes** in Apple Music's sidebar and pick a theme.

Run `overtone.exe` again each time you open Apple Music. To turn it off, use **Turn off Overtone** in the
Settings tab. Your themes and settings live in `Documents\Overtone`.

Windows SmartScreen may warn about the download because it isn't code-signed; the full source is here.

## Features

**Look**
- **34 themes** that switch instantly: Catppuccin, Nord, Dracula, Tokyo Night, Rosé Pine, Gruvbox, Synthwave,
  Cyberpunk, OLED Black, High Contrast and more.
- **Liquid Glass** themes make the window see-through, with frosted panes tinted by the album cover.
- Everything follows the theme: sidebar, pages, song rows, buttons, switches, sliders and pop-ups.

**Listening**
- **Floating lyrics**: an always-on-top window with the line being sung, each word glowing as it's sung.
- **Discord status** (off by default): "Listening to Apple Music" with the song, artist, cover and progress.
  Covers are looked up by song and artist in Apple's public iTunes Search.
- **Genre EQ**: the equalizer switches to a preset that suits each song's genre.
- **Sleep timer** with a gentle fade-out, and **playback speed** from 0.75x to 1.5x.
- **Smart Shuffle**: a sparkle button next to shuffle. Mixing in songs from your library is paused for now.

All of it is in the **Settings** tab of the Themes page, and every setting is remembered.

## Make your own theme

Themes are `.css` files in `Documents\Overtone\themes`. Copy one, change the colours and save: Apple Music
updates the moment you do. Delete a bundled file to get the original back on the next run.

<details>
<summary>Theme syntax</summary>

```css
@title:    My Theme;                      /* shown on the Themes page */
@desc:     One line about it;
@preview:  #FF101018 #FF202030 #FFFF2D6F; /* three swatch colours for the card */
@backdrop: clear;                         /* clear | acrylic | mica | mica-alt */

@accent: #FFFF2D6F;                              /* variables, declared before use */
TextBlock { Foreground: #FFECECF6; }             /* every element of a type */
Grid#TransportBar { Background: #FF12121F; }     /* Type#Name */
#MainSidebar FontIcon { Foreground: @accent; }   /* descendant */
Grid#PaneRoot { Background: linear(165, #30FFFFFF, #10FFFFFF); CornerRadius: 24; }
Grid#PageRoot { Background: artwork(0.6); }      /* the playing song's cover */
```

**Values:** `#AARRGGBB` colours, `transparent`, `linear(angle, c1, c2, ...)`, `radial(c1, c2, ...)`,
`acrylic(#tint, tintOpacity, luminosity)` for frosted glass, `artwork(opacity)` for the cover, and anything
XAML accepts for the property (`12` corner radius, `0,0,1,0` thickness, font names...). Later rules win.

**Useful elements:** `Grid#PageRoot` (window), `SplitView#RootSplitView > Grid > Grid#PaneRoot` (sidebar),
`Grid#TransportBar` (player bar), `NowPlayingControl#LCD` (now playing), `Frame#ContentFrame` (pages).

`@accent` also recolours switches, toggles and progress bars. The theme cards preview
`@bg @pane @bar @card @text @accent`.

</details>

## How it works

Instead of patching Apple Music, Overtone uses **XAML Diagnostics**, the Windows interface behind Visual
Studio's Live Visual Tree. It loads into Apple Music's UI and sets properties on its elements as they appear,
so most Apple Music updates don't break it. Turning it off clears every value it set.

<details>
<summary>Build from source</summary>

Needs Visual Studio 2022 (or Build Tools) with **Desktop development with C++**, a Windows SDK, and Apple
Music installed.

```powershell
.\build.ps1                          # build -> build\Release
.\build.ps1 -Run                     # build, then attach
.\build.ps1 -Package -Version 0.2.2  # build and zip a release into dist\
```

The WinUI and Apple Music API headers are generated from your installed Apple Music, once per version.
Close and reopen Apple Music after rebuilding.

</details>

## Troubleshooting

- **A theme looks half applied after an Apple Music update:** pick another theme until Overtone is updated;
  `Documents\Overtone\logs\core.log` lists what failed.
- **Apple Music won't open right after closing it:** wait a few seconds and try again.
- **Something looks stuck:** click **Turn off Overtone**, or close Apple Music.

## License

[GPL-3.0](LICENSE)
