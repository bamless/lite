# lite
![screenshot](doc/screenshot.png)

A lightweight text editor written in Lua — fork of
[rxi/lite](https://github.com/rxi/lite).

This fork keeps lite's spirit: the editor is written in Lua on top of a small,
simple C core. It aims to make lite a smooth daily driver: rendering that keeps
up with high refresh rate displays, better text rendering, and a handful of
UI features that upstream leaves to plugins.

* **[Get started](doc/usage.md)** — A quick overview on how to get started
* **[Get plugins](https://github.com/rxi/lite-plugins)** — Add additional
  functionality
* **[Get color themes](https://github.com/rxi/lite-colors)** — Add additional
  color themes

## What's different from lite

**Rendering**
* Lua and rendering run on separate threads: Lua records a frame while the
  previous one is drawn.
* Vsync, with the refresh rate and display scale detected automatically.
* Only changed regions are redrawn, and frames where nothing changed aren't
  presented at all: an idle editor does no drawing.
* [LuaJIT](https://luajit.org) instead of the stock Lua interpreter.

**Text**
* Glyphs are rasterized on demand into a shared glyph cache.
* Kerning and fractional advances for proportional fonts; glyphs are placed at
  fractional pixel  (most visible in **Markdown** previews, see
  `Plugins and languages`).
* Font collections (`.ttc`) are supported.

**UI**
* Reworked tab bar: variable width tabs, tooltips and per-pane view history.
* Horizontal scrolling and scrollbars, improved scrollbar behaviour.
* Right click context menus, including in the tree view.
* Framerate independent animations.

**Plugins and languages**
* `markdownview`: a Markdown preview, with support for remote images.
* An improved tree view.
* Syntax highlighting for Rust and [J\*](https://github.com/bamless/jstar),
  and capture groups in syntax patterns.

**Defaults**
* Emacs-style keybindings (see below) and 4-space indentation.

## Keybindings
The default keybindings differ from upstream lite. The most important ones:

| Shortcut       | Command                        |
|----------------|--------------------------------|
| `ctrl+shift+p` | Command palette                |
| `ctrl+alt+p`   | Find a file in the project     |
| `ctrl+shift+o` | Open a project in a new window |
| `ctrl+x`       | Close the current view         |
| `ctrl+p/n`     | Previous / next line or item   |

The full list is in [`data/core/keymap.lua`](data/core/keymap.lua).

## Overview
lite is a lightweight text editor written mostly in Lua — it aims to provide
something practical, pretty, *small* and fast, implemented as simply as
possible; easy to modify and extend, or to use without doing either.

## Customization
Additional functionality can be added through plugins which are available from
the [plugins repository](https://github.com/rxi/lite-plugins); additional color
themes can be found in the [colors repository](https://github.com/rxi/lite-colors).
Note that upstream plugins and themes were written for rxi/lite, and some may
need small changes to work with this fork.

The editor can be customized by making changes to the
[user module](data/user/init.lua).

## Building
lite builds with CMake. It needs SDL2 and libcurl. LuaJIT is bundled in
`lib/LuaJIT` and built along with the editor.

```sh
cmake -B build
cmake --build build
./build/lite
```

The build type picks the optimization level:

- `RelWithDebInfo` (default): `-O3`, asserts enabled
- `Release`: `-O3`, defines `NDEBUG`, no debug info
- `Debug`: `-O0`, for stepping through with a debugger

Options, set with `-D<option>=ON|OFF`:

- `LITE_NATIVE` (ON): tune for the build machine (`-march=native`). Turn it
  off for builds meant to run on other machines.
- `LITE_DEV` (OFF): developer tooling, e.g. `core:dump-glyph-cache`.

For example, `cmake -B build -DCMAKE_BUILD_TYPE=Release -DLITE_NATIVE=OFF`.
`compile_commands.json` is generated in the build directory and linked into
the project root.

`build/lite` reads `data/` straight from the source tree, so its user module
and plugins are the ones in `data/`. To install lite with a desktop entry and
icon, run:

```sh
cmake --install build --prefix ~/.local   # or --prefix /usr/local, as root
```

An installed lite keeps its user module and plugins in `~/.config/lite`
instead; see [usage](doc/usage.md#user-module).

To cross compile for Windows with MinGW, pass the toolchain file:

```sh
cmake -B build-windows -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake
cmake --build build-windows
```

`./build_release.sh` builds portable Linux and Windows release binaries and
packages them with their DLLs into `lite.zip`.

On Linux lite detaches from the terminal it was started from. Run with
`lite --foreground` to keep it attached.

## Contributing
This is a personal fork, and it does add features to the core. Bug reports
and patches are welcome. For upstream lite, see
[rxi/lite](https://github.com/rxi/lite).

## License
This project is free software; you can redistribute it and/or modify it under
the terms of the MIT license. See [LICENSE](LICENSE) for details.
