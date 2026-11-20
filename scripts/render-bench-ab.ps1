# A/B comparison of the renderer's speed (docs/design/rhi-benchmark.md): a kept copy of an older
# build (A) and the current Release build (B), run alternately in one session, one process per run,
# so both see the same GPU clocks and desktop load. Prints a Markdown table of the best 10th
# percentile per scene (CPU recording, GPU frame) and every run.
#
#   powershell -File scripts\render-bench-ab.ps1 [-Rounds 4] [-Frames 300] [-Baseline build\rhi-baseline]
#                                                [-Vfx <dir of .vfxc>] [-Label B] [-Env NAME=value]
#                                                [-BenchArgs '--scene new --moving-sun'] [-BArgs '--no-fit' (B only)]
#
# The baseline folder holds bin\ (render_bench.exe and the engine's DLLs) and shaders\ of the older
# build. -Env sets an environment variable for B only (e.g. ME_VULKAN_MAX_API=1.2).
param(
    [int]$Rounds = 4,
    [int]$Frames = 300,
    [string]$Baseline = '',
    [string]$Vfx = '',
    [string]$Label = 'B',
    [string]$Env = '',
    [string]$BenchArgs = '',
    [string]$BArgs = ''
)
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Baseline) { $Baseline = Join-Path $root 'build\rhi-baseline' }
$A = @{ exe = Join-Path $Baseline 'bin\render_bench.exe'; shaders = (Join-Path $Baseline 'shaders') + '\' }
$B = @{ exe = Join-Path $root 'build\Release\bin\render_bench.exe'; shaders = (Join-Path $root 'build\Release\shaders') + '\' }
$vfxArgs = if ($Vfx) { @('--vfx', $Vfx) } else { @() }
$res = @{ A = @{}; B = @{} }
$order = @()
for ($r = 0; $r -lt $Rounds; $r++) {
    foreach ($k in 'A', 'B') {
        $c = if ($k -eq 'A') { $A } else { $B }
        if ($k -eq 'B' -and $Env) { $n, $v = $Env.Split('=', 2); Set-Item "Env:$n" $v }
        $extra = if ($BenchArgs) { $BenchArgs.Split(" ", [StringSplitOptions]::RemoveEmptyEntries) } else { @() }
        if ($k -eq 'B' -and $BArgs) { $extra += $BArgs.Split(" ", [StringSplitOptions]::RemoveEmptyEntries) }
        $out = & $c.exe --runs 1 --frames $Frames --warmup 120 @vfxArgs @extra --shaders $c.shaders --out (Join-Path $root "build\ab-$k") 2>&1
        if ($k -eq 'B' -and $Env) { Remove-Item "Env:$($Env.Split('=')[0])" }
        foreach ($line in $out) {
            # the p10 columns (the last two): steadier than the medians on a desktop
            if ("$line" -match '^\| (\w+) \| [\d.]+ \| [\d.]+ \|.*\| ([\d.]+) \| ([\d.]+) \|\s*$') {
                $s = $Matches[1]
                if (-not $res[$k][$s]) { $res[$k][$s] = @{ cpu = @(); gpu = @() }; if ($order -notcontains $s) { $order += $s } }
                $res[$k][$s].cpu += [double]$Matches[2]
                $res[$k][$s].gpu += [double]$Matches[3]
            }
        }
    }
}
$inv = [Globalization.CultureInfo]::InvariantCulture
function fmt($v) { $v.ToString('0.000', $inv) }
function pct($a, $b) { (100 * ($b - $a) / $a).ToString('+0.0;-0.0', $inv) + '%' }
"| scene | CPU p10 A | CPU p10 $Label | CPU | GPU p10 A | GPU p10 $Label | GPU | CPU A runs | CPU $Label runs | GPU A runs | GPU $Label runs |"
"|---|---|---|---|---|---|---|---|---|---|---|"
foreach ($s in $order) {
    $a = $res.A[$s]; $b = $res.B[$s]
    if (-not $a -or -not $b) { continue }
    $ca = ($a.cpu | Measure-Object -Minimum).Minimum; $cb = ($b.cpu | Measure-Object -Minimum).Minimum
    $ga = ($a.gpu | Measure-Object -Minimum).Minimum; $gb = ($b.gpu | Measure-Object -Minimum).Minimum
    "| $s | $(fmt $ca) | $(fmt $cb) | $(pct $ca $cb) | $(fmt $ga) | $(fmt $gb) | $(pct $ga $gb) | " +
    (($a.cpu | ForEach-Object { fmt $_ }) -join ' / ') + ' | ' + (($b.cpu | ForEach-Object { fmt $_ }) -join ' / ') + ' | ' +
    (($a.gpu | ForEach-Object { fmt $_ }) -join ' / ') + ' | ' + (($b.gpu | ForEach-Object { fmt $_ }) -join ' / ') + ' |'
}
