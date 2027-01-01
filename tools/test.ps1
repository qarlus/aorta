# Runs the tests of what the bar works out by itself: sums, search, settings, and who the servers are. Takes seconds,
# because these files need neither the window nor the C side.
param([Parameter(ValueFromRemainingArguments)][string[]]$More)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$dir = Join-Path $root 'target\test'
New-Item -ItemType Directory -Force $dir | Out-Null
foreach ($f in 'text', 'sums', 'prefs', 'find', 'servers', 'vitals', 'dial', 'drives', 'update', 'ai', 'agents', 'keeper', 'ended', 'orders', 'tasks', 'days', 'typed', 'kinds', 'weather', 'removal', 'shelf', 'toast', 'news', 'discord', 'switch', 'man', 'hue', 'git') { Copy-Item (Join-Path $root "app\$f.blood") $dir -Force }
Set-Content (Join-Path $dir 'package.blood') @'
Package {
    name: "aorta"
    version: "0.0.0"
    ffi: Ffi { symbols: ["LCMapStringEx", "aorta_*"], windows: Link { libs: ["kernel32"] } }
}
'@
$blood = Get-Command blood.exe -ErrorAction SilentlyContinue
$blood = if ($blood) { $blood.Source } else { "$env:LOCALAPPDATA\Programs\Blood\bin\blood.exe" }
if (-not $env:BLOOD_CC) {
    $clang = Get-Command clang.exe -ErrorAction SilentlyContinue
    $env:BLOOD_CC = if ($clang) { $clang.Source } else { (Get-Item "$env:ProgramFiles\LLVM\bin\clang.exe", "$env:LOCALAPPDATA\Programs\LLVM*\bin\clang.exe" -ErrorAction SilentlyContinue | Select-Object -Last 1).FullName }
}
$env:BLOOD_TOOLCHAIN = 'local'
Push-Location $dir
try { & $blood test @More } finally { Pop-Location }
exit $LASTEXITCODE
