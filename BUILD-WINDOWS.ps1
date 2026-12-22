# Build the PC port of Phantom Hourglass from YOUR OWN game, on Windows, in one go.
# No WSL, no installs: every tool is downloaded into a work folder (C:\PHBuild by
# default) and used from there. Double-click BUILD-WINDOWS.bat, or run:
#
#   powershell -ExecutionPolicy Bypass -File BUILD-WINDOWS.ps1 [-Rom "path\to\game.nds"] [-Work C:\PHBuild]
#
# It finds your ROM (next to this folder, in a roms\ folder, or asks), checks it is the
# USA, European or Japanese release, translates the game's code to C and compiles dist\ph-native-win\
# (ph-native.exe for USA, ph-native-eur.exe for Europe, ph-native-jp.exe for Japan; they can sit in the same
# folder). A raw dump of a card is partly encrypted: put your bios7.bin next to the ROM (or in the folder
# above) and it is decrypted while it is read.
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
function GameCode($p) {   # the header's game code: AZEE USA, AZEP Europe
    $fs = [IO.File]::OpenRead($p); try { $b = New-Object byte[] 16; [void]$fs.Read($b, 0, 16) } finally { $fs.Close() }
    [Text.Encoding]::ASCII.GetString($b, 12, 4)
}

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
        if (-not $Rom) { foreach ($c in $cands) { if (@("AZEP", "AZEJ") -contains (GameCode $c.FullName)) { $Rom = $c.FullName; break } } }
    }
    if (-not $Rom) {
        Add-Type -AssemblyName System.Windows.Forms
        $dlg = New-Object System.Windows.Forms.OpenFileDialog
        $dlg.Title = "Your Phantom Hourglass ROM (USA, Europe or Japan)"
        $dlg.Filter = "DS ROM (*.nds)|*.nds"
        if ($dlg.ShowDialog() -ne "OK") { Fail "No ROM chosen." }
        $Rom = $dlg.FileName
    }
    $Rel = "usa"; $Suf = ""
    $Code = GameCode $Rom
    if ($Code -eq "AZEK") { Fail "The Korean release isn't supported yet (it boots, but the port's controls and screens don't know its memory yet)." }
    if ($Code -eq "AZEP") { $Rel = "eur"; $Suf = "-eur" }   # Europe / Japan: checked once it is read (step 5)
    elseif ($Code -eq "AZEJ") { $Rel = "jp"; $Suf = "-jp" }
    elseif ((Sha1 $Rom) -ne $UsaSha1) { Fail "That isn't a Phantom Hourglass ROM this port is made for:`n$Rom`nDump your own cartridge (USA, Europe or Japan) and try again." }
    Write-Host "   $Rom ($Rel)"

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
    & $Py -m pip install --quiet --no-warn-script-location pyyaml
    if ($LASTEXITCODE -ne 0) { Fail "pip couldn't install pyyaml." }

    Say "3/7" "GCC (WinLibs, portable)"
    Fetch $GccZip "$Work\dl\gcc.zip"
    Unzip "$Work\dl\gcc.zip" "$Work\gcc"
    $GccBin = (Get-ChildItem -Path "$Work\gcc" -Recurse -Filter gcc.exe | Select-Object -First 1).DirectoryName
    $env:PATH = "$GccBin;$env:PATH"

    Say "4/7" "SDL $SdlVersion"
    Fetch "https://github.com/libsdl-org/SDL/releases/download/release-$SdlVersion/SDL2-devel-$SdlVersion-mingw.zip" "$Work\dl\sdl.zip"
    Unzip "$Work\dl\sdl.zip" "$Work\sdl"
    $Sdl = (Get-ChildItem -Path "$Work\sdl" -Recurse -Directory -Filter x86_64-w64-mingw32 | Select-Object -First 1).FullName
    if (-not $Sdl) { Fail "SDL didn't unpack as expected." }

    Say "5/7" "the zeldaret/ph decomp (where the game's code is) and your ROM's files"
    Fetch "https://github.com/zeldaret/ph/archive/$DecompCommit.zip" "$Work\dl\decomp.zip"
    Unzip "$Work\dl\decomp.zip" "$Work\decomp-src"
    $Decomp = (Get-ChildItem -Path "$Work\decomp-src" -Directory | Select-Object -First 1).FullName
    Fetch "https://github.com/AetiasHax/ds-decomp/releases/download/$DsdVersion/dsd-windows-x86_64.exe" "$Work\dl\dsd.exe"
    if (-not (Test-Path "$Decomp\extract\$Rel\config.yaml")) {
        $RomDir = Split-Path -Parent $Rom; $Bios7 = $null
        foreach ($b in @("$RomDir\bios7.bin", "$RomDir\..\bios7.bin", "$RomDir\BIOS\bios7.bin", "$RomDir\..\BIOS\bios7.bin")) {
            if ((Test-Path -LiteralPath $b) -and (Get-Item -LiteralPath $b).Length -eq 16384) { $Bios7 = $b; break }
        }
        if ($Bios7) { & "$Work\dl\dsd.exe" rom extract --rom $Rom --output-path "$Decomp\extract\$Rel" --arm7-bios $Bios7 }
        else { & "$Work\dl\dsd.exe" rom extract --rom $Rom --output-path "$Decomp\extract\$Rel" }
        if ($LASTEXITCODE -ne 0) { Fail "Extracting the ROM failed. If it says it is encrypted, put your bios7.bin next to the ROM and run this again." }
    }
    if ($Rel -eq "jp") {   # no decomp config for Japan: dsd makes one from the ROM (the port's hook list was made against it)
        if (Test-Path "$Decomp\config\jp") { Remove-Item -Recurse -Force "$Decomp\config\jp" }
        & "$Work\dl\dsd.exe" init -r "$Decomp\extract\jp\config.yaml" -o "$Decomp\config\jp" -b "$Decomp\build\jp" | Out-Null
        if ($LASTEXITCODE -ne 0) { Fail "Reading the game's code failed." }
        & $Py "$Here\tools\release_check.py" $Decomp jp
        if ($LASTEXITCODE -ne 0) { Remove-Item -Recurse -Force "$Decomp\extract" -ErrorAction SilentlyContinue; Fail "That isn't the Phantom Hourglass (Japan) ROM this port is made for: its code differs from the release the port knows." }
    }
    if ($Rel -eq "eur") {   # every code module must be the European release's (dsd's own check, on what was just read)
        $Chk = "$Decomp\build\eur\build"
        if (Test-Path $Chk) { Remove-Item -Recurse -Force $Chk }
        New-Item -ItemType Directory -Force -Path $Chk | Out-Null
        foreach ($f in @("arm9", "itcm", "dtcm")) { Copy-Item "$Decomp\extract\eur\arm9\$f.bin" "$Chk\$f.bin" }
        Get-ChildItem "$Decomp\extract\eur\arm9_overlays\ov*.bin" | ForEach-Object { Copy-Item $_.FullName "$Chk\arm9_$($_.Name)" }
        Push-Location $Decomp
        & "$Work\dl\dsd.exe" check modules -c config/eur/arm9/config.yaml -f | Out-Null
        $okm = $LASTEXITCODE -eq 0
        Pop-Location
        Remove-Item -Recurse -Force $Chk
        if (-not $okm) { Remove-Item -Recurse -Force "$Decomp\extract" -ErrorAction SilentlyContinue; Fail "That isn't the Phantom Hourglass (Europe) ROM this port is made for: its code differs from the European release." }
    }

    Say "6/7" "translating the game's code to C"
    $Src = "$Work\src"
    if (Test-Path $Src) { Remove-Item -Recurse -Force $Src }
    New-Item -ItemType Directory -Force -Path $Src | Out-Null
    Copy-Item -Recurse "$Here\runtime", "$Here\recomp" $Src
    New-Item -ItemType Directory -Force -Path "$Src\tools" | Out-Null
    Copy-Item "$Here\tools\arm7prof.py" "$Src\tools\"   # (recomp\arm7gen.py reads it: the ARM7's compiled blocks)
    & $Py "$Src\recomp\recomp.py" $Decomp --version $Rel --out "$Work\gen$Suf"
    if ($LASTEXITCODE -ne 0) { Fail "The translator failed." }

    Say "7/7" "compiling (several minutes; uses every core)"
    $B = "$Work\build$Suf"; $Exe = "ph-native$Suf.exe"; $Def = ""; if ($Rel -eq "eur") { $Def = "-DPH_EUR" } elseif ($Rel -eq "jp") { $Def = "-DPH_JP" }
    New-Item -ItemType Directory -Force -Path $B | Out-Null
    $W = $Work -replace '\\', '/'
    $SdlF = $Sdl -replace '\\', '/'
    $mk = @"
