## New in {VERSION}

- **Maps you have a replay on at TMX are left out.** Enter your TMX name or ID under Rules > Map choice, no login needed.
- **No more "TMX keeps returning maps you already played".** The randomizer now picks from the list of matching maps instead of trying random ones, so it works even if you have played most of them.
- **Replays in other folders count too.** For "Skip finished maps", if you keep your autosaves somewhere else.
- Layout mode: every panel can be moved again, and the one with the TMX screenshot no longer flickers.
- "Play last map", "Open in History" and a few other buttons are easier to hit.
- The bundles carry Horizon Client {HOSTVERSION}.

I made a Random Map Challenge for old TrackMania games that runs inside the game. Press Start, get a random map from TM Exchange, reach the goal medal, next map. Challenge, Survival and Free play modes, filters, a HUD you can move around, run history.

Works with TrackMania Nations ESWC (unofficial 1.80 exe), TrackMania Sunrise (Win10 repack) and, less tested, TrackMania Original (Online Patch v2 exe), solo only. It is a plugin for the [Horizon Client](https://github.com/cheatoskar/horizon-client/releases).

## Downloads

- `LegacyRandomizer-{VERSION}-ESWC-with-Horizon-Client.zip` - Horizon Client {HOSTVERSION} and the plugin for ESWC
- `LegacyRandomizer-{VERSION}-Sunrise-with-Horizon-Client.zip` - Horizon Client {HOSTVERSION} and the plugin for Sunrise
- `LegacyRandomizer-{VERSION}-Original-with-Horizon-Client.zip` - Horizon Client {HOSTVERSION} and the plugin for TrackMania Original (experimental)
- `LegacyRandomizer-{VERSION}-plugin.zip` - only the plugin, if you already have the Horizon Client
- `legacy-randomizer-{VERSION}-<platform>.zip` - for OpenTMF, which downloads them itself; not for Horizon
- `SHA256SUMS.txt`

Unzip into the game folder. The bundles need a double-click on Horizon-Install.cmd afterwards (an existing dinput8.dll is kept as dinput8.chain.dll). Menu key is Insert. More in the README inside the zip.

## Known limitations

- Sunrise: finish detection needs Horizon Client 0.3.1 or newer (the bundles have it).
- Original: experimental, less tested than ESWC. Use the Original bundle, or the Horizon Client's Original zip plus the plugin zip.
- Not in this version: Platform / Stunts / Puzzle modes (they need a score from the host), Discord Rich Presence, replay file naming and per-run replay folders (need the host's save_replay).
- Saving the replay of every goal medal is off for now (the host does not support it yet). On ESWC the Autosave plugin still saves replays.
- Edit layout, "Never a map you finished before" and "Avoid maps you skipped" are off by default and not as well tested.
- Forever (TMNF/TMUF) is experimental, less tested than ESWC (see docs/plugin.md).

Maps and screenshots come from TMX. The mod asks for one map at a time, please keep it that way. RMC idea by Flink, rules modelled after BigBang1112's RandomizerTMF (no code from it). MIT licensed.
