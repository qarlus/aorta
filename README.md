# Aorta

A bar for the top or bottom of your Windows 11 screen, written in [Blood](https://github.com/anomalyco/blood). The aorta is the artery that arches over the heart and that all others branch from; its name is Greek for what hangs above.

![The bar, with its home panel open](docs/bar.png)

Each pill grows into a panel when you click it:

- **Start:** your apps, and a search that finds them, your files, the pages of Windows' settings, and the answer to a sum. Files come from Windows' own search index, so only from the folders it covers; the small folder beside one shows it where it is.
- **Apps:** what is pinned and what is open. Point at one to see its windows, click it to bring it to the front or, if it is there, to put it away, right-click it for its menu.
- **Music:** what is playing, with its cover, a seek bar and the buttons.
- **Tray:** the icons of programs that run in the background. Clicks go on to the program.
- **Clock:** the calendar with your plans (`lunch 13:00`, `gym tomorrow 7am`). For a moment after you turn the volume it shows how loud it is. Beside it are small signs; each opens a panel of its own, the arrow opens all controls.
  - *Tailscale:* switch it on and off, see who is online, copy an address.
  - *Servers:* those of your Tailscale network and `.ssh/config`, and your [boxd](https://boxd.sh) machines. Click one to see its CPU, memory, disk and network live, or the button beside it for a terminal.
  - *Network:* the cable, and Wi-Fi networks to join. With location switched off, Windows only tells of the saved ones; "All networks" opens its own list.
  - *Sound:* where it plays, with the other devices a click away, and how loud, also of each app. A click on an app's icon mutes it. An Arctis Nova Pro Wireless, whose volume Windows can't change, is turned at its base station over USB, by the slider and by the volume keys; it needs no SteelSeries program.
  - Bluetooth devices with their battery are behind the arrow; headphones and speakers connect from there.
- **Home:** behind the greeting: what you copied, a to-do list, a focus timer, memory and free space. The notifications Windows keeps are its second tab; a bell in the pill counts them and opens it. The cog beside the tabs leads to the bar's settings.

While it runs, the Windows taskbar is out of the way. It comes back as soon as the bar ends, also after a crash: a second, tiny process sees to that.

It is small and quick: a program of 1.9 MB that uses about 11 MB of memory of its own at rest, and draws on the processor instead of the graphics card.

## State

Early. So far it has only run on one PC, with one screen. There is no download yet, so you build it yourself.

## Build

You need Windows 11 (x64) and:

- [Blood](https://github.com/anomalyco/blood) 0.0.25
- [LLVM](https://github.com/llvm/llvm-project/releases) 23, for `clang`, and the Windows SDK with the Visual C++ build tools
- Git and PowerShell 7

```powershell
tools\build.ps1
target\Aorta.exe
```

The first build fetches Blood's source into `target`, because the bar needs changes to Blood's Windows UI and runtime that aren't in Blood itself. They are in [`patches`](patches).

## Use

Its **settings** are behind the cog in Home, or a right-click on the bar: top or bottom, whether it hides by itself, what is in it and in what order, colours, the clock, keys. All of it applies at once.

| | |
|---|---|
| <kbd>Win</kbd>, <kbd>Ctrl</kbd>+<kbd>Esc</kbd> | Start |
| <kbd>Win</kbd>+<kbd>1</kbd> to <kbd>9</kbd> | that app in the bar; with <kbd>Shift</kbd> a new window |
| <kbd>Win</kbd>+<kbd>A</kbd>, <kbd>N</kbd>, <kbd>B</kbd> | controls, notifications, icons of background programs |
| <kbd>Win</kbd>+<kbd>V</kbd> | what you copied; <kbd>Enter</kbd> pastes it |
| drag an app | moves it along the row |
| drag a pill | moves it along the bar; Home keeps the middle of the screen, unless you put it at an end. The tray moves by its arrow, the row of apps in the settings |
| right-click an app | its windows, pin, close |

The settings, pins, plans and the to-do list are text files in `%LOCALAPPDATA%\Aorta`. `AORTA_DATA` names another folder.

Who signs in to which server is in `servers.toml` in the same folder. Aorta fills it in from the `ssh` commands in your PowerShell and Git Bash history, looks at nothing else there, and never changes what the file already says. Keys and passphrases stay with `ssh`; with Git installed, its key agent remembers an unlocked key until you sign out of Windows.

The page of a server signs in with `ssh` and your key, runs a few commands that only read (`/proc`, `df`, `ps`), and hangs up when you leave the page. It needs a Linux server and a key that is unlocked; nothing is installed there. Machines of boxd are never asked, because that would wake them: their page shows what boxd says.

*Start with Windows*, under *About*, makes a task in the Windows Task Scheduler that runs when you sign in. Programs that start the usual way wait for each other, and a bar can't be the last of twenty.

Aorta itself sends nothing anywhere. Tailscale is asked on this PC; the list of boxd machines comes from the `boxd` program, which asks its service, and only while the servers are on screen. A Wi-Fi password goes to Windows, which keeps it; Aorta forgets it at once. Notifications are read from Windows to show them, and never stored. What you copy is kept in memory until Aorta ends, 60 things at most; only what you pin is saved, encrypted for your Windows account. What a password manager marks as secret is left out, and a switch under *Keys and mouse* turns the history off. To answer the Windows key it sees which keys are pressed; it keeps none of them, and the two keyboard switches on the same page turn that off.

## How it is made

| Folder | What is in it |
|---|---|
| `app/*.blood` | what you see, and what it does |
| `app/servers.blood`, `vitals.blood`, `find.blood`, `prefs.blood`, `sums.blood`, `dial.blood` | what the bar works out by itself; `tools\test.ps1` tests these in seconds |
| `app/win/*.c` | the parts that talk to Windows: one thread each, asleep until Windows reports something. They fetch, Blood decides what it means |
| `patches` | our changes to Blood 0.0.25 |

## Licence

[GPL-3.0](LICENSE). Parts of it come from [Smooth](https://github.com/fursonek/smooth), and the patch changes files of Blood, which are under the MIT licence. [NOTICE.md](NOTICE.md) says which.
