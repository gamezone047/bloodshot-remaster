# Run from the repository root. Without -Publish this only checks the public release.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateRange(1,1000000)][int]$Build,
    [switch]$Publish,
    [string]$TempRoot = 'G:\Codex\Temp'
)
$ErrorActionPreference = 'Stop'
$repo = 'gamezone047/bloodshot-remaster'
$tag = "v$Build"
$base = "https://github.com/$repo/releases/latest/download"
$zip = "Bloodshot-$tag-Windows.zip"
$exe = 'BloodshotLauncher.exe'
$work = Join-Path $TempRoot ("bloodshot-verify-" + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($work) | Out-Null

function Invoke-ReleaseGh {
    $result = & gh @args
    if ($LASTEXITCODE) { throw "GitHub command failed ($LASTEXITCODE)" }
    return $result
}
function Get-CurrentRelease {
    Invoke-ReleaseGh api "repos/$repo/releases/latest" | ConvertFrom-Json
}
function Assert-LatestRelease {
    $latest = Get-CurrentRelease
    if ($latest.tag_name -cne $tag -or $latest.draft -or $latest.prerelease) {
        throw "$tag is not the latest stable release."
    }
    return $latest
}
function Get-AssetHash([string]$Name) {
    (Get-FileHash -LiteralPath (Join-Path $work $Name) -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Confirm-Assets {
    $metadata = Get-Content -LiteralPath (Join-Path $work 'update.json') -Raw | ConvertFrom-Json
    $archive = Get-Item -LiteralPath (Join-Path $work $zip)
    if ($metadata.schema -ne 1 -or $metadata.build -ne $Build -or $metadata.size -ne $archive.Length -or
        $archive.Length -gt 256MB -or $metadata.sha256 -cne (Get-AssetHash $zip)) {
        throw 'Game manifest, size or checksum does not match the ZIP.'
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $package = [IO.Compression.ZipFile]::OpenRead($archive.FullName)
    try {
        foreach ($name in @('Bloodshot.exe','data/build.json','data/updater.ps1','data/game.bin',
                            'data/runtime/bloodshot-core.exe','data/runtime/SDL2.dll','package.json')) {
            if (!$package.GetEntry("Bloodshot/$name")) { throw "Missing $name" }
        }
        foreach ($name in @('package.json','data/build.json')) {
            $reader = [IO.StreamReader]::new($package.GetEntry("Bloodshot/$name").Open())
            try { $item = $reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
            if ($item.build -ne $Build -or $item.schema -ne 1) { throw "Invalid $name" }
        }
    } finally { $package.Dispose() }
    $launcher = Get-Item -LiteralPath (Join-Path $work $exe)
    $revision = [Reflection.AssemblyName]::GetAssemblyName($launcher.FullName).Version.Major
    $hash = Get-AssetHash $exe
    if ($launcher.Length -gt 8MB -or $revision -lt $channel.revision -or
        ($revision -eq $channel.revision -and $hash -ne $channel.sha256)) {
        throw 'Launcher downgrade or changed executable without a revision increase.'
    }
    [ordered]@{schema=1; revision=$revision; build=$Build; size=$launcher.Length; sha256=$hash}
}

$channel = Get-Content -LiteralPath ./launcher.json -Raw | ConvertFrom-Json
if ($Publish) {
    if ((git branch --show-current) -ne 'main' -or (git status --porcelain) -or
        (git rev-parse HEAD) -ne (Invoke-ReleaseGh api "repos/$repo/commits/main" --jq .sha)) {
        throw 'Publish from a clean main branch synchronized with GitHub.'
    }
    $current = Get-CurrentRelease
    if ($current.tag_name -notmatch '^v([0-9]+)$' -or [int]$Matches[1] -gt $Build) {
        throw 'Refusing to replace a newer release.'
    }
    if ($current.tag_name -ne $tag) {
        $draft = Invoke-ReleaseGh release view $tag -R $repo --json 'isDraft,isPrerelease,assets' | ConvertFrom-Json
        if (!$draft.isDraft -or $draft.isPrerelease) { throw 'Expected a stable release draft.' }
        if ($exe -cnotin $draft.assets.name) {
            $carry = Join-Path $work 'carry'
            Invoke-ReleaseGh release download $current.tag_name -R $repo -p $exe -D $carry
            $file = Join-Path $carry $exe
            if ((Get-FileHash -LiteralPath $file).Hash -ne $channel.sha256) { throw 'Previous launcher mismatch.' }
            Invoke-ReleaseGh release upload $tag $file -R $repo
        }
        Invoke-ReleaseGh release download $tag -R $repo -p $exe -p $zip -p update.json -D $work
        $null = Confirm-Assets
        Invoke-ReleaseGh release edit $tag -R $repo --draft=false --latest
    }
}
$latest = Assert-LatestRelease
foreach ($name in @('update.json',$zip,$exe)) {
    $asset = @($latest.assets | Where-Object name -CEQ $name)
    if ($asset.Count -ne 1 -or $asset[0].state -ne 'uploaded') { throw "Missing asset $name" }
    Invoke-WebRequest "$base/$name" -UseBasicParsing -OutFile (Join-Path $work $name)
    if ($asset[0].digest -cne ('sha256:' + (Get-AssetHash $name))) { throw "Public download mismatch for $name" }
}
$next = Confirm-Assets
Write-Host "Verified all three public downloads for $tag."
foreach ($name in @('update.json',$zip,$exe,"carry/$exe")) {
    $path = Join-Path $work $name
    if (Test-Path -LiteralPath $path -PathType Leaf) { Remove-Item -LiteralPath $path }
}
$carryDir = Join-Path $work 'carry'
if ([IO.Directory]::Exists($carryDir)) { [IO.Directory]::Delete($carryDir, $false) }
[IO.Directory]::Delete($work, $false)
if (!$Publish) { return }

if ($channel.build -ne $Build -or $channel.sha256 -ne $next.sha256 -or $channel.size -ne $next.size) {
    [IO.File]::WriteAllText((Resolve-Path ./launcher.json).Path, ($next | ConvertTo-Json) + [Environment]::NewLine)
    git commit -m "Point the desktop launcher at $tag" -- launcher.json
    if ($LASTEXITCODE) { throw 'Could not commit the launcher channel.' }
    git push "https://github.com/$repo.git" main
    if ($LASTEXITCODE) { throw 'Could not push the launcher channel.' }
}
$remote = Invoke-ReleaseGh api "repos/$repo/contents/launcher.json?ref=main" --jq .content
$published = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String(($remote -join ''))) | ConvertFrom-Json
foreach ($key in $next.Keys) {
    if ($published.$key -ne $next[$key]) { throw "Unverified launcher channel field $key" }
}
$releases = Invoke-ReleaseGh release list -R $repo --limit 100 --json 'tagName,isDraft,isLatest,isPrerelease' | ConvertFrom-Json
foreach ($release in $releases) {
    if ($release.isDraft -or $release.isLatest -or $release.isPrerelease) { continue }
    if ($release.tagName -cmatch '^v([1-9][0-9]{0,6})$' -and [int]$Matches[1] -lt $Build) {
        $null = Assert-LatestRelease
        Invoke-ReleaseGh release delete $release.tagName -R $repo --yes
    }
}
