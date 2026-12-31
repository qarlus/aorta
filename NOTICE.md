# Where parts of Aorta come from

## Smooth

These files follow the rules, and some of the code, of [Smooth](https://github.com/fursonek/smooth) by fursonek and contributors, under the GNU GPL version 3. They were rewritten from Rust to C and changed in December 2026.

| File | From |
|---|---|
| `app/win/apps_win.c`, `app/find.blood` | `crates/platform/src/wins.rs`, `crates/platform/src/apps.rs`, `crates/core/src/tasks.rs` |
| `app/removal.blood` | `crates/core/src/removal.rs` |
| `app/win/clips_win.c` | `crates/platform/src/clipboard.rs` |
| `app/win/desk_win.c` | `crates/platform/src/taskbar.rs`, `crates/shell/src/guard.rs` |
| `app/win/far_win.c`, `app/servers.blood` | `crates/platform/src/machines.rs`, `crates/core/src/machines.rs`, `crates/core/src/logins.rs`, `crates/core/src/clouds.rs` |
| `app/win/files_win.c` (recent files) | `crates/platform/src/apps.rs` |
| `app/win/keys_win.c` | `crates/platform/src/keys.rs` |
| `app/win/net_win.c` | `crates/platform/src/net.rs` |
| `app/win/notes_win.c` | `crates/platform/src/notify.rs`, `crates/platform/src/sqlite.rs`, `crates/core/src/toast.rs` (its words are read in `app/toast.blood`) |
| `app/win/tray_win.c` | `crates/platform/src/tray.rs` |

The weather (`app/weather.blood`, `app/sky.blood`) follows its `feeds.rs` and `views/widgets.rs`. The home panel (`app/home.blood`) and the window previews (`app/win/peek_win.c`) follow its `views/home.rs` and `thumbs.rs`.

## Pilune

These follow the rules, and some of the code, of [Pilune](https://github.com/JunnDung/pilune) by JunnDung and contributors, under the GNU GPL version 3. They were rewritten from Rust to Blood and C and changed in December 2026.

| File | From |
|---|---|
| `app/news.blood` | `crates/core/src/pill.rs` |
| `app/toast.blood`, `app/win/notes_win.c` (answers and buttons) | `crates/platform/src/notices/toast.rs` |
| `app/win/voice_win.c` | `crates/platform/src/status.rs` |
| `app/win/hush_win.c` | `crates/platform/src/control/power.rs` |
| `app/switch.blood`, `app/win/switch_win.c`, `app/win/keys_win.c` (Alt+Tab) | `crates/core/src/switch.rs`, `crates/platform/src/keys.rs` |

## The Arctis base station

What the messages in `app/dial.blood` mean was worked out and published by [nova-chatmix-linux](https://git.dymstro.nl/Dymstro/nova-chatmix-linux) and [GGWP](https://github.com/hughes/GGWP). None of their code is used.

## The logos of the AI tools

The outlines in `app/usage.blood` are made from [LobeHub's icons](https://github.com/lobehub/lobe-icons), Copyright (c) 2023 LobeHub, under the MIT licence, whose text is below. T3 Code's is made from the one in [T3 Code](https://github.com/pingdotgg/t3code), Copyright (c) 2026 T3 Tools Inc., under the same licence. Those of Bitwarden and Proton are made from [Simple Icons](https://github.com/simple-icons/simple-icons), which are in the public domain (CC0 1.0). The logos belong to their companies.

## Blood

`patches/blood-0.0.28.patch` changes files of [Blood](https://github.com/anomalyco/blood), and a built `Aorta.exe` contains Blood's runtime, standard library and UI. Blood is under this licence:

```
MIT License

Copyright (c) 2026 Anomaly

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
