# SPDX-License-Identifier: GPL-3.0-only
# Builds dist\TouchKeyboardGestureEnhancement.exe from a fresh clone. Needs nothing installed: fixed versions of the llvm-mingw
# compiler, the .NET SDK, CMake and the engine's sources are downloaded into build\ the first time (640 MB) and checked against their hashes.
# The VERSION file holds the version of the next build. After a build its last number goes up by one. For a new major or
# minor version, change the file; counting continues from there. -Version builds that version and leaves the file alone.
param([switch]$Test, [string]$Version, [string[]]$Define = @())
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = $PSScriptRoot
$build = Join-Path $root 'build'
New-Item -ItemType Directory -Force $build | Out-Null

$count = !$Test -and !$Version
if (!$Version) { $Version = (Get-Content "$root\VERSION" -Raw).Trim() }
if ($Version -notmatch '^(\d{1,4})\.(\d{1,4})\.(\d{1,4})$') { throw "The version should look like 1.2.3, not '$Version'." }
$major, $minor, $patch = [int]$Matches[1], [int]$Matches[2], [int]$Matches[3]

function Invoke-Tool($tool, $arguments) {
    & $tool @arguments
    if ($LASTEXITCODE) { throw "$(Split-Path $tool -Leaf) failed." }
}

function Get-Tool($name, $url, $algorithm, $hash, $folder, $unpack = @()) {
    if (Test-Path "$build\$name.ok") { return }
    $archive = Join-Path $build "$name.download"
    if (!(Test-Path $archive) -or (Get-FileHash $archive -Algorithm $algorithm).Hash -ne $hash) {
        Write-Host "Downloading $name..."
        Invoke-Tool "$env:SystemRoot\System32\curl.exe" @('-fsSL', '--retry', '3', '-o', $archive, $url)
    }
    if ((Get-FileHash $archive -Algorithm $algorithm).Hash -ne $hash) { Remove-Item $archive; throw "$name isn't the expected file." }
    New-Item -ItemType Directory -Force $folder | Out-Null
    if ($url -match '\.h$') { Move-Item -Force $archive (Join-Path $folder $name) }
    else {
        Write-Host "Unpacking $name..."
        Invoke-Tool "$env:SystemRoot\System32\tar.exe" (@('-xf', $archive, '-C', $folder) + $unpack)
        Remove-Item $archive
    }
    New-Item -ItemType File "$build\$name.ok" | Out-Null
}

$mingw = 'llvm-mingw-20261215-ucrt-x86_64'
$sdk = 'dotnet-sdk-10.0.405'
Get-Tool $mingw "https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/$mingw.zip" SHA256 '3a8a99a53ba23f48e8f9c41214e3170a97aeb1b0b7d9dd2eb4e2c514669a2797' $build
Get-Tool $sdk "https://builds.dotnet.microsoft.com/dotnet/Sdk/10.0.405/$sdk-win-x64.zip" SHA512 '0f6f74b00a3a610520f722ae54ef00fdd5039df797eae23f42ed705a0d7d156759ca4aedbf888f5039d60d75e9a547e330e03e3f73a567a06c519fb09237c282' "$build\$sdk"

$cmake = 'cmake-4.5.1-windows-x86_64'
Get-Tool $cmake "https://github.com/Kitware/CMake/releases/download/v4.5.1/$cmake.zip" SHA256 'bfe6eadb245dc8213e0d3feea316b520cb2aae92f5667ffd76059ba6b05c430c' $build
Get-Tool 'ninja-1.13.2' 'https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip' SHA256 '07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65' "$build\ninja-1.13.2"

