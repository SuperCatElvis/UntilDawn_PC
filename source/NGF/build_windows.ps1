# Repository copy (v0.6.0): build with  -Tree source\NGF -BuildDir <a folder OUTSIDE source\NGF>  (see source\README.md).
# build_windows_v051.ps1 - build UntilDawn.exe, e6_loader.exe (and ud_update.exe) for Windows x64 ON WINDOWS with the
# w50 N1 (12 Dec 2026) COPY of w46_p2p3\build_windows_m4.ps1: production = NO E6 (e3_loader.c defaults to UD_NO_E6; udr_prod.c, the
# E6-era producer, is not built); -WithE6 builds the separate E6 DEVELOPMENT REFERENCE (-DUD_WITH_E6, udr_prod linked). Was: w46_p2p3 milestone 4 COPY of w36_feas\build_windows_v060.ps1 + -Vma (UDR_WITH_VMA + renderer\vma\udr_vma.cpp). Otherwise identical.
# official LLVM tools (clang + lld-link + llvm-dlltool + llvm-rc) - no Windows SDK, no MSVC, no Linux.
#
# MIRRORS (v0.5.0 tree): source\runtime\build_update.sh, then
#     UD_NO_NATIVE=1 UD_EMBED_UPDATER=1 sh source\runtime\build_windows_from_linux.sh
# i.e. the v0.5.0 release build. Derived from bench\agents\w31_perf\mt\build_windows.ps1 (same structure, log, success
# marker), extended with the release options. Neither that script nor the tree is changed; this script lives OUTSIDE the
# tree (worker folder) and is told where the tree is.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File build_windows_v051.ps1 -Tree <tree root> -LlvmBin <LLVM bin>
#        [-BuildDir <out>] [-NoNative] [-EmbedUpdater] [-Icon <ico>] [-Opt <flags>] [-LinkTimestamp <v>]
#
# Parameters (environment variables of the .sh in brackets; a parameter wins over the variable):
#   -Tree      folder that contains source\runtime and source\renderer (e.g. ...\tree_v050). Required.
#   -LlvmBin   folder with clang.exe, lld-link.exe, llvm-dlltool.exe, llvm-rc.exe. Required; no PATH lookup.
#   -BuildDir  output folder [UD_BUILD_DIR]; default <Tree>\build; a relative path is taken from the folder the script is
#              started in (25 Nov fix). Must not be inside <Tree>\source, must not exist or be empty. Objects go to <out>\obj.
#   -NoNative  [UD_NO_NATIVE=1] -DUD_NO_NATIVE on e3_loader.c; of the renderer objects only udr_shader_sig is built/linked.
#   -EmbedUpdater [UD_EMBED_UPDATER=1] first builds <out>\ud_update.exe exactly as build_update.sh (UD_VERSION parsed from
#              e3_platform.h, upd_kernel32/upd_user32/winhttp/msvcrt import libs, -O1, /subsystem:windows /stack:0x200000),
#              then `python -I blob_h.py <out>\ud_update.exe <obj>\ud_update_blob.h ud_update_exe`, then e3_loader.c gets
#              -DUD_EMBED_UPDATER -I<obj>. Needs `python` on PATH (run with -I).
#   -Icon      optional .ico (READ ONLY, never copied or changed). With it: the path is put into a copy of untildawn.rc
#              (as the .sh's sed does for an icon) and the .res is compiled. Without it: the '1 ICON' line is stripped
#              (grep -v '^1 ICON') and the .res with version info is still compiled and linked, as the .sh does.
#   -Opt       optimisation flags of e3_loader.c [UD_OPT]; default -O1 (blanks split into separate arguments).
#   -LinkTimestamp  PE link timestamp [UD_LINK_TIMESTAMP]; default none (lld-link writes the current time). Applies to
#              ud_update.exe and the two runtime links, as the .sh's TS does.
# Differences from the .sh (all deliberate): (1) the script is outside the tree (-Tree); (2) the icon comes from -Icon only
# (the .sh looks for source\runtime\untildawn.ico or <out>\untildawn.ico); (3) the output folder must be new/empty and a
# build_log.txt + build_ok.txt (success marker, written last) are produced; (4) clang/lld-link come from -LlvmBin, not PATH
# (a different toolchain from the release's, so the binary is expected to differ); (5) no data\pipelines.udm in the v0.5.0
# tree: the .sh's "no pipelines.udm" note is logged and the build continues; (6) the .sh's `set -e` = every step here stops
# the build on a non-zero exit or a missing output; (7) ud_update.c is compiled with -Wall -Wno-unused-function as in the .sh.
# Source paths are passed relative with forward slashes, as the .sh does.
param(
    [Parameter(Mandatory = $true)][string]$Tree,
    [Parameter(Mandatory = $true)][string]$LlvmBin,
    [string]$BuildDir = $env:UD_BUILD_DIR,
    [switch]$NoNative,
    [switch]$EmbedUpdater,
    [string]$Icon,
    [string]$Opt = $env:UD_OPT,
    [string]$LinkTimestamp = $env:UD_LINK_TIMESTAMP,
    [switch]$Vma,
    [switch]$WithE6
)
$ErrorActionPreference = 'Stop'
$StartDir = (Get-Location).ProviderPath   # 25 Nov: relative -BuildDir is resolved against this, not against source\runtime
Set-StrictMode -Version 2.0
$Utf8 = New-Object System.Text.UTF8Encoding($false)
$script:Log = $null
$script:PrevOutEnc = [Console]::OutputEncoding

