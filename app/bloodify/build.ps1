# Builds out\Bloodify: the program, its fonts, its icon and the licences of what is built in. Run it from anywhere:
#   powershell -ExecutionPolicy Bypass -File app\bloodify\build.ps1
# It needs Blood 0.0.23 and LLVM's clang and lld-link, on the PATH or in %LOCALAPPDATA%\Programs, and the C++ build tools of Visual Studio.
$ErrorActionPreference = 'Stop'
Set-Location "$PSScriptRoot\..\.."
$llvm = "$env:LOCALAPPDATA\Programs\llvm-19"
if (-not (Test-Path "$llvm\bin\clang.exe")) { $llvm = Split-Path (Split-Path (Get-Command clang.exe).Source) }
$env:PATH = "$env:LOCALAPPDATA\Programs\Blood-0.0.23\bin;$env:PATH"

# Windows SDKs older than 10.0.20348 have a fault in d3d12.h (see win\sdk\d3d12.h). Blood lets no other folder stand before
# the SDK's than the compiler's own, so a copy of the compiler gets the right one, with a cache of its own.
$work = "$env:LOCALAPPDATA\Temp\bloodify-build"
if (-not (Test-Path "$work\llvm\lib\clang")) {
    New-Item -ItemType Directory -Force "$work\llvm\bin", "$work\llvm\lib\clang" | Out-Null
    Copy-Item "$llvm\bin\clang.exe", "$llvm\bin\lld-link.exe" "$work\llvm\bin"
    Copy-Item -Recurse "$llvm\lib\clang\*" "$work\llvm\lib\clang"
}
Get-ChildItem "$work\llvm\lib\clang\*\include" -Directory | ForEach-Object { Copy-Item app\bloodify\win\sdk\d3d12.h $_.FullName }
$env:PATH = "$work\llvm\bin;$env:PATH"
$env:BLOOD_CACHE_DIR = "$work\cache"
blood pkg fetch
if ($LASTEXITCODE) { exit 1 }

$new = 'out\.Bloodify'; $app = 'out\Bloodify'
if (Test-Path $new) { Remove-Item -Recurse -Force $new }
New-Item -ItemType Directory -Force "$new\fonts" | Out-Null
blood build --release bloodify.main -o "$new\Bloodify.exe"
if ($LASTEXITCODE) { exit 1 }

# A program with a window and no console: that is one number in its head (2 instead of 3).
$exe = (Resolve-Path "$new\Bloodify.exe").Path
$b = [IO.File]::ReadAllBytes($exe)
$pe = [BitConverter]::ToInt32($b, 0x3C)
if ($pe -lt 64 -or $pe + 94 -gt $b.Length -or [BitConverter]::ToUInt32($b, $pe) -ne 0x4550 -or
    [BitConverter]::ToUInt16($b, $pe + 4) -ne 0x8664 -or [BitConverter]::ToUInt16($b, $pe + 24) -ne 0x20b -or
    [BitConverter]::ToUInt16($b, $pe + 0x5C) -notin 2,3) { throw 'Expected a Windows x64 PE32+ executable.' }
$b[$pe + 0x5C] = 2
[IO.File]::WriteAllBytes($exe, $b)

# Its icon, inside the program: the taskbar and Explorer look for it there while it doesn't run. An icon file is a list of
# pictures; in a program each has a number, and the list names them by it.
Add-Type -Namespace Win -Name Res -MemberDefinition @'
[DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)] public static extern IntPtr BeginUpdateResource(string file, bool clear);
[DllImport("kernel32", SetLastError = true)] public static extern bool UpdateResource(IntPtr h, IntPtr type, IntPtr name, ushort lang, byte[] data, int size);
[DllImport("kernel32", SetLastError = true)] public static extern bool EndUpdateResource(IntPtr h, bool discard);
'@
$ico = [IO.File]::ReadAllBytes("$PWD\app\bloodify\win\icon.ico")
$h = [Win.Res]::BeginUpdateResource($exe, $false)
[byte[]]$list = $ico[0..5]; $good = $h -ne [IntPtr]::Zero
for ($i = 1; $i -le [BitConverter]::ToUInt16($ico, 4); $i++) {
    $e = 6 + 16 * ($i - 1); $size = [BitConverter]::ToInt32($ico, $e + 8); $at = [BitConverter]::ToInt32($ico, $e + 12)
    $good = $good -and [Win.Res]::UpdateResource($h, 3, $i, 0, $ico[$at..($at + $size - 1)], $size)
    $list += $ico[$e..($e + 11)] + [BitConverter]::GetBytes([uint16]$i)
}
$good = $good -and [Win.Res]::UpdateResource($h, 14, 1, 0, $list, $list.Length)
if (-not ([Win.Res]::EndUpdateResource($h, -not $good) -and $good)) { throw 'The icon does not get into the program.' }

Copy-Item app\bloodify\fonts\*.ttf, app\bloodify\fonts\*.txt "$new\fonts"
& "$PSScriptRoot\win\Test-Update.ps1"
Copy-Item app\bloodify\win\icon.ico, app\bloodify\win\Check-Update.ps1, app\bloodify\win\Check-Update.cmd, LICENSE $new
$utf8 = New-Object Text.UTF8Encoding $false
$all = [IO.File]::ReadAllText("$PWD\NOTICE")
foreach ($f in @('LICENSE', 'librespot\NOTICE', 'vorbis\NOTICE', 'app\bloodify\NOTICE') + (Get-ChildItem app\bloodify\fonts\*-OFL.txt, licenses\* | Resolve-Path -Relative)) {
    $all += "`n`n======== $f ========`n`n" + [IO.File]::ReadAllText((Resolve-Path $f).Path)
}
# dr_flac and dr_mp3 carry theirs at their end.
$dr = [IO.File]::ReadAllText("$PWD\sound\win\dr\dr_mp3.h")
$all += "`n`n======== dr_flac and dr_mp3 ========`n`n" + $dr.Substring($dr.LastIndexOf('This software is available as a choice')).Replace('*/', '')
[IO.File]::WriteAllText("$PWD\$new\NOTICES.txt", $all, $utf8)

if (Test-Path $app) { Remove-Item -Recurse -Force $app }
Move-Item $new $app
"$app  {0:N1} MB" -f ((Get-ChildItem -Recurse $app | Measure-Object Length -Sum).Sum / 1MB)
