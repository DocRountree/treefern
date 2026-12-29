<div align="center">

<img src="packaging/treefern.svg" width="120" alt="TreeFern icon">

# TreeFern

**A lightweight, free and open-source editor for cladograms.**

[![Build](https://github.com/DocRountree/treefern/actions/workflows/build.yml/badge.svg)](https://github.com/DocRountree/treefern/actions/workflows/build.yml)
[![Latest release](https://img.shields.io/github/v/release/DocRountree/treefern)](https://github.com/DocRountree/treefern/releases/latest)
[![License](https://img.shields.io/github/license/DocRountree/treefern)](LICENSE)
[![Platforms](https://img.shields.io/badge/platforms-Windows%20%7C%20Linux-informational)](#download)

[![Download for Windows](https://img.shields.io/badge/Download-Windows-0078D6?style=for-the-badge)](https://github.com/DocRountree/treefern/releases/latest/download/TreeFern-Setup.exe)
[![Download for Linux](https://img.shields.io/badge/Download-Linux-E95420?style=for-the-badge&logo=linux&logoColor=white)](https://github.com/DocRountree/treefern/releases/latest/download/TreeFern-x86_64.AppImage)
[![Open in your browser](https://img.shields.io/badge/Open-in%20your%20browser-3a5ca0?style=for-the-badge)](https://docrountree.github.io/treefern/)

<img width="860" alt="TreeFern showing the whole Tree of life" src="docs/screenshot-cover.png">

</div>

TreeFern is written in C++ with Qt 6. Cladograms are stored as plain JSON files: every edit is saved immediately, and changes made to the file by other programs are picked up live.

You can also [use TreeFern in your browser](https://docrountree.github.io/treefern/), on desktop or phone, with no install. The web version opens the same JSON files, includes the sample trees, and supports editing by mouse, keyboard or touch. Files can be dropped onto the page, recently opened files are listed in the File menu, and once the site is installed as an app (from the browser's install button) it can open .json files from your file manager.

## Contents

- [Features](#features)
- [Download](#download)
- [Building from source](#building-from-source)
- [Usage](#usage)
- [File format](#file-format)
- [Screenshots](#screenshots)
- [License](#license)

## Features

- **Four layouts** (Ctrl+1 to Ctrl+4 on the desktop, 1 to 4 on the web)
  - **Standard**: a tapered branching tree in which heavier daughter clades curve away from their mother clade, inspired by the [OneZoom](https://www.onezoom.org/) viewer. Spread, shrink and curl can be adjusted from the keyboard.
  - **Disks**: nested circle packing, with each daughter clade drawn as a disk inside its mother clade.
  - **Rectangular cladogram**: the right-angled tree of journal figures, with the tips aligned in a column and labelled beside it, and clade names placed along their branches.
  - **Circular cladogram**: the same tree around a circle, with the root at the center and the tip labels radiating outward.
- **Family trees**: make and edit family trees with two parents per person, on one page that opens up as you zoom in. See [Genealogy view](#genealogy-view).
- **Editing**: add daughter clades, rename clades and attach free-form notes to them, collapse or expand subtrees, delete subtrees, and move a subtree to a new mother clade with cut and paste.
- **Pictures in the notes**: drag pictures onto a clade, the side panel or the Edit box. They are kept in the cladogram file, scaled to at most 1200 px.
- **Autosave and live sync**: each change is written to disk atomically, and the file is reloaded automatically if another program modifies it.
- **Search and navigation**: find clades by name from the side panel, follow the trail of mother clades above the selection, and move around the tree entirely by keyboard or entirely by mouse.
- **Export**: save the current view or the whole tree as a PNG image (at 1x, 2x or 4x resolution) or a scalable SVG, optionally with a transparent background, or copy it to the clipboard.
- **Command palette**: Ctrl+K finds any command by typing part of its name.
- **Dark and light themes.**
- **Remembered preferences**: layout, theme and recently opened files persist between sessions.

## Download

Prebuilt packages are attached to each [release](https://github.com/DocRountree/treefern/releases/latest).

| Platform | File | Notes |
|---|---|---|
| Windows 10/11 (64-bit) | [`TreeFern-Setup.exe`](https://github.com/DocRountree/treefern/releases/latest/download/TreeFern-Setup.exe) | Installer. Installs for the current user and does not require administrator rights. |
| Windows 10/11 (64-bit) | [`treefern-windows.zip`](https://github.com/DocRountree/treefern/releases/latest/download/treefern-windows.zip) | Portable version. Unzip and run `treefern.exe`. |
| Linux (x86-64) | [`TreeFern-x86_64.AppImage`](https://github.com/DocRountree/treefern/releases/latest/download/TreeFern-x86_64.AppImage) | Single self-contained file. Requires glibc 2.35 or newer (Ubuntu 22.04, Debian 12, Fedora 36 or later). |
| All | [`TreeFern-samples.zip`](https://github.com/DocRountree/treefern/releases/latest/download/TreeFern-samples.zip) | Sample cladograms. The Windows packages already include them next to `treefern.exe`. |

**Windows:** the installer is not code-signed, so Windows SmartScreen may show "Windows protected your PC". Click **More info**, then **Run anyway**.

**Linux:** make the AppImage executable,

```sh
chmod +x TreeFern-x86_64.AppImage
```

then run it:

```sh
./TreeFern-x86_64.AppImage
```

macOS packages are not yet supported; macOS users can build from source.

## Building from source

### Requirements

- A C++17 compiler (GCC, Clang or MSVC)
- CMake 3.16 or newer
- Qt 6 with the Widgets and Svg modules

Installing the dependencies:

| System | Command |
|---|---|
| Debian, Ubuntu, Mint | `sudo apt install build-essential cmake qt6-base-dev qt6-svg-dev` |
| Fedora | `sudo dnf install gcc-c++ cmake qt6-qtbase-devel qt6-qtsvg-devel` |
| Arch, Manjaro | `sudo pacman -S base-devel cmake qt6-base qt6-svg` |
| openSUSE | `sudo zypper install gcc-c++ cmake qt6-base-devel qt6-svg-devel` |
| macOS (Homebrew) | `brew install cmake qt` |
| Windows | Install Qt 6 with the [Qt Online Installer](https://www.qt.io/download-qt-installer) and CMake, or use [vcpkg](https://vcpkg.io/). |

### Build

```sh
git clone https://github.com/DocRountree/treefern.git
cd treefern
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

The program is a single source file, so downloading just `main.cpp` and `CMakeLists.txt` into one directory and running the last two commands also works.

## Usage

Start TreeFern from your application menu, by double-clicking the executable, or from a terminal:

```sh
./build/treefern                 # reopen the last file, or show the start prompt
./build/treefern cladogram.json  # open a file, creating it from the sample tree if it does not exist
```

Typical workflow:

1. Click a clade to select it. Its name, position in the tree and notes appear in the side panel.
2. Press **F** to focus the camera on the clade's node.
3. Press the **up arrow** key to select the daughter clade, or the **down arrow** to select the mother clade.
4. Press **A** or **D** to add a daughter clade, **S** to add a sister clade, or **E** to edit the clade's name and notes. While adding, press **Enter** to add the clade, **Shift+Enter** to add it and start a daughter of it, or **Shift+Tab** to add it and start a sister. **Tab** moves to the info box.
5. To move a subtree, select it and press **X**, then select the new mother clade and press **V**.
6. Press **K** to colour the clade and everything inside it.
7. Press **Ctrl+Z** to undo any mistake.

Press **Ctrl+K** to find any other command by name.

There is no save command: every change is written to the file as soon as it is made. Use **File > Save As** to continue editing under a new file name.

Sample cladograms are in the [`samples`](samples) directory.

### Sharing a tree to view

`view.html` is a view-only page: it shows one tree, with search, notes, pictures and the four layouts, and has no editing commands. Name the file in the link:

- `https://docrountree.github.io/treefern/view.html?file=life` shows `samples/life.json`.
- Add `&layout=disks`, `rectangular` or `circular` to start in another layout.

To publish a tree for viewing only, put its JSON file in a `trees` directory at the top of the repository. It opens by name in the same way and is not listed in the editor's Samples menu. It is still public, like everything else in the repository.

### Genealogy view

Family trees, where a person can have two parents, have a view of their own. The desktop app makes and edits them; the web version only shows them.

- **On the desktop**, choose *File › New family tree…* (`Ctrl+Shift+N`) to start one, or open a family file as you would a cladogram. It opens in its own window, and is reloaded when another program changes the file. [`samples/darwin-wedgwood.json`](samples/darwin-wedgwood.json) is one to try.
- **On the web**, [`family.html`](https://docrountree.github.io/treefern/family.html) shows a family file kept in `trees`: `family.html?file=name` opens `trees/name.json`. (The older address, `beta.html`, leads there too, and `view.html?file=name` goes there by itself for family files.)

The arrangement is inspired by [ZoomPast](https://www.zoompast.com/about); the code and drawing are TreeFern's own.

- A couple is side by side, with an M where a marriage is recorded. Their children hang from a bar below them, and each person's parents are a smaller couple above.
- Brothers and sisters are in a grid on the outer side. Other partners are beside a person.
- A faded circle has more family inside. Select it, or zoom in, to open it.
- **Redraw from here** puts the selected person at the centre. The panel shows how they are related to the person at the centre.
- On the desktop, **Ctrl+F** searches, **Home** fits the tree, **Alt+Left** goes back and **Ctrl+R** redraws from the selected person.

To edit a family tree on the desktop, select someone and use the buttons beside the chart, the *Person* menu, a right click, or these keys:

| Key | Action |
| --- | --- |
| `A` / `S` | Add a child / a sibling |
| `P` / `W` | Add a partner / a parent |
| `E` or double-click | Edit the name, dates, colour, notes, relationships, sources and pictures |
| `Del` | Delete the person |
| `Ctrl+Z` / `Ctrl+Y` | Undo / redo |

- When you add a relative, *Who* can also be someone already in the tree, so that two branches can be joined.
- *Person › Remove a link…* separates two people without deleting either.
- *Person › Open the tree on them* sets whose tree it is; *Edit › Title and notes of the tree…* names it.
- Every change is saved to the file at once. Anything in the file that TreeFern does not know about is kept.

## File format

A cladogram is a JSON object with the id of the root clade and a flat list of clades. Every clade except the root names its mother clade in `parent`.

```json
{
  "root": "a1",
  "nodes": [
    { "id": "a1", "name": "Root Clade", "info": "The big clade.", "collapsed": false },
    { "id": "b2", "parent": "a1", "name": "Daughter Clade 1", "info": "One of the little clades.", "collapsed": false },
    { "id": "c3", "parent": "a1", "name": "Daughter Clade 2", "info": "Another little clade.", "collapsed": true }
  ]
}
```

| Field | Type | Description |
|---|---|---|
| `id` | string | Unique identifier for the clade |
| `parent` | string | Id of the mother clade; omitted for the root |
| `name` | string | Display name |
| `info` | string | Free-form notes, shown in the side panel |
| `collapsed` | boolean | Whether the clade's descendants are hidden |
| `title` | string | Optional, at the top level: the name the web app's Samples menu shows for a file in `samples/` (otherwise the root clade's name) |
| `images` | array of strings | Optional pictures for the notes, as PNG or JPEG data URLs (`data:image/jpeg;base64,…`) |
| `color` | string | Optional color as `"#rrggbb"`, inherited by the clade's descendants; omitted when the clade uses its mother clade's colour |

Because the format is plain JSON, files can be generated or edited by scripts and other tools while TreeFern is open; it reloads them automatically. Clades whose parent chain does not reach the root are ignored when a file is loaded.

### Family files

A family file has a `focus` id (whose tree it is), an optional `title`, a list of `people` (`id`, `name`, `info`, and optional `dates`, `color`, `images` and `sources`, each source with a `title` and `url`, and optionally a `note` and the number of the `image` that shows it, counted from 0) and a list of `families`:

```json
{ "parents": ["a", "b"], "children": ["c", "d"], "kind": "Married" }
```

A family can have `"step": true`. `"likely": { "b": ["c"] }` marks a parent who is probable but not recorded. A person with `"group": true` is a set of grandchildren whose own parents are not known. With an `about` note on the whole family, the tree opens on that note. This format is newer than the cladogram format and may still change.

## Screenshots

<p align="center">
  <img width="720" alt="Zooming from Proto-Indo-European into German" src="docs/zoom-german.gif">
  <br>
  <em>Zooming from Proto-Indo-European into German in <code>samples/indo-european.json</code></em>
</p>

<table>
  <tr>
    <td width="50%"><img alt="Standard layout" src="docs/screenshot-standard.png"></td>
    <td width="50%"><img alt="Disks layout" src="docs/screenshot-disks.png"></td>
  </tr>
  <tr>
    <td align="center"><em>Standard layout</em></td>
    <td align="center"><em>Disks layout</em></td>
  </tr>
  <tr>
    <td width="50%"><img alt="Rectangular cladogram layout" src="docs/screenshot-rectangular.png"></td>
    <td width="50%"><img alt="Circular cladogram layout" src="docs/screenshot-circular.png"></td>
  </tr>
  <tr>
    <td align="center"><em>Rectangular cladogram layout</em></td>
    <td align="center"><em>Circular cladogram layout</em></td>
  </tr>
  <tr>
    <td colspan="2" align="center"><img width="75%" alt="Genealogy view" src="docs/screenshot-genealogy.png"></td>
  </tr>
  <tr>
    <td colspan="2" align="center"><em>Genealogy view: <code>samples/darwin-wedgwood.json</code></em></td>
  </tr>
  <tr>
    <td colspan="2" align="center"><img width="50%" alt="Light mode" src="docs/screenshot-light.png"></td>
  </tr>
  <tr>
    <td colspan="2" align="center"><em>Light mode</em></td>
  </tr>
</table>

## License

TreeFern is free software, distributed under the terms of the [GNU General Public License, version 3](https://www.gnu.org/licenses/gpl-3.0.html). See [LICENSE](LICENSE) for the full text.

TreeFern uses the [Qt](https://www.qt.io/) toolkit, which is available under the GNU GPL and LGPL. The Windows and Linux packages include unmodified Qt libraries.