CC := gcc
GEN := $W/gen$Suf
RT := $W/src/runtime/src
GOBJS := `$(patsubst `$(GEN)/%.c,gen_%.o,`$(wildcard `$(GEN)/*.c))
ROBJS := `$(patsubst `$(RT)/%.c,rt_%.o,`$(wildcard `$(RT)/*.c))
INC := -I$W/src/runtime/include -I$SdlF/include
GFLAGS := -std=gnu17 -fpermissive -O1 -fno-stack-protector -w -fno-strict-aliasing `$(INC)
RFLAGS := -std=gnu17 -fpermissive -O2 -fno-stack-protector -fno-reorder-functions -fno-reorder-blocks-and-partition -w -fno-strict-aliasing -DPH_SDL $Def -DPH_DLG_FILE=\"$W/src/runtime/data/dialogue.txt\" `$(INC)
include $W/src/runtime/link_order.mk
${Exe}: `$(LINKOBJS)
	`$(CC) -o `$@ `$^ -L$SdlF/lib -lSDL2 -lcomdlg32 -lwinhttp -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic -static-libgcc -Wl,--stack,16777216 -Wl,--disable-dynamicbase,--disable-high-entropy-va -s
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
    Copy-Item "$B\$Exe", "$Sdl\bin\SDL2.dll" $Out -Force
    Remove-Item "$Out\unicorn.dll" -ErrorAction SilentlyContinue   # (no longer needed since 0.9.7)
    Copy-Item "$Here\docs\CONTROLS.txt" $Out -Force -ErrorAction SilentlyContinue
    Remove-Item -Recurse -Force "$Decomp\extract" -ErrorAction SilentlyContinue   # the files from your ROM
    Write-Host ""
    Write-Host "Done: $Out" -ForegroundColor Green
    Write-Host "Put your bios7.bin / bios9.bin next to it (or it asks on first start), then double-click $Exe."
    Write-Host "This build contains code translated from your copy of the game: it's for you only. Don't share it."
    Read-Host "Press Enter to close"
} catch {
    Fail "Something went wrong: $($_.Exception.Message)"
}
