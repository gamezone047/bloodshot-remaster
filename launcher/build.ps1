$ErrorActionPreference = 'Stop'
$out = Join-Path (Split-Path $PSScriptRoot) 'dist'
[IO.Directory]::CreateDirectory($out) | Out-Null
$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
$exe = Join-Path $out 'BloodshotLauncher.exe'
& $csc /nologo /target:winexe /platform:x64 /optimize+ /warnaserror+ "/out:$exe" "/win32icon:$PSScriptRoot\bloodshot.ico" /r:System.Web.Extensions.dll /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll "$PSScriptRoot\Launcher.cs"
if ($LASTEXITCODE) { throw 'Launcher compilation failed' }
Get-FileHash -LiteralPath $exe
