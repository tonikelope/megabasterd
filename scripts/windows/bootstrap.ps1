# Windows PowerShell 5.1. Only the package installers may request elevation.
$ErrorActionPreference = 'Stop'
$buildArgs = $args
$installer = $buildArgs -contains '--installer'
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"

function Install-BuildPackage([string]$Id, [string]$Override) {
    if (!(Get-Command winget.exe -ErrorAction SilentlyContinue)) {
        throw "WinGet is unavailable. Install or update Microsoft App Installer, then rerun build-windows.cmd."
    }
    Write-Host "Installing $Id via WinGet..."
    $options = @('install', '--source', 'winget', '--exact', '--id', $Id)
    if ($Override) { $options += @('--override', $Override) }
    & winget.exe @options
    if ($LASTEXITCODE) { throw "$Id installation failed ($LASTEXITCODE). Check the installer output and retry." }
}

function Find-BuildPython {
    # A launcher without 3.12 writes to stderr. Keep probing other locations.
    $ErrorActionPreference = 'Continue'
    $probe = 'import sys,venv,ensurepip; assert sys.version_info[:2]==(3,12) and sys.maxsize>2**32; print(sys.executable)'
    if (Get-Command py.exe -ErrorAction SilentlyContinue) {
        $path = & py.exe -3.12 -I -c $probe 2>$null
        if (!$LASTEXITCODE -and $path) { return $path }
    }
    $paths = @("$env:LOCALAPPDATA\Programs\Python\Python312\python.exe", "$env:ProgramFiles\Python312\python.exe")
    $paths += (Get-Command python.exe -All -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source)
    foreach ($path in $paths) {
        if ($path -and $path -notlike '*\WindowsApps\*' -and (Test-Path -LiteralPath $path)) {
            & $path -I -c $probe >$null 2>$null
            if (!$LASTEXITCODE) { return $path }
        }
    }
}

function Find-BuildStudio {
    if (!(Test-Path -LiteralPath $vswhere)) { return }
    $paths = & $vswhere -products '*' -version '[17.0,)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.CMake.Project -property installationPath
    foreach ($path in $paths) {
        $tools = "$path\Common7\IDE\CommonExtensions\Microsoft\CMake"
        if ((Test-Path "$tools\CMake\bin\ctest.exe") -and (Test-Path "$tools\Ninja\ninja.exe") -and
            (Test-Path "$path\VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT") -and
            (Test-Path "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\rc.exe")) { return $path }
    }
}

function Find-BuildInno {
    # ISCC.exe reports 0.0.0.0 even for 6.7.3. Read the installer metadata.
    foreach ($root in 'HKCU:\Software', 'HKLM:\Software', 'HKLM:\Software\WOW6432Node') {
        $key = "$root\Microsoft\Windows\CurrentVersion\Uninstall\Inno Setup 6_is1"
        $entry = Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue
        if ($entry.InstallLocation -and $entry.DisplayVersion -match '^6\.(\d+)' -and [int]$Matches[1] -ge 7) {
            $compiler = Join-Path $entry.InstallLocation 'ISCC.exe'
            if (Test-Path -LiteralPath $compiler) { return $compiler }
        }
    }
    # Keep supporting portable installations supplied on PATH.
    $command = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if ($command) { return $command.Source }
}

if (![Environment]::Is64BitProcess -or $env:PROCESSOR_ARCHITECTURE -ne 'AMD64') { throw 'Use an x64 Windows terminal.' }
$python = Find-BuildPython
if ($buildArgs -contains '--help' -or $buildArgs -contains '-h') {
    if ($python) { & $python -I -B "$PSScriptRoot\build.py" --help; exit $LASTEXITCODE }
    Write-Host 'build-windows.cmd [--installer] [--jobs N] [--work-dir PATH] [--qt PATH]'
    exit 0
}
function Find-BuildGit {
    $paths = @((Get-Command git.exe -All -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source))
    $paths += @("$env:ProgramFiles\Git\cmd\git.exe", "$env:LOCALAPPDATA\Programs\Git\cmd\git.exe")
    foreach ($path in $paths) {
        if (Test-Path -LiteralPath $path) {
            $dir = Split-Path $path
            if ((Test-Path "$dir\..\usr\bin\openssl.exe") -or (Get-Command openssl.exe -ErrorAction SilentlyContinue)) {
                return $dir
            }
        }
    }
}
$gitDir = Find-BuildGit
if (!$gitDir) {
    Install-BuildPackage 'Git.Git'
    $gitDir = Find-BuildGit
    if (!$gitDir) { throw 'Git with OpenSSL unavailable. Restart the terminal and retry.' }
}
$env:PATH = "$gitDir;$env:PATH"
if (!$python) {
    Install-BuildPackage 'Python.Python.3.12'
    $python = Find-BuildPython
    if (!$python) { throw 'Python 3.12 x64 unavailable after installation.' }
}
if ($installer) {
    $iscc = Find-BuildInno
    if (!$iscc) {
        Install-BuildPackage 'JRSoftware.InnoSetup'
        $iscc = Find-BuildInno
        if (!$iscc) { throw 'Inno Setup 6.7+ unavailable after installation.' }
    }
    $env:PATH = "$(Split-Path $iscc);$env:PATH"
}
$studio = Find-BuildStudio
if (!$studio) {
    $workload = '--add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --passive --norestart'
    $existing = if (Test-Path $vswhere) { & $vswhere -latest -products Microsoft.VisualStudio.Product.BuildTools -version '[17.0,)' -property installationPath }
    if ($existing) {
        $setup = Join-Path (Split-Path $vswhere) 'setup.exe'
        $result = Start-Process -FilePath $setup -Verb RunAs -ArgumentList "modify --installPath `"$existing`" $workload" -Wait -PassThru -WorkingDirectory $env:TEMP
        if ($result.ExitCode) { throw "Visual Studio setup returned $($result.ExitCode). Check for a pending restart." }
    } else {
        Install-BuildPackage 'Microsoft.VisualStudio.BuildTools' "--wait $workload"
    }
    $studio = Find-BuildStudio
    if (!$studio) { throw 'C++ tools incomplete. Check for a pending restart and rerun build-windows.cmd.' }
}
$env:VSCMD_SKIP_SENDTELEMETRY = '1'
$env:MB2_VS = $studio
$environment = & cmd.exe /d /c 'call "%MB2_VS%\Common7\Tools\VsDevCmd.bat" -no_logo -arch=x64 -host_arch=x64 && set'
if ($LASTEXITCODE) { throw "VsDevCmd failed: $environment" }
foreach ($line in $environment) {
    # Windows PowerShell deletes variables when assigning an empty string.
    # Preserve inherited empty values such as Git's GIT_CONFIG_VALUE_0.
    if ($line -match '^([^=]+)=(.+)$' -and [Environment]::GetEnvironmentVariable($Matches[1]) -cne $Matches[2]) {
        [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
    }
}
$env:VSLANG = '1033'
$tools = "$studio\Common7\IDE\CommonExtensions\Microsoft\CMake"
$env:PATH = "$tools\CMake\bin;$tools\Ninja;$env:PATH"
# Keep CMake's localized /showIncludes detection and Ninja on the same encoding.
$oldPage = (chcp.com) -replace '\D',''
try {
    if ($oldPage) { chcp.com 65001 | Out-Null }
    & $python -I -B "$PSScriptRoot\build.py" @buildArgs
    exit $LASTEXITCODE
} finally {
    if ($oldPage) { chcp.com $oldPage | Out-Null }
}
