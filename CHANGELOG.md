# Changelog

Older versions: [releases](https://github.com/cheatoskar/legacy-randomizer/releases).

## 0.4.1

- **Also for OpenTMF.** The randomizer runs in OpenTMF 0.4.0 (Windows, Linux, Android) as a plugin that OpenTMF installs and updates itself. The packages are on the same release page. What differs there: `docs/opentmf.md`.
- **Fix: closing the game during "Play again".** Closing the game while a map from the history was downloading froze it until the download was done or timed out.
- **Fix: a map you change yourself.** If you load another map during a run without going through the menu, the run now offers Resume and Skip.
- **Fix: an unexpected error while looking for a map** stops the search with a message. It could end the game before.
