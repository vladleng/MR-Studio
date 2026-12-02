param(
    [Parameter(Mandatory)][string]$Exe,
    [Parameter(Mandatory)][string]$ArgumentsJson
)
$ErrorActionPreference = 'Stop'
& (Join-Path $PSScriptRoot '..\Enter-DevEnvironment.ps1') -BuildToolsOnly
$toolArguments = @($ArgumentsJson | ConvertFrom-Json)
& $Exe @toolArguments
exit $LASTEXITCODE
