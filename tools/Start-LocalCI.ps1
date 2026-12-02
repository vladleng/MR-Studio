[CmdletBinding()]
param(
    [switch]$Once,
    [string]$ScratchRoot
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Push-Location -LiteralPath $root
try {
    $python = Get-Command python -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (!$python) { throw 'python.exe was not found in PATH. Install Python 3.9+ or open a shell where "python" resolves.' }
    $arguments = @('tools/ci/local_ci.py', 'work')
    if ($Once) { $arguments += '--drain' }
    if ($ScratchRoot) { $arguments += @('--scratch-root', $ScratchRoot) }
    Write-Host "MR Studio Local CI worker: $root"
    Write-Host 'Waiting for requests. Close this window to stop the worker.'
    & $python.Source @arguments
    exit $LASTEXITCODE
}
finally { Pop-Location }
