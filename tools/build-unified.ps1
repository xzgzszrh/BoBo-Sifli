# Run in a shell activated for the dedicated SiFli-EPD-Platform checkout (README).
[CmdletBinding(DefaultParameterSetName='Build')]
param([Parameter(ParameterSetName='Build',Mandatory)][ValidateRange(1,2147483647)][int]$Version,
      [Parameter(ParameterSetName='Check',Mandatory)][switch]$Check,
      [Parameter(ParameterSetName='Build',Mandatory)][Parameter(ParameterSetName='Check',Mandatory)][string]$WorkDir,
      [Parameter(ParameterSetName='Build')][Parameter(ParameterSetName='Check')][ValidateNotNullOrEmpty()][string]$EnvFile,
      [Parameter(ParameterSetName='Bump',Mandatory)][string]$Bump,
      [string]$FirmwareRepo = $env:BOBO_FIRMWARE_REPO,
      [Parameter(ParameterSetName='Build')][ValidateRange(1,128)][int]$Jobs = 2)
$ErrorActionPreference = 'Stop'
if (-not $FirmwareRepo) { throw 'Set BOBO_FIRMWARE_REPO or pass -FirmwareRepo (with freeink-sdk initialized).' }
if ($Bump) {
    & python -B "$PSScriptRoot/fwsrc_lock.py" bump $FirmwareRepo $Bump
} else {
    $previous = $env:BOBO_FIRMWARE_REPO
    try {
        $env:BOBO_FIRMWARE_REPO = (Resolve-Path -LiteralPath $FirmwareRepo).Path
        [string[]]$mode = if ($Check) { @('--check') } else { @('--version', "$Version", '--jobs', "$Jobs") }
        if ($PSBoundParameters.ContainsKey('EnvFile')) { $mode += @('--env-file', $EnvFile) }
        & python -B "$PSScriptRoot/public_build.py" --work $WorkDir @mode
    } finally { $env:BOBO_FIRMWARE_REPO = $previous }
}
exit $LASTEXITCODE
