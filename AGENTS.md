# Bloodshot Remaster

- Push every completed project update to gamezone047/bloodshot-remaster on GitHub unless the user asks to keep it local. Website and documentation changes only need a push to main.
- For every game or desktop launcher change, publish the tested build to GitHub in the same task. Increase the game build for game changes and the launcher revision for EXE changes. Verify that an existing launcher can detect and install the update before reporting it live.
- Follow [the release guide](RELEASING.md) and use tools/Publish-Release.ps1 for releases. Keep only the newest verified stable game release, retaining Git tags and commits. Include the desktop EXE, update.json and the matching Windows ZIP every time.
- Keep save files and settings under userdata intact. Test a new install and an upgrade from the previous release before publishing.
- Preserve the original game's notices and corresponding runtime source in the downloadable package.
