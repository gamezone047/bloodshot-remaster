# Publishing updates

## Game releases

Players keep one desktop EXE. Each time it opens it checks GitHub for a newer launcher revision, then reads [the latest game manifest](https://github.com/gamezone047/bloodshot-remaster/releases/latest/download/update.json). A commit to main alone does not publish a game update.

1. Increase the numeric game build. Use a matching tag such as `v68`. Package the complete working game under `Bloodshot/` in `Bloodshot-v68-Windows.zip`. Include `Bloodshot.exe`, `Read me.txt`, `data/` and `package.json`. Exclude `userdata` and updater work files. Keep the ZIP under 256 MiB.
2. Keep the existing schema 1 format. Set the same build in `data/build.json` and `package.json`. In the latter, list every payload file except package.json itself under `files`, with a relative forward-slash `path` and lowercase SHA-256 `sha256`. Test the package, including the bundled Play screen.
3. Create `update.json` using [the current format](https://github.com/gamezone047/bloodshot-remaster/releases/latest/download/update.json). Set schema 1, the numeric build, version string, ZIP size in bytes and lowercase ZIP SHA-256. Use `Get-FileHash` to check the file.
4. Test a new install and an upgrade with disposable saves. Upload the ZIP and update.json to **one draft GitHub release**. If the launcher changed, attach the tested new EXE too. Otherwise the script copies the current verified EXE.
5. From a synchronized, clean main branch, run the publisher with the new build number. For example, to publish a prepared v68 draft, run the following command.

```powershell
.\tools\Publish-Release.ps1 -Build 68 -Publish
```

The script checks the draft files, publishes the release, verifies all three public downloads and updates the launcher manifest on main. Only then does it remove older stable numeric GitHub releases and their assets. It retains Git tags, commits, drafts and prereleases. The download buttons always point at the latest release.

Publishing through the GitHub web interface alone skips these steps. If publication stops after the draft goes live, resolve the reported problem and rerun the same command. Omit `-Publish` to verify the current public build without changing GitHub. The script needs GitHub CLI, Git and PowerShell. Use `-TempRoot` to override the default temporary folder on G:.

## Desktop launcher revisions

Build on 64-bit Windows with Windows PowerShell or PowerShell 7.

```powershell
.\launcher\build.ps1
.\dist\BloodshotLauncher.exe --install-only "D:\Tests\Bloodshot" | Out-Null
```

The test switch uses the selected folder without saving it or opening the game. Use a disposable folder. Run with `--choose` to test the interactive picker. The regular launcher remembers the path in `HKCU\Software\Bloodshot Remaster\InstallPath`.

For a change to the desktop EXE, increase the AssemblyVersion major number, build, test and attach `BloodshotLauncher.exe` to the new draft before running the publisher. Keep game-only updates on the exact same desktop binary. The launcher checks `launcher.json` on main even when the game build is unchanged.

The release archive includes runtime source and licenses. This repository maintains the desktop launcher and distribution page. Keep the game development source and build tools separately backed up.
