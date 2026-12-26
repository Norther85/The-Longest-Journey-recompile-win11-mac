<#
.SYNOPSIS
  The Longest Journey - static recompilation, start to finish, on Windows 10/11.

.DESCRIPTION
  1. Checks what the build needs and says how to get anything missing
     (-InstallMissing gets it with winget and pip).
  2. Finds your game, English, Polish or both: -GameDir, else what an earlier
     run used, else an unpacked copy in extract\, else the GOG installer in cd\
     (unpacked with innoextract, never run), else the GOG install.
  3. Recompiles game.exe and its four engine DLLs to C and builds the 32-bit
     host, once per language: rebase -> catalog -> lift -> build. A stage whose
     inputs have not changed since its last run is skipped (-Force redoes all).
  4. Checks the new programs: each maps its game and binds every import.
  5. Puts a shortcut on the desktop and in the Start menu. -Restore removes it.

  Your GOG install is not changed: the recompiled game is a program of its own,
  tlj-recomp\build\tlj.exe, that reads the game's data.

  Nothing of the game is downloaded or uploaded: the C is made from your copy
  and stays on this machine.

.EXAMPLE
  .\build.ps1 -CheckOnly
.EXAMPLE
  .\build.ps1                                   # find the game, build, shortcut
.EXAMPLE
  .\build.ps1 -GameDir "C:\GOG Games\The Longest Journey"
.EXAMPLE
  .\build.ps1 -Lang pl                          # one language only
.EXAMPLE
  .\build.ps1 -Restore                          # remove the shortcuts
