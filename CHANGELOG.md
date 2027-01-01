# What's new in Aorta

## 0.21.3 (2027-01-01)

- AI usage in the bar is a glass drop that fills up with what you have used, and the liquid in it moves a little. When a tool has used 80% of a limit it drips off the large drop, with its logo and number beside it, and runs back once the limit resets.
- *AI Usage* in the settings can show a drop for every tool instead, with its logo in it.

## 0.21.2 (2027-01-01)

- AI usage has one sign in the bar for all your tools, in place of the logo of a single one. The ring around it has a part for each tool, as full as what it has used, and the number beside it is the fullest's.

## 0.21.1 (2027-01-01)

- New icons in the bar for T3 Code, GitHub and AI usage: each a sign in a ring, with a number beside it when there is one to know.
- T3 Code: orange with how many agents wait for you, a turning blue ring with how many work, green with how many are done.
- GitHub: a ring of seven parts, one for each day of this week, and your contributions today. It turns orange with the number of reviews that wait for you.
- AI usage: the tool nearest to its limit, and how much of it is used. *AI Usage* in the settings can show a ring for every tool instead.

## 0.21.0 (2027-01-01)

- Weather cards that move like the weather outside: sun with turning rays, drifting clouds, rain that leans with the wind, snow, fog, lightning, and a night with moon and stars. Harder rain and stronger wind look it.
- Each of your other places has a small moving card of its own. Click one to switch to it. Warm and cold days have their own colours in the week.
- T3 Code has a new panel: how many agents wait, work and are done in large numbers, and a card for each thread with its model and project, its sub-agents on the same card. A ring turns around what is at work.
- GitHub has a new panel: your contributions this week and your days in a row, the squares with their months, pull requests as cards, and commits along a line. Point at a day for its count.
- AI usage has a new panel: a ring for each tool, and below it the limits of the one you point at, with a bar for each.
- The cards only move while their panel is open, and stand still if animations are off in Windows.

## 0.20.0 (2027-01-01)

- A new look for all of Aorta: panes of glass with your wallpaper showing softly through them, dark and light. The pills stay where they are, and what opens is a panel of its own below.
- Panels drip open. They run out of their pill in heavy drops and gather into the panel, and are drawn up again when they close. Nothing bounces.
- Closing something has a proper button: a cross that turns red when you point at it, as on any window.
- Softer, rounder corners everywhere, tiles that fill with colour when they are on, slimmer sliders, and a line under whatever you can type in.
- Alt+Tab, the previews of windows and the menus of the bar have the same look.
- Aorta switches to glass and the colour of your wallpaper by itself this once. The plain backgrounds and your own colour are still under *Look* in the settings.

## 0.19.0 (2027-01-01)

- Home opens on your week. Click a day for its to-dos and plans, or open the month and the year. To-dos belong to a day now; what wasn't done moves along to today.
- What is playing is in Home, with its cover, and the Home pill shows the song. Under *Pills* you can have the music pill back.
- Files, a new tab in Home: what you downloaded lately, sorting Downloads into folders by kind with an undo, the largest files, and a clean-up over all your drives. Nothing is removed before you have seen how much it is and pressed twice. The recycle bin, caches of developer tools and old installers are only included if you tick them.
- All controls have a new look: large tiles, and sliders you can drag anywhere.
- Start: drag its edges to make it larger or smaller. Type sums, `5 km in miles`, `days until 28 jan`, `timer 10`, `volume 30`, `dark mode`, `to-do milk tomorrow`, `clean up` and more, and press Enter.
- Alt+Tab shows all windows side by side, live, and finds one as you type.
- Aorta tells you when there is a new version. *What's new* in the settings says what changed in each.
- While an app has the whole screen, messages wait, and are told in one line afterwards. Store apps that Windows has put to sleep stay in the bar.
- A calmer look for every panel, dark and light.

## 0.18.4 (2026-12-31)

- Home takes about a quarter less work to open and close, Start about a fifth less, and half as much when you open it again within half a minute. Aorta also needs a bit less memory, and the program is smaller.
- T3 Code: the list no longer goes empty for a moment when the connection to a server breaks off halfway.
- Built with Blood 0.0.28. Text is drawn the way Windows does it, so it looks a little fuller on dark backgrounds.

## 0.18.3 (2026-12-31)

- Lighter right-click menus: while you are away, the part of Aorta that makes them gives back the memory it doesn't need. After many menus it starts afresh, so it no longer grows the longer the PC is on.

## 0.18.2 (2026-12-31)

- Right-click menus: if the mouse moved a little during the click, Windows' own menu came up instead of Aorta's, and could end up beside another one. Over the empty desktop, beside the pills and in the empty part of a folder, a right click now always gets Aorta's menu. Files can still be dragged with the right button.
- A menu that is still being made no longer appears after you have clicked somewhere else, and a menu of Windows that stays open when you go on in another program is closed.

