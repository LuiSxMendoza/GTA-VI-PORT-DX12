# ============================================================================
#  Mendoza | GTA VI — Pre-Launch Shader Precompiler UI (Ronda 3)
#  - Runs mendoza_shader_precompile.exe and reads stdout line-by-line live
#  - Flicker-free console UI (Crimson Red #D91E36/#FF2A4B + Vice City
#    #FF2E97/#00F0FF + crisp White #FFFFFF text) with clean Red/White fallback
#  - Auto-closes immediately on PRECOMPILE_DONE (or missing == 0)
# ============================================================================
[CmdletBinding()]
param(
    [string]$PrecompileExe = "",
    [string]$IsaDir        = "",
    [string]$CacheDir      = "",
    [string]$LogPath       = "",
    [int]$Threads          = 0,
    [switch]$O3,
    [switch]$BakePso       = $true,
    [switch]$NoBakePso
)

$ErrorActionPreference = 'Continue'

# Ensure UTF-8 box drawing characters render cleanly
try {
    [Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
    $OutputEncoding = [System.Text.UTF8Encoding]::new($false)
} catch {}

# Resolve repo root & executable
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot  = Split-Path -Parent $ScriptDir

if ([string]::IsNullOrWhiteSpace($PrecompileExe) -or -not (Test-Path -LiteralPath $PrecompileExe)) {
    $candidates = @(
        (Join-Path $RepoRoot 'mendoza_shader_precompile.exe'),
        (Join-Path $RepoRoot 'build-relwithdebinfo\bin\mendoza_shader_precompile.exe'),
        (Join-Path $ScriptDir 'mendoza_shader_precompile.exe')
    )
    foreach ($c in $candidates) {
        if (Test-Path -LiteralPath $c) { $PrecompileExe = $c; break }
    }
}

if ([string]::IsNullOrWhiteSpace($LogPath) -and -not [string]::IsNullOrWhiteSpace($env:MENDOZA_PRELAUNCH_LOG)) {
    $LogPath = $env:MENDOZA_PRELAUNCH_LOG
}

$logWriter = $null
if (-not [string]::IsNullOrWhiteSpace($LogPath)) {
    try {
        $logParent = Split-Path -Parent $LogPath
        if (-not [string]::IsNullOrWhiteSpace($logParent)) {
            New-Item -ItemType Directory -Force -Path $logParent | Out-Null
        }
        $logWriter = [System.IO.StreamWriter]::new($LogPath, $false, [System.Text.UTF8Encoding]::new($false))
        $logWriter.AutoFlush = $true
    } catch {
        $logWriter = $null
    }
}

function Write-LogLine([string]$line) {
    if ($null -ne $logWriter) {
        try { $logWriter.WriteLine($line) } catch {}
    }
}

if ([string]::IsNullOrWhiteSpace($PrecompileExe) -or -not (Test-Path -LiteralPath $PrecompileExe)) {
    Write-LogLine "[Prelaunch] mendoza_shader_precompile.exe not found; skipping."
    if ($null -ne $logWriter) { $logWriter.Dispose() }
    exit 0
}

# Detect interactive console and enable ENABLE_VIRTUAL_TERMINAL_PROCESSING (0x0004)
$isInteractive = $false
try {
    $isInteractive = (-not [Console]::IsOutputRedirected) -and ([Console]::WindowWidth -ge 40)
} catch {
    $isInteractive = $false
}

$supportsVT = $false
if ($isInteractive) {
    try {
        if ($Host.UI -and $Host.UI.SupportsVirtualTerminal) {
            $supportsVT = $true
        }
    } catch {}
    try {
        Add-Type -Namespace MendozaConsole -Name NativeVT -MemberDefinition @'
            [System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
            public static extern System.IntPtr GetStdHandle(int nStdHandle);
            [System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
            public static extern bool GetConsoleMode(System.IntPtr hConsoleHandle, out uint lpMode);
            [System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
            public static extern bool SetConsoleMode(System.IntPtr hConsoleHandle, uint dwMode);
'@ -ErrorAction SilentlyContinue
        $hOut = [MendozaConsole.NativeVT]::GetStdHandle(-11)
        [uint32]$mode = 0
        if ([MendozaConsole.NativeVT]::GetConsoleMode($hOut, [ref]$mode)) {
            if ([MendozaConsole.NativeVT]::SetConsoleMode($hOut, ($mode -bor 0x0004))) {
                $supportsVT = $true
            }
        }
    } catch {}
}

$ESC = [char]27
$C_RESET    = "${ESC}[0m"
$C_BG_DARK  = "${ESC}[48;2;11;6;18m"
$C_CRIMSON  = "${ESC}[38;2;217;30;54m"
$C_CRIMSONB = "${ESC}[1;38;2;255;42;75m"
$C_VICEPINK = "${ESC}[1;38;2;255;46;151m"
$C_VICECYAN = "${ESC}[1;38;2;0;240;255m"
$C_WHITE    = "${ESC}[1;38;2;255;255;255m"
$C_WHITE_N  = "${ESC}[38;2;255;255;255m"
$C_DIM      = "${ESC}[38;2;175;165;195m"
$C_HIDE_CUR = "${ESC}[?25l"
$C_SHOW_CUR = "${ESC}[?25h"

$origTitle = ""
$origBg    = [ConsoleColor]::Black
$origFg    = [ConsoleColor]::Gray
$cursorWasVisible = $true

if ($isInteractive) {
    try {
        $origTitle = [Console]::Title
        $origBg    = [Console]::BackgroundColor
        $origFg    = [Console]::ForegroundColor
        $cursorWasVisible = [Console]::CursorVisible
        [Console]::Title = "MENDOZA GTA VI — PREPARANDO SHADERS"
        [Console]::BackgroundColor = [ConsoleColor]::Black
        [Console]::ForegroundColor = [ConsoleColor]::White
        [Console]::CursorVisible = $false
        [Console]::Clear()
        if ($supportsVT) {
            [Console]::Write($C_HIDE_CUR)
        }
    } catch {}
}

function Render-Frame {
    param(
        [int64]$Total,
        [int64]$Cached,
        [int64]$Missing,
        [int64]$Done,
        [int64]$CompiledOk,
        [int64]$Failed,
        [double]$Pct,
        [string]$Stage,
        [string]$HashHex,
        [string]$AbiHex,
        [double]$ElapsedSec,
        [string]$StatusLine
    )
    if (-not $isInteractive) { return }

    $boxW = 72
    $barW = 54
    if ($Pct -lt 0.0) { $Pct = 0.0 }
    if ($Pct -gt 100.0) { $Pct = 100.0 }
    $filled = [int][Math]::Round(($Pct / 100.0) * $barW)
    if ($filled -gt $barW) { $filled = $barW }
    if ($filled -lt 0) { $filled = 0 }
    $empty = $barW - $filled

    $pctStr    = [string]::Format([System.Globalization.CultureInfo]::InvariantCulture, "{0,5:0.0}%", $Pct)
    $elapSpan  = [TimeSpan]::FromSeconds([Math]::Max(0.0, $ElapsedSec))
    $elapStr   = $elapSpan.ToString("mm\:ss")
    $shaderRow = "Shader $Done / $Total"
    $stageRow  = if ([string]::IsNullOrEmpty($HashHex)) { "Esperando..." } else { "$Stage  0x$HashHex" }
    $cacheRow  = "Cacheados: $Cached   |   Compilados: $CompiledOk   |   Fallos: $Failed"
    $abiRow    = "ABI activo: $AbiHex   |   Tiempo: $elapStr"
    $innerW    = $boxW - 4

    function Pad-Line([string]$s, [int]$w) {
        if ($s.Length -gt $w) { return $s.Substring(0, $w) }
        return $s.PadRight($w)
    }

    try { [Console]::SetCursorPosition(0, 0) } catch { return }

    if ($supportsVT) {
        $topBorder = "╔" + ("═" * ($boxW - 2)) + "╗"
        $midBorder = "╠" + ("═" * ($boxW - 2)) + "╣"
        $botBorder = "╚" + ("═" * ($boxW - 2)) + "╝"
        $emptyRow  = " " * $innerW

        # Crimson bar with Vice City cyan leading spark
        $barFillStr = ""
        if ($filled -gt 0) {
            if ($filled -gt 1 -and $filled -lt $barW) {
                $barFillStr = "${C_CRIMSONB}" + ("█" * ($filled - 1)) + "${C_VICECYAN}█"
            } else {
                $barFillStr = "${C_CRIMSONB}" + ("█" * $filled)
            }
        }
        $barEmptyStr = if ($empty -gt 0) { "${C_DIM}" + ("░" * $empty) } else { "" }

        $sb = [System.Text.StringBuilder]::new(2048)
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}${topBorder}${C_RESET}`n")
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}║ ${C_VICEPINK}◆ ${C_WHITE}" + (Pad-Line "MENDOZA GTA VI — PREPARANDO SHADERS" ($innerW - 4)) + "${C_VICECYAN} ◆ ${C_CRIMSON}║${C_RESET}`n")
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}${midBorder}${C_RESET}`n")
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}║ ${C_WHITE}" + (Pad-Line ("PROGRESO TOTAL:   $pctStr      ($shaderRow)") $innerW) + " ${C_CRIMSON}║${C_RESET}`n")
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}║ ${C_RESET}${C_BG_DARK}${emptyRow} ${C_CRIMSON}║${C_RESET}`n")
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}║ ${C_CRIMSON}[${barFillStr}${barEmptyStr}${C_CRIMSON}] ${C_WHITE}${pctStr}" + (" " * [Math]::Max(0, $innerW - $barW - 9)) + " ${C_CRIMSON}║${C_RESET}`n")
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}║ ${C_RESET}${C_BG_DARK}${emptyRow} ${C_CRIMSON}║${C_RESET}`n")
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}║ ${C_WHITE}" + (Pad-Line ("Etapa actual:  $stageRow") $innerW) + " ${C_CRIMSON}║${C_RESET}`n")
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}║ ${C_WHITE_N}" + (Pad-Line $cacheRow $innerW) + " ${C_CRIMSON}║${C_RESET}`n")
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}║ ${C_WHITE_N}" + (Pad-Line $abiRow $innerW) + " ${C_CRIMSON}║${C_RESET}`n")
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}${midBorder}${C_RESET}`n")
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}║ ${C_WHITE}" + (Pad-Line $StatusLine $innerW) + " ${C_CRIMSON}║${C_RESET}`n")
        [void]$sb.Append("${C_BG_DARK}${C_CRIMSON}${botBorder}${C_RESET}")
        [Console]::Write($sb.ToString())
    } else {
        # Clean non-VT fallback: Red borders/bar + crisp White text
        $topBorder = "╔" + ("═" * ($boxW - 2)) + "╗"
        $midBorder = "╠" + ("═" * ($boxW - 2)) + "╣"
        $botBorder = "╚" + ("═" * ($boxW - 2)) + "╝"
        $barStr = ("█" * $filled) + ("░" * $empty)

        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::WriteLine($topBorder)
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::Write("║ ")
        [Console]::ForegroundColor = [ConsoleColor]::White; [Console]::Write((Pad-Line "MENDOZA GTA VI — PREPARANDO SHADERS" $innerW))
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::WriteLine(" ║")
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::WriteLine($midBorder)
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::Write("║ ")
        [Console]::ForegroundColor = [ConsoleColor]::White; [Console]::Write((Pad-Line ("PROGRESO TOTAL:   $pctStr      ($shaderRow)") $innerW))
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::WriteLine(" ║")
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::Write("║ [")
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::Write($barStr)
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::Write("] ")
        [Console]::ForegroundColor = [ConsoleColor]::White; [Console]::Write((Pad-Line $pctStr ($innerW - $barW - 3)))
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::WriteLine(" ║")
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::Write("║ ")
        [Console]::ForegroundColor = [ConsoleColor]::White; [Console]::Write((Pad-Line ("Etapa actual:  $stageRow") $innerW))
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::WriteLine(" ║")
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::Write("║ ")
        [Console]::ForegroundColor = [ConsoleColor]::White; [Console]::Write((Pad-Line $cacheRow $innerW))
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::WriteLine(" ║")
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::Write("║ ")
        [Console]::ForegroundColor = [ConsoleColor]::White; [Console]::Write((Pad-Line $abiRow $innerW))
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::WriteLine(" ║")
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::WriteLine($midBorder)
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::Write("║ ")
        [Console]::ForegroundColor = [ConsoleColor]::White; [Console]::Write((Pad-Line $StatusLine $innerW))
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::WriteLine(" ║")
        [Console]::ForegroundColor = [ConsoleColor]::Red;   [Console]::Write($botBorder)
    }
}

