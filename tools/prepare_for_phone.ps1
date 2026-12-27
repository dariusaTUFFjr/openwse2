# Prepares the game for your phone on this PC (much faster than on the phone), 2026-11-21.
#
#   Double-click tools\prepare_for_phone.bat (or: powershell -ExecutionPolicy Bypass -File tools\prepare_for_phone.ps1)
#
# It translates YOUR OWN mb_warband_wse2_x64.exe and lua5164.dll for Android phones and writes
# Downloads\wse2-prepared-for-phone.zip. Copy that zip into the Warband folder on your phone (the
# one you picked in the app); pressing Play in the app finds it and asks before importing it. The zip is
# made from your copy of the game: keep it for yourself, do not share it.
#
# Needs WSL with Ubuntu (the first run installs the build tools and builds the translator, once).
# The translation itself runs tools/r4_run --for-phone (docs/RECOMP_PLAN.md "Preparing on a PC").
#
# A performance profile recorded on the phone (Advanced > "Record performance profile", then
# "Save performance profile") speeds up the code the game runs in battles: put the saved
# wse_pgo.txt in Downloads (or pass -PgoProfile <file>). Its hot functions are translated at -O3
# and the zip carries the profile, so the phone's parts match it.

param(
    [string]$Game = "",     # the Warband folder; asked for when not found
    [int]$Cores = 0,        # translation threads (default: what WSL's memory allows)
    [string]$PgoProfile = ""  # wse_pgo.txt saved on the phone (default: Downloads\wse_pgo.txt if it exists)
)

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot
$zipName = "wse2-prepared-for-phone.zip"

function Say([string]$text) { Write-Host $text }
function Fail([string]$text) {
    Write-Host ""
    Write-Host $text -ForegroundColor Red
    Write-Host ""
    Read-Host "Press Enter to close" | Out-Null
    exit 1
}
# Any other error: say it and wait, or the window opened by the .bat just closes.
trap { Fail "Something went wrong: $_" }
function Wsl-Run([string]$script) {
    # Runs a bash script inside WSL as root; returns its exit code (output goes to the screen).
    $tmp = Join-Path $env:TEMP "wse2_prepare_step.sh"
    [System.IO.File]::WriteAllText($tmp, ($script -replace "`r", ""))
    $wslTmp = (& wsl.exe -u root -e wslpath -a "$tmp").Trim()
    # Out-Host: without it the output joins the return value and any printed line reads as a failure.
    & wsl.exe -u root -e bash "$wslTmp" | Out-Host
    return $LASTEXITCODE
}

Say "Preparing Warband (WSE2) for your phone"
Say "========================================"

# 1. WSL
# With "Stop", Windows PowerShell takes a line wsl.exe writes to stderr for an error and ends here.
$hasWsl = $false
$ErrorActionPreference = "Continue"
try { $null = & wsl.exe -u root -e true 2>$null; $hasWsl = $LASTEXITCODE -eq 0 } catch { }
$ErrorActionPreference = "Stop"
if (-not $hasWsl) {
    Fail ("This needs WSL (Windows Subsystem for Linux) with Ubuntu.`n" +
          "Open PowerShell as administrator, run:  wsl --install -d Ubuntu`n" +
          "restart the PC, then run this again.")
}

