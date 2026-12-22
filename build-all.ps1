# Builds both versions on Windows into dist\: New 3DS and the light Old 3DS one, each as .3dsx and .cia.
#   .\build-all.ps1                 (version from git, or v0.0.0 without a tag)
#   .\build-all.ps1 -Version v1.1.0 (the CIA's version numbers are major.minor.micro, micro at most 15)
#   .\build-all.ps1 -Repo owner/name  (the GitHub repository the self-updater follows; empty = updater off)
# Needs devkitPro with the 3ds-dev group and the portlibs 3ds-curl 3ds-mbedtls 3ds-zlib (see README.md).
# The .cia is packed by tools/make-cia.sh through WSL (devkitPro for Windows has no bannertool); without WSL only the
# .3dsx files are made, and the GitHub Actions build (.github/workflows/build.yml) makes the .cia files.
param([string]$Version = "", [string]$Repo = "")
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$dkp = if ($env:DEVKITPRO -and (Test-Path $env:DEVKITPRO)) { $env:DEVKITPRO } else { "C:\devkitPro" }
$bash = Join-Path $dkp "msys2\usr\bin\bash.exe"
if (-not (Test-Path $bash)) { throw "devkitPro not found ($bash). Install devkitPro (3ds-dev) first." }
$dist = Join-Path $root "dist"
New-Item -ItemType Directory -Force $dist | Out-Null
$wsl = Get-Command wsl.exe -ErrorAction SilentlyContinue
# The project folder as devkitPro's MSYS2 shell names it (C:\x\y -> /c/x/y).
$unix = "/" + $root.Substring(0, 1).ToLower() + $root.Substring(2).Replace("\", "/")
$versionArg = if ($Version) { "VERSION=$Version" } else { "" }
$variants = @(
  @{ Name = "new"; Old = 0; Out = "SuperMetroid3DSNew";  Title = "Super Metroid 3DS New" ; Code = "SM3DS-NEW"; Uid = "0xF53D1" },
  @{ Name = "old"; Old = 1; Out = "SuperMetroid3DSOld";  Title = "Super Metroid 3DS Old";  Code = "SM3DS-OLD"; Uid = "0xF53D2" }
)
foreach ($v in $variants) {
  Write-Host "== $($v.Title)"
  & $bash -lc "cd '$unix' && make -j4 FULL_NATIVE=1 OLD3DS=$($v.Old) UPDATE_REPO=$Repo $versionArg 3dsx"
  if ($LASTEXITCODE -ne 0) { throw "make failed for the $($v.Name) version" }
  Copy-Item (Join-Path $root "output\$($v.Out).3dsx") (Join-Path $dist "SuperMetroid3DS-$($v.Name).3dsx") -Force
  if ($wsl) {
    $ver = if ($Version) { $Version } else { (& $bash -lc "cd '$unix' && make -s print-version").Trim() }
    & wsl.exe --cd $root sh tools/make-cia.sh "output/$($v.Out).elf" "dist/SuperMetroid3DS-$($v.Name).cia" $v.Title $v.Code $v.Uid $ver
    if ($LASTEXITCODE -ne 0) { throw "the .cia failed for the $($v.Name) version" }
  }
}
if (-not $wsl) { Write-Host "WSL not found: only the .3dsx files were made (the GitHub build makes the .cia files)." }
Get-ChildItem $dist | Format-Table Name, Length
