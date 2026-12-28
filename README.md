# Aorta

A bar for the top or bottom of your Windows 11 screen, written in [Blood](https://github.com/anomalyco/blood). The aorta is the artery that arches over the heart and that all others branch from; its name is Greek for what hangs above.

![The bar, with its home panel open](docs/bar.png)

Each pill grows into a panel when you click it:

- **Start:** your apps, and a search that finds them, the pages of Windows' settings, and the answer to a sum.
- **Apps:** what is pinned and what is open. Point at one to see its windows, right-click it for its menu.
- **Music:** what is playing, with its cover, a seek bar and the buttons.
- **Tray:** the icons of programs that run in the background. Clicks go on to the program.
- **Controls:** volume, also of each app, Wi-Fi networks to join, and Bluetooth devices with their battery; headphones and speakers connect from here.
- **Bell:** the notifications Windows keeps.
- **Home:** what you copied, a to-do list, a calendar with your plans (`lunch 13:00`, `gym tomorrow 7am`), a focus timer, memory and free space.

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

Right-click the bar for its **settings**: top or bottom, whether it hides by itself, what is in it and in what order, colours, the clock, keys. All of it applies at once.

| | |
|---|---|
| <kbd>Win</kbd>, <kbd>Ctrl</kbd>+<kbd>Esc</kbd> | Start |
| <kbd>Win</kbd>+<kbd>1</kbd> to <kbd>9</kbd> | that app in the bar; with <kbd>Shift</kbd> a new window |
| <kbd>Win</kbd>+<kbd>A</kbd>, <kbd>N</kbd>, <kbd>B</kbd> | controls, notifications, icons of background programs |
| <kbd>Win</kbd>+<kbd>V</kbd> | what you copied; <kbd>Enter</kbd> pastes it |
| drag an app | moves it along the row |
| drag a pill | moves it along the bar; the clock keeps the middle of the screen, unless you put it at an end. The tray moves by its arrow, the row of apps in the settings |
| right-click an app | its windows, pin, close |

The settings, pins, plans and the to-do list are text files in `%LOCALAPPDATA%\Aorta`. `AORTA_DATA` names another folder.

Aorta sends nothing anywhere. A Wi-Fi password goes to Windows, which keeps it; Aorta forgets it at once. Notifications are read from Windows to show them, and never stored. What you copy is kept in memory until Aorta ends, 60 things at most; only what you pin is saved, encrypted for your Windows account. What a password manager marks as secret is left out, and a switch under *Keys and mouse* turns the history off. To answer the Windows key it sees which keys are pressed; it keeps none of them, and the two keyboard switches on the same page turn that off.

## How it is made

| Folder | What is in it |
|---|---|
| `app/*.blood` | what you see, and what it does |
| `app/win/*.c` | the parts that talk to Windows: one thread each, asleep until Windows reports something |
| `patches` | our changes to Blood 0.0.25 |

## Licence

[GPL-3.0](LICENSE). Parts of it come from [Smooth](https://github.com/fursonek/smooth), and the patch changes files of Blood, which are under the MIT licence. [NOTICE.md](NOTICE.md) says which.
