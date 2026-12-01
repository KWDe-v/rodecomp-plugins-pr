# Installs the Visual C++ 2008 SP1 (VC9 x86) kit that rodecomp pins for MD5.cpp and CRC32.cpp, and sets
# RODECOMP_VC90_TOOLCHAIN for the current user. The kit is "Microsoft Visual C++ Compiler for Python 2.7"
# (VCForPython27.msi), no longer on Microsoft's site; the archive.org copy is checked against the SHA-256 that
# rodecomp/data/toolchain.lock.json pins, then unpacked with an administrative install (no admin rights, no
# system changes). Run from anywhere:
#   powershell -ExecutionPolicy Bypass -c "irm https://raw.githubusercontent.com/rodecomp/rodecomp-plugins/main/scripts/install-vc90.ps1 | iex"
$ErrorActionPreference = 'Stop'
$url = 'https://archive.org/download/vcfor-python-27/VCForPython27.msi'
$msiSha256 = '070474db76a2e625513a5835df4595df9324d820f9cc97eab2a596dcbc2f5cbf'
$clSha256 = '2954bed141f2f283e3109b2187406704a2d5cb6378cb3074f1b09bc5045d65c1'
$dir = Join-Path $env:LOCALAPPDATA 'rodecomp\vc90'
$root = Join-Path $dir 'Microsoft\Visual C++ for Python\9.0'

function Sha256([string]$path) { ((certutil -hashfile $path SHA256)[1] -replace ' ', '').ToLower() }

$cl = Join-Path $root 'VC\bin\cl.exe'
if (-not ((Test-Path $cl) -and (Sha256 $cl) -eq $clSha256)) {
    New-Item -ItemType Directory -Force $dir | Out-Null
    $msi = Join-Path $env:TEMP 'VCForPython27.msi'
    Write-Host "Downloading $url"
    $ProgressPreference = 'SilentlyContinue'
    Invoke-WebRequest -UseBasicParsing $url -OutFile $msi
    if ((Sha256 $msi) -ne $msiSha256) { throw "VCForPython27.msi does not match the SHA-256 rodecomp pins" }
    Write-Host "Unpacking to $dir"
    $process = Start-Process msiexec -Wait -PassThru -ArgumentList '/a', "`"$msi`"", '/qn', "TARGETDIR=`"$dir`""
    Remove-Item $msi
    if ($process.ExitCode -ne 0) { throw "msiexec failed with exit code $($process.ExitCode)" }
    if ((Sha256 $cl) -ne $clSha256) { throw "$cl does not match the SHA-256 rodecomp pins" }
}
[Environment]::SetEnvironmentVariable('RODECOMP_VC90_TOOLCHAIN', $root, 'User')
$env:RODECOMP_VC90_TOOLCHAIN = $root
Write-Host "RODECOMP_VC90_TOOLCHAIN = $root"
Write-Host 'Open a new terminal (or restart Visual Studio) so builds see it.'