# Sources of the engine: ExecuTorch 1.2.0 and the versions of its parts that belong to it.
$parts = @(
    @('executorch', 'pytorch/executorch', '0b0e2c5cdd67c8b4396a46ea1d1aa72ffb0128d7', '2dbae2738b2482e2da81fb34fe08a35bb0526c23b970c6fd92db6c4f8965eb5e'),
    @('xnnpack', 'google/XNNPACK', '3131afead790c5c69a9aa12273dfc40399789ad7', 'ae1cba8e79d2b9ad7c8f81ef8b5d075863ffbbd3f580aae2ffbfa31d9596fca1'),
    @('cpuinfo', 'pytorch/cpuinfo', '8a9210069b5a37dd89ed118a783945502a30a4ae', 'ffc1aea17a580ae5de75ac3762128824eeb869aa3b2cc5c0e167cd192e3eacf6'),
    @('pthreadpool', 'google/pthreadpool', 'c2ba5c50bb58d1397b693740cf75fad836a0d1bf', '31ebb07be655f3a5a0818d3c53e2502a0891e08e8f45850cf1f53db6e68e58bc'),
    @('fxdiv', 'Maratyszcza/FXdiv', 'b408327ac2a15ec3e43352421954f5b1967701d1', '9ccf554541666b5c089ad5dd465141d671c99971f36d72f313652f5c49ffce14'),
    @('fp16', 'Maratyszcza/FP16', '4dfe081cf6bcd15db339cf2680b9281b8451eeb3', '90f20492621d5ed80b442aa682ff92d7ccf333ac8fac4a10e7e02afb159f3c13'),
    @('flatbuffers', 'google/flatbuffers', '595bf0007ab1929570c7671f091313c8fc20644e', '987300083ec1f1b095d5596ef8fb657ba46c45d786bc866a5e9029d7590a5e48'))
$engineSources = Join-Path $build 'src'
foreach ($part in $parts) {
    $name, $repo, $commit, $hash = $part
    $unpack = @('--strip-components=1')
    if ($name -eq 'executorch') { $unpack += 'LICENSE', 'runtime', 'schema', 'kernels', 'extension/data_loader', 'extension/memory_allocator', 'extension/threadpool', 'backends/xnnpack/runtime' | ForEach-Object { "executorch-$commit/$_" } }
    # Left out: symbolic links, which Windows only lets administrators and developers create.
    if ($name -eq 'flatbuffers') { $unpack += "flatbuffers-$commit/LICENSE", "flatbuffers-$commit/include" }
    if ($name -eq 'xnnpack') { $unpack += '--exclude', '*/tools/xngen' }
    Get-Tool $name "https://github.com/$repo/archive/$commit.tar.gz" SHA256 $hash "$engineSources\$name" $unpack
}
$onnx = 'https://raw.githubusercontent.com/microsoft/onnxruntime/v1.32.0/include/onnxruntime/core/session'
Get-Tool 'onnxruntime_c_api.h' "$onnx/onnxruntime_c_api.h" SHA256 '4a8df643e1667147db6a9de16570aac452cc17fb2423984530c964363d6ff5f8' "$engineSources\onnxruntime"
Get-Tool 'onnxruntime_ep_c_api.h' "$onnx/onnxruntime_ep_c_api.h" SHA256 '7ca769301114baeb8cb7e0aed901b44a0b3726079fd908daada68fb47bd33bb2' "$engineSources\onnxruntime"
Get-Tool 'onnxruntime_error_code.h' "$onnx/onnxruntime_error_code.h" SHA256 '5ce3b054e798eced8d14f5b86e98692fd33470463f96194ce0700a2d53dd8721' "$engineSources\onnxruntime"

$out = if ($Test) { Join-Path $build 'test' } else { Join-Path $build 'app' }
$dist = Join-Path $root 'dist'
New-Item -ItemType Directory -Force $out, $dist | Out-Null

Set-Content "$out\version.h" -Encoding ASCII -Value "#define APP_VERSION L`"$Version`"", "#define APP_VERSION_TEXT `"$Version`"", "#define APP_VERSION_NUMBERS $major,$minor,$patch,0"