#>
[CmdletBinding()]
param(
    [string]$GameDir,             # a folder with game.exe; its language is recognised
    [string[]]$Lang,              # en, pl, or en,pl; default: every one that is found
    [switch]$CheckOnly,           # the requirements, nothing else
    [switch]$InstallMissing,      # winget/pip what is missing
    [switch]$NoInstall,           # build, no shortcuts
    [switch]$Restore,             # remove the shortcuts
    [switch]$Force,               # redo every stage
    [ValidateSet('RelWithDebInfo', 'Release', 'Debug')]
    [string]$BuildType = 'RelWithDebInfo'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

$Root     = Split-Path -Parent $MyInvocation.MyCommand.Path
$Proj     = Join-Path $Root 'tlj-recomp'
$BuildDir = Join-Path $Proj 'build'
$Logs     = Join-Path $Proj 'work\logs'
$GogId    = '1207658794'
$ShortcutName = 'The Longest Journey (recompiled).lnk'

# One entry per release: GOG build 142 (24607). The DLLs tell them apart, the
# game.exe is the same file. The folders are the ones tools\rebase.py uses.
$GameSha = '7a431e0a1eee1247d04bc1547682af72e92147c59bb97658ab1120b19559a4b1'
$Langs = [ordered]@{
    en = @{ Name = 'English'; Link = 'game';    Unpack = 'gog';    Work = 'work';    Gen = 'gen';    Exe = 'tlj.exe'
            Dx = '2a627f8018beecf2fb64488d4adb57b5db4e2064fc504f07e67ec189210b8340' }
    pl = @{ Name = 'Polish';  Link = 'game-pl'; Unpack = 'gog-pl'; Work = 'work\pl'; Gen = 'gen-pl'; Exe = 'tlj-pl.exe'
            Dx = '5777f1f4b2bce0571979b9116954e9cee0c3e58f8418d313ca446d257f02c1b1' }
}
$Modules = @('game.exe', 'DX_Module.dll', 'w_module.dll', 's_module.dll', 'l_module.dll')

# ---------------------------------------------------------------- output ----
function Step($t)  { Write-Host ''; Write-Host "== $t" -ForegroundColor Cyan }
function Ok($t)    { Write-Host "  [ ok ] $t" -ForegroundColor Green }
function Warn($t)  { Write-Host "  [warn] $t" -ForegroundColor Yellow }
function Bad($t)   { Write-Host "  [MISS] $t" -ForegroundColor Red }
function Info($t)  { Write-Host "         $t" -ForegroundColor DarkGray }
function Die($t)   { Write-Host ''; Write-Host "error: $t" -ForegroundColor Red; exit 1 }

function Sha256($path) { (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash.ToLower() }

# ------------------------------------------------------ the game folders ----
# 'en' or 'pl' for a folder that holds a known release, else $null.
function Get-GameLang($d) {
    if (-not $d) { return $null }
    $exe = Join-Path $d 'game.exe'; $dx = Join-Path $d 'DX_Module.dll'
    if (-not (Test-Path -LiteralPath $exe) -or -not (Test-Path -LiteralPath $dx) -or
        -not (Test-Path -LiteralPath (Join-Path $d 'x.xarc'))) { return $null }
    if ((Sha256 $exe) -ne $GameSha) { return $null }
    $h = Sha256 $dx
    foreach ($l in $Langs.Keys) { if ($Langs[$l].Dx -eq $h) { return $l } }
    return $null
}

function Find-GogGame {
    foreach ($k in @("HKLM:\SOFTWARE\WOW6432Node\GOG.com\Games\$GogId", "HKLM:\SOFTWARE\GOG.com\Games\$GogId")) {
        try { $p = (Get-ItemProperty -LiteralPath $k -ErrorAction Stop).path; if ($p -and (Test-Path -LiteralPath $p)) { return $p } } catch {}
    }
    return $null
}

# The GOG installer of a language in cd\: the Polish one has "(polish)" in its name.
function Get-Installer($l) {
    $all = @(Get-ChildItem -LiteralPath (Join-Path $Root 'cd') -Filter 'setup_the_longest_journey_*.exe' -ErrorAction SilentlyContinue)
    $hit = @($all | Where-Object { if ($l -eq 'pl') { $_.Name -match 'polish' } else { $_.Name -notmatch '\((polish|french|german|russian|spanish|italian)\)' } })
    if ($hit.Count) { return $hit[0].FullName }
    return $null
}

# What each language is built from: @{ en = @{ Dir = ... } or @{ Installer = ... } }
function Resolve-Games {
    $found = [ordered]@{}
    if ($GameDir) {
        $d = Resolve-Path -LiteralPath $GameDir -ErrorAction SilentlyContinue
        if (-not $d) { Die "$GameDir does not exist" }
        $l = Get-GameLang $d.Path
        if (-not $l) { Die "$GameDir is not the GOG release this project knows (build 142, English or Polish)" }
        $found[$l] = @{ Dir = $d.Path }
    }
    $gog = $null; $gogLang = $null; $asked = $false
    foreach ($l in $Langs.Keys) {
        if ($found.Contains($l) -or ($Lang -and $Lang -notcontains $l)) { continue }
        $link = Join-Path $Proj $Langs[$l].Link
        $unpacked = Join-Path $Root ('extract\' + $Langs[$l].Unpack)
        if ((Get-GameLang $link) -eq $l)     { $found[$l] = @{ Dir = $link }; continue }
        if ((Get-GameLang $unpacked) -eq $l) { $found[$l] = @{ Dir = $unpacked }; continue }
        $inst = Get-Installer $l
        if ($inst) { $found[$l] = @{ Installer = $inst }; continue }
        if (-not $asked) { $asked = $true; $gog = Find-GogGame; $gogLang = Get-GameLang $gog }
        if ($gogLang -eq $l) { $found[$l] = @{ Dir = $gog } }
    }
    if ($Lang) { foreach ($l in @($found.Keys)) { if ($Lang -notcontains $l) { $found.Remove($l) } } }
    return $found
}

# tlj-recomp\game (game-pl) is a junction to the game's folder: the tools and
# the program find the game there.
function Set-GameLink($l, $dir) {
    $link = Join-Path $Proj $Langs[$l].Link
    if ($dir -eq $link) { return }
    $item = Get-Item -LiteralPath $link -Force -ErrorAction SilentlyContinue
    if ($item) {
        if (-not ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { Die "$link is a real folder, not a link; move it away first" }
        $was = @($item.Target)[0]
        if ($was -and ($was.TrimEnd('\') -eq $dir.TrimEnd('\'))) { return }
        Warn "$($Langs[$l].Name): the game folder was $was; saves made there stay there"
        [IO.Directory]::Delete($link)            # the link only, never what it points to
    }
    New-Item -ItemType Junction -Path $link -Target $dir | Out-Null
}

# ------------------------------------------------------------ the tools ----
$script:Py = $null
$script:VS = $null
$script:Missing = @()

# A native program, its stderr not an error: Windows PowerShell 5.1 turns
# stderr output into a terminating error under -ErrorAction Stop.
function Invoke-Quiet([scriptblock]$cmd) {
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $cmd 2>$null } finally { $ErrorActionPreference = $old }
}

function Find-Python {
    foreach ($c in @(@('py', '-3'), @('python'), @('python3'))) {
        $exe = Get-Command $c[0] -ErrorAction SilentlyContinue
        if (-not $exe) { continue }
        # the Microsoft Store's python.exe stub prints nothing useful
        if ($exe.Source -like '*\WindowsApps\python*') { continue }
        $pre = @($c | Select-Object -Skip 1)
        # no quotes inside: 5.1 drops them on the way to a native program
        $v = Invoke-Quiet { & $exe.Source @pre -c 'import sys;print(sys.version.split()[0])' }
        if ($LASTEXITCODE -eq 0 -and $v) {
            return @{ Exe = $exe.Source; Args = $pre; Version = [version](($v | Select-Object -First 1).Trim() -replace '[^0-9.].*$', '') }
        }
    }
    return $null
}

function Invoke-Py {
    param([Parameter(ValueFromRemainingArguments = $true)] $Rest)
    & $script:Py.Exe @($script:Py.Args + $Rest)
}

function Find-VS {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { return $null }
    $p = Invoke-Quiet { & $vswhere -latest -products * -version '[16.0,)' `
           -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath }
    if ($p) {
        $ver = Invoke-Quiet { & $vswhere -latest -products * -version '[16.0,)' `
                 -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property catalog_productDisplayVersion }
        return @{ Path = @($p)[0]; Version = @($ver)[0] }
    }
    return $null
}

function Need($what, $fix, $winget) {
    Bad $what
    Info "fix: $fix"
    $script:Missing += @{ What = $what; Winget = $winget }
}

function Test-Requirements($games) {
    Step 'Requirements'
    $script:Missing = @()

    # Windows 10/11, 64-bit
    $os = [Environment]::OSVersion.Version
    $caption = (Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue).Caption
    if ($os.Major -ge 10 -and [Environment]::Is64BitOperatingSystem) { Ok "$caption ($os), 64-bit" }
    else { Need "Windows 10 or 11, 64-bit (found $os)" 'this build runs on 64-bit Windows 10/11 only' $null }

    # disk: 1 GB for the build, 2 GB for each installer to unpack
    $want = 1 + 2 * @($games.Values | Where-Object { $_.ContainsKey('Installer') }).Count
    $drive = (Get-Item -LiteralPath $Root).PSDrive
    $free = [math]::Round($drive.Free / 1GB, 1)
    if ($free -ge $want) { Ok "$free GB free on $($drive.Name): ($want GB needed)" }
    else { Need "$want GB free on $($drive.Name): (have $free GB)" 'free some space' $null }

    # Python 3.10+ with pefile and capstone
    $script:Py = Find-Python
    if (-not $script:Py) {
        Need 'Python 3.10+' 'winget install Python.Python.3.12  (then open a new terminal)' 'Python.Python.3.12'
    } elseif ($script:Py.Version -lt [version]'3.10') {
        Need "Python 3.10+ (found $($script:Py.Version))" 'winget install Python.Python.3.12' 'Python.Python.3.12'
    } else {
        Ok "Python $($script:Py.Version) ($($script:Py.Exe))"
        foreach ($mod in @('pefile', 'capstone')) {
            Invoke-Quiet { Invoke-Py -c "import $mod" } | Out-Null
            if ($LASTEXITCODE -eq 0) { Ok "Python module $mod" }
            else { Need "Python module $mod" "$($script:Py.Exe) $($script:Py.Args -join ' ') -m pip install --user pefile capstone" "pip:$mod" }
        }
    }

    # Visual Studio 2019/2022 (or Build Tools) with the C++ x86/x64 tools, CMake, Ninja
    $script:VS = Find-VS
    if (-not $script:VS) {
        Need 'Visual Studio 2022 (or its Build Tools) with "Desktop development with C++"' `
             'winget install Microsoft.VisualStudio.2022.BuildTools --override "--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"' `
             'vs'
    } else {
        Ok "Visual Studio $($script:VS.Version) C++ tools ($($script:VS.Path))"
        $cm = Join-Path $script:VS.Path 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
        $nj = Join-Path $script:VS.Path 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
        if ((Test-Path $cm) -or (Get-Command cmake -ErrorAction SilentlyContinue)) { Ok 'CMake' }
        else { Need 'CMake 3.20+' 'add the "C++ CMake tools for Windows" component, or: winget install Kitware.CMake' 'Kitware.CMake' }
        if ((Test-Path $nj) -or (Get-Command ninja -ErrorAction SilentlyContinue)) { Ok 'Ninja' }
        else { Need 'Ninja' 'add the "C++ CMake tools for Windows" component, or: winget install Ninja-build.Ninja' 'Ninja-build.Ninja' }
    }

    # the game, in one language at least
    $unpack = $false
    foreach ($l in $Langs.Keys) {
        $n = $Langs[$l].Name
        if (-not $games.Contains($l)) {
            if ($Lang -contains $l) { Need "the $n game" "put its GOG installer in cd\ (both files), or pass -GameDir" $null }
            else { Info "$n game: not found, left out" }
            continue
        }
        $g = $games[$l]
        if ($g.ContainsKey('Dir')) { Ok "$n game, GOG build 142 ($($g.Dir))" }
        else { $unpack = $true; Ok "$n GOG installer ($(Split-Path -Leaf $g.Installer)), will be unpacked" }
    }
    if (-not $games.Count -and -not $Lang) {
        Need 'the game: nothing in cd\ or extract\, and no known GOG install' `
             'put setup_the_longest_journey_*.exe and its -1.bin in cd\, or pass -GameDir "<folder with game.exe>"' $null
    }
    if ($unpack) {
        if (Get-Command innoextract -ErrorAction SilentlyContinue) { Ok 'innoextract' }
        else { Need 'innoextract, to unpack the GOG installer' 'winget install dscharrer.innoextract' 'dscharrer.innoextract' }
    }

    Write-Host ''
    if ($script:Missing.Count) {
        Write-Host "  $($script:Missing.Count) requirement(s) missing." -ForegroundColor Red
        return $false
    }
    Write-Host '  everything needed is here.' -ForegroundColor Green
    return $true
}

function Install-Missing {
    Step 'Installing what is missing'
    $winget = Get-Command winget -ErrorAction SilentlyContinue
    foreach ($m in $script:Missing) {
        $id = $m.Winget
        if (-not $id) { Warn "cannot install by itself: $($m.What)"; continue }
        if ($id -like 'pip:*') {
            Info "pip install $($id.Substring(4))"
            Invoke-Py -m pip install --user $id.Substring(4) | Out-Host
        } elseif (-not $winget) {
            Warn "winget is not available; install by hand: $($m.What)"
        } elseif ($id -eq 'vs') {
            Info 'Visual Studio 2022 Build Tools with the C++ workload (several GB, takes a while)'
            winget install --id Microsoft.VisualStudio.2022.BuildTools -e --accept-package-agreements --accept-source-agreements `
                --override '--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended' | Out-Host
        } else {
            Info "winget install $id"
            winget install --id $id -e --accept-package-agreements --accept-source-agreements | Out-Host
        }
    }
    # a fresh PATH for what winget just added
    $env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
}

function Expand-Installer($l, $inst) {
    $out = Join-Path $Root ('extract\' + $Langs[$l].Unpack)
    Step "Unpacking $(Split-Path -Leaf $inst)"
    New-Item -ItemType Directory -Force $out | Out-Null
    $log = Join-Path $Root "extract\innoextract-$l.log"
    Invoke-Logged $log { innoextract -s --gog -d $out $inst }
    if ($LASTEXITCODE -ne 0) { Die "innoextract failed; see $log" }
    if ((Get-GameLang $out) -ne $l) { Die "$out is not the $($Langs[$l].Name) GOG build 142 this project knows" }
    # What GOG's own setup changes after unpacking: the game draws with its
    # software renderer, into one buffer. Latin-1, so no byte is changed otherwise.
    $ini = Join-Path $out 'preferences.ini'
    $enc = [Text.Encoding]::GetEncoding(28591)
    $t = [IO.File]::ReadAllText($ini, $enc)
    $t = $t -replace '(?m)^bool_UseHardware=1', 'bool_UseHardware=0' -replace '(?m)^bool_IsDoubleBuffer=1', 'bool_IsDoubleBuffer=0'
    if ($t -notmatch 'bool_AllowUseWBuffer') { $t = $t -replace '(?m)^(bool_ForceSingleBuffer=\d)(\r?\n)', '$1$2bool_AllowUseWBuffer=0$2' }
    [IO.File]::WriteAllText($ini, $t, $enc)
    Ok "unpacked to $out"
    return $out
}

# ------------------------------------------------------------ the stages ----
# A stage is skipped when a stamp file holds the same key as now: the hashes
# of its inputs. The keys chain (each stage's key includes the one before),
# so a new game or a new toolkit redoes everything after it.
function Get-TreeKey($paths) {
    $sb = New-Object System.Text.StringBuilder
    foreach ($p in $paths) {
        if (Test-Path -LiteralPath $p -PathType Container) {
            Get-ChildItem -LiteralPath $p -Recurse -File |
                Where-Object { $_.Extension -match '^\.(py|c|h|cmake|json|txt|cmd)$' -and $_.FullName -notmatch '\\__pycache__\\' } |
                Sort-Object FullName | ForEach-Object { [void]$sb.Append($_.Name).Append((Sha256 $_.FullName)) }
        } elseif (Test-Path -LiteralPath $p) {
            [void]$sb.Append((Split-Path -Leaf $p)).Append((Sha256 $p))
        }
    }
    $bytes = [Text.Encoding]::UTF8.GetBytes($sb.ToString())
    $sha = [Security.Cryptography.SHA256]::Create()
    return ([BitConverter]::ToString($sha.ComputeHash($bytes)) -replace '-', '').ToLower()
}

function Invoke-Stage($name, $stamp, $key, $outputs, [scriptblock]$body) {
    $have = $true
    foreach ($o in $outputs) { if (-not (Test-Path -LiteralPath $o)) { $have = $false } }
    if (-not $Force -and $have -and (Test-Path -LiteralPath $stamp) -and ((Get-Content -Raw -LiteralPath $stamp).Trim() -eq $key)) {
        Ok "$name : up to date, skipped"
        return
    }
    $log = Join-Path $Logs "$($name -replace ' ', '-').log"
    Info "$name ... (log: $log)"
    $t = [Diagnostics.Stopwatch]::StartNew()
    & $body $log
    if ($LASTEXITCODE -ne 0) {
        Get-Content -LiteralPath $log -Tail 25 -ErrorAction SilentlyContinue | ForEach-Object { Info $_ }
        Die "$name failed (exit $LASTEXITCODE); the whole log is $log"
    }
    foreach ($o in $outputs) { if (-not (Test-Path -LiteralPath $o)) { Die "$name made no $o; see $log" } }
    Set-Content -LiteralPath $stamp -Value $key -Encoding ASCII
    Ok ("$name : done in {0:n0} s" -f $t.Elapsed.TotalSeconds)
}

function Invoke-Logged($log, [scriptblock]$cmd) {
    # Python and MSVC write progress to stderr: both streams go to the log,
    # and the exit code is the tool's, not PowerShell's.
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $cmd *>&1 | ForEach-Object { "$_" } | Out-File -LiteralPath $log -Encoding utf8 }
    finally { $ErrorActionPreference = $old }
}

function Build-All($which) {
    Step 'Recompiling'
    New-Item -ItemType Directory -Force $Logs | Out-Null
    $env:PCRECOMP = Join-Path $Root 'pcrecomp'
    $env:TLJ_GAME = $null                         # the junctions decide
    $toolkit = Get-TreeKey @((Join-Path $Root 'pcrecomp\tools'))
    $rebasePy = Join-Path $Proj 'tools\rebase.py'
    $all = ''
    Push-Location $Proj
    try {
        foreach ($l in $which) {
            $c = $Langs[$l]
            $env:TLJ_LANG = $l
            $work = Join-Path $Proj $c.Work
            New-Item -ItemType Directory -Force $work | Out-Null
            $seeds = Join-Path $Proj 'tools\seeds'
            if ($l -ne 'en') { $seeds = Join-Path $seeds $l }
            $game = Join-Path $Proj $c.Link
            $kRebase  = Get-TreeKey (@($Modules | ForEach-Object { Join-Path $game $_ }) + $rebasePy)
            $kCatalog = $kRebase + (Get-TreeKey (@((Join-Path $Proj 'tools\catalog.py')) + @(Get-ChildItem -LiteralPath $seeds -Filter '*.json' | ForEach-Object { $_.FullName }))) + $toolkit
            $kLift    = $kCatalog + (Get-TreeKey @((Join-Path $Proj 'run_lift.py')))
            $all += $kLift
            Invoke-Stage "$l rebase" (Join-Path $work 'rebase.stamp') $kRebase @($Modules | ForEach-Object { Join-Path $work "rebased\$_" }) {
                param($log) Invoke-Logged $log { Invoke-Py tools\rebase.py }
            }
            Invoke-Stage "$l catalog" (Join-Path $work 'catalog.stamp') $kCatalog @($Modules | ForEach-Object { Join-Path $work "$_.functions.json" }) {
                param($log) Invoke-Logged $log { Invoke-Py tools\catalog.py --force }
            }
            Invoke-Stage "$l lift" (Join-Path $work 'lift.stamp') $kLift @((Join-Path $Proj "src\recomp\$($c.Gen)\recomp_dispatch.c")) {
                param($log) Invoke-Logged $log { Invoke-Py run_lift.py }
            }
            $stats = Get-Content -Raw (Join-Path $work 'lift_stats.json') | ConvertFrom-Json
            $n = 0; $e = 0
            foreach ($m in $Modules) { $n += $stats.$m.lifted; $e += $stats.$m.errors }
            Info "$($c.Name): $n functions, $e lift errors"
        }
        Invoke-Stage 'resources' (Join-Path $Proj 'work\resources.stamp') (Get-TreeKey @((Join-Path $Proj 'tools\resources.py'), $rebasePy)) @((Join-Path $Proj 'work\tlj.rc')) {
            param($log) Invoke-Logged $log { Invoke-Py tools\resources.py }
        }
        $kBuild = $all + (Get-TreeKey @((Join-Path $Proj 'src\runtime'), (Join-Path $Proj 'CMakeLists.txt'), (Join-Path $Proj 'build.cmd'),
                                        (Join-Path $Root 'pcrecomp\runtime'), (Join-Path $Root 'pcrecomp\cmake'))) + $BuildType
        Invoke-Stage 'build' (Join-Path $Proj 'work\build.stamp') $kBuild @($which | ForEach-Object { Join-Path $BuildDir $Langs[$_].Exe }) {
            param($log)
            $env:BUILD_TYPE = $BuildType
            $env:BUILD_DIR = 'build'
            Invoke-Logged $log { cmd /c (Join-Path $Proj 'build.cmd') }
        }
    } finally { Pop-Location; $env:TLJ_LANG = $null }
}

function Test-Hosts($which) {
    Step 'Checking the new programs'
    foreach ($l in $which) {
        $exe = Join-Path $BuildDir $Langs[$l].Exe
        $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
        $out = & $exe --dry-run 2>&1 | ForEach-Object { "$_" }
        $code = $LASTEXITCODE
        $ErrorActionPreference = $old
        if ($code -ne 0 -or -not ($out -match 'dry run OK')) {
            $out | ForEach-Object { Info $_ }
            Die "$($Langs[$l].Exe) did not map and bind the game (see above)"
        }
        Ok "$($Langs[$l].Exe) maps the $($Langs[$l].Name) game and binds every import"
    }
}

# ------------------------------------------------------- install, restore ----
function Get-ShortcutPaths {
    return @([Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('Programs')) |
        Where-Object { $_ } | ForEach-Object { Join-Path $_ $ShortcutName }
}

function Install-Shortcuts($which) {
    Step 'Shortcuts'
    $first = @($which)[0]                         # tlj.exe when it is there: it starts the language used last
    $exe = Join-Path $BuildDir $Langs[$first].Exe
    $shell = New-Object -ComObject WScript.Shell
    foreach ($p in Get-ShortcutPaths) {
        $s = $shell.CreateShortcut($p)
        $s.TargetPath = $exe
        $s.WorkingDirectory = $BuildDir
        $s.IconLocation = "$exe,0"
        $s.Description = 'The Longest Journey, recompiled'
        $s.Save()
        Ok $p
    }
    Info "play: the shortcut, or double-click $exe"
    Info 'your GOG install is not changed; .\build.ps1 -Restore removes the shortcuts'
}

function Remove-Shortcuts {
    Step 'Removing the shortcuts'
    $n = 0
    foreach ($p in Get-ShortcutPaths) {
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p; Ok "removed $p"; $n++ }
    }
    if (-not $n) { Ok 'nothing to remove' }
    Info 'the game itself was never changed. Saves are in tlj-recomp\game\Save and game-pl\Save'
}

# ------------------------------------------------------------------ main ----
Write-Host 'The Longest Journey - static recompilation for Windows' -ForegroundColor White

if ($Restore) { Remove-Shortcuts; exit 0 }
$Lang = @($Lang | Where-Object { $_ } | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim().ToLower() })   # -File passes "en,pl" as one word
foreach ($l in $Lang) { if (-not $Langs.Contains($l)) { Die "-Lang: en or pl, not $l" } }

$games = Resolve-Games
$ready = Test-Requirements $games
if (-not $ready -and $InstallMissing) {
    Install-Missing
    $ready = Test-Requirements $games
}
if ($CheckOnly) { if ($ready) { exit 0 } else { exit 1 } }
if (-not $ready) { Die 'requirements missing (above). -InstallMissing gets what winget and pip can.' }

if (Get-Process -Name tlj, tlj-pl -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($BuildDir, 'OrdinalIgnoreCase') }) {
    Die 'the recompiled game is running; quit it first'
}
$build = @($Langs.Keys | Where-Object { $games.Contains($_) })
foreach ($l in $build) {
    $g = $games[$l]
    $dir = if ($g.ContainsKey('Dir')) { $g.Dir } else { Expand-Installer $l $g.Installer }
    Set-GameLink $l $dir
}
Build-All $build
Test-Hosts $build
if ($NoInstall) {
    Write-Host ''
    Ok "built in $BuildDir (no shortcuts: -NoInstall)"
    Info "play: double-click $(Join-Path $BuildDir $Langs[$build[0]].Exe)"
    exit 0
}
Install-Shortcuts $build
