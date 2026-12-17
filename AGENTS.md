# Bloodshot Remaster

- Publish player-facing updates exclusively through gamezone047/bloodshot-remaster on GitHub. Keep the existing desktop launcher usable across releases.
- Read [the release guide](RELEASING.md) before publishing. Use tools/Publish-Release.ps1 for each GitHub update. Keep only the newest verified stable game release, retaining Git tags and commits. Include the desktop EXE, update.json and the matching Windows ZIP every time.
- Keep save files and settings under userdata intact. Test a new install and an upgrade from the previous release before publishing.
- Preserve the original game's notices and corresponding runtime source in the downloadable package.
