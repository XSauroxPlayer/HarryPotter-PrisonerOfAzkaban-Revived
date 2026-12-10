# Background test run of game\System\hppoa.exe: a framed window behind the others that is never activated, no sound,
# the real mouse and keyboard unused (wrapper/src/test.c), so the PC stays usable. The engine uses its own test
# settings (System\HP3Test.ini, through the command line's INI=), so the player's hppoa.ini is never touched; User.ini
# is saved and put back (the engine's USERINI= overflows a buffer in appInit: a crash). The saved games
# (System\Save) are set aside and come back afterwards: each run starts with no saved game, unless -KeepSaves. -Fresh
# starts the test settings again from Default.ini. The port saves the picture it shows every
# -Frames seconds in scratch\frames; a contact sheet goes to scratch\sheet.png. Prints the end of the run, any crash,
# the port's and the engine's log, and checks that nothing was written to the registry or to Documents.
# Usage: pwsh -File tools/run_test.ps1 [-Seconds 40] [-Frames 3] [-Events "10:key:esc 15:click"] [-Level 2]
#        [-Map HP3_Adv1Express] [-Set "display.max_fps=30"] [-Grep regex] [-Fresh] [-Args "-log"] [-GameDir dist\x]
# -PlayerSettings: the engine's own hppoa.ini instead of HP3Test.ini, as a player starts it (the first start makes it
#   from Default.ini); put back as it was afterwards (deleted when it was not there).
# -Fullscreen: [display] mode as in HP3Revived.ini (borderless: the game believes it is full screen), its window over
#   the monitor but behind the others and never activated.
# -Events: see wrapper/src/test.c (key, down, up, type, mouse:<dx>,<dy>, click[:right], wheel, focus).
# -Set: "section.key=value ..." written to HP3Revived.ini for this run only (restored afterwards).
# -EngineSet: "Section.Key=value ..." written to the engine's test settings (System\HP3Test.ini).
param([int]$Seconds = 40, [double]$Frames = 3, [string]$Events = "", [int]$Level = 2, [string]$Set = "",
      [string]$Grep = "", [switch]$Fresh, [string]$EngineSet = "", [string]$Args = "", [string]$Map = "",
      [string]$GameDir = "", [int]$EngineLogLines = 60, [switch]$KeepSaves, [switch]$Fullscreen, [switch]$PlayerSettings)
$root = Split-Path -Parent $PSScriptRoot
$game = if ($GameDir) { (Resolve-Path $GameDir).Path } else { Join-Path $root "game" }
$sys = Join-Path $game "System"
$exe = Join-Path $sys "hppoa.exe"
$ini = Join-Path $game "HP3Revived.ini"
$log = Join-Path $game "HP3Revived.log"
$frameDir = Join-Path $root "scratch\frames"
if (Get-Process hppoa -ErrorAction SilentlyContinue) { "hppoa.exe is already running (the user may be playing): not starting"; exit 1 }

$saved = if (Test-Path $ini) { Get-Content $ini -Raw } else { $null }
if ($Set) {
    Add-Type -Namespace W -Name P -MemberDefinition '[DllImport("kernel32.dll")] public static extern bool WritePrivateProfileString(string s, string k, string v, string f);'
    foreach ($kv in ($Set -split " " | Where-Object { $_ })) {
        $k, $v = $kv -split "=", 2
        $sec, $key = $k -split "\.", 2
        [W.P]::WritePrivateProfileString($sec, $key, $v, $ini) | Out-Null
    }
}
if ($Fresh) { Remove-Item (Join-Path $sys "HP3Test.ini") -ErrorAction SilentlyContinue }
$userIni = Join-Path $sys "User.ini"
$savedUser = if (Test-Path $userIni) { [IO.File]::ReadAllBytes($userIni) } else { $null }
$playerIni = Join-Path $sys "hppoa.ini"
$savedPlayer = if (Test-Path $playerIni) { [IO.File]::ReadAllBytes($playerIni) } else { $null }
$saves = Join-Path $sys "Save"
$savesAside = Join-Path $root "scratch\saves_aside"
if (-not $KeepSaves) {
    if (Test-Path $savesAside) { throw "$savesAside exists: an earlier run did not put the saved games back" }
    if (Test-Path $saves) { Move-Item $saves $savesAside }
    New-Item -ItemType Directory $saves | Out-Null
}
if ($EngineSet) {   # "Section.Key=value ..." (the last dot splits section and key) written to HP3Test.ini
    Add-Type -Namespace W2 -Name P -MemberDefinition '[DllImport("kernel32.dll", CharSet=CharSet.Unicode)] public static extern bool WritePrivateProfileString(string s, string k, string v, string f);'
    $testIni = Join-Path $sys "HP3Test.ini"
    if (-not (Test-Path $testIni)) { Copy-Item (Join-Path $sys "Default.ini") $testIni }
    foreach ($kv in ($EngineSet -split " " | Where-Object { $_ })) {
        $k, $v = $kv -split "=", 2
        $i = $k.LastIndexOf(".")
        [W2.P]::WritePrivateProfileString($k.Substring(0, $i), $k.Substring($i + 1), $v, $testIni) | Out-Null
    }
}
Remove-Item (Join-Path $sys "Running.ini") -ErrorAction SilentlyContinue
$diKey = "HKCU\System\CurrentControlSet\Control\MediaProperties\PrivateProperties\DirectInput"
$regBefore = (reg.exe query $diKey /s 2>$null | Select-String -SimpleMatch "HPPOA.EXE").Count
$docs = Join-Path ([Environment]::GetFolderPath("MyDocuments")) "Harry Potter e il Prigioniero di Azkaban"
$docsBefore = Test-Path $docs

