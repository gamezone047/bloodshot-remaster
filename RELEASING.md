# Publishing updates

## Game releases

Players keep one desktop EXE. Each time it opens it checks GitHub for a newer launcher revision, then reads [the latest game manifest](https://github.com/gamezone047/bloodshot-remaster/releases/latest/download/update.json). A commit to main alone does not publish a game update.

1. Increase the numeric game build. Use a matching tag such as `v68`. Package the complete working game under `Bloodshot/` in `Bloodshot-v68-Windows.zip`. Include `Bloodshot.exe`, `Read me.txt`, `data/` and `package.json`. Exclude `userdata` and updater work files. Keep the ZIP under 256 MiB.
2. Keep the existing schema 1 format. Set the same build in `data/build.json` and `package.json`. In the latter, list every payload file except package.json itself under `files`, with a relative forward-slash `path` and lowercase SHA-256 `sha256`. Test the package, including the bundled Play screen.
3. Create `update.json` using [the current format](https://github.com/gamezone047/bloodshot-remaster/releases/download/v67/update.json). Set schema 1, the numeric build, version string, ZIP size in bytes and lowercase ZIP SHA-256. Use `Get-FileHash` to check the file.
4. Upload the ZIP and update.json to **one draft GitHub release**. Verify the assets and publish it as the latest stable release. Keep previous releases accessible. The desktop EXE and download page stay the same for game-only updates.
5. Check the public latest URL and test an upgrade with disposable saves. The desktop launcher stages and verifies updates and keeps a recovery journal until all replacements succeed.

## Desktop launcher revisions

Build on 64-bit Windows with Windows PowerShell or PowerShell 7.

```powershell
.\launcher\build.ps1
.\dist\BloodshotLauncher.exe --install-only "D:\Tests\Bloodshot" | Out-Null
```

The test switch uses the selected folder without saving it or opening the game. Use a disposable folder. Run with `--choose` to test the interactive picker. The regular launcher remembers the path in `HKCU\Software\Bloodshot Remaster\InstallPath`.

For a change to the desktop EXE, increase the AssemblyVersion major number, build, test and attach `BloodshotLauncher.exe` to a new game release. Verify GitHub's SHA-256 digest. Update `launcher.json` on main with the new revision, game build hosting the EXE, byte size and lowercase checksum. Point the links in README.md and docs/index.html at that release. Commit and push after the asset is public. The launcher checks the manifest on main even when the game build is unchanged.

The release archive includes runtime source and licenses. This repository maintains the desktop launcher and distribution page. Keep the game development source and build tools separately backed up.
