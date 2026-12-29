$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/Check-Update.ps1"
function New-Preview([string]$Tag) {
    $name = "Bloodify-$($Tag.Substring(1))-x64.zip"
    $uri = "https://github.com/yavasilek/Bloodify-Win/releases/download/$Tag/$name"
    [pscustomobject]@{tag_name=$Tag; prerelease=$true; draft=$false; assets=@(
        [pscustomobject]@{name=$name; browser_download_url=$uri; digest='sha256:' + ('f'*64)}
    )}
}
function Assert-Blocked($Release) {
    if (Find-BloodifyUpdate -Releases @($Release) -Installed $CurrentVersion) { throw "Unexpected update $($Release.tag_name)" }
}
$a = New-Preview 'v0.2.4-win.2'
$b = New-Preview 'v0.2.4-win.10'
if ((Find-BloodifyUpdate -Releases @($b,$a) -Installed $CurrentVersion).Tag -cne $b.tag_name) { throw 'Version order' }
foreach ($tag in @('v0.2.4-win.1','v0.2.3-win.99','v0.2.4','v0.2.4-win.0','v1.2.3-win.2/../')) { Assert-Blocked (New-Preview $tag) }
$previous = New-Preview 'v0.2.4-win.1'
if ((Find-BloodifyUpdate -Releases @($previous) -Installed ([version]'0.2.3.1')).Tag -cne $previous.tag_name) { throw 'Migration from 0.2.3' }
$oldName = New-Preview $b.tag_name
$oldName.assets[0].browser_download_url = $oldName.assets[0].browser_download_url.Replace('Bloodify-Win/', 'bloodify/')
Assert-Blocked $oldName
$a.prerelease = $false; Assert-Blocked $a
$a.prerelease = $true; $a.draft = $true; Assert-Blocked $a
$a.draft = $false
$a.assets[0].browser_download_url = $a.assets[0].browser_download_url.Replace('yavasilek','someone'); Assert-Blocked $a
$a = New-Preview $b.tag_name; $a.assets[0].name = $a.assets[0].name.Replace('x64','arm64'); Assert-Blocked $a
$a = New-Preview $b.tag_name; $a.assets[0].digest = 'sha256:bad'; Assert-Blocked $a
$a = New-Preview $b.tag_name; $a.assets += $a.assets; Assert-Blocked $a
$badHash=$false
try { Confirm-BloodifyFile -Path $PSCommandPath -Expected ('0'*64) } catch { $badHash=$true }
if (!$badHash) { throw 'Incorrect digest accepted' }
Confirm-BloodifyFile -Path $PSCommandPath -Expected (Get-FileHash -Algorithm SHA256 -LiteralPath $PSCommandPath).Hash
function Get-BloodifyReleases { throw 'Simulated offline' }
$offline=$false
try { Invoke-BloodifyUpdate -Save } catch { $offline=$_.Exception.Message -eq 'Simulated offline' }
if (!$offline) { throw 'Network failure not propagated' }
Write-Output 'Update tests passed'
