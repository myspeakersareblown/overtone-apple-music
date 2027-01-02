<div align="center">

# Overtone

**Themes and extras for the Apple Music app on Windows.**

31 themes · see-through glass · floating lyrics · Discord status · equalizer · smart shuffle

[Install](#install) · [Features](#features) · [Make a theme](#make-your-own-theme) · [Releases](../../releases)

![Overtone — themes switching live](docs/images/demo.gif)


</div>

Overtone restyles the Microsoft Store version of Apple Music while it runs. Pick a theme from the new
**Themes** row in Apple Music's sidebar and the whole app changes instantly — no patching, no installer.

- **Reversible** — one click puts Apple Music back exactly as it was.
- **No account access, no telemetry** — it only restyles the window, on your PC.
- **Open source** (GPL-3.0) — read every line.

> Not affiliated with or endorsed by Apple. Apple Music updates can break it; use at your own risk.

## Themes

<table>
<tr>
<td align="center"><img src="docs/images/catppuccin.png" width="250"><br><sub><b>Catppuccin</b></sub></td>
<td align="center"><img src="docs/images/aurora.png" width="250"><br><sub><b>Aurora</b></sub></td>
<td align="center"><img src="docs/images/sakura.png" width="250"><br><sub><b>Sakura</b></sub></td>
</tr>
<tr>
<td align="center"><img src="docs/images/blood-moon.png" width="250"><br><sub><b>Blood Moon</b></sub></td>
<td align="center"><img src="docs/images/arctic.png" width="250"><br><sub><b>Arctic</b></sub></td>
<td align="center"><img src="docs/images/matrix.png" width="250"><br><sub><b>Matrix</b></sub></td>
</tr>
</table>

31 themes in all, most painted with soft layered light instead of one flat color — Catppuccin, Nord, Dracula, Tokyo Night, Rosé Pine, Gruvbox, Synthwave, Cyberpunk, OLED
Black, High Contrast and more — switched live from the **Themes** row in the sidebar. Want glass? Any theme can
be [made see-through](#make-your-own-theme).

## Install

1. Install [Apple Music](https://apps.microsoft.com/detail/9pfhdd62mxs1) from the Microsoft Store and open it once.
2. Download the zip from [Releases](../../releases) and unzip it anywhere.
3. Run `overtone.exe`. It opens Apple Music if needed.
4. Click **Themes** in Apple Music's sidebar and pick a theme.

To skip running it every time, turn on **Start with Apple Music** in Overtone's Settings: a tiny helper then starts
with Windows and loads Overtone whenever you open Apple Music.

To update, close Apple Music and run the new `overtone.exe` once. To turn Overtone off, use **Turn off Overtone** in
the Settings tab (and switch off **Start with Apple Music**, which also removes the helper from startup). Your themes
and settings live in `Documents\Overtone`. Updates refresh the built-in themes but leave the ones you've edited alone.

Windows SmartScreen may warn about the download because it isn't code-signed; the full source is here.

## Features

**Look**
- **31 themes** that switch instantly, covering the whole app: sidebar, pages, song rows, buttons, switches,
  sliders, pop-ups, the MiniPlayer, the fullscreen player and word-by-word lyrics.
- **See-through glass** — any theme can turn the window into frosted acrylic, tinted live by the album cover.
  None ship by default; it's one line in [your own theme](#make-your-own-theme).

**Listening**
- **Smart Shuffle**: a sparkle button next to shuffle that mixes Apple's own Autoplay picks into your queue
  every few songs, like Spotify's Smart Shuffle. A dot marks the added songs; turning it off removes them.
- **Floating lyrics**: an always-on-top window with the line being sung, each word glowing as it's sung. It also
  shows a small badge for Lossless, Hi-Res or Dolby Atmos tracks.
- **Discord status** (off by default): "Listening to" your song, with the artist, cover and progress.
  Covers are looked up by song and artist in Apple's public iTunes Search.
- **Equalizer**: a full 10-band equalizer with a preamp, live curve, bypass and your own saved presets. Start from
  Super Bass, V-Shape, Warm or Vocal Boost, or let it match each song's genre.
- **Music visualizer** (off by default): a small floating window that stays on top; drag it anywhere or resize it.
  Six styles (bars, falling peaks, mirror, LED blocks, wave, circle) and eight color sets, including your theme's
  color and the album cover's. It listens only to Apple Music, on your PC, and records nothing.
- **Moving colors** (off by default): your theme's colors drifting slowly behind the lyrics and Playing Next.
- **This song menu** in the player bar: add it to your library, download it, or save its synced lyrics as a `.lrc` file.
- **Playback problems explained**: when a song is stuck, Overtone says why and offers to skip it.
- **Playback settings and quick toggles**: Apple Music's own streaming quality, Dolby Atmos, crossfade length, Sound
  Enhancer strength, Sound Check, listening history, lyric translations, animated artwork and more, in one place.
- **Sleep timer** with a gentle fade-out, and **playback speed** from 0.75x to 1.5x.

All of it is in the **Equalizer** and **Settings** tabs of the Themes page, and every setting is remembered.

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

**Glass:** set `@backdrop: acrylic;` and paint elements with `acrylic(#tint, tintOpacity, luminosity)` to make
the window see-through and frosted. `artwork(opacity)` tints it with the playing cover.

**Values:** `#AARRGGBB` colours, `transparent`, `linear(angle, c1, c2, ...)`, `radial(c1, c2, ...)`,
`mesh(#base, #light x y width height, ...)` (soft lights over a background, in percent; more than one base colour
blends top to bottom), `acrylic(...)`, `artwork(opacity)`, and anything XAML accepts for the property (`12` corner radius,
`0,0,1,0` thickness, font names...). Later rules win.

**Useful elements:** `Grid#PageRoot` (window), `SplitView#RootSplitView > Grid > Grid#PaneRoot` (sidebar),
`Grid#TransportBar` (player bar), `NowPlayingControl#LCD` (now playing), `Frame#ContentFrame` (pages),
`MiniPlayerPage > Grid`, `FullScreenPlayerPage > Grid`, and `KaraokeLyricsLine` with `SungColor` and `UnsungColor`.

`@accent` also recolours switches, toggles and progress bars. The theme cards preview
`@bg @pane @bar @card @text @accent`.

</details>

**Made a theme you like?** Open a pull request or post it in [Discussions](../../discussions) — good ones get
added to the gallery.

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
.\build.ps1 -Package -Version 1.0.0  # build and zip a release into dist\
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