# Build argument list for mendoza_shader_precompile.exe
$argList = [System.Collections.Generic.List[string]]::new()
if (-not [string]::IsNullOrWhiteSpace($IsaDir))   { $argList.Add('--isa-dir');   $argList.Add($IsaDir) }
if (-not [string]::IsNullOrWhiteSpace($CacheDir)) { $argList.Add('--cache-dir'); $argList.Add($CacheDir) }
if ($Threads -gt 0)                               { $argList.Add('--threads');   $argList.Add($Threads.ToString()) }
if ($O3)                                          { $argList.Add('--o3') }
if ($BakePso -and -not $NoBakePso)                {
    $argList.Add('--bake-pso')
    $argList.Add('--lib-dir')
    $argList.Add((Join-Path $RepoRoot 'cache'))
}

$psi = [System.Diagnostics.ProcessStartInfo]::new()
$psi.FileName = $PrecompileExe
$psi.WorkingDirectory = $RepoRoot
$psi.UseShellExecute = $false
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError = $false
$psi.CreateNoWindow = $true
$escapedArgs = foreach ($a in $argList) {
    if ($a -match '\s|"') { '"' + ($a -replace '"', '\"') + '"' } else { $a }
}
$psi.Arguments = ($escapedArgs -join ' ')

$total      = [int64]0
$cached     = [int64]0
$missing    = [int64]0
$done       = [int64]0
$compiledOk = [int64]0
$failed     = [int64]0
$pct        = 0.0
$curStage   = ""
$curHash    = ""
$abiHex     = "4D330008-4D330009-4D33000A"
$elapsedSec = 0.0
$exitCode   = 0
$inv        = [System.Globalization.CultureInfo]::InvariantCulture

