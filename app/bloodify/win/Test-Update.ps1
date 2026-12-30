# Compile the private Windows helper and run the offline checks outside the package.
param([Parameter(Mandatory)][string]$Package)
$ErrorActionPreference = 'Stop'
$csc = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
$source = "$PSScriptRoot\Update.cs"
$version = [regex]::Match((Get-Content -LiteralPath $source -Raw), 'const string Installed = "([0-9.]+-win\.[0-9]+)"').Groups[1].Value
if (!$version) { throw 'Missing updater version' }
$flags = @('/nologo','/target:exe','/platform:x64','/optimize+','/codepage:65001',
           '/reference:System.IO.Compression.dll','/reference:System.Runtime.Serialization.dll')
New-Item -ItemType Directory -Force "$Package\bin" | Out-Null
& $csc @flags "/out:$Package\bin\Updater-$version.exe" $source
if ($LASTEXITCODE) { throw 'Could not build updater' }
$tests = Join-Path (Split-Path $Package) 'UpdateTests.exe'
& $csc @flags "/out:$tests" /main:UpdateTests $source "$PSScriptRoot\TestUpdate.cs"
if ($LASTEXITCODE) { throw 'Could not build update tests' }
& $tests
if ($LASTEXITCODE) { throw 'Update tests failed' }
if ($env:GITHUB_ACTIONS -eq 'true') {
    $bridge = Join-Path $env:RUNNER_TEMP ("Player " + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory "$bridge\bin" -Force | Out-Null
    Copy-Item -LiteralPath $tests -Destination "$bridge\bin\Updater-0-test.exe"
    & clang.exe -fuse-ld=lld "$PSScriptRoot\TestBridge.c" shlwapi.lib -o "$bridge\Bloodify.exe"
    if ($LASTEXITCODE) { throw 'Could not build the IPC test' }
    & "$bridge\Bloodify.exe"
    if ($LASTEXITCODE) { throw "Player / updater pipe check failed, code $LASTEXITCODE" }
}
