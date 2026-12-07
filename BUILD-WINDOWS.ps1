# Build the PC port of Phantom Hourglass from YOUR OWN game, on Windows, in one go.
# No WSL, no installs: every tool is downloaded into a work folder (C:\PHBuild by
# default) and used from there. Double-click BUILD-WINDOWS.bat, or run:
#
#   powershell -ExecutionPolicy Bypass -File BUILD-WINDOWS.ps1 [-Rom "path\to\game.nds"] [-Work C:\PHBuild]
#
# It finds your ROM (next to this folder, in a roms\ folder, or asks), checks it is the
# USA release, translates the game's code to C and compiles dist\ph-native-win\.
# Nothing made from the game is downloaded or uploaded; the result is for you only.
param(
    [string]$Rom = "",
    [string]$Work = "$env:SystemDrive\PHBuild",
    [switch]$Clean
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"   # Invoke-WebRequest is much faster without the progress bar
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$UsaSha1 = "4c8f52dd719918bbcd46e73a8bae8628139c1b85"

# pinned versions (the ones the port is built and tested with)
$DecompCommit = "f0799bd6038be6858499ec68f0d03cdbbfa53d0b"
$DsdVersion = "v0.11.0"
$PyVersion = "3.12.7"
$GccZip = "https://github.com/brechtsanders/winlibs_mingw/releases/download/16.2.0posix-14.0.0-ucrt-r1/winlibs-x86_64-posix-seh-gcc-16.2.0-mingw-w64ucrt-14.0.0-r1.zip"
$SdlVersion = "2.32.10"
$UnicornVersion = "2.1.4"

function Say($n, $text) { Write-Host ""; Write-Host "== $n  $text" -ForegroundColor Cyan }
function Fail($text) { Write-Host ""; Write-Host $text -ForegroundColor Red; Read-Host "Press Enter to close"; exit 1 }
function Fetch($url, $out) {
    if (Test-Path $out) { return }
    Write-Host "   downloading $(Split-Path -Leaf $out) ..."
    $tmp = "$out.part"
    Invoke-WebRequest -Uri $url -OutFile $tmp -UseBasicParsing
    Move-Item $tmp $out -Force
}
function Unzip($zip, $dest) {
    if (Test-Path $dest) { return }
    Write-Host "   unpacking $(Split-Path -Leaf $zip) ..."
    Expand-Archive -Path $zip -DestinationPath "$dest.part" -Force
    Move-Item "$dest.part" $dest -Force
}
function Sha1($p) { (Get-FileHash -Algorithm SHA1 -LiteralPath $p).Hash.ToLower() }

try {
    if ($Work -match " ") { Fail "The work folder can't have spaces in its path (the compiler's tools don't like them): $Work" }
    if ($Clean -and (Test-Path $Work)) { Remove-Item -Recurse -Force $Work }
    New-Item -ItemType Directory -Force -Path $Work, "$Work\dl" | Out-Null

    Say "1/7" "your ROM"
    if (-not $Rom) {
        $cands = @()
        foreach ($d in @($Here, (Split-Path -Parent $Here), "$Here\roms", "$(Split-Path -Parent $Here)\roms")) {
            if (Test-Path $d) { $cands += Get-ChildItem -LiteralPath $d -Filter *.nds -File -ErrorAction SilentlyContinue }
        }
        foreach ($c in $cands) { if ($c.Length -eq 67108864 -and (Sha1 $c.FullName) -eq $UsaSha1) { $Rom = $c.FullName; break } }
    }
    if (-not $Rom) {
        Add-Type -AssemblyName System.Windows.Forms
        $dlg = New-Object System.Windows.Forms.OpenFileDialog
        $dlg.Title = "Your Phantom Hourglass (USA) ROM"
        $dlg.Filter = "DS ROM (*.nds)|*.nds"
        if ($dlg.ShowDialog() -ne "OK") { Fail "No ROM chosen." }
        $Rom = $dlg.FileName
    }
    if ((Sha1 $Rom) -ne $UsaSha1) { Fail "That isn't the Phantom Hourglass (USA) ROM this port is made for:`n$Rom`nDump your own cartridge of the USA release and try again." }
    Write-Host "   $Rom"

    Say "2/7" "Python $PyVersion (portable)"
    $Py = "$Work\python\python.exe"
    if (-not (Test-Path $Py)) {
        Fetch "https://www.python.org/ftp/python/$PyVersion/python-$PyVersion-embed-amd64.zip" "$Work\dl\python.zip"
        Unzip "$Work\dl\python.zip" "$Work\python"
        # the embeddable Python ignores site-packages until "import site" is switched on
        $pth = Get-ChildItem "$Work\python\python*._pth" | Select-Object -First 1
        (Get-Content $pth.FullName) -replace '^#\s*import site', 'import site' | Set-Content $pth.FullName
        Fetch "https://bootstrap.pypa.io/get-pip.py" "$Work\dl\get-pip.py"
        & $Py "$Work\dl\get-pip.py" --no-warn-script-location | Out-Null
    }
    & $Py -m pip install --quiet --no-warn-script-location pyyaml "unicorn==$UnicornVersion"
    if ($LASTEXITCODE -ne 0) { Fail "pip couldn't install pyyaml / unicorn." }

    Say "3/7" "GCC (WinLibs, portable)"
    Fetch $GccZip "$Work\dl\gcc.zip"
    Unzip "$Work\dl\gcc.zip" "$Work\gcc"
    $GccBin = (Get-ChildItem -Path "$Work\gcc" -Recurse -Filter gcc.exe | Select-Object -First 1).DirectoryName
    $env:PATH = "$GccBin;$env:PATH"

    Say "4/7" "SDL $SdlVersion and Unicorn $UnicornVersion"
    Fetch "https://github.com/libsdl-org/SDL/releases/download/release-$SdlVersion/SDL2-devel-$SdlVersion-mingw.zip" "$Work\dl\sdl.zip"
    Unzip "$Work\dl\sdl.zip" "$Work\sdl"
    $Sdl = (Get-ChildItem -Path "$Work\sdl" -Recurse -Directory -Filter x86_64-w64-mingw32 | Select-Object -First 1).FullName
    $UcPkg = & $Py -c "import unicorn, os; print(os.path.dirname(unicorn.__file__))"
    $UcDll = (Get-ChildItem -Path $UcPkg -Recurse -Filter unicorn.dll | Select-Object -First 1).FullName
    $UcInc = (Get-ChildItem -Path $UcPkg -Recurse -Directory -Filter include -ErrorAction SilentlyContinue | Where-Object { Test-Path "$($_.FullName)\unicorn\unicorn.h" } | Select-Object -First 1).FullName
    if (-not $UcInc) {   # headers from the Unicorn source release
        Fetch "https://github.com/unicorn-engine/unicorn/archive/refs/tags/$UnicornVersion.zip" "$Work\dl\unicorn-src.zip"
        Unzip "$Work\dl\unicorn-src.zip" "$Work\unicorn-src"
        $UcInc = (Get-ChildItem -Path "$Work\unicorn-src" -Directory | Select-Object -First 1).FullName + "\include"
    }
    if (-not $UcDll -or -not $Sdl) { Fail "Unicorn or SDL didn't unpack as expected." }

    Say "5/7" "the zeldaret/ph decomp (where the game's code is) and your ROM's files"
    Fetch "https://github.com/zeldaret/ph/archive/$DecompCommit.zip" "$Work\dl\decomp.zip"
    Unzip "$Work\dl\decomp.zip" "$Work\decomp-src"
    $Decomp = (Get-ChildItem -Path "$Work\decomp-src" -Directory | Select-Object -First 1).FullName
    Fetch "https://github.com/AetiasHax/ds-decomp/releases/download/$DsdVersion/dsd-windows-x86_64.exe" "$Work\dl\dsd.exe"
    if (-not (Test-Path "$Decomp\extract\usa\config.yaml")) {
        & "$Work\dl\dsd.exe" rom extract --rom $Rom --output-path "$Decomp\extract\usa"
        if ($LASTEXITCODE -ne 0) { Fail "Extracting the ROM failed." }
    }

    Say "6/7" "translating the game's code to C"
    $Src = "$Work\src"
    if (Test-Path $Src) { Remove-Item -Recurse -Force $Src }
    New-Item -ItemType Directory -Force -Path $Src | Out-Null
    Copy-Item -Recurse "$Here\runtime", "$Here\recomp" $Src
    & $Py "$Src\recomp\recomp.py" $Decomp --out "$Work\gen"
    if ($LASTEXITCODE -ne 0) { Fail "The translator failed." }

    Say "7/7" "compiling (several minutes; uses every core)"
    $B = "$Work\build"
    New-Item -ItemType Directory -Force -Path $B | Out-Null
    $W = $Work -replace '\\', '/'
    $SdlF = $Sdl -replace '\\', '/'; $UcIncF = $UcInc -replace '\\', '/'; $UcDllF = $UcDll -replace '\\', '/'
    $mk = @"
CC := gcc
GEN := $W/gen
RT := $W/src/runtime/src
GOBJS := `$(patsubst `$(GEN)/%.c,gen_%.o,`$(wildcard `$(GEN)/*.c))
ROBJS := `$(patsubst `$(RT)/%.c,rt_%.o,`$(wildcard `$(RT)/*.c))
INC := -I$W/src/runtime/include -I$UcIncF -I$SdlF/include
GFLAGS := -std=gnu17 -fpermissive -O1 -fno-stack-protector -w -fno-strict-aliasing `$(INC)
RFLAGS := -std=gnu17 -fpermissive -O2 -fno-stack-protector -w -fno-strict-aliasing -DPH_SDL -DPH_DLG_FILE=\"$W/src/runtime/data/dialogue.txt\" `$(INC)
include $W/src/runtime/link_order.mk
ph-native.exe: `$(LINKOBJS)
	`$(CC) -o `$@ `$^ $UcDllF -L$SdlF/lib -lSDL2 -lcomdlg32 -lwinhttp -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic -static-libgcc -Wl,--stack,16777216 -Wl,--disable-dynamicbase,--disable-high-entropy-va -s
gen_%.o: `$(GEN)/%.c
	`$(CC) `$(GFLAGS) -c `$< -o `$@
rt_%.o: `$(RT)/%.c `$(wildcard $W/src/runtime/include/*.h) `$(wildcard `$(RT)/*.inc)
	`$(CC) `$(RFLAGS) -c `$< -o `$@
rt_dialogue.o: $W/src/runtime/data/dialogue.txt
"@
    Set-Content -Path "$B\Makefile" -Value $mk -Encoding ASCII
    $jobs = [Environment]::ProcessorCount
    Push-Location $B
    & mingw32-make -j $jobs SHELL=cmd.exe
    $ok = $LASTEXITCODE -eq 0
    Pop-Location
    if (-not $ok) { Fail "Compiling failed (see the messages above)." }

    $Out = "$Here\dist\ph-native-win"
    New-Item -ItemType Directory -Force -Path $Out | Out-Null
    Copy-Item "$B\ph-native.exe", $UcDll, "$Sdl\bin\SDL2.dll" $Out -Force
    Copy-Item "$Here\docs\CONTROLS.txt" $Out -Force -ErrorAction SilentlyContinue
    Remove-Item -Recurse -Force "$Decomp\extract" -ErrorAction SilentlyContinue   # the files from your ROM
    Write-Host ""
    Write-Host "Done: $Out" -ForegroundColor Green
    Write-Host "Put your bios7.bin / bios9.bin next to it (or it asks on first start), then double-click ph-native.exe."
    Write-Host "This build contains code translated from your copy of the game: it's for you only. Don't share it."
    Read-Host "Press Enter to close"
} catch {
    Fail "Something went wrong: $($_.Exception.Message)"
}