## 0.18.1 (2026-12-31)

- Right-click menus: there is only ever one. Clicking beside the pills of the bar could bring up Windows' own menu, which then stayed when you clicked somewhere else. That spot now gets the right menu, and a menu Windows has open goes first.
- Two quick right clicks no longer leave two menus, and the bar's own menu goes when you right-click the desktop or File Explorer.

## 0.18.0 (2026-12-31)

- GitHub has a pill of its own: a square for each day of the last eighteen weeks, your last commits and your open pull requests. Private repositories count too. Click a commit, a pull request or a day to open it on GitHub.
- The mark is pale until your first commit of the day, and orange while somebody waits for your review.
- It works through gh, GitHub's own tool, with the account you are signed in to there. Aorta only reads and never sees your token. If gh is signed out, the panel has a button to sign in. Pills in the settings turns it all off.
- Home is a little taller, so that all eleven pills fit on their page without scrolling.

## 0.17.0 (2026-12-31)

- The desktop and File Explorer can have a right-click menu in the look of the bar, with everything your programs bring to it: cut, copy, paste, rename and delete side by side at the top, the rest below. It is off at first: switch it on in Settings, under Shortcuts. Hold Shift for Windows' own.
- Nothing is loaded into Explorer for it. If the menu can't be made, Windows' own opens instead.

## 0.16.2 (2026-12-30)

- An update no longer gets stuck when the task manager is still open from the version before. It said "Can't write to the folder Aorta is in", though nothing was wrong with the folder.
- The same goes for the aorta command while a tool is still using an older one.

## 0.16.1 (2026-12-30)

- Window previews: the pictures are all the same size now and go out to the edges, with the title above, like Alt+Tab. The title no longer repeats the app's name. A window Windows has no picture of shows its icon.
- Right-click menu: the flat look of the panels, for the apps in the bar, for the bar itself and in Start. Windows and actions stand in one line, and window titles leave out the app's name.
- Smaller: the previews and Alt+Tab are drawn by the same code.

## 0.16.0 (2026-12-30)

- Passwords in groups: secrets are grouped by project, Bitwarden's items by folder and Proton's by vault. Click a group to open or close it. Searching finds the name of a group too.
- Passwords in a window: the arrow at the top of the panel opens everything in a window of its own, with the groups on the left. It has its own button in the bar, and can be minimised, resized, pinned and closed. It remembers where it was.
- Still locks by itself: a window left open and not used locks after the time you chose, like the panel.
- Fixed: the mouse wheel did nothing over the list of passwords.
- Proton Pass: Aorta now says beforehand that Proton's command-line tool needs a paid plan.

## 0.15.0 (2026-12-30)

- Weather in more than one place: add up to six places under Clock and weather in the settings. The weather panel lists them all with their sky and temperature; click one to switch to it. The bar shows that one too.
- The time there: the same places stand in the calendar behind the clock, with their time and how far ahead or behind they are. Click one to see it large. The clock in the bar always stays your own.
- Settings: the units, the date and the seconds share rows now, so the page still fits without scrolling.

## 0.14.2 (2026-12-30)

- Settings without scrolling: every page now shows all it has at once. Rows are a little lower, and equally tall on every page, and the name of the page has moved up beside "Settings".
- Pills: In the exact middle, Always shown, Sound and network and Tailscale and servers now stand in the row of the pill they belong to.
- Clock and weather: the weather comes first, and the towns you can pick from take the place of the rest while you search.
- T3 Code: more than five computers stand in two columns.

## 0.14.1 (2026-12-30)

- Sharper text: on a screen of ordinary density small text is now drawn on whole pixels, with even gaps between the letters. It used to fall between pixels, which made it look blurred.
- Password fields: the dots stand evenly. Before, they stood as wide apart as the letters behind them, which looked odd and said something about the password.

## 0.14.0 (2026-12-30)

- Passwords: Bitwarden's cards, secure notes, identities and SSH keys are in the list too, each with what you would want to copy. Type card, note, ssh or secret to see only those.
- Bitwarden Secrets Manager: its secrets are in the same search. It needs Bitwarden's tool bws (Install) and the access token of a machine account, both under Passwords in the settings. The token is saved encrypted.
- No more master password each time: Open Bitwarden again with in the settings takes Windows Hello, or nothing, in place of it. You type the master password once more, and from then on it also stays that way after a restart.
- The field for the master password now always has the keyboard when the panel opens.

## 0.13.1 (2026-12-30)

- Passwords: Sign in for Bitwarden now asks first where your account is: bitwarden.com, bitwarden.eu or your own server. Before, it always went to bitwarden.com, so an account in the EU could not sign in.
