# Builds the docs generator tools into obj\docs\ (needs the Visual C++ build tools):
#   gen_forms.exe   encodes / decodes every opcode entry's forms with Zydis (docs/build.py --forms runs it)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot)
$out = Join-Path $root 'obj\docs'
New-Item -ItemType Directory -Force $out | Out-Null

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvarsall.bat'
if (-not (Test-Path $vcvars)) { throw 'vcvarsall.bat not found' }

$z = Join-Path $root 'third_party\zydis'
$q = { param($files) ($files | ForEach-Object { "`"$($_.FullName)`"" }) -join ' ' }
$zydis = & $q (Get-ChildItem "$z\src\*.c")
$zycore = & $q ((Get-ChildItem "$z\dependencies\zycore\src\*.c") + (Get-ChildItem "$z\dependencies\zycore\src\API\*.c"))
$inc = "/I`"$z\include`" /I`"$z\src`" /I`"$z\dependencies\zycore\include`""
$defs = '/DZYDIS_STATIC_BUILD /DZYCORE_STATIC_BUILD /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX'
$flags = "/nologo /O2 /MT /utf-8 $defs $inc"
New-Item -ItemType Directory -Force "$out\zydis", "$out\zycore" | Out-Null
# Zydis and Zycore both have a String.c: separate object folders keep both.
$bat = Join-Path $out 'build_tools.bat'
@(
    "@call `"$vcvars`" x64 >nul",
    "cd /d `"$out`"",
    "cl /c $flags $zydis /Fo`"$out\zydis\\`" || exit /b 1",
    "cl /c $flags $zycore /Fo`"$out\zycore\\`" || exit /b 1",
    "cl $flags /std:c++20 /EHsc `"$root\docs\tools\gen_forms.cpp`" zydis\*.obj zycore\*.obj /Fe:gen_forms.exe || exit /b 1"
) -join "`r`n" | Set-Content -Encoding ascii $bat
& cmd.exe /c $bat
if ($LASTEXITCODE -ne 0) { throw 'build failed' }
Write-Host "Built $out\gen_forms.exe"
