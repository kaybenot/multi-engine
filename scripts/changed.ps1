# Multi Engine - tells build.bat whether a step can be skipped:
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\changed.ps1 <stamp> <tag> <inputs> [<outputs>]
#
# Exit code 3: nothing changed since the stamp was written, the step can be skipped.
# Exit code 0: the step must run - the stamp file is missing, it holds another tag (e.g. the last build was Debug and
# this one is Release), an output is missing, or a file under the inputs is newer than the stamp. Any other code (an
# error) means the same: when in doubt, build.
#
# <inputs> and <outputs> are lists separated by ';'. An input is a file or a folder (searched recursively, bin\ and obj\
# folders skipped) and may contain wildcards (packages\*\Managed). An output is a file that must exist.
param(
    [Parameter(Mandatory = $true)][string]$Stamp,
    [Parameter(Mandatory = $true)][string]$Tag,
    [Parameter(Mandatory = $true)][string]$Inputs,
    [string]$Outputs = ""
)
$ErrorActionPreference = "Stop"

if (-not (Test-Path -LiteralPath $Stamp -PathType Leaf)) { exit 0 }
if ((Get-Content -LiteralPath $Stamp -Raw).Trim() -ne $Tag) { exit 0 }
foreach ($o in ($Outputs -split ';' | Where-Object { $_ })) {
    if (-not (Test-Path -LiteralPath $o)) { exit 0 }
}
$since = (Get-Item -LiteralPath $Stamp).LastWriteTimeUtc

foreach ($pattern in ($Inputs -split ';' | Where-Object { $_ })) {
    foreach ($item in (Get-Item -Path $pattern -ErrorAction SilentlyContinue)) {
        if (-not $item.PSIsContainer) {
            if ($item.LastWriteTimeUtc -gt $since) { exit 0 }
            continue
        }
        # Folders: everything except build output. A newer folder also counts (a file was added, removed or renamed).
        $stack = [System.Collections.Generic.Stack[System.IO.DirectoryInfo]]::new()
        $stack.Push($item)
        while ($stack.Count -gt 0) {
            $dir = $stack.Pop()
            if ($dir.LastWriteTimeUtc -gt $since) { exit 0 }
            foreach ($entry in $dir.EnumerateFileSystemInfos()) {
                if ($entry -is [System.IO.DirectoryInfo]) {
                    if ($entry.Name -ne 'bin' -and $entry.Name -ne 'obj') { $stack.Push($entry) }
                } elseif ($entry.LastWriteTimeUtc -gt $since) {
                    exit 0
                }
            }
        }
    }
}
exit 3
