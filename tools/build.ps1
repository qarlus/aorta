# Builds Aorta: fetches Blood's source at the version below, applies our changes to it, and compiles the app with it.
#   tools\build.ps1 [-Out <file.exe>] [-Blood <folder>]
# -Blood uses a copy of Blood's source that already has the changes, and doesn't touch it apart from apps\aorta.
param([string]$Out, [string]$Blood)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$version = '0.0.28'
$root = Split-Path $PSScriptRoot
$target = Join-Path $root 'target'
if (-not $Out) { $Out = Join-Path $target 'Aorta.exe' }
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
New-Item -ItemType Directory -Force $target | Out-Null

function Find-Program([string]$name, [string[]]$places) {
    $found = Get-Command $name -ErrorAction SilentlyContinue
    if ($found) { return $found.Source }
    foreach ($p in $places) { $f = Get-Item $p -ErrorAction SilentlyContinue | Select-Object -Last 1; if ($f) { return $f.FullName } }
    throw "$name wasn't found. The README says what you need."
}
$compiler = Find-Program 'blood.exe' @("$env:LOCALAPPDATA\Programs\Blood\bin\blood.exe")
$clang = if ($env:BLOOD_CC) { $env:BLOOD_CC } else { Find-Program 'clang.exe' @("$env:ProgramFiles\LLVM\bin\clang.exe", "$env:LOCALAPPDATA\Programs\LLVM*\bin\clang.exe") }
$have = & $compiler --version
if ("$have" -notmatch [regex]::Escape("blood $version")) { throw "This needs Blood $version, but found: $have" }

if (-not $Blood) {
    $Blood = Join-Path $target "blood-$version"
    $patch = Join-Path $root "patches\blood-$version.patch"
    $mark = Join-Path $target "blood-$version.patched"
    $sum = (Get-FileHash $patch).Hash
    if (-not (Test-Path $Blood)) {
        git -c core.autocrlf=false -c advice.detachedHead=false clone --quiet --depth 1 --branch "v$version" https://github.com/anomalyco/blood.git $Blood
        if ($LASTEXITCODE) { throw "Couldn't fetch Blood's source." }
        git -C $Blood config core.autocrlf false
    }
    if (-not (Test-Path $mark) -or (Get-Content $mark -Raw).Trim() -ne $sum) {
        git -C $Blood checkout --quiet -- pkg std
        git -C $Blood clean --quiet -fd -- pkg std
        git -C $Blood apply --whitespace=nowarn $patch
        if ($LASTEXITCODE) { throw "Our changes don't fit this copy of Blood." }
        Set-Content $mark $sum
    }
}

$app = Join-Path $Blood 'apps\aorta'
if (Test-Path $app) { Remove-Item -Recurse -Force $app }
Copy-Item -Recurse (Join-Path $root 'app') $app

$env:BLOOD_CC = $clang
$env:BLOOD_TOOLCHAIN = 'local'
# The linker reads this: a list of what is where in the program, for `tools\where.ps1`.
$env:_LINK_ = '/OPT:REF /OPT:ICF /MAP:"{0}"' -f [IO.Path]::ChangeExtension($Out, '.map')
Push-Location $Blood
try { & $compiler build aorta.main --opt=z --lto=full -o $Out } finally { Pop-Location }
if ($LASTEXITCODE) { throw 'The build failed.' }
"Built $Out"
