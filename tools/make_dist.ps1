# Builds the playable release: the game folder from the installed Italian copy and the US release's English voices,
# plus our d3d8.dll, launcher, settings and readme.
# Usage: powershell -ExecutionPolicy Bypass -File tools/make_dist.ps1 [-Src "path\to\the installed game"]
#        [-SrcEn "path\to\the US release's files"]
# Writes dist\Harry Potter e il Prigioniero di Azkaban\ and dist\HarryPotter-PrisonerOfAzkaban-Revived.zip. Needs Python 3,
# 7-Zip and Visual Studio 2022 (C++).
param([string]$Src = "", [string]$SrcEn = "")
$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $root "dist"
$game = Join-Path $dist "Harry Potter e il Prigioniero di Azkaban"
$zip = Join-Path $dist "HarryPotter-PrisonerOfAzkaban-Revived.zip"
$sevenZip = "$env:ProgramFiles\7-Zip\7z.exe"
if (-not (Test-Path $sevenZip)) { throw "7-Zip not found: $sevenZip" }

& (Join-Path $root "build.bat")
if ($LASTEXITCODE) { throw "build failed" }

Remove-Item $dist -Recurse -Force -ErrorAction SilentlyContinue
$srcArgs = @()
if ($Src) { $srcArgs += "--src", $Src }
if ($SrcEn) { $srcArgs += "--src-en", $SrcEn }
python (Join-Path $root "tools\build.py") @srcArgs --out $game --port
if ($LASTEXITCODE) { throw "tools\build.py failed" }
# everything the game needs, the runtimes too (Bink, OpenAL, the C runtime of 2002)
foreach ($f in "HarryPotterAzkaban.exe", "HP3Revived.ini", "README-Revived.txt", "System\hppoa.exe", "System\d3d8.dll", "System\Default.ini",
               "System\DefUser.ini", "System\binkw32.dll", "System\ALAudio.dll", "System\DefOpenAL32.dll",
               "System\msvcr70.dll", "System\D3DDrv.dll", "Movies\wb_1024.bik", "Movies\eag_1024.bik", "Sounds\alldialog.ita_uax", "Sounds\alldialog.uax",
               "System\HpDialog.Ita", "System\HpDialog.int",
               "Maps\HP_Preamble.unr", "Maps\HP3_Adv1Express.unr") {
    if (-not (Test-Path (Join-Path $game $f))) { throw "$f missing from $game" }
}
# Nothing of anyone's play: the folder is made from the installed files only, but check (saves, logs, the engine's
# settings, the test settings, the port's registry file).
$personal = Get-ChildItem $game -Recurse -File | Where-Object {
    $_.Extension -match '^\.(usa|log)$' -or $_.Name -match '^(hppoa|User|HP3Test|Running|registry)\.ini$' }
if ($personal) { throw "not for the release: $($personal.FullName -join ', ')" }
if (Test-Path (Join-Path $game "System\Save")) { throw "not for the release: System\Save" }

& $sevenZip a -tzip -mx=7 $zip $game | Out-Null
if ($LASTEXITCODE) { throw "zip failed" }
Write-Output "$zip ($([math]::Round((Get-Item $zip).Length / 1MB, 1)) MB)"
