param([switch]$SkipInstall)
$ErrorActionPreference = 'Stop'
Push-Location (Split-Path $PSScriptRoot -Parent)
try {
    $python = 'build-win\channel-env\Scripts\python.exe'
    if (!(Test-Path $python)) {
        python -m venv build-win\channel-env
        if ($LASTEXITCODE) { throw 'Could not create Python environment' }
    }
    if (!$SkipInstall) {
        & $python -m pip install -r channel\requirements.txt
        if ($LASTEXITCODE) { throw 'Could not install channel dependencies' }
    }
    $doc = Resolve-Path 'build-win\channel-env\Lib\site-packages\googleapiclient\discovery_cache\documents\youtube.v3.json'
    & $python -m PyInstaller --noconfirm --onedir --console --log-level ERROR --name channel --add-data "$doc;." --specpath build-win --workpath build-win\channel-work --distpath build-win\Release channel\channel.py
    if ($LASTEXITCODE) { throw 'Channel build failed' }
    & 'build-win\Release\channel\channel.exe' --self-test
    if ($LASTEXITCODE) { throw 'Channel launch failed' }
} finally {
    Pop-Location
}
