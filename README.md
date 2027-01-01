# Aorta

A bar for the top or bottom of your Windows 11 screen, written in [Blood](https://github.com/anomalyco/blood). The aorta is the artery that arches over the heart and that all others branch from; its name is Greek for what hangs above.

![The bar, with its home panel open](docs/bar.png)

Click a pill and its panel runs out of it, like something thick, and gathers below:

- **Start:** your pinned apps as tiles, the files you had open lately, and all apps from A to Z with letters to jump to. A right click pins an app to Start or to the bar, runs it as administrator, shows where it is or uninstalls it, after asking once more. Drag its edges to make it larger or smaller. The search finds apps, files and the pages of Windows' settings, and answers what you type: sums, units (`5 km in miles`), dates (`days until 28 jan`, `week`), and orders such as `timer 10`, `volume 30`, `dark mode`, `lock`, `clean up` or `to-do milk tomorrow`. Files come from Windows' own search index and, for what that leaves out, from a list of names Aorta makes of every drive. The small folder beside a file shows it where it is.
- **Apps:** what is pinned and what is open. Point at one to see its windows, click it to bring it to the front or, if it is there, to put it away, right-click it for its menu.
- **Right-click menus**, if you switch them on under *Shortcuts*: the desktop and File Explorer get a menu in the look of the bar, with everything your programs bring to it. Nothing is loaded into Explorer. Hold Shift for Windows' own.
- **Music:** what is playing, where it is in it, and the buttons, in Home; its pill shows the song. *Pills* in the settings gives music a pill of its own instead, or none. A song from an album comes with its cover.
- **Tray:** the icons of programs that run in the background. Clicks go on to the program.
- **Clock:** the calendar with your plans (`lunch 13:00`, `gym tomorrow 7am`), and what time it is in your other places. For a moment after you turn the volume it shows how loud it is. Beside it are small signs; each opens a panel of its own, the arrow opens all controls.
  - *Servers:* those of your Tailscale network and `.ssh/config`, and your [boxd](https://boxd.sh) machines, with the switch of Tailscale and your other devices. Click one to see its CPU, memory, disk and network live, or the button beside it for a terminal. The list says so if the last look found it nearly full, or it didn't let you in.
  - *Network:* the cable, and Wi-Fi networks to join. With location switched off, Windows only tells of the saved ones; "All networks" opens its own list.
  - *Sound:* where it plays, with the other devices a click away, and how loud, also of each app. A click on an app's icon mutes it. An Arctis Nova Pro Wireless, whose volume Windows can't change, is turned at its base station over USB, by the slider and by the volume keys; it needs no SteelSeries program.
  - *Brightness*, *night light* and the *power mode* are behind the arrow too. The brightness is that of the screen itself, set over its cable (DDC/CI); a screen that has that switched off, and most laptop screens, show no slider. A right click on *Night light* leads to its strength and hours. The power mode is there while Windows' power plan is *Balanced*.
  - Bluetooth devices with their battery are behind the arrow; headphones and speakers connect from there.
- **Weather:** a small picture and the temperature beside the clock. Click it for a card that moves like the weather outside, the next hours and seven days. It shows once you have picked a town under *Clock and weather* in the settings, in °C or °F. With up to six places, each has a card of its own; click one to switch to it.
- **AI usage:** one glass drop for all your AI tools, as full as the one that has used most. A tool past 80% of a limit drips off it, with its logo and number. Or a drop for each tool if you like. Behind it is a ring for each tool, and below what its plan has used of its 5 hours, week and month, when that resets, and the resets you can still spend. It knows Codex, Claude, Antigravity, Mistral Vibe, Grok and OpenCode Go; *AI Usage* in the settings says which to show.
- **T3 Code:** the agents of [T3 Code](https://github.com/pingdotgg/t3code) on this PC and on your servers. Its logo turns orange while one waits for you, and its ring turns while they work; the number says how many. Behind it is a card for each that waits for you (orange), works (blue) or has finished since you looked (green), with the sub-agents that are at work on the card of the agent that started them, and threads you have put in a group in T3 Code together under its name; click one to open its thread. This PC needs no setup. For a server, make a code or link for pairing there (*Settings, Sharing & access*) and paste it under *T3 Code* in the settings. With a bare code Aorta looks for the server in your Tailscale network; if there are several, write its name in front: `my-server ABC234DEF567`. Aorta may then read the list of threads on it and nothing else, and keeps that session encrypted on this PC.
- **GitHub:** your contributions this week, a square for each day of the last eighteen weeks, your last commits, and open pull requests: those that wait for your review first, which also turn the mark in the bar orange. The ring around the mark is this week, a part for each day. Click any of them, or a day, to open it on GitHub. It works through [`gh`](https://cli.github.com), GitHub's own tool, with the account you are signed in to there: Aorta only reads, never sees your token, and asks every half hour and when you open the panel. Commits in private repositories count too. Without `gh` there is no pill; *Pills* in the settings turns it off.
- **What agents need from you:** when a thread on a connected server ends its reply with a list under the heading `## Your to-do list`, those items appear in your to-do list under the name of the thread. The newest list of a thread replaces its last one; an empty one clears it. Click an item to open its thread; ticking or removing it stays on this PC. Tell your agents, for example in `AGENTS.md`: *End your reply with "## Your to-do list" and one short bullet for each thing only I can do. Always list everything still open.*
- **Passwords:** what you keep in [Bitwarden](https://bitwarden.com/help/cli/) and [Proton Pass](https://protonpass.github.io/pass-cli/), through the command-line tools they make themselves. Bitwarden's is free; Proton's only works with a [paid plan](https://proton.me/blog/proton-pass-cli). Search, then <kbd>Enter</kbd> or a click copies the password; two buttons copy the user name and the code for signing in. Everything is grouped: secrets by project, Bitwarden's items by folder, Proton's by vault. The arrow at the top opens it all in a window of its own, with the groups on the left; it has a button in the bar like any app, and can be minimised, resized, pinned and closed. Bitwarden's cards, notes, identities and SSH keys are there too, and so are the secrets of its [Secrets Manager](https://bitwarden.com/help/secrets-manager-cli/), once you have given Aorta the access token of a machine account under *Passwords* in the settings. After the first time Windows Hello can open Bitwarden in place of the master password, or nothing at all; that is a setting. If a tool is missing, signed out or locked, a button beside it installs it, opens a terminal to sign in, or takes your master password. For Bitwarden the terminal first asks where your account is: bitwarden.com, bitwarden.eu or a server of your own. The pill shows when you have one of the two; *Passwords* in the settings says which to use and when to lock.
- **Home:** behind the greeting: your week. Click a day for its to-dos and plans, or open the whole month or year. What wasn't done moves along to today. Beside it are the music, a focus timer, what you copied, memory and free space; a click on the memory opens the task manager. A tab of its own has all you copied, and another the notifications Windows keeps, and Aorta's own: agents that need you or are done, timers that are over, appointments, a new version of Aorta. They stay until you click them or clear them; a bell in the pill counts them and opens it. The cog beside the tabs leads to the bar's settings.
- **Files,** a tab in Home: what you downloaded lately, and *Sort*, which puts your downloads into folders by kind and can undo it. *Clean up* looks on all drives for temporary files, the caches of browsers and apps, and reports of crashes, and says how much each would free; nothing is removed before you press twice. The recycle bin, the caches of developer tools and old installers are left alone unless you tick them, and so is everything of a browser that is open. *Large files* lists what takes the most room.
- **Screenshots:** of the whole screen, of a window or of an area, picked on a still picture of the screen with a magnifier at the pointer. Each goes onto the clipboard and into *Screenshots* in your Pictures, and shows up in Home's pill: drag it from there into a chat, a mail or a folder, or click it for a larger picture with *Copy*, *Edit*, *Folder* and *Delete*. The last four stay at hand behind a button in Home. Later on, any picture in the clipboard list of Home can be dragged out just the same, also one copied from another program; a click shows it large, with *Save* if it has no file yet. *Screenshots* in the settings says which keys take them, or leaves them to Windows.
- **What is happening:** Home's pill tells of it for a moment and lights up in the colour of the app: a new message, an agent that needs you or is done, a timer that is over, an appointment, sound that comes out of something else. A call or a reminder stays until you have seen to it. A code to sign in with has a button to copy it. If the app takes answers from its notifications, *Reply* opens a small card to write one in; its other buttons are there too. Any other message opens where it leads. Apps can only send any while notifications are on in Windows; so that nothing is told twice, Aorta keeps Windows' own pop-ups away by turning on "do not disturb" while it runs, and turns it off again when it ends. Calls and reminders still pop up, and Windows plays no sound for the rest. While an app has the whole screen, messages and news from agents wait, and are told in one line afterwards; calls, timers and codes still show. *Notifications* in the settings turns this off, and says whether Home should also tell you things while you have "do not disturb" on yourself.
- **In voice:** while you are in a voice channel or a call on Discord there is a pill for it, which says for how long; it goes when you leave, and *Pills* in the settings turns it off altogether. Aorta goes by which program Windows says is using the microphone; it never listens itself. Connect it to Discord and it shows the channel, who is there, with their pictures from Discord, and who is talking; a click on the microphone mutes you, a click anywhere else on the pill opens a card to mute, deafen or leave. Messages then reach Home even with Windows' notifications off; answering one opens Discord. They come with the picture of who wrote, as do those of any other program that hands Windows one.
  - Discord only allows this to an app of your own, which is free: make one in its [developer portal](https://discord.com/developers/applications), add the redirect `http://localhost` under *OAuth2* and save, then enter its Client ID and Client Secret under *Discord* in the settings and press *Authorise* in Discord. All of that stays on this PC, encrypted for your Windows account, and goes to nobody but Discord.

While it runs, the Windows taskbar is out of the way. It comes back as soon as the bar ends, also after a crash: a second, tiny process sees to that.

If the bar ever ends by itself, Settings → About says when. **Report** opens a GitHub issue with everything filled in: what stopped it, the calls that led there, the version, for how long it had run and which panel was open. You read it and send it, or not; nothing goes out by itself, and nothing of what the panels showed is in it. `tools\where.ps1` turns the numbers in such a log into names of functions.

The **task manager** is a window and a program of its own, which runs only while it is open. Ctrl+Shift+Esc opens it (*Settings*, *Shortcuts* gives that back to Windows), and so does a right click on the bar.

- **Processes** by app. What an app has started, such as Node, Git and terminals, stands under it and counts for it, and Windows itself is one line at the end. A line at the top says what slows the PC down, or that nothing does; for a disk, which one and how much it reads and writes.
- **Ports:** which program listens on which port, whether only this PC can reach it, what started it, and a way to open it in the browser or end it.
- **Servers:** the ones of the bar, with processor, memory and disk on a page of their own.
- **Locked files:** drop a file or folder that can't be deleted on the window, and it says which programs hold it.
- **Performance**, **Startup apps**, **Details** and **Services** as in Windows' own, and **Users** when somebody else is signed in too.

From there you can end a program alone or with all it has started, pause it, close and reopen it, set its priority, its processors or efficiency mode, write a memory dump, stop and start services, switch off what starts with Windows, and run something new. A right click on the headings picks the columns. How much each program sends over the network is only told to an administrator; *Settings* there restarts it as one, and the column shows up.

Aorta is small and quick: a program of about 3 MB that uses about 11 MB of memory of its own at rest, and draws on the processor instead of the graphics card.

## State

Early. So far it has only run on one PC, with one screen.

## Get it

Download `Aorta.exe` from the [latest release](https://github.com/qarlus/aorta/releases/latest), put it in a folder you can write to, and start it. There is nothing to install. It isn't signed, so Windows may warn the first time. It needs Windows 11 (x64).

Home tells you once when there is a newer version, and its cog turns orange. *What's new* in the settings says what changed in each version. *Update*, there or under *About*, fetches it, checks it against the checksum of the release, and swaps it in while the bar stays on screen. If the new one doesn't start, the old one stays. What you copied and didn't pin is forgotten.

## Build

You need Windows 11 (x64) and:

- [Blood](https://github.com/anomalyco/blood) 0.0.28
- [LLVM](https://github.com/llvm/llvm-project/releases) 23, for `clang`, and the Windows SDK with the Visual C++ build tools
- Git and PowerShell 7

```powershell
tools\build.ps1
target\Aorta.exe
```

The first build fetches Blood's source into `target`, because the bar needs changes to Blood's Windows UI and runtime that aren't in Blood itself. They are in [`patches`](patches).

## Use

Its **settings** are behind the cog in Home, or a right-click on the bar: top or bottom, whether it hides by itself (windows in its way then slide aside while it is out), what is in it and in what order, colours, the clock, keys. All of it applies at once. Under *Look* it can be dark, light or as Windows is, and its panels are glass with your wallpaper behind them, tinted by it, or plain; the colour comes from the wallpaper too, or is one you pick.

| | |
|---|---|
| <kbd>Win</kbd>, <kbd>Ctrl</kbd>+<kbd>Esc</kbd> | Start |
| <kbd>Alt</kbd>+<kbd>Tab</kbd> | all open windows as live pictures, last used first. While <kbd>Alt</kbd> is down, type to find one, <kbd>1</kbd> to <kbd>9</kbd> opens one, <kbd>Del</kbd> closes the one picked, <kbd>Esc</kbd> stays where you were, <kbd>Print Screen</kbd> puts a picture of the screen on the clipboard. A switch under *Shortcuts* gives you Windows' own back |
| <kbd>Win</kbd>+<kbd>1</kbd> to <kbd>9</kbd> | that app in the bar; with <kbd>Shift</kbd> a new window |
| <kbd>Win</kbd>+<kbd>A</kbd>, <kbd>N</kbd>, <kbd>B</kbd> | controls, notifications, icons of background programs |
| <kbd>Win</kbd>+<kbd>V</kbd> | what you copied; <kbd>Enter</kbd> pastes it |
| <kbd>Print Screen</kbd> | a screenshot of the whole screen; with <kbd>Ctrl</kbd> of an area, with <kbd>Alt</kbd> of the window in front |
| <kbd>Ctrl</kbd>+<kbd>F11</kbd>, <kbd>Win</kbd>+<kbd>Shift</kbd>+<kbd>S</kbd> | a screenshot of an area: drag one, or click a window. <kbd>Enter</kbd> takes the whole screen, <kbd>Esc</kbd> none |
| arrows, <kbd>Enter</kbd> | move through the panels for servers, network, sound and all controls, and choose |
| drag an app | moves it along the row |
| drag a pill | moves it along the bar. The bar as a whole is in the middle of the screen; a setting keeps Home there instead. The tray moves by its arrow, the row of apps in the settings |
| right-click an app | its windows, pin, close |

The to-do list and the focus timer can be used from a terminal, by scripts and by agents. Switch on *Let agents use your to-do list* under T3 Code in the settings; that puts an `aorta` command next to the ones of the Microsoft Store, which are in the PATH.

```
aorta todo add Call Ada at 5
aorta todo done ada
aorta focus start 25
aorta help
```

`aorta mcp` offers the same as tools over the Model Context Protocol, for any agent that takes such servers. All of it goes to the bar that is running, through a pipe only you can write to.

The settings, pins, plans and the to-do list are text files in `%LOCALAPPDATA%\Aorta`. `AORTA_DATA` names another folder.

Who signs in to which server is in `servers.toml` in the same folder. Aorta fills it in from the `ssh` commands in your PowerShell and Git Bash history, looks at nothing else there, and never changes what the file already says. Keys and passphrases stay with `ssh`; with Git installed, its key agent remembers an unlocked key until you sign out of Windows.

The page of a server signs in with `ssh` and your key, runs a few commands that only read (`/proc`, `df`, `ps`), and hangs up when you leave the page. It needs a Linux server and a key that is unlocked; nothing is installed there. Machines of boxd are never asked, because that would wake them: their page shows what boxd says.

For the AI usage Aorta starts the tools you have, without a window, asks each for its limits and ends it: `codex app-server`, `claude`, `agy usage`, `vibe-acp` and `grok agent`. That happens every ten minutes while you are at the PC (Vibe: every thirty) and when you open the panel. No message goes to a model, nothing of your plan is used, and Aorta never sees how you are signed in. Vibe gets a home of its own in Aorta's folder, so that your conversations stay yours. The resets Claude hands out are only known if you use T3 Code, which writes them to a file. OpenCode Go has no such tool: Aorta asks `opencode.ai` with the key opencode has, or with one you type in the settings, which it keeps encrypted for your Windows account.

For the passwords Aorta runs `bw` and `pass-cli` without a window. It keeps a list of names, user names and the like in memory while the manager is open, and fetches a password only when you copy it. The copy is kept out of the clipboard history, Aorta's and Windows', and is gone after 30 seconds unless you have copied something else since. Your master password goes to `bw` and is wiped; the key `bw` gives back for the session stays in memory, encrypted. Bitwarden is locked again when you lock the PC, press the lock, end Aorta, or have not used it for 15 minutes (a setting). The window of its own doesn't change that: left open and not used, it locks as well. If you let Windows Hello open it, or nothing, that key is also saved in the folder above, encrypted for your Windows account. Windows Hello keeps out whoever sits down at your PC; it can't keep out a program that runs as you, which could read the key either way. With *Nothing*, Bitwarden stays open until you press the lock. The access token of Secrets Manager is saved in the same way and goes to `bws`, on the server your Bitwarden is on; give its machine account no more than the right to read what you need. Its secrets are locked together with Bitwarden. Proton's tool stays signed in by itself until you sign out of it; locking only makes Aorta forget the list.

*Start with Windows*, under *About*, makes a task in the Windows Task Scheduler that runs when you sign in. Programs that start the usual way wait for each other, and a bar can't be the last of twenty.

The weather comes from [Open-Meteo](https://open-meteo.com) (CC BY 4.0), every twenty minutes. It is told what you type to find a town, and then where your places are, to about a kilometre. Without a place nothing is asked. The time there is worked out on this PC.

Once a day Aorta asks GitHub for the version of the latest release, and tells it nothing but that; a switch under *About* turns it off. Otherwise it sends nothing anywhere itself, but for what is said above about AI usage; the tools of the password managers talk to their own service. Recent files in Start come from the list Windows keeps itself; Aorta stores none of it, and a switch under *Search and copy* leaves them out. The list of file names is `files.idx` in the folder above, made again when you open Start and it is over ten minutes old; it leaves out hidden folders and those of Windows and programs, and a switch under *Search and copy* deletes it. Tailscale is asked on this PC; the list of boxd machines comes from the `boxd` program, which asks its service, and only while the servers are on screen. A Wi-Fi password goes to Windows, which keeps it; Aorta forgets it at once. Notifications are read from Windows to show them, and never stored; an answer goes to the app the message is from, on this PC, and nowhere else. What you copy is kept in memory until Aorta ends, 60 things at most; only what you pin is saved, encrypted for your Windows account. What a password manager marks as secret is left out, and a switch under *Search and copy* turns the history off. To answer the Windows key and Alt+Tab it sees which keys are pressed; it keeps none of them, and the keyboard switches on the same page turn that off. The right-click menus, off at first, see mouse clicks and, while one is open, the keys in the same way.

## How it is made

| Folder | What is in it |
|---|---|
| `app/*.blood` | what you see, and what it does |
| `app/servers.blood`, `vitals.blood`, `find.blood`, `prefs.blood`, `sums.blood`, `dial.blood`, `drives.blood`, `update.blood`, `ai.blood`, `agents.blood`, `ended.blood`, `weather.blood`, `toast.blood`, `news.blood`, `days.blood`, `typed.blood`, `kinds.blood` | what the bar works out by itself; `tools\test.ps1` tests these in seconds |
| `app/win/*.c` | the parts that talk to Windows: one thread each, asleep until Windows reports something. They fetch, Blood decides what it means |
| `patches` | our changes to Blood 0.0.28 |
| `tools` | building, testing, and `release.ps1`, which publishes a version |

## Licence

[GPL-3.0](LICENSE). Parts of it come from [Smooth](https://github.com/fursonek/smooth), and the patch changes files of Blood, which are under the MIT licence. [NOTICE.md](NOTICE.md) says which.