$env:HP3_TEST_BACKGROUND = "1"
$env:HP3_TEST_FULLSCREEN = if ($Fullscreen) { "1" } else { "0" }
$env:HP3_TEST_MUTE = "1"
$env:HP3_INPUT = $Events
$env:HP3_LOG_LEVEL = $Level
$env:HP3_FRAMES = $Frames
$env:HP3_FRAMES_DIR = $frameDir
$env:HP3_WATCHDOG = "1"
Remove-Item $frameDir -Recurse -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $frameDir | Out-Null
Remove-Item $log -ErrorAction SilentlyContinue
$t0 = Get-Date
$iniArg = if ($PlayerSettings) { "" } else { "-INI=HP3Test.ini" }
$gameArgs = "$Map $iniArg -LOG=hppoa.log -CREATELOG $Args".Trim()
$p = Start-Process -FilePath $exe -WorkingDirectory $sys -ArgumentList $gameArgs -PassThru
if (-not $p.WaitForExit($Seconds * 1000)) {
    $p.Refresh(); "game still running after $Seconds s ({0:n1} s of CPU): closing it" -f $p.TotalProcessorTime.TotalSeconds
    Stop-Process -Id $p.Id -Force
} else { "game exited after {0:n1} s with code 0x{1:X8}" -f ((Get-Date) - $t0).TotalSeconds, $p.ExitCode }
Start-Sleep -Seconds 1
Remove-Item (Join-Path $sys "Running.ini") -ErrorAction SilentlyContinue
if ($null -ne $saved) { Set-Content -Path $ini -Value $saved -NoNewline }
if ($null -ne $savedPlayer) { [IO.File]::WriteAllBytes($playerIni, $savedPlayer) } else { Remove-Item $playerIni -ErrorAction SilentlyContinue }
if ($null -ne $savedUser) { [IO.File]::WriteAllBytes($userIni, $savedUser) } else { Remove-Item $userIni -ErrorAction SilentlyContinue }
if (-not $KeepSaves) {
    Remove-Item $saves -Recurse -Force
    if (Test-Path $savesAside) { Move-Item $savesAside $saves }
}

Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000; StartTime = $t0 } -ErrorAction SilentlyContinue |
    Where-Object { $_.Message -match 'hppoa.exe' } | ForEach-Object { "CRASH: " + (($_.Message -split "`n")[0..6] -join " | ") }
python (Join-Path $PSScriptRoot "sheet.py") $frameDir (Join-Path $root "scratch\sheet.png")

"---- registry and Documents"
$written = $false
foreach ($k in @("HKCU\Software\Electronic Arts\Harry Potter and the Prisoner of Azkaban", "HKCU\Software\KnowWonder",
                 "HKCU\Software\Unreal Technology")) {
    if (reg.exe query $k 2>$null) { "PRESENT: $k"; $written = $true }
}
$regAfter = (reg.exe query $diKey /s 2>$null | Select-String -SimpleMatch "HPPOA.EXE").Count
if ($regAfter -gt $regBefore) { "WRITTEN: DirectInput's MediaProperties entry for HPPOA.EXE"; $written = $true }
if (-not $docsBefore -and (Test-Path $docs)) { "WRITTEN: $docs"; $written = $true }
if (-not $written) { "nothing written" }

if (Test-Path $log) {
    "---- HP3Revived.log"
    $lines = Get-Content $log
    if ($Grep) { $lines = $lines | Select-String $Grep }
    $lines | Select-Object -First 200
}
$elog = Join-Path $sys "hppoa.log"
if (Test-Path $elog) {
    "---- hppoa.log (last $EngineLogLines lines)"
    Get-Content $elog | Select-Object -Last $EngineLogLines
}
