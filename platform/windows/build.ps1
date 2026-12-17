# SPDX-License-Identifier: GPL-2.0-only
<#
.SYNOPSIS
    Builds moth for Windows and checks what it needs from its embedder.

.DESCRIPTION
    The Windows counterpart of `make cross`: it builds every file of the
    library -- the VM and its load, and the language that compiles text to
    programs -- for the MSVC ABI with the flags in platform/windows/flags,
    which make win builds with too, audits the objects for any symbol beyond
    memset and memcpy, and runs platform/windows/test.c against them.

    It builds with clang-cl, not cl.exe. vm.c dispatches through a computed
    goto (`goto *ops[in->op]`), takes the address of a label (`&&bad`),
    initialises a range of an array (`[0 ... 255]`) and holds an empty
    `__asm__` to keep the handlers' jumps apart. MSVC compiles none of the
    four, and clang-cl compiles all of them while emitting objects that
    link with MSVC's, so an embedder built by cl.exe links these in. The
    -Compiler parameter is there to confirm that: pass cl to see it refuse.

    -Dll additionally links a DLL with /NODEFAULTLIB against the embedder's
    own memset and memcpy, which is how a host with no C runtime -- an
    injected DLL, a kernel module -- consumes moth, and has test.c load it
    and call its export, which compiles a chunk and runs it.

.EXAMPLE
    pwsh -File platform/windows/build.ps1
    pwsh -File platform/windows/build.ps1 -Dll
#>
[CmdletBinding()]
param(
    [string]$Build = "build/win",
    [ValidateSet("clang-cl", "cl")]
    [string]$Compiler = "clang-cl",
    [switch]$Dll,
    [switch]$KeepGoing
)

$ErrorActionPreference = "Stop"
Set-Location (Join-Path $PSScriptRoot "../..")

# The library: the VM and its load, and the language.
$sources = Get-ChildItem -Path src -Filter *.c | Sort-Object Name |
    ForEach-Object { "src/" + $_.Name }

