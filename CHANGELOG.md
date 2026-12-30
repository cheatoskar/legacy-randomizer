# Changelog

Older versions: [releases](https://github.com/cheatoskar/legacy-randomizer/releases).

## 0.4.2

- **Maps you have a replay on at TMX are left out.** Enter your TMX name or ID under Rules > Map choice, no login needed. The list is public and read once per session (suggested by a player with replays on 40 % of the Original maps).
- **Played maps are sorted out before the pick.** The randomizer asked TMX for a random map up to eight times and gave up when all of them were played. Now it reads the list of matching maps and picks one you have not played.
- **Replays in other folders count too.** With "Skip finished maps" on you can add folders, for autosaves you have moved elsewhere.
- **Fix: every panel can be moved in layout mode.** From the second time on Horizon's layout mode lay above the panels of a run and took the clicks.
- **Fix: the panel with the TMX screenshot flickered in layout mode.** It switched between two sizes. Panels now have the same size there as in a race.
- Some old map names had a "?" in front.
- "Play last map", "Open in History" and a few other buttons were only as high as their text.

## 0.4.1

- **Also for OpenTMF.** The randomizer runs in OpenTMF 0.4.0 (Windows, Linux, Android) as a plugin that OpenTMF installs and updates itself. The packages are on the same release page. What differs there: `docs/opentmf.md`.
- **Fix: closing the game during "Play again".** Closing the game while a map from the history was downloading froze it until the download was done or timed out.
- **Fix: a map you change yourself.** If you load another map during a run without going through the menu, the run now offers Resume and Skip.
- **Fix: an unexpected error while looking for a map** stops the search with a message. It could end the game before.
