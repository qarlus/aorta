# Publishes what is committed and pushed as a release: tests, builds, and uploads Aorta.exe with the small file that the
# updater reads (`version.txt`: the version, the SHA-256 of the program, its size) and the map that `where.ps1` reads.
#   tools\release.ps1 -Notes <file.md> [-DryRun]
param([Parameter(Mandatory)][string]$Notes, [switch]$DryRun)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$root = Split-Path $PSScriptRoot
$notes = (Resolve-Path $Notes).Path
$version = [regex]::Match((Get-Content "$root\app\package.blood" -Raw), 'version: "([\d.]+)"').Groups[1].Value
if (-not $version -or (Get-Content "$root\app\main.blood" -Raw) -notmatch "VERSION: str = `"$([regex]::Escape($version))`"") { throw 'package.blood and main.blood name different versions.' }
$head = git -C $root rev-parse HEAD
if (-not $DryRun) {
    if (git -C $root status --porcelain) { throw 'There are changes that are not committed.' }
    git -C $root fetch --quiet origin
    if ((git -C $root rev-parse origin/main) -ne $head) { throw 'origin/main is something else than what is here.' }
}
& "$PSScriptRoot\test.ps1"
if ($LASTEXITCODE) { throw 'A test failed.' }
$out = New-Item -ItemType Directory -Force "$root\target\release-$version"
$exe = Join-Path $out 'Aorta.exe'
& "$PSScriptRoot\build.ps1" -Out $exe
if ($LASTEXITCODE -or -not (Test-Path $exe)) { throw 'The build failed.' }
# Nothing about the PC it was built on may be in there.
$bytes = [Text.Encoding]::Latin1.GetString([IO.File]::ReadAllBytes($exe))
$map = Join-Path $out 'Aorta.map'
$plain = $bytes + $bytes.Replace("`0", '') + [IO.File]::ReadAllText($map)
foreach ($s in $env:USERNAME, $env:COMPUTERNAME, $root, $root.Replace('\', '/'), $env:USERPROFILE, '.pdb') {
    if ($s -and $plain.IndexOf($s, [StringComparison]::OrdinalIgnoreCase) -ge 0) { throw "The program contains '$s'." }
}
$sum = (Get-FileHash $exe -Algorithm SHA256).Hash.ToLower()
$line = "$version $sum $((Get-Item $exe).Length)"
[IO.File]::WriteAllText("$out\version.txt", "$line`n")
$line
if ($DryRun) { return }
# What *What's new* in the settings reads
$changes = Join-Path $out 'changes.md'
Copy-Item "$root\CHANGELOG.md" $changes
if ((Get-Content $changes -Raw) -notmatch "(?m)^## $([regex]::Escape($version)) ") { throw "CHANGELOG.md says nothing about $version." }
gh release create "v$version" $exe "$out\version.txt" $map $changes --repo qarlus/aorta --target $head --title "Aorta $version" --notes-file $notes
if ($LASTEXITCODE) { throw 'GitHub said no.' }