function Import-VsEnvironment {
    if ($env:VSCMD_ARG_TGT_ARCH -eq "x64") { return }

    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio/Installer/vswhere.exe"
    if (-not (Test-Path -LiteralPath $vswhere)) {
        throw "vswhere.exe not found: install Visual Studio with the C++ workload."
    }
    $root = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
        -property installationPath
    if (-not $root) { throw "No Visual Studio install with the C++ tools was found." }

    $vcvars = Join-Path $root "VC/Auxiliary/Build/vcvars64.bat"
    if (-not (Test-Path -LiteralPath $vcvars)) { throw "vcvars64.bat not found under $root." }

    # Take the environment the batch file leaves, so INCLUDE, LIB and PATH
    # reach clang-cl, which reads them as cl.exe does.
    & cmd /c "`"$vcvars`" >nul 2>&1 && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') {
            Set-Item -Path "env:$($matches[1])" -Value $matches[2]
        }
    }
    Write-Host "Visual Studio environment: $root"
}

# link.exe and dumpbin.exe by their full path, never through PATH: MSYS2 and
# Git for Windows both ship a coreutils `link.exe`, and whichever of them sits
# earlier in PATH would answer instead of the linker.
function Get-VsTool {
    param([string]$Name)

    $dir = $env:VCToolsInstallDir
    if ($dir) {
        $arch = if ($env:VSCMD_ARG_HOST_ARCH) { $env:VSCMD_ARG_HOST_ARCH } else { "x64" }
        $path = Join-Path $dir "bin/Host$arch/x64/$Name"
        if (Test-Path -LiteralPath $path) { return (Resolve-Path -LiteralPath $path).Path }
    }
    $found = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue |
        Where-Object { $_.Source -notmatch '(msys64|usr\\bin|Git\\usr)' } |
        Select-Object -First 1
    if ($found) { return $found.Source }
    throw "$Name was not found in the Visual Studio tools."
}

function Invoke-Tool {
    param([string]$Exe, [string[]]$Arguments, [string]$What)

    # Windows PowerShell wraps each stderr line of a native command in an
    # ErrorRecord, which under `Stop` ends the script on the compiler's first
    # diagnostic and buries the rest. Let it through as text, and decide on the
    # exit code alone.
    $previous = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $output = & $Exe @Arguments 2>&1 | ForEach-Object {
            if ($_ -is [System.Management.Automation.ErrorRecord]) {
                # The line the tool wrote is in the exception's message; the
                # record's own ToString can be just the type's name.
                if ($_.Exception -and $_.Exception.Message) { $_.Exception.Message }
                elseif ($_.TargetObject) { [string]$_.TargetObject }
            } else {
                [string]$_
            }
        } | Where-Object { $_ -ne $null -and $_ -ne "" }
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previous
    }

    if ($code -ne 0) {
        $output | ForEach-Object { Write-Host "  $_" }
        throw "$What failed ($(Split-Path $Exe -Leaf) exited $code)."
    }
    # clang-cl and cl both name the file they compiled on stdout; keep warnings.
    $output | Where-Object { $_ -notmatch '^[\w.\-]+\.(c|obj)$' } |
        ForEach-Object { Write-Host "  $_" }
}

Import-VsEnvironment
$linkExe = Get-VsTool "link.exe"
$dumpbinExe = Get-VsTool "dumpbin.exe"

# clang-cl comes either from LLVM's own install or from Visual Studio's
# "C++ Clang tools for Windows", and neither is always on PATH.
function Resolve-Compiler {
    param([string]$Name)

    $onPath = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($onPath) { return $onPath.Source }

    $candidates = @()
    if ($env:VCINSTALLDIR) {
        $candidates += Join-Path $env:VCINSTALLDIR "Tools/Llvm/x64/bin/$Name.exe"
        $candidates += Join-Path $env:VCINSTALLDIR "Tools/Llvm/bin/$Name.exe"
    }
    $candidates += Join-Path $env:ProgramFiles "LLVM/bin/$Name.exe"
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate)) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
    throw "$Name was not found. Install LLVM, or Visual Studio's 'C++ Clang tools for Windows'."
}

# A variable of its own: assigning to $Compiler would be checked against the
# parameter's ValidateSet, which a full path is not in.
$compilerExe = Resolve-Compiler $Compiler
Write-Host "Compiler: $compilerExe"

New-Item -ItemType Directory -Path $Build -Force | Out-Null
$objDir = Join-Path $Build "obj"
New-Item -ItemType Directory -Path $objDir -Force | Out-Null

# Freestanding, as a kernel module or an injected DLL builds: no C runtime
# headers, no stack protector, no FPU. The object must come out needing
# memset and memcpy and nothing else. The flags are make win's too.
$libFlags = @("/c", "/Iinclude") + (Get-Content platform/windows/flags |
    Where-Object { $_ -and $_ -notmatch '^#' })
if ($Compiler -eq "cl") {
    # cl has none of the clang flags and, as the help above says, compiles
    # none of what vm.c is written with. Kept so the refusal is reproducible.
    $libFlags = @("/c", "/O2", "/W4", "/Iinclude", "/GS-", "/Zl")
}

Write-Host "`n== building the library ($Compiler, freestanding) =="
$objects = @()
foreach ($src in $sources) {
    $obj = Join-Path $objDir ([IO.Path]::GetFileNameWithoutExtension($src) + ".obj")
    $objects += $obj
    try {
        Invoke-Tool $compilerExe ($libFlags + @("/Fo$obj", $src)) "compiling $src"
        Write-Host "  $src -> $obj"
    } catch {
        if (-not $KeepGoing) { throw }
        Write-Host "  $src FAILED: $($_.Exception.Message)"
    }
}

# ---- the audit: what the objects ask their embedder for --------------------
Write-Host "`n== what the embedder must supply =="
$allowed = @("memset", "memcpy")
# dumpbin names an external UNDEF where an object asks for it and by its
# section where one defines it; the symbol is the last field. One object's
# ask that another answers is the library's own.
$defined = @{}
$asked = @()
foreach ($obj in $objects) {
    if (-not (Test-Path -LiteralPath $obj)) { continue }
    & $dumpbinExe /SYMBOLS $obj 2>$null | Where-Object { $_ -match 'External' } | ForEach-Object {
        # The MSVC ABI prefixes nothing on x64, but strip a leading _ anyway.
        $name = (($_ -split '\s+')[-1]) -replace '^_', ''
        if ($_ -match 'UNDEF') { $asked += "$name|$(Split-Path $obj -Leaf)" }
        else { $defined[$name] = $true }
    }
}
$undefined = @()
foreach ($entry in $asked) {
    $name, $from = $entry -split '\|'
    if (-not $defined.ContainsKey($name) -and $allowed -notcontains $name) {
        $undefined += "$name (in $from)"
    }
}
if ($undefined.Count -gt 0) {
    $undefined | Sort-Object -Unique | ForEach-Object { Write-Host "  beyond memset/memcpy: $_" }
    throw "The library's objects need more than memset and memcpy."
}
Write-Host "  memset and memcpy, and nothing else"

$total = ($objects | Where-Object { Test-Path -LiteralPath $_ } |
    ForEach-Object { (Get-Item -LiteralPath $_).Length } | Measure-Object -Sum).Sum
Write-Host ("  {0} objects, {1:N0} bytes" -f $objects.Count, $total)

# ---- the no-runtime link ----------------------------------------------------
$dllPath = $null
if ($Dll) {
    Write-Host "`n== a DLL with no C runtime =="
    $dllObj = Join-Path $objDir "embed.obj"
    Invoke-Tool $compilerExe ($libFlags + @("/Fo$dllObj", "platform/windows/embed.c")) "compiling platform/windows/embed.c"
    $dllPath = Join-Path $Build "moth-embed.dll"
    Invoke-Tool $linkExe (@(
        "/DLL", "/NOLOGO", "/NODEFAULTLIB", "/NOENTRY", "/MACHINE:X64",
        "/EXPORT:moth_embed_selftest", "/OUT:$dllPath", $dllObj
    ) + $objects) "linking $dllPath"
    Write-Host "  $dllPath"
    $imports = & $dumpbinExe /IMPORTS $dllPath 2>$null | Select-String -Pattern '^\s{4}\S+\.dll'
    if ($imports) {
        $imports | ForEach-Object { Write-Host "  imports: $_" }
        throw "The DLL imports something; it should import nothing."
    }
    Write-Host "  imports nothing"
}

# ---- the test --------------------------------------------------------------
Write-Host "`n== platform/windows/test.c =="
$testExe = Join-Path $Build "win-test.exe"
# The test prints, so it gets the C runtime headers the library does without.
Invoke-Tool $compilerExe (@(
    "/O1", "/W4", "/WX", "/Iinclude", "/clang:-std=gnu99", "/clang:-Wno-unused-parameter",
    "/Fe$testExe", "/Fo$objDir\", "platform/windows/test.c"
) + $objects) "building platform/windows/test.c"

# Given the DLL, the test loads it and calls its export too: linking proves
# the symbols resolve, and only a call proves moth runs with no runtime
# under it. LoadLibrary is enough: the DLL has no entry point.
if ($dllPath) { & $testExe (Resolve-Path -LiteralPath $dllPath).Path }
else { & $testExe }
if ($LASTEXITCODE -ne 0) { throw "platform/windows/test.c failed." }

Write-Host "`nall ok"
