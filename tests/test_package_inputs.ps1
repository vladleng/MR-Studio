param([string]$Output='build/packaging-contract-input',[switch]$Consume)
$ErrorActionPreference='Stop'
. "$PSScriptRoot/../tools/ci/Package-Inputs.ps1"
$sha=git rev-parse HEAD
if($LASTEXITCODE){throw 'Cannot resolve fixture source'}
$env:CHECK_SCOPE='studio-live'
$env:INTEGRATION='false'
$env:MR_STUDIO_VERSION='0.14.1-fix3'
$env:MR_LIVE_VERSION='0.9.4'
$inputs=Get-PackageInputs 'build/windows' $false $false $true 'prepared'
$payload=Join-Path $Output 'payload'
function Expect-Rejection([scriptblock]$Check,[string]$Expected){
    $caught=$false
    try { & $Check | Out-Null }
    catch {
        if($_.Exception.Message -notlike "*$Expected*"){throw}
        $caught=$true
    }
    if(!$caught){throw "Expected rejection: $Expected"}
}
if(!$Consume){
    New-Item -ItemType Directory -Force $payload | Out-Null
    foreach($name in $inputs.Keys){
        $file=Join-Path $payload $name
        New-Item -ItemType Directory -Force (Split-Path -Parent $file) | Out-Null
        Set-Content -LiteralPath $file -Value "synthetic package input: $name"
    }
    $manifest=@{source=$sha;run=$env:GITHUB_RUN_ID;scope=$env:CHECK_SCOPE;integration=$env:INTEGRATION;ara=$true;studio=$env:MR_STUDIO_VERSION;live=$env:MR_LIVE_VERSION;sdk=(Get-FileHash -LiteralPath "$PSScriptRoot/../tools/ci/sdk-lock.json").Hash;files=@(Get-PayloadHashes $payload $inputs)}
    $manifest | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $Output 'input-manifest.json')
}
$null=Assert-PreparedPayload $Output $inputs $sha $true
if($Consume){Write-Host 'Artifact transfer + provenance/hash verification PASS';return}
Expect-Rejection {Assert-PreparedPayload $Output $inputs ('0'*40) $true} 'provenance'
Expect-Rejection {Assert-PreparedPayload $Output $inputs $sha $false} 'provenance'
$name='MR Live.exe'
$file=Join-Path $payload $name
$original=[IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $file).Path)
try{
    Set-Content -LiteralPath $file -Value 'tampered'
    Expect-Rejection {Assert-PreparedPayload $Output $inputs $sha $true} 'integrity mismatch'
}finally{[IO.File]::WriteAllBytes((Resolve-Path -LiteralPath $file).Path,$original)}
$extra=Join-Path $payload 'unexpected.bin'
try{
    Set-Content -LiteralPath $extra -Value 'extra'
    Expect-Rejection {Assert-PreparedPayload $Output $inputs $sha $true} 'unmanifested'
}finally{Remove-Item -LiteralPath $extra}
$nested=Join-Path $payload 'PitchNet/models/GAME/encoder.onnx'
$original=[IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $nested).Path)
try{
    Set-Content -LiteralPath $nested -Value 'tampered model'
    Expect-Rejection {Assert-PreparedPayload $Output $inputs $sha $true} 'integrity mismatch'
}finally{[IO.File]::WriteAllBytes((Resolve-Path -LiteralPath $nested).Path,$original)}
$extraNested=Join-Path $payload 'PitchNet/models/GAME/unexpected.onnx'
try{
    Set-Content -LiteralPath $extraNested -Value 'unlisted model'
    Expect-Rejection {Assert-PreparedPayload $Output $inputs $sha $true} 'unmanifested'
}finally{Remove-Item -LiteralPath $extraNested}
$source=Get-PackageInputs 'build/windows' $false $false $true 'source'
Assert-PackageInputs $source
$source['missing-fixture']='this-file-must-not-exist-449'
Expect-Rejection {Assert-PackageInputs $source} 'Missing package input'
foreach($scope in @('live','studio','studio-ui','studio-live','separation-ui','profile','integration')){
    foreach($ara in @($false,$true)){
        if($scope -eq 'live' -and $ara){continue}
        $live=$scope -eq 'live'
        $studio=$scope -in @('studio','studio-ui','separation-ui')
        $map=Get-PackageInputs 'build/windows' $live $studio $ara 'prepared'
        if($map.Contains('MR Live.exe') -eq $studio -or $map.Contains('Moon River Studio JUCE.exe') -eq $live -or $map.Contains('mrs_ara_scan.exe') -ne $ara){throw "Wrong allowlist: $scope/$ara"}
        foreach($name in (Get-PitchNetPackageNames)){
            if($map.Contains($name) -eq $live){throw "Wrong PitchNet allowlist: $scope/$ara/$name"}
        }
    }
}
$null=Assert-PreparedPayload $Output $inputs $sha $true
Write-Host 'Package input contracts PASS (synthetic payload, not PE validation)'