Write-Host 'Building the window...'
$env:DOTNET_ROOT = "$build\$sdk"
$env:DOTNET_CLI_HOME = "$build\dotnet-home"
$env:NUGET_PACKAGES = "$build\nuget"
$env:DOTNET_CLI_TELEMETRY_OPTOUT = $env:DOTNET_NOLOGO = $env:MSBUILDDISABLENODEREUSE = '1'
$ui = Join-Path $build 'ui'
if (Test-Path $ui) { Remove-Item -Recurse -Force $ui }
Invoke-Tool "$build\$sdk\dotnet.exe" @('publish', "$root\ui\TouchKeyboardGestureEnhancementSettings.csproj", '-c', 'Release', '-o', $ui, '-p:RestoreLockedMode=true', '-p:UseSharedCompilation=false', '-v', 'quiet')
# The window is in English, so the toolkit's other languages can go.
Get-ChildItem $ui -Directory | Where-Object { $_.Name -match '^[a-z]{2,3}(-[A-Za-z0-9]+)+$' -and $_.Name -ne 'en-us' } | Remove-Item -Recurse -Force
Invoke-Tool "$env:SystemRoot\System32\tar.exe" @('-a', '-cf', "$out\ui.zip", '-C', $ui, '*')
$id = (Get-FileHash "$out\ui.zip").Hash.Substring(0, 12).ToLower()
Set-Content "$out\ui-id.h" -Encoding ASCII -Value "#define UI_ID L`"$id`""

Write-Host 'Building the engine (a few minutes the first time)...'
$bin = Join-Path $build "$mingw\bin"
$slashes = { param($path) $path -replace '\\', '/' }
$options = @('-G', 'Ninja', '-S', "$root\engine", '-B', "$build\engine", '-DCMAKE_BUILD_TYPE=Release', '-Wno-author', '--log-level=WARNING', "-DCMAKE_MAKE_PROGRAM=$(& $slashes "$build\ninja-1.13.2\ninja.exe")")
$options += @{ C = 'clang'; CXX = 'clang++'; ASM = 'clang'; RC = 'windres' }.GetEnumerator() | ForEach-Object { "-DCMAKE_$($_.Key)_COMPILER=$(& $slashes "$bin\x86_64-w64-mingw32-$($_.Value).exe")" }
$options += $parts.ForEach({ "-D$($_[0].ToUpper())_DIR=$(& $slashes "$engineSources\$($_[0])")" }) + "-DONNXRUNTIME_DIR=$(& $slashes "$engineSources\onnxruntime")"
Invoke-Tool "$build\$cmake\bin\cmake.exe" $options
Invoke-Tool "$build\ninja-1.13.2\ninja.exe" @('-C', "$build\engine", '--quiet', 'gesture-engine')

Write-Host 'Building the app...'
$cc = Join-Path $bin 'x86_64-w64-mingw32-clang++.exe'
$flags = @('-O2', '-Wall', '-Wextra', '-DUNICODE', '-D_UNICODE', '-D_WIN32_WINNT=0x0A00', '-static', '-s') + ($Define | ForEach-Object { "-D$_" })
if ($Test) { $flags += '-DSWIPE_TEST' }
$src = Join-Path $root 'src'
Invoke-Tool $cc (@('-std=c++23') + $flags + @('-shared', "$src\connector.cpp", '-o', "$out\connector.dll", '-lole32', '-loleaut32', '-luuid'))
Invoke-Tool $cc (@('-std=c++23') + $flags + @('-shared', "$src\keys.cpp", '-o', "$out\keys.dll", '-lole32', '-lruntimeobject', '-luser32'))
Invoke-Tool $cc (@('-std=c++23') + $flags + @('-shared', "$src\swipe-start.cpp", '-o', "$out\swipe-start.dll", '-luser32'))
Copy-Item "$build\engine\gesture-engine.exe", "$root\LICENSE" $out
$notices = foreach ($part in $parts) { "===== $($part[1]) =====`r`n`r`n" + ((Get-Content "$engineSources\$($part[0])\LICENSE") -join "`r`n") + "`r`n" }
Set-Content "$out\THIRD-PARTY-NOTICES.txt" -Encoding UTF8 -Value (@("gesture-engine.exe includes parts of these projects.`r`n") + $notices)
Push-Location $out  # the resource file names its parts relative to here
try { Invoke-Tool (Join-Path $bin 'x86_64-w64-mingw32-windres.exe') @("-I$src", '-I.', "$src\app.rc", '-O', 'coff', '-o', 'app.res') } finally { Pop-Location }
Invoke-Tool $cc (@('-std=c++23') + $flags + @('-municode', '-mwindows', "-I$out", "$src\app.cpp", "$out\app.res", '-o', "$out\touch-keyboard-gesture-enhancement.exe", '-lshell32', '-luser32', '-lruntimeobject',
    '-lversion', '-lwinhttp', '-lbcrypt', '-lole32', '-loleaut32', '-luuid', '-ladvapi32', '-ltaskschd'))
if (!$Test) {
    Copy-Item "$out\touch-keyboard-gesture-enhancement.exe" "$dist\TouchKeyboardGestureEnhancement.exe"
    if ($count) { [IO.File]::WriteAllText("$root\VERSION", "$major.$minor.$($patch + 1)`n") }
    Write-Host "Done: $dist\TouchKeyboardGestureEnhancement.exe, version $Version"
}
