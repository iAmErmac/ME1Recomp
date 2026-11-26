[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Ndk,

    [string]$XDroid360Root = $env:XDROID360_ROOT,
    [string]$PpcDir = (Join-Path $PSScriptRoot '../build/ppc'),
    [string]$BuildDir = (Join-Path $PSScriptRoot '../build/android-arm64'),
    [string]$Ninja = 'ninja',
    [string]$Gradle = 'gradle',
    [string]$ShaderLibrary,
    [ValidateRange(1, 128)]
    [int]$Jobs = 4,
    [switch]$Offline
)

$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
if (!$XDroid360Root) {
    $XDroid360Root = Join-Path $Root 'build/deps/XDroid360'
}
$Ndk = (Resolve-Path -LiteralPath $Ndk).Path
if ($ShaderLibrary) {
    $ShaderLibrary = (Resolve-Path -LiteralPath $ShaderLibrary).Path
    if (!(Test-Path -LiteralPath $ShaderLibrary -PathType Leaf)) {
        throw "Shader library is not a file: $ShaderLibrary"
    }
}
$XDroid360Root = (Resolve-Path -LiteralPath $XDroid360Root).Path
$PpcDir = (Resolve-Path -LiteralPath $PpcDir).Path
$BuildDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDir)
$Ninja = (Get-Command $Ninja -CommandType Application -ErrorAction Stop).Source
$Toolchain = Join-Path $Ndk 'build/cmake/android.toolchain.cmake'

if (!(Test-Path -LiteralPath $Toolchain -PathType Leaf)) {
    throw "Android NDK toolchain not found at $Toolchain"
}
if (!(Test-Path -LiteralPath (Join-Path $PpcDir 'ppc_func_mapping.cpp') -PathType Leaf)) {
    throw 'Generated PPC sources are missing. Run scripts/recompile_game.py first.'
}

cmake -G Ninja -S (Join-Path $Root 'android/app/cpp') -B $BuildDir `
    "-DCMAKE_MAKE_PROGRAM=$Ninja" "-DCMAKE_TOOLCHAIN_FILE=$Toolchain" `
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static `
    -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON -DCMAKE_BUILD_TYPE=Release `
    "-DXDROID360_ROOT=$XDroid360Root" "-DME1_PPC_DIR=$PpcDir"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
cmake --build $BuildDir --target game SDL3-shared --parallel $Jobs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$JniRoot = Join-Path $BuildDir 'jniLibs'
$Arm64 = Join-Path $JniRoot 'arm64-v8a'
New-Item -ItemType Directory -Path $Arm64 -Force | Out-Null
$Strip = Join-Path $Ndk 'toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-strip.exe'
foreach ($Library in @('libgame.so', 'sdl/libSDL3.so')) {
    $Destination = Join-Path $Arm64 (Split-Path $Library -Leaf)
    & $Strip --strip-debug -o $Destination (Join-Path $BuildDir $Library)
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$GradleArgs = @('-p', (Join-Path $Root 'android/standalone'), ":app:assembleDebug", "-Pme1.prebuiltJniDir=$JniRoot", "-Pme1.xdroid360Root=$XDroid360Root")
if ($ShaderLibrary) {
    $GradleArgs += "-Pme1.shaderLibrary=$ShaderLibrary"
}
if ($Offline) { $GradleArgs += '--offline' }
& $Gradle @GradleArgs
exit $LASTEXITCODE
