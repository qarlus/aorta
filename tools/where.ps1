# Says which functions a log is about: `Aorta.exe+1a2b` becomes a name.
#   tools\where.ps1 <ended.txt> [-Map <Aorta.map>]
# Without a map, that of the version in the log comes from its release.
param([Parameter(Mandatory)][string]$Log, [string]$Map)
$ErrorActionPreference = 'Stop'
$text = Get-Content $Log -Raw
if (-not $Map) {
    $version = [regex]::Matches($text, 'Aorta (\d+\.\d+\.\d+),') | Select-Object -Last 1 | ForEach-Object { $_.Groups[1].Value }
    if (-not $version) { throw 'The log names no version.' }
    $dir = Join-Path (Split-Path $PSScriptRoot) "target\release-$version"
    $Map = Join-Path $dir 'Aorta.map'
    if (-not (Test-Path $Map)) {
        $null = New-Item -ItemType Directory -Force $dir
        Invoke-WebRequest "https://github.com/qarlus/aorta/releases/download/v$version/Aorta.map" -OutFile $Map
    }
}
$lines = [IO.File]::ReadAllLines((Resolve-Path $Map).Path)
$base = 0L
$all = foreach ($l in $lines) {
    if ($l -match 'load address is ([0-9a-f]+)') { $base = [Convert]::ToInt64($Matches[1], 16) }
    elseif ($l -match '^ [0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})') { [pscustomobject]@{ At = [Convert]::ToInt64($Matches[2], 16) - $base; Name = $Matches[1] } }
}
$all = @($all | Where-Object At -gt 0 | Sort-Object At)
$at = [long[]]$all.At
[regex]::Replace($text, '[\w-]+\.exe\+([0-9a-f]+)', {
    param($m)
    $n = [Convert]::ToInt64($m.Groups[1].Value, 16)
    $i = [Array]::BinarySearch($at, $n)
    if ($i -lt 0) { $i = -$i - 2 }
    if ($i -lt 0) { return $m.Value }
    # Of several names for one place, the first
    while ($i -gt 0 -and $at[$i - 1] -eq $at[$i]) { $i-- }
    '{0}+{1:x}' -f $all[$i].Name, ($n - $at[$i])
}) -replace ' < ', "`n    < "
