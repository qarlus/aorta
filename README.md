# Valance

A bar for the top of your Windows 11 screen, written in [Blood](https://github.com/anomalyco/blood). A valance is the strip of fabric across the top of a window.

![The bar, with its home panel open](docs/bar.png)

Each pill grows into a panel when you click it:

- **Start:** your apps, and a search that lists them as you type.
- **Apps:** what is pinned and what is open. Right-click one for its menu.
- **Music:** what is playing, with its cover, a seek bar and the buttons.
- **Tray:** the icons of programs that run in the background. Clicks go on to the program.
- **Controls:** volume and network.
- **Bell:** the notifications Windows keeps.
- **Home:** the time, a focus timer, a to-do list, memory, free space and the calendar.

It can also take the place of the Windows taskbar: right-click Start and choose **Replace the Windows taskbar**. The taskbar comes back when you quit the bar.

It is small and quick: a program of 1.7 MB that uses about 11 MB of memory of its own at rest, and draws on the processor instead of the graphics card.

## State

Early. So far it has only run on one PC, with one screen. There is no download yet, so you build it yourself.

## Build

You need Windows 11 (x64) and:

- [Blood](https://github.com/anomalyco/blood) 0.0.25
- [LLVM](https://github.com/llvm/llvm-project/releases) 23, for `clang`, and the Windows SDK with the Visual C++ build tools
- Git and PowerShell 7

```powershell
tools\build.ps1
target\Valance.exe
```

The first build fetches Blood's source into `target`, because the bar needs changes to Blood's Windows UI and runtime that aren't in Blood itself. They are in [`patches`](patches).

## Use

- Right-click Start for the menu: replace the taskbar, start with Windows, quit.
- `Valance.exe --bottom` puts the bar at the bottom of the screen.
- Settings and the to-do list are text files in `%LOCALAPPDATA%\Valance`. `VALANCE_DATA` names another folder.

Valance sends nothing anywhere. Notifications are read from Windows to show them, and never stored.

## How it is made

| Folder | What is in it |
|---|---|
| `app/*.blood` | what you see, and what it does |
| `app/win/*.c` | the parts that talk to Windows: one thread each, asleep until Windows reports something |
| `patches` | our changes to Blood 0.0.25 |

## Licence

[GPL-3.0](LICENSE). Parts of it come from [Smooth](https://github.com/fursonek/smooth), and the patch changes files of Blood, which are under the MIT licence. [NOTICE.md](NOTICE.md) says which.
