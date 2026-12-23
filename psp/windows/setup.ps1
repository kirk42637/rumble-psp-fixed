# Opened by "Build Rumble.bat": asks for your disc and a folder, downloads portable Python and runs psp/tools/build.py.
# Installs nothing on Windows: everything stays in the work folder, which you can delete afterwards.
param([string]$Disc, [string]$Output, [string]$Work = "$env:SystemDrive\rumble-psp-build", [switch]$Yes)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
[Console]::OutputEncoding = New-Object Text.UTF8Encoding $false
Add-Type -AssemblyName System.Windows.Forms

$python = @{ url = 'https://www.python.org/ftp/python/3.13.17/python-3.13.17-embed-amd64.zip'; sha = '9e35319bffedab8b36ad44d8f377cb4f1733bcec257a0b6d04d94f01486ddb38'; file = 'python.zip' }
$pillow = @{ url = 'https://files.pythonhosted.org/packages/d7/ed/1b16fb66a37e1b9e41370b93b2c614c7da761a5b2a41dc333f7af4639962/pillow-13.0.0-cp313-cp313-win_amd64.whl'; sha = '9dda0788a9932776a75d8bcc020076edc308ce2508b51f6739a45e3158b3fc42'; file = 'pillow.zip' }

function Get-Verified($item, $name) {
    $target = Join-Path "$Work\downloads" $item.file
    if (-not ((Test-Path $target) -and (Get-FileHash $target -Algorithm SHA256).Hash -eq $item.sha)) {
        Write-Host "  downloading $name"
        Invoke-WebRequest $item.url -OutFile $target -UseBasicParsing
        if ((Get-FileHash $target -Algorithm SHA256).Hash -ne $item.sha) {
            Remove-Item $target
            throw "The download of $name does not match the expected file, so it was discarded. Please try again."
        }
    }
    $target
}

try {
    Write-Host "Rumble Racing for PSP`n"
    if (-not [Environment]::Is64BitOperatingSystem) { throw '64-bit Windows is required.' }
    if (-not $Disc) {
        Write-Host 'Choose your disc image (USA, SLUS-20174).'
        $d = New-Object Windows.Forms.OpenFileDialog
        $d.Title = 'Your Rumble Racing disc image (USA)'
        $d.Filter = 'Disc image (*.iso;*.bin;*.cue)|*.iso;*.bin;*.cue'
        if ($d.ShowDialog() -ne 'OK') { Write-Host 'Cancelled.'; exit 1 }
        $Disc = $d.FileName
    }
    if (-not $Output) {
        Write-Host 'Choose where to put the RUMBLEPSP folder.'
        $c = New-Object Windows.Forms.FolderBrowserDialog
        $c.Description = 'Where to put the RUMBLEPSP folder (600 MB)'
        if ($c.ShowDialog() -ne 'OK') { Write-Host 'Cancelled.'; exit 1 }
        $Output = $c.SelectedPath
    }
    if (-not $Yes -and -not (Test-Path "$Work\pspdev\ready")) {
        Write-Host "`nThe first run downloads about 190 MB: Python, Pillow, the PSP compiler, MSYS2 and the game decompilation."
        Write-Host "They stay in $Work, which you can delete later."
        if ((Read-Host 'Continue? (y/n)') -notmatch '^[yYsS]') { Write-Host 'Cancelled.'; exit 1 }
    }
    New-Item -ItemType Directory -Force "$Work\downloads" | Out-Null
    $py = "$Work\python"
    if (-not (Test-Path "$py\ready")) {
        $a = Get-Verified $python 'Python (11 MB)'
        $b = Get-Verified $pillow 'Pillow (7 MB)'
        if (Test-Path $py) { Remove-Item $py -Recurse -Force }
        Expand-Archive $a $py
        Expand-Archive $b $py
        Remove-Item "$py\python*._pth"   # with that file Python does not look for modules next to each script
        Set-Content "$py\ready" 'ok'
        Remove-Item $a, $b
    }
    $env:PYTHONUTF8 = '1'
    & "$py\python.exe" (Join-Path $PSScriptRoot '..\tools\build.py') $Disc $Output --work $Work
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    Write-Host "If you will not build it again, you can delete $Work."
    if (-not $Yes) { Invoke-Item (Join-Path $Output 'RUMBLEPSP') }
} catch {
    Write-Host "`nThe build failed.`n$($_.Exception.Message)"
    exit 1
}
