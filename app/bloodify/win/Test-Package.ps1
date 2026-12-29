# Exercise only the just-built package, with an empty profile on an isolated Windows runner.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Archive)
$ErrorActionPreference = 'Stop'
if (!$IsWindows -or $env:GITHUB_ACTIONS -ne 'true') { throw 'Requires a Windows CI runner.' }
$root = Join-Path $env:RUNNER_TEMP ([guid]::NewGuid().ToString('N'))
$dir = Join-Path $root 'Portable player\Bloodify'
Expand-Archive -LiteralPath $Archive -DestinationPath (Split-Path $dir)
foreach ($item in 'Bloodify.exe','icon.ico','fonts\geist-regular.ttf','Check-Update.cmd','Check-Update.ps1','LICENSE','NOTICES.txt') {
    if (!(Test-Path -LiteralPath (Join-Path $dir $item) -PathType Leaf)) { throw "Missing file: $item" }
}
$profileRoot = Join-Path $root 'Local profile'
New-Item -Type Directory -Path $profileRoot | Out-Null
$state = Join-Path $profileRoot 'Bloodify-Win\state.json'
function Test-Window([string]$Language) {
    $process = Start-Process -FilePath (Join-Path $dir 'Bloodify.exe') -WorkingDirectory $dir -Environment @{ LOCALAPPDATA=$profileRoot } -PassThru
    try {
        $clock = [Diagnostics.Stopwatch]::StartNew()
        do {
            Start-Sleep -Milliseconds 200
            $process.Refresh()
            if ($process.HasExited) { throw "Exited before opening a window: $($process.ExitCode)" }
            if ($clock.Elapsed.TotalSeconds -gt 35) { throw 'No Bloodify Win window' }
        } until ($process.MainWindowHandle -ne 0 -and $process.MainWindowTitle -ceq 'Bloodify Win')
        Start-Sleep -Seconds 2
        $process.Refresh()
        if ($process.HasExited -or !$process.Responding) { throw 'The main window is unresponsive.' }
        if (!$process.CloseMainWindow() -or !$process.WaitForExit(15000)) { throw 'The main window did not close.' }
        if ($process.ExitCode -ne 0) { throw "Exit code: $($process.ExitCode)" }
        if ((Get-Content -LiteralPath $state -Raw | ConvertFrom-Json).language -cne $Language) { throw "Expected $Language in state.json" }
        Write-Host "Bloodify Win opened, responded, closed and saved language=$Language"
    } finally {
        if (!$process.HasExited) { $process.Kill() }
        $process.Dispose()
    }
}
Test-Window 'ru'
# Change only the saved language, keeping all other settings from the first run.
$before = Get-Content -Raw -LiteralPath $state
$after = $before -replace '"language"\s*:\s*"ru"', '"language":"en"'
if ($before -ceq $after) { throw 'Could not prepare English profile.' }
[IO.File]::WriteAllText($state, $after)
Test-Window 'en'