function Write-Log([string]$t) {
    Write-Host $t
    if ($script:Log) { [IO.File]::AppendAllText($script:Log, $t + "`r`n", $Utf8) } }
function Stop-Build([string]$why) {
    Write-Log "BUILD FAILED: $why"
    try { [Console]::OutputEncoding = $script:PrevOutEnc } catch { }
    exit 1 }
trap { Stop-Build ("PowerShell error: " + $_.Exception.Message) }

# ---- the source tree, before anything is created
if (-not (Test-Path -LiteralPath $Tree -PathType Container)) { Stop-Build "tree not found: $Tree; nothing was created" }
$TreeFull = (Resolve-Path -LiteralPath $Tree).ProviderPath
if (Test-Path -LiteralPath (Join-Path $TreeFull 'runtime\e3_loader.c') -PathType Leaf) { $Here = Join-Path $TreeFull 'runtime'; $SrcBase = $TreeFull }   # repository layout: -Tree source\NGF
else { $Here = Join-Path $TreeFull 'source\runtime'; $SrcBase = Join-Path $TreeFull 'source' }   # development tree layout: -Tree <tree root>
$need = @('e3_loader.c', 'e3_platform.h', 'gcn2spv.c', 'blob_h.py', 'untildawn.rc', 'ud_update.c', 'build_windows_from_linux.sh', 'build_update.sh',
          'kernel32.def', 'msvcrt.def', 'user32.def', 'gdi32.def', 'winmm.def', 'upd_kernel32.def', 'upd_user32.def', 'winhttp.def',
          '../renderer/udr_prod.c', '../renderer/udr_desc.c', '../renderer/udr_tess.c', '../renderer/udr_tile.c', '../renderer/udr_shaderc.c',
          '../renderer/udr_vk.c', '../renderer/udr_shader_res.c', '../renderer/udr_shader_sig.c', '../renderer/udr_bindplan.c')
if (-not $WithE6) { $need = @($need | Where-Object { $_ -notmatch 'udr_prod\.c$' }) }   # repository copy: udr_prod.c (E6) lives in source\E6 and is needed only with -WithE6
foreach ($f in $need) { if (-not (Test-Path -LiteralPath (Join-Path $Here $f) -PathType Leaf)) { Stop-Build "source file missing: $f (in $Here); nothing was created" } }
if (-not (Test-Path -LiteralPath (Join-Path $Here 'vk') -PathType Container)) { Stop-Build "source folder missing: vk (in $Here); nothing was created" }
$ICO = $null
if ($Icon) {
    if (-not (Test-Path -LiteralPath $Icon -PathType Leaf)) { Stop-Build "icon not found: $Icon; nothing was created" }
    $ICO = (Resolve-Path -LiteralPath $Icon).ProviderPath }

