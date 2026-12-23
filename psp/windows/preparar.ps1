# Lo abre "Preparar Rumble.bat": pide tu disco y una carpeta, baja Python portátil y llama a psp/tools/armar.py.
# No instala nada en Windows: todo queda en la carpeta de trabajo, que se puede borrar al terminar.
param([string]$Disco, [string]$Salida, [string]$Trabajo = "$env:SystemDrive\rumble-psp-trabajo", [switch]$Si)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
[Console]::OutputEncoding = New-Object Text.UTF8Encoding $false
Add-Type -AssemblyName System.Windows.Forms

$python = @{ url = 'https://www.python.org/ftp/python/3.13.17/python-3.13.17-embed-amd64.zip'; sha = '9e35319bffedab8b36ad44d8f377cb4f1733bcec257a0b6d04d94f01486ddb38'; archivo = 'python.zip' }
$pillow = @{ url = 'https://files.pythonhosted.org/packages/d7/ed/1b16fb66a37e1b9e41370b93b2c614c7da761a5b2a41dc333f7af4639962/pillow-13.0.0-cp313-cp313-win_amd64.whl'; sha = '9dda0788a9932776a75d8bcc020076edc308ce2508b51f6739a45e3158b3fc42'; archivo = 'pillow.zip' }

function Bajar($que, $nombre) {
    $destino = Join-Path "$Trabajo\bajadas" $que.archivo
    if (-not ((Test-Path $destino) -and (Get-FileHash $destino -Algorithm SHA256).Hash -eq $que.sha)) {
        Write-Host "  bajando $nombre"
        Invoke-WebRequest $que.url -OutFile $destino -UseBasicParsing
        if ((Get-FileHash $destino -Algorithm SHA256).Hash -ne $que.sha) {
            Remove-Item $destino
            throw "La descarga de $nombre no coincide con la esperada, así que no se usa. Vuelve a intentarlo."
        }
    }
    $destino
}

try {
    Write-Host "Rumble Racing para PSP`n"
    if (-not [Environment]::Is64BitOperatingSystem) { throw 'Hace falta Windows de 64 bits.' }
    if (-not $Disco) {
        Write-Host 'Elige la imagen de tu disco (USA, SLUS-20174).'
        $d = New-Object Windows.Forms.OpenFileDialog
        $d.Title = 'Imagen de tu disco de Rumble Racing (USA)'
        $d.Filter = 'Imagen de disco (*.iso;*.bin;*.cue)|*.iso;*.bin;*.cue'
        if ($d.ShowDialog() -ne 'OK') { Write-Host 'Cancelado.'; exit 1 }
        $Disco = $d.FileName
    }
    if (-not $Salida) {
        Write-Host 'Elige dónde dejar la carpeta RUMBLEPSP.'
        $c = New-Object Windows.Forms.FolderBrowserDialog
        $c.Description = 'Dónde dejar la carpeta RUMBLEPSP (600 MB)'
        if ($c.ShowDialog() -ne 'OK') { Write-Host 'Cancelado.'; exit 1 }
        $Salida = $c.SelectedPath
    }
    if (-not $Si -and -not (Test-Path "$Trabajo\pspdev\listo")) {
        Write-Host "`nLa primera vez se bajan unos 190 MB: Python, Pillow, el compilador de PSP, MSYS2 y la decomp del juego."
        Write-Host "Quedan en $Trabajo, que después puedes borrar."
        if ((Read-Host '¿Continuar? (s/n)') -notmatch '^[sSyY]') { Write-Host 'Cancelado.'; exit 1 }
    }
    New-Item -ItemType Directory -Force "$Trabajo\bajadas" | Out-Null
    $py = "$Trabajo\python"
    if (-not (Test-Path "$py\listo")) {
        $a = Bajar $python 'Python (11 MB)'
        $b = Bajar $pillow 'Pillow (7 MB)'
        if (Test-Path $py) { Remove-Item $py -Recurse -Force }
        Expand-Archive $a $py
        Expand-Archive $b $py
        Remove-Item "$py\python*._pth"   # con ese archivo Python no busca los módulos junto a cada script
        Set-Content "$py\listo" 'ok'
        Remove-Item $a, $b
    }
    $env:PYTHONUTF8 = '1'
    & "$py\python.exe" (Join-Path $PSScriptRoot '..\tools\armar.py') $Disco $Salida --trabajo $Trabajo
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    Write-Host "Si no vas a volver a armarlo, puedes borrar $Trabajo."
    if (-not $Si) { Invoke-Item (Join-Path $Salida 'RUMBLEPSP') }
} catch {
    Write-Host "`nNo se pudo armar.`n$($_.Exception.Message)"
    exit 1
}