Render-Frame -Total 0 -Cached 0 -Missing 0 -Done 0 -CompiledOk 0 -Failed 0 -Pct 0.0 `
    -Stage "" -HashHex "" -AbiHex $abiHex -ElapsedSec 0.0 `
    -StatusLine "Analizando isa_cache y shader_cache..."

$proc = $null
try {
    $proc = [System.Diagnostics.Process]::Start($psi)
    if ($null -eq $proc) {
        throw "Failed to launch $PrecompileExe"
    }

    while ($null -ne ($line = $proc.StandardOutput.ReadLine())) {
        Write-LogLine $line
        if (-not $isInteractive) {
            [Console]::Out.WriteLine($line)
        }
        $parts = $line.Split('|')
        if ($parts.Length -ge 5 -and $parts[0] -eq 'PRECOMPILE_START') {
            $total   = [int64]$parts[1]
            $cached  = [int64]$parts[2]
            $missing = [int64]$parts[3]
            $abiHex  = $parts[4]
            $done    = $cached
            $pct     = if ($total -gt 0) { (100.0 * $cached) / $total } else { 100.0 }
            $stMsg   = if ($missing -eq 0) { "Cache 100% caliente. Iniciando GTA VI..." } else { "Compilando $missing shaders faltantes en paralelo..." }
            Render-Frame -Total $total -Cached $cached -Missing $missing -Done $done `
                -CompiledOk $compiledOk -Failed $failed -Pct $pct `
                -Stage "INIT" -HashHex "" -AbiHex $abiHex -ElapsedSec 0.0 -StatusLine $stMsg
        }
        elseif ($parts.Length -ge 8 -and $parts[0] -eq 'PRECOMPILE_STEP') {
            $done       = [int64]$parts[1]
            $total      = [int64]$parts[2]
            $pct        = [double]::Parse($parts[3], $inv)
            $curStage   = $parts[4]
            $curHash    = $parts[5]
            $elapsedSec = [double]::Parse($parts[6], $inv)
            $stepStatus = $parts[7]
            if ($stepStatus -eq 'OK') { $compiledOk++ } else { $failed++ }
            Render-Frame -Total $total -Cached $cached -Missing $missing -Done $done `
                -CompiledOk $compiledOk -Failed $failed -Pct $pct `
                -Stage $curStage -HashHex $curHash -AbiHex $abiHex -ElapsedSec $elapsedSec `
                -StatusLine "Compilando shaders SM 6.6 en paralelo ($stepStatus)..."
        }
        elseif ($parts.Length -ge 5 -and $parts[0] -eq 'PRECOMPILE_PSO_START') {
            $psoTotal  = [int64]$parts[1]
            $psoCached = [int64]$parts[2]
            $psoMiss   = [int64]$parts[3]
            $stMsg     = if ($psoMiss -eq 0) { "PipelineLibrary 100% caliente ($psoTotal PSOs)." } else { "Horneando $psoMiss PSOs nativos DX12 en paralelo..." }
            Render-Frame -Total $psoTotal -Cached $psoCached -Missing $psoMiss -Done $psoCached `
                -CompiledOk 0 -Failed 0 -Pct $(if ($psoTotal -gt 0) { (100.0 * $psoCached) / $psoTotal } else { 100.0 }) `
                -Stage "PSO" -HashHex "" -AbiHex $abiHex -ElapsedSec $elapsedSec -StatusLine $stMsg
        }
        elseif ($parts.Length -ge 8 -and $parts[0] -eq 'PRECOMPILE_PSO_STEP') {
            $pDone   = [int64]$parts[1]
            $pTotal  = [int64]$parts[2]
            $pPct    = [double]::Parse($parts[3], $inv)
            $pStage  = $parts[4]
            $pHash   = $parts[5]
            $pElap   = [double]::Parse($parts[6], $inv)
            $pStatus = $parts[7]
            Render-Frame -Total $pTotal -Cached $cached -Missing $missing -Done $pDone `
                -CompiledOk $compiledOk -Failed $failed -Pct $pPct `
                -Stage $pStage -HashHex $pHash -AbiHex $abiHex -ElapsedSec $pElap `
                -StatusLine "Horneando PSOs nativos DX12 ($pStatus)..."
        }
        elseif ($parts.Length -ge 6 -and $parts[0] -eq 'PRECOMPILE_PSO_DONE') {
            $pBaked  = [int64]$parts[1]
            $pHits   = [int64]$parts[2]
            $pFail   = [int64]$parts[3]
            $pElap   = [double]::Parse($parts[4], $inv)
            $pSizeMb = $parts[5]
            Render-Frame -Total $total -Cached $cached -Missing $missing -Done $total `
                -CompiledOk $pBaked -Failed $pFail -Pct 100.0 `
                -Stage "PSO OK" -HashHex "" -AbiHex $abiHex -ElapsedSec $pElap `
                -StatusLine "PipelineLibrary horneada: $pBaked nuevos / $pHits hits (${pSizeMb} MB)"
        }
        elseif ($parts.Length -ge 5 -and $parts[0] -eq 'PRECOMPILE_DONE') {
            $compiledOk = [int64]$parts[1]
            $cached     = [int64]$parts[2]
            $failed     = [int64]$parts[3]
            $elapsedSec = [double]::Parse($parts[4], $inv)
            $done       = $total
            $pct        = 100.0
            Render-Frame -Total $total -Cached $cached -Missing $missing -Done $done `
                -CompiledOk $compiledOk -Failed $failed -Pct $pct `
                -Stage "LISTO" -HashHex "" -AbiHex $abiHex -ElapsedSec $elapsedSec `
                -StatusLine "Precompilacion completa. Lanzando Mendoza GTA VI..."
        }
    }

    $proc.WaitForExit()
    $exitCode = $proc.ExitCode
} finally {
    if ($null -ne $proc) { $proc.Dispose() }
    if ($null -ne $logWriter) { $logWriter.Dispose() }
    if ($isInteractive) {
        try {
            if ($supportsVT) { [Console]::Write("${C_RESET}${C_SHOW_CUR}") }
            [Console]::CursorVisible = $cursorWasVisible
            [Console]::BackgroundColor = $origBg
            [Console]::ForegroundColor = $origFg
            if (-not [string]::IsNullOrEmpty($origTitle)) { [Console]::Title = $origTitle }
        } catch {}
    }
}

exit $exitCode