# 2. The game folder
$candidates = @(
    $Game,
    "C:\GOG Games\Mount and Blade - Warband",
    "C:\Program Files (x86)\Steam\steamapps\common\MountBlade Warband",
    "C:\Program Files\Steam\steamapps\common\MountBlade Warband"
) | Where-Object { $_ -ne "" }
# Not `$game`: PowerShell ignores case, so that is the `[string]$Game` parameter, which turns $null into "".
$gameDir = $null
foreach ($c in $candidates) {
    if (Test-Path (Join-Path $c "mb_warband_wse2_x64.exe")) { $gameDir = $c; break }
}
if ($null -eq $gameDir) {
    Add-Type -AssemblyName System.Windows.Forms
    $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
    $dlg.Description = "Choose your Warband folder (the one with mb_warband_wse2_x64.exe)"
    if ($dlg.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { Fail "No folder chosen." }
    $gameDir = $dlg.SelectedPath
}
$gameDir = $gameDir.TrimEnd('\', '/')
foreach ($f in @("mb_warband_wse2_x64.exe", "mb_warband_wse2_x64.pdb", "lua5164.dll")) {
    if (-not (Test-Path (Join-Path $gameDir $f))) {
        Fail "$f is missing from $gameDir. Choose the Warband folder that has WSE2 installed."
    }
}
Say "Game folder: $gameDir"

$wslRepo = (& wsl.exe -u root -e wslpath -a "$repo").Trim()
$wslGame = (& wsl.exe -u root -e wslpath -a "$gameDir").Trim()
$downloads = Join-Path $env:USERPROFILE "Downloads"
$wslZip = (& wsl.exe -u root -e wslpath -a (Join-Path $downloads $zipName)).Trim()
$jobs = if ($Cores -gt 0) { $Cores } else { 0 }
$pgo = if ($PgoProfile -ne "") { $PgoProfile } else { Join-Path $downloads "wse_pgo.txt" }
$wslPgo = ""
if (Test-Path -LiteralPath $pgo -PathType Leaf) {
    $wslPgo = (& wsl.exe -u root -e wslpath -a "$pgo").Trim()
    Say "Performance profile: $pgo"
} elseif ($PgoProfile -ne "") {
    Fail "The performance profile $PgoProfile was not found."
} else {
    Say "No performance profile (Downloads\wse_pgo.txt): translating without one."
}

# 3. Build tools and the translator (first run only; later runs rebuild only what changed)
Say ""
Say "Step 1 of 3: getting the translator ready (the first time takes a while)..."
$code = Wsl-Run @"
set -e
need=""
for p in cmake clang-18 lld-18 llvm-18-dev liblld-18-dev python3; do
  dpkg -s `$p >/dev/null 2>&1 || need="`$need `$p"
done
if [ -n "`$need" ]; then
  echo "Installing build tools:`$need"
  apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq `$need >/dev/null
fi
OUT=/root/wse/build-phone
mkdir -p "`$OUT"
# A build set up from another copy of the source would rebuild that copy: set it up again.
if [ -f "`$OUT/CMakeCache.txt" ] && ! grep -qxF "CMAKE_HOME_DIRECTORY:INTERNAL=$wslRepo" "`$OUT/CMakeCache.txt"; then
  rm -rf "`$OUT/CMakeCache.txt" "`$OUT/CMakeFiles"
fi
if [ ! -f "`$OUT/CMakeCache.txt" ]; then
  CC=clang-18 CXX=clang++-18 cmake -S "$wslRepo" -B "`$OUT" -DWSE_ENABLE_LLVM=ON -DCMAKE_BUILD_TYPE=Release \
    -DWSE_BUILD_TESTS=OFF -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm -DLLD_DIR=/usr/lib/llvm-18/lib/cmake/lld \
    "-DCMAKE_CXX_FLAGS=-Wno-#warnings" >"`$OUT/configure.log" 2>&1 || { tail -20 "`$OUT/configure.log"; exit 1; }
fi
cmake --build "`$OUT" -j2 --target r4_run >"`$OUT/build.log" 2>&1 || { grep -m20 error "`$OUT/build.log"; exit 1; }
"@
if ($code -ne 0) { Fail "Could not build the translator (details above). Please share this window's text." }

# 4. Translate for the phone
Say ""
Say "Step 2 of 3: preparing the game for your phone (usually under an hour)..."
$code = Wsl-Run @"
set -o pipefail
J=$jobs
if [ "`$J" -le 0 ]; then
  # About 1.5 GB per thread; WSL often has only a few GB.
  J=`$(( `$(awk '/MemAvailable/ {print `$2}' /proc/meminfo) / 1500000 ))
  [ "`$J" -lt 1 ] && J=1
  [ "`$J" -gt `$(nproc) ] && J=`$(nproc)
fi
echo "Using `$J threads."
mkdir -p /root/wse/phone-parts /root/wse/phone-work
# The profile goes into the zip with the parts made from it; without one, none from an earlier run.
rm -f /root/wse/phone-parts/wse_pgo.txt
PGO=""
if [ -n "$wslPgo" ]; then
  cp "$wslPgo" /root/wse/phone-parts/wse_pgo.txt
  PGO="--profile-in /root/wse/phone-parts/wse_pgo.txt"
fi
/root/wse/build-phone/r4_run "$wslGame" --work /root/wse/phone-work --for-phone /root/wse/phone-parts --jobs "`$J" --quiet `$PGO 2>&1 \
  | grep --line-buffered -E "batches|batch [0-9]+ done|RESULT|error|cannot|PDB|PGO" \
  | sed -u -E 's/^ *(exe|lua5164) batch [0-9]+ done \(([0-9]+)\/([0-9]+), ([0-9]+) s\)/  \1: \2 of \3 parts done (\4 s)/'
"@
if ($code -ne 0) { Fail "Preparing the game did not finish (details above). Run this again: finished parts are kept." }

# 5. Zip
Say ""
Say "Step 3 of 3: packing it into one file..."
# The game's post effects (HDR, depth of field, FXAA, SMAA, sharpening), which only Windows can
# compile (tools/compile_post_effects.ps1). Without them the phone turns those effects off.
$fxDir = Join-Path $env:TEMP "wse2-post-effects"
Remove-Item -Recurse -Force -LiteralPath $fxDir -ErrorAction SilentlyContinue
& powershell -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "compile_post_effects.ps1") -Game $gameDir -Out $fxDir
if ($LASTEXITCODE -ne 0) { Say "The post effects could not be compiled: on the phone, HDR and the other post effects stay off." }
New-Item -ItemType Directory -Force $fxDir | Out-Null
$wslFx = (& wsl.exe -u root -e wslpath -a "$fxDir").Trim()
$code = Wsl-Run @"
set -e
cd /root/wse/phone-parts
rm -f "$wslZip"
python3 - "$wslZip" "$wslFx" <<'PY'
import datetime, glob, hashlib, json, os, sys, zipfile

files = sorted(
    glob.glob("exe_w*.so")
    + glob.glob("exe_w*.key")
    + glob.glob("exe_hot_*.so")
    + glob.glob("exe_hot_*.key")
    + glob.glob("lua5164_w*.so")
    + glob.glob("lua5164_w*.key")
    + glob.glob("wse_pgo.txt")
    + glob.glob("texcache/*.etc2")
)
effects = sorted(glob.glob(os.path.join(sys.argv[2], "*.fxo")))
# A part cut short (the PC switched off while it was written) can be all zeros: drop it with its
# key, so the next run translates it again, instead of packing it.
broken = [f for f in files if f.endswith(".so") and open(f, "rb").read(4) != bytes([0x7F]) + b"ELF"]
if broken:
    for f in broken:
        for g in (f, f[:-3] + ".key"):
            if os.path.exists(g):
                os.remove(g)
    print("damaged parts removed (" + ", ".join(broken) + "): run this again to translate them", file=sys.stderr)
    sys.exit(3)
hashes = {}
fingerprint = ""
for f in files + effects:
    h = hashlib.sha256()
    with open(f, "rb") as fp:
        for chunk in iter(lambda: fp.read(65536), b""):
            h.update(chunk)
    hashes[os.path.basename(f)] = h.hexdigest()
    if not fingerprint and f.endswith(".key"):
        with open(f, "r", encoding="utf-8", errors="ignore") as kf:
            first_line = kf.readline().strip()
            idx = first_line.find("lifter ")
            if idx >= 0:
                fingerprint = first_line[idx:]

manifest = {
    "format": 1,
    "created_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    "translator_fingerprint": fingerprint,
    "files": hashes,
}

with zipfile.ZipFile(sys.argv[1], "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
    z.writestr("manifest.json", json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    for f in files:
        z.write(f)
    for f in effects:
        z.write(f, "fxcache/" + os.path.basename(f))
PY
"@
if ($code -ne 0) { Fail "Could not write the zip (details above)." }

$zip = Join-Path $downloads $zipName
$mb = [math]::Round((Get-Item $zip).Length / 1MB)
Say ""
Write-Host "Done! Your phone's game files are ready: $zip ($mb MB)" -ForegroundColor Green
Say ""
Say "Next:"
Say "  1. Copy $zipName into the Warband folder on your phone (the folder you picked in the app)."
Say "     USB cable (choose 'File transfer' on the phone), Quick Share, or Google Drive all work."
Say "  2. In the app, press Play. It finds the file and asks you before using it."
Say ""
Read-Host "Press Enter to close" | Out-Null
