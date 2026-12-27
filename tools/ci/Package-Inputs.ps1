# Shared allowlist for preflight, staged payload and final package.
function Get-PitchNetPackageNames {
    @('onnxruntime.dll','onnxruntime_providers_shared.dll',
      'PitchNet/LICENSE','PitchNet/THIRD_PARTY_NOTICES.txt',
      'PitchNet/ONNXRuntime-LICENSE.txt','PitchNet/ONNXRuntime-ThirdPartyNotices.txt',
      'PitchNet/UPSTREAM.txt','PitchNet/models/swift_f0.onnx',
      'PitchNet/models/GAME/encoder.onnx','PitchNet/models/GAME/segmenter.onnx',
      'PitchNet/models/GAME/estimator.onnx','PitchNet/models/GAME/bd2dur.onnx',
      'PitchNet/models/GAME/config.json')
}

# Both Windows PowerShell 5.1 (Local CI) and PowerShell 7 (GitHub) execute
# this allowlist. Resolve only paths under the known package root.
function Get-PackageRelativePath([string]$Root,[string]$Path) {
    $prefix=[IO.Path]::GetFullPath($Root).TrimEnd('\','/')+[IO.Path]::DirectorySeparatorChar
    $full=[IO.Path]::GetFullPath($Path)
    if(!$full.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase)){
        throw "Package entry outside the package root: $Path"
    }
    return $full.Substring($prefix.Length).Replace('\','/')
}

# Only exact allowlisted nested file paths and their parent directories may be
# transferred; never trust a manifest-provided arbitrary relative path.
function Assert-PackageTree([string]$Root,$Names,[string]$Extra='') {
    $rootPath=(Resolve-Path -LiteralPath $Root).Path
    $allowed=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $dirs=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach($name in $Names){
        $null=$allowed.Add($name)
        $parts=$name -split '/'
        for($i=1;$i -lt $parts.Count;$i++){
            $null=$dirs.Add(($parts[0..($i-1)] -join '/'))
        }
    }
    if($Extra){$null=$allowed.Add($Extra)}
    foreach($entry in Get-ChildItem -LiteralPath $rootPath -Recurse -Force){
        $relative=(Get-PackageRelativePath $rootPath $entry.FullName)
        if(($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
           ($entry.PSIsContainer -and !$dirs.Contains($relative)) -or
           (!$entry.PSIsContainer -and !$allowed.Contains($relative))){
            throw "Unexpected or unmanifested package entry: $relative"
        }
    }
}

function Copy-PackageFile([string]$Source,[string]$Root,[string]$Name) {
    $target=Join-Path $Root $Name
    New-Item -ItemType Directory -Force (Split-Path -Parent $target) | Out-Null
    Copy-Item -LiteralPath $Source -Destination $target
}
function Get-PackageInputs([string]$Build, [bool]$LiveOnly, [bool]$StudioOnly, [bool]$Ara, [string]$Phase) {
    if($LiveOnly -and ($StudioOnly -or $Ara)){throw 'Invalid package scope/ARA'}
    $inputs=[ordered]@{
        'OFL.txt'='apps/studio-juce/assets/OFL.txt'
        'Signalsmith-Stretch-LICENSE.txt'='third_party/signalsmith-stretch/LICENSE.txt'
        'Signalsmith-Linear-LICENSE.txt'='third_party/signalsmith-linear/LICENSE.txt'
    }
    if(!$LiveOnly){
        $inputs['PitchNet/THIRD_PARTY_NOTICES.txt']='tools/mr-pitch-prototype/THIRD_PARTY_NOTICES.txt'
        $inputs['mr_separation_scnet.py']='tools/separation/mr_separation_scnet.py'
        $inputs['SCNet-MIT-LICENSE.txt']='tools/separation/SCNet-MIT-LICENSE.txt'
        $inputs['mr_separation_profiles.json']='tools/separation/mr_separation_profiles.json'
        $inputs['mr_separation_worker.py']='tools/separation/worker.py'
        $inputs['mr_separation_requirements.txt']='tools/separation/requirements-cpu.txt'
        $inputs['mr_transcription_worker.py']='tools/transcription/worker.py'
        $inputs['mr_transcription_requirements.txt']='tools/transcription/requirements-cpu.txt'
    }
    if($Phase -eq 'source'){return $inputs}
    $inputs['JUCE-LICENSE.md']='build/sdk/juce/LICENSE.md'
    $inputs['PortAudio-LICENSE.txt']='build/sdk/portaudio/LICENSE.txt'
    $inputs['VST3-LICENSE.txt']='build/sdk/vst3/LICENSE.txt'
    $inputs['VST3-base-LICENSE.txt']='build/sdk/vst3/base/LICENSE.txt'
    $inputs['VST3-pluginterfaces-LICENSE.txt']='build/sdk/vst3/pluginterfaces/LICENSE.txt'
    $inputs['VST3-public-sdk-LICENSE.txt']='build/sdk/vst3/public.sdk/LICENSE.txt'
    if($Ara){
        $inputs['ARA-API-LICENSE.txt']='build/sdk/ara/ARA_API/LICENSE.txt'
        $inputs['ARA-Library-LICENSE.txt']='build/sdk/ara/ARA_Library/LICENSE.txt'
    }
    if($Phase -eq 'prepared'){
        # A retry has only the allowlisted files, never the SDK/build tree.
        $inputs['ASIO-SDK-LICENSE.txt']=''
    }else{
        $asio=@(Get-ChildItem -LiteralPath "$Build/_deps/portaudio-build" -Recurse -File -Filter LICENSE.txt | Where-Object {$_.FullName -match 'asiosdk|ASIOSDK'})
        if(!$asio.Count){throw 'ASIO license notice missing'}
        $inputs['ASIO-SDK-LICENSE.txt']=$asio[0].FullName
    }
    if(!$LiveOnly){
        $studioRuntime=Join-Path $Build 'MoonRiverStudioJuce_artefacts/Release'
        $videoCache=Join-Path $Build 'CMakeCache.txt'
        if(Test-Path -LiteralPath $videoCache){
            $videoRoot=(Select-String -LiteralPath $videoCache -Pattern '^MRS_FFMPEG_ROOT:PATH=').Line -replace '^MRS_FFMPEG_ROOT:PATH=',''
            if($videoRoot -and (Test-Path -LiteralPath "$videoRoot/include/libavformat/avformat.h")){
                foreach($line in (Get-Content -LiteralPath "$PSScriptRoot/FFmpeg.sha256")){
                    if($line -notmatch '^([0-9A-F]{64})  ([a-z0-9-]+\.(?:dll|exe))$'){throw 'Invalid FFmpeg manifest'}
                    $name=$Matches[2]
                    $expected=$Matches[1]
                    $inputs[$name]=if($Phase -eq 'configured'){"$videoRoot/bin/$name"}else{Join-Path $studioRuntime $name}
                    if($Phase -ne 'prepared' -and (Get-FileHash -LiteralPath $inputs[$name]).Hash -ne $expected){
                        throw "FFmpeg binary differs from the verified LGPL build: $name"
                    }
                }
                $inputs['FFmpeg-LGPL.txt']="$videoRoot/LICENSE.txt"
                $inputs['FFmpeg-NOTICE.txt']=Join-Path $PSScriptRoot 'FFmpeg-NOTICE.txt'
            }
        }
        foreach($name in (Get-PitchNetPackageNames)){
            if($Phase -eq 'prepared'){$inputs[$name]=''}
            elseif($Phase -eq 'configured'){
                if($name.StartsWith('PitchNet/models/')){
                    $inputs[$name]=Join-Path $Build ('_deps/mrs-pitchnet-models/'+$name.Substring('PitchNet/models/'.Length))
                }elseif($name -eq 'PitchNet/LICENSE'){
                    $inputs[$name]=Join-Path $Build '_deps/mrs_pitchnet_upstream-src/LICENSE'
                }elseif($name -eq 'PitchNet/THIRD_PARTY_NOTICES.txt'){
                    $inputs[$name]='tools/mr-pitch-prototype/THIRD_PARTY_NOTICES.txt'
                }elseif($name.StartsWith('PitchNet/')){
                    $inputs[$name]=Join-Path $Build ('_deps/mrs-pitchnet-notices/'+$name.Substring('PitchNet/'.Length))
                }else{
                    $inputs[$name]=Join-Path $Build ('_deps/mrs-pitchnet-onnxruntime-1.19.2/lib/'+$name)
                }
            }else{$inputs[$name]=Join-Path $studioRuntime $name}
        }
    }
    if($Phase -eq 'configured'){return $inputs}
    if(!$LiveOnly){$inputs['Moon River Studio JUCE.exe']=Join-Path $Build 'MoonRiverStudioJuce_artefacts/Release/Moon River Studio JUCE.exe'}
    if(!$StudioOnly){$inputs['MR Live.exe']=Join-Path $Build 'MRLiveJuce_artefacts/Release/MR Live.exe'}
    foreach($name in @('mrs_vst3_scan.exe','mrs_crash_reporter.exe')){$inputs[$name]=Join-Path $Build "Release/$name"}
    if($Ara){$inputs['mrs_ara_scan.exe']=Join-Path $Build 'Release/mrs_ara_scan.exe'}
    return $inputs
}

function Assert-PackageInputs($Inputs) {
    foreach($entry in $Inputs.GetEnumerator()){
        if(!(Test-Path -LiteralPath $entry.Value -PathType Leaf)){throw "Missing package input $($entry.Key): $($entry.Value)"}
    }
}

function Get-PayloadHashes([string]$Root, $Inputs) {
    foreach($name in $Inputs.Keys){
        $file=Get-Item -LiteralPath (Join-Path $Root $name)
        if($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw "Invalid payload file: $name"}
        @{name=$name;bytes=$file.Length;sha256=(Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash}
    }
}

function Assert-PreparedPayload([string]$Root, $Inputs, [string]$Sha, [bool]$Ara) {
    $manifest=Get-Content -LiteralPath (Join-Path $Root 'input-manifest.json') -Raw | ConvertFrom-Json
    if($manifest.source -cne $Sha -or $manifest.run -cne $env:GITHUB_RUN_ID -or
       $manifest.scope -cne $env:CHECK_SCOPE -or $manifest.ara -ne $Ara -or
       $manifest.studio -cne $env:MR_STUDIO_VERSION -or $manifest.live -cne $env:MR_LIVE_VERSION -or
       $manifest.integration -cne $env:INTEGRATION -or
       $manifest.sdk -cne (Get-FileHash -LiteralPath "$PSScriptRoot/sdk-lock.json" -Algorithm SHA256).Hash){
        throw 'Staged payload provenance mismatch'
    }
    $payload=Join-Path $Root 'payload'
    $seen=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach($item in $manifest.files){
        if(!$Inputs.Contains($item.name) -or !$seen.Add($item.name)){throw "Unexpected or duplicate payload entry: $($item.name)"}
        $path=Join-Path $payload $item.name
        $file=Get-Item -LiteralPath $path
        if($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
           $file.Length -ne $item.bytes -or (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -cne $item.sha256){
            throw "Staged payload integrity mismatch: $($item.name)"
        }
    }
    if($seen.Count -ne $Inputs.Count){throw 'Incomplete/unmanifested staged payload'}
    Assert-PackageTree $payload $Inputs.Keys
    return $manifest
}
