# Windows PowerShell 5.1 / PowerShell 7. Explicitly requested checks only.
[CmdletBinding()]
param([switch]$Download)
$ErrorActionPreference = 'Stop'
$CurrentVersion = [version]'0.2.4.1'

function Find-BloodifyUpdate {
    param([object[]]$Releases, [version]$Installed)
    $best = $null
    foreach ($release in $Releases) {
        if ($release.draft -ne $false -or $release.prerelease -ne $true) { continue }
        $tag = [string]$release.tag_name
        if ($tag -cnotmatch '\Av(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})-win\.([1-9]\d{0,4})\z') { continue }
        $version = [version]::new([int]$Matches[1], [int]$Matches[2], [int]$Matches[3], [int]$Matches[4])
        if ($version -le $Installed -or ($best -and $version -le $best.Version)) { continue }
        $name = "Bloodify-$($tag.Substring(1))-x64.zip"
        $uri = "https://github.com/yavasilek/Bloodify-Win/releases/download/$tag/$name"
        $files = @($release.assets | Where-Object { $_.name -ceq $name })
        if ($files.Count -ne 1 -or $files[0].browser_download_url -cne $uri) { continue }
        if ($files[0].digest -cnotmatch '\Asha256:([0-9a-f]{64})\z') { continue }
        $best = [pscustomobject]@{ Version=$version; Tag=$tag; Name=$name; Uri=$uri; Hash=$Matches[1] }
    }
    return $best
}

function Confirm-BloodifyFile {
    param([string]$Path, [string]$Expected)
    if ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ne $Expected) {
        throw 'SHA-256 не совпадает. Файл отклонён.'
    }
}

function Get-BloodifyReleases {
    Invoke-RestMethod -Uri 'https://api.github.com/repos/yavasilek/Bloodify-Win/releases?per_page=100' -Headers @{
        'User-Agent'='Bloodify-Win-Updates'
        'Accept'='application/vnd.github+json'
    } -TimeoutSec 20 -MaximumRedirection 0
}

function Invoke-BloodifyUpdate {
    param([switch]$Save)
    $new = Find-BloodifyUpdate -Releases (Get-BloodifyReleases) -Installed $CurrentVersion
    if (!$new) { Write-Host 'Новых проверяемых выпусков Windows x64 в канале предварительных версий нет.'; return }
    Write-Host "Доступна версия $($new.Tag)."
    if (!$Save -and (Read-Host 'Скачать архив и проверить его? [Y/N]') -notin 'Y','Д') { return }
    $to = Join-Path $PSScriptRoot $new.Name
    if (Test-Path -LiteralPath $to) { throw 'Такой файл уже есть в папке. Переместите его перед загрузкой.' }
    $part = Join-Path $PSScriptRoot ([guid]::NewGuid().ToString('N') + '.part')
    try {
        Invoke-WebRequest -UseBasicParsing -Uri $new.Uri -OutFile $part -TimeoutSec 120
        Confirm-BloodifyFile -Path $part -Expected $new.Hash
        [IO.File]::Move($part, $to)
        Write-Host "SHA-256 совпал. Архив сохранён в $to"
        Write-Host 'Закройте Bloodify, распакуйте архив в новую папку и запустите Bloodify.exe. Старую папку можно сохранить для отката.'
    } finally {
        if (Test-Path -LiteralPath $part) { Remove-Item -LiteralPath $part -Force }
    }
}

if ($MyInvocation.InvocationName -ne '.') {
    if ($env:OS -ne 'Windows_NT' -or ($env:PROCESSOR_ARCHITEW6432 -ne 'AMD64' -and $env:PROCESSOR_ARCHITECTURE -ne 'AMD64')) {
        throw 'Проверка предназначена для Windows x64.'
    }
    Invoke-BloodifyUpdate -Save:$Download
}