# ---- the tools
if (-not (Test-Path -LiteralPath $LlvmBin -PathType Container)) { Stop-Build "LLVM bin folder not found: $LlvmBin; nothing was created" }
$LlvmBin = (Resolve-Path -LiteralPath $LlvmBin).ProviderPath
function Get-Tool([string]$name) {
    $p = Join-Path $LlvmBin $name
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { Stop-Build "required tool missing: $p (no substitute is used)" }
    return $p }
$CLANG = Get-Tool 'clang.exe'; $LLD = Get-Tool 'lld-link.exe'; $DLLTOOL = Get-Tool 'llvm-dlltool.exe'; $RC = Get-Tool 'llvm-rc.exe'
$PY = $null
if ($EmbedUpdater) {
    $pc = Get-Command python -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $pc) { Stop-Build "-EmbedUpdater needs python on PATH; nothing was created" }
    $PY = $pc.Source }

if ([string]::IsNullOrEmpty($Opt)) { $Opt = '-O1' }
$OptArgs = @($Opt -split '\s+' | Where-Object { $_ -ne '' })

# ---- the output folder: new, or existing and empty
if ([string]::IsNullOrEmpty($BuildDir)) { $BuildDir = Join-Path $TreeFull 'build' }
# 25 Nov (w36_feas): a relative path is taken from the folder the script was STARTED in (it used to be taken from
# source\runtime, which put a build inside the source tree); and no output folder may lie inside the source tree.
if (-not [IO.Path]::IsPathRooted($BuildDir)) { $BuildDir = Join-Path $StartDir $BuildDir }
$B = [IO.Path]::GetFullPath($BuildDir)
$SrcRoot = [IO.Path]::GetFullPath($SrcBase).TrimEnd('\') + '\'
if (($B.TrimEnd('\') + '\').StartsWith($SrcRoot, [StringComparison]::OrdinalIgnoreCase)) { Stop-Build "output folder $B is inside the source tree $SrcRoot - use a folder outside it; nothing was created" }
if (Test-Path -LiteralPath $B -PathType Leaf) { Stop-Build "output path is a file: $B; nothing was created" }
if ((Test-Path -LiteralPath $B -PathType Container) -and @(Get-ChildItem -LiteralPath $B -Force).Count -gt 0) {
    Stop-Build "output folder is not empty: $B (nothing in it is deleted or overwritten - use a new folder); nothing was created" }
New-Item -ItemType Directory -Force -Path (Join-Path $B 'obj') | Out-Null
$O = Join-Path $B 'obj'
$script:Log = Join-Path $B 'build_log.txt'
Write-Log ("build_windows_v051.ps1 started " + (Get-Date).ToUniversalTime().ToString('yyyy-MM-dd HH:mm:ss') + ' UTC')
try { [Console]::OutputEncoding = $Utf8 }
catch { Write-Log "note: console output encoding could not be set to UTF-8" }
Set-Location -LiteralPath $Here

function Invoke-Tool([string]$exe, [string[]]$a, [string[]]$mustExist = @()) {
    Write-Log ('> ' + (Split-Path -Leaf $exe) + ' ' + ($a -join ' '))
    $prev = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    $out = & $exe @a 2>&1; $code = $LASTEXITCODE
    $ErrorActionPreference = $prev
    foreach ($l in $out) { Write-Log ([string]$l) }
    if ($code -ne 0) { Stop-Build ((Split-Path -Leaf $exe) + " exited with $code") }
    foreach ($f in $mustExist) { if (-not (Test-Path -LiteralPath $f -PathType Leaf)) { Stop-Build "expected output missing: $f" } }
}
function Write-ToolInfo([string]$exe, [string[]]$verArgs) {
    $h = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash
    $fv = (Get-Item -LiteralPath $exe).VersionInfo.FileVersion
    Write-Log "tool $exe  sha256 $h  file version $fv"
    $prev = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    $out = & $exe @verArgs 2>&1; $code = $LASTEXITCODE
    $ErrorActionPreference = $prev
    foreach ($l in $out) { Write-Log ('  ' + [string]$l) }
}
function Get-Md5([string]$p) { return (Get-FileHash -LiteralPath $p -Algorithm MD5).Hash.ToLower() }

Write-Log "tree: $TreeFull"
Write-Log "source folder: $Here"
Write-Log "output folder: $B"
Write-Log "LLVM bin: $LlvmBin"
Write-Log "options: NoNative=$($NoNative.IsPresent) EmbedUpdater=$($EmbedUpdater.IsPresent) Icon=$(if ($ICO) { $ICO } else { '(none)' })"
Write-ToolInfo $CLANG @('--version')
Write-ToolInfo $LLD @('--version')
Write-ToolInfo $DLLTOOL @('--version')
Write-ToolInfo $RC @('/?')
if ($PY) {   # (python may be a Windows Store app alias that cannot be hashed: version only)
    Write-Log "python: $PY"
    $prev = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    $pv = & $PY -I --version 2>&1; $ErrorActionPreference = $prev
    foreach ($l in $pv) { Write-Log ('  ' + [string]$l) } }
foreach ($v in 'UD_BUILD_DIR', 'UD_OPT', 'UD_LINK_TIMESTAMP', 'UD_NO_NATIVE', 'UD_EMBED_UPDATER', 'UD_UPDATE_CFLAGS', 'SOURCE_DATE_EPOCH', 'TZ') {
    $val = [Environment]::GetEnvironmentVariable($v); Write-Log ("env $v=" + $(if ($null -eq $val) { '(not set)' } else { $val })) }
Write-Log ("runtime optimisation: " + ($OptArgs -join ' ') + "; link timestamp: " + $(if ($LinkTimestamp) { $LinkTimestamp } else { '(none: current time)' }))

$T = @('--target=x86_64-pc-windows-msvc')
$FF = @('-ffreestanding', '-fno-builtin', '-mno-stack-arg-probe', '-fno-stack-protector', '-Wcomment', '-Werror=comment')   # n278 (user 20 Dec): an unterminated comment is a build ERROR (n228 swallowed the SP-1 recipe call unnoticed; the -Wall warning was buried in the log)
$TS = @(); if ($LinkTimestamp) { $TS = @("/timestamp:$LinkTimestamp") }

# 0. build_update.sh: ud_update.exe into the same build folder (only with -EmbedUpdater)
$EMB = @()
if ($EmbedUpdater) {
    $V = $null
    foreach ($ln in [IO.File]::ReadAllLines((Join-Path $Here 'e3_platform.h'))) {
        if ($ln -match '^#define UD_VERSION "([^"]*)"') { $V = $Matches[1]; break } }
    if (-not $V) { Stop-Build "UD_VERSION not found in e3_platform.h" }
    Write-Log "ud_update version (from e3_platform.h): $V"
    $UPDX = @(); if ($env:UD_UPDATE_CFLAGS) { $UPDX = @($env:UD_UPDATE_CFLAGS -split '\s+' | Where-Object { $_ -ne '' }) }
    # the define reaches clang as -DUD_VERSION="0.5.0" (quotes part of the macro value); PowerShell 5.1 passes the argument
    # through the Windows command line, so the inner quotes are escaped with a backslash
    $verDef = '-DUD_VERSION="\"' + $V + '\""'
    Invoke-Tool $CLANG ($T + @('-O1') + $FF + @('-Wall', '-Wno-unused-function', $verDef) + $UPDX + @('-c', 'ud_update.c', '-o', "$O\ud_update.obj")) @("$O\ud_update.obj")
    $ULIBS = @()
    foreach ($d in @('upd_kernel32', 'upd_user32', 'winhttp', 'msvcrt')) {
        Invoke-Tool $DLLTOOL @('-m', 'i386:x86-64', '-d', "$d.def", '-l', "$O\$d.lib") @("$O\$d.lib")
        $ULIBS += "$O\$d.lib" }
    Invoke-Tool $LLD ($TS + @('/subsystem:windows', '/entry:entry', '/nodefaultlib', '/stack:0x200000', "$O\ud_update.obj") + $ULIBS + @("/out:$B\ud_update.exe")) @("$B\ud_update.exe")
    Write-Log ("md5 ud_update.exe " + (Get-Md5 "$B\ud_update.exe"))
    $sz = (Get-Item -LiteralPath "$B\ud_update.exe").Length
    Invoke-Tool $PY @('-I', 'blob_h.py', "$B\ud_update.exe", "$O\ud_update_blob.h", 'ud_update_exe') @("$O\ud_update_blob.h")
    $EMB = @('-DUD_EMBED_UPDATER', "-I$O")
    Write-Log "embedding $B\ud_update.exe ($sz bytes)"
}

# 1. the runtime (unity build) and the translator
$NN = @(); if ($NoNative) { $NN = @('-DUD_NO_NATIVE') }
if ($NoNative -and -not $WithE6) { Stop-Build '-NoNative builds an E6-only renderer: needs -WithE6 (development reference only)' }
if ($WithE6) { $NN += @('-DUD_WITH_E6') }
$G2SD = @(); if (-not $WithE6) { $G2SD = @('-DUD_NO_E6') }
Invoke-Tool $CLANG ($T + $OptArgs + $FF + @('-Wall', '-Wno-unused-function', '-Ivk') + $NN + $EMB + @('-c', 'e3_loader.c', '-o', "$O\e6_loader.obj")) @("$O\e6_loader.obj")
Invoke-Tool $CLANG ($T + @('-O2') + $FF + $G2SD + @('-Wno-unused-function', '-c', 'gcn2spv.c', '-o', "$O\gcn2spv.obj")) @("$O\gcn2spv.obj")

# 2. the native renderer core (UD_NO_NATIVE: only udr_shader_sig)
$RCF = $T + @('-O2') + $FF + @('-Wall', '-Wno-unused-function', '-Wno-missing-field-initializers', '-Wno-misleading-indentation', '-Ivk', '-D_WIN32')
$UDRLIST = @('udr_desc', 'udr_tess', 'udr_tile', 'udr_shaderc', 'udr_vk', 'udr_shader_res', 'udr_shader_sig', 'udr_bindplan')
if ($WithE6) { $UDRLIST = @('udr_prod') + $UDRLIST }
if ($NoNative) { $UDRLIST = @('udr_shader_sig') }
$UDR = @()
$VMAD = @(); if ($Vma -and -not $NoNative) { $VMAD = @('-DUDR_WITH_VMA') }   # w46_p2p3 M4: --udr-vma feasibility build
foreach ($f in $UDRLIST) {
    Invoke-Tool $CLANG ($RCF + $VMAD + @('-c', "../renderer/$f.c", '-o', "$O\$f.obj")) @("$O\$f.obj")
    $UDR += "$O\$f.obj" }
if ($VMAD.Count) {   # w46_p2p3 M4: VMA in ONE freestanding C++ unit (no C++ standard library: shim headers in renderer\vma\shim only)
    $CLANGXX = Join-Path $LlvmBin 'clang++.exe'
    Write-ToolInfo $CLANGXX @('--version')
    $VXF = $T + @('-O2', '-std=c++17') + $FF + @('-fno-exceptions', '-fno-rtti', '-fno-threadsafe-statics', '-nostdinc++',
        '-I../renderer/vma/shim', '-Ivk', '-Wall', '-Wno-nullability-completeness', '-Wno-unused-function', '-Wno-unused-variable', '-Wno-unused-private-field')
    Invoke-Tool $CLANGXX ($VXF + @('-c', '../renderer/vma/udr_vma.cpp', '-o', "$O\udr_vma.obj")) @("$O\udr_vma.obj")
    $UDR += "$O\udr_vma.obj" }

# 3. import libraries
$LIBS = @()
foreach ($d in 'kernel32', 'msvcrt', 'user32', 'gdi32', 'winmm') {
    Invoke-Tool $DLLTOOL @('-m', 'i386:x86-64', '-d', "$d.def", '-l', "$O\$d.lib") @("$O\$d.lib")
    $LIBS += "$O\$d.lib" }

# 4. e6_loader.exe (console)
$OBJS = @("$O\e6_loader.obj", "$O\gcn2spv.obj") + $UDR
Invoke-Tool $LLD ($TS + @('/subsystem:console', '/entry:entry', '/nodefaultlib', '/stack:0x400000', "/map:$B\e6_loader.map") + $OBJS + $LIBS + @("/out:$B\e6_loader.exe")) @("$B\e6_loader.exe")

# 5. UntilDawn.exe (no console window); .res always (version info), icon line kept only with -Icon
$l1 = [Text.Encoding]::GetEncoding(28591)   # byte for byte, as sed / grep
$rcSrc = [IO.File]::ReadAllText((Join-Path $Here 'untildawn.rc'), $l1)
if ($ICO) {
    $icoFwd = $ICO -replace '\\', '/'
    $rcText = $rcSrc.Replace('"untildawn.ico"', '"' + $icoFwd + '"')
} else {
    $rcText = (($rcSrc -split "`r?`n" | Where-Object { $_ -notmatch '^1 ICON' }) -join "`n")
    if (-not $rcText.EndsWith("`n")) { $rcText += "`n" }
    Write-Log "no icon: UntilDawn.exe with version information and no embedded icon (the '1 ICON' line is stripped, as the .sh)" }
[IO.File]::WriteAllText("$O\untildawn.rc", $rcText, $l1)
Invoke-Tool $RC @('/fo', "$O\untildawn.res", "$O\untildawn.rc") @("$O\untildawn.res")
Invoke-Tool $LLD ($TS + @('/subsystem:windows', '/entry:entry', '/nodefaultlib', '/stack:0x400000', "/map:$B\UntilDawn.map", "$O\untildawn.res") + $OBJS + $LIBS + @("/out:$B\UntilDawn.exe")) @("$B\UntilDawn.exe")

# 6. the shader preparation manifest
$udm = Join-Path $Here '..\..\data\pipelines.udm'
if (Test-Path -LiteralPath $udm -PathType Leaf) { Copy-Item -LiteralPath $udm -Destination (Join-Path $B 'pipelines.udm') }
else { Write-Log 'no data/pipelines.udm: the build has no shader preparation manifest' }

# 7. md5s and the success marker (last)
$outs = @('UntilDawn.exe', 'e6_loader.exe'); if ($EmbedUpdater) { $outs += 'ud_update.exe' }
$okt = "build ok " + (Get-Date).ToUniversalTime().ToString('yyyy-MM-dd HH:mm:ss') + " UTC`r`n"
foreach ($x in $outs) { $m = Get-Md5 (Join-Path $B $x); Write-Log ("md5 $x $m (" + (Get-Item -LiteralPath (Join-Path $B $x)).Length + " bytes)"); $okt += "$x md5 $m`r`n" }
$okt += "options: NoNative=$($NoNative.IsPresent) EmbedUpdater=$($EmbedUpdater.IsPresent) Icon=$(if ($ICO) { 'yes' } else { 'no' }) Vma=$($Vma.IsPresent)`r`n"
[IO.File]::WriteAllText((Join-Path $B 'build_ok.tmp'), $okt, $Utf8)
Rename-Item -LiteralPath (Join-Path $B 'build_ok.tmp') -NewName 'build_ok.txt'
Write-Log "built $B\UntilDawn.exe and $B\e6_loader.exe (build_ok.txt written)"
try { [Console]::OutputEncoding = $script:PrevOutEnc } catch { }
exit 0
