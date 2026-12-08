# Dot-source in a fresh Windows PowerShell. Install the vendor tools separately, using the same settings.
param([string]$Platform = $env:SIFLI_PLATFORM)
if (-not $Platform) { throw 'Set SIFLI_PLATFORM to a dedicated SiFli-EPD-Platform checkout, or pass -Platform.' }
$env:SIFLI_PLATFORM = (Resolve-Path -LiteralPath $Platform -ErrorAction Stop).Path
$activate = Join-Path $env:SIFLI_PLATFORM 'SiFli-SDK/export.ps1'
if (-not (Test-Path -LiteralPath $activate -PathType Leaf)) { throw "Missing $activate (initialize the platform submodules)." }
$env:PYTHONUTF8 = '1'
. $activate
$env:SIFLI_SDK_BOARD_SEARCH_PATH = Join-Path $env:SIFLI_PLATFORM 'boards'
