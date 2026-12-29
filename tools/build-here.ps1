# Builds this repository locally with Visual Studio 2022's clang-cl, CMake and Ninja, following the
# windows: job in .github/workflows/build.yml. Build folder: <workspace>\_work\emu-build (or EMU_BUILD_DIR).
# Never starts the built exe.
$ErrorActionPreference = 'Stop'

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if ($env:EMU_BUILD_DIR) {
    $build = [IO.Path]::GetFullPath($env:EMU_BUILD_DIR)
} else {
    $build = [IO.Path]::GetFullPath((Join-Path $repo '..\..\_work\emu-build'))
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) {
    throw 'vswhere.exe was not found. Install Visual Studio 2022 with Desktop development with C++.'
}
$vsPath = (& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1)
if (-not $vsPath) {
    throw 'No Visual Studio installation with the C++ toolset was found.'
}
$vsPath = $vsPath.Trim()

$clang = Join-Path $vsPath 'VC\Tools\Llvm\x64\bin\clang-cl.exe'
$cmake = Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$ninja = Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
$devShell = Join-Path $vsPath 'Common7\Tools\Launch-VsDevShell.ps1'
foreach ($tool in @($clang, $cmake, $ninja, $devShell)) {
    if (-not (Test-Path $tool)) {
        throw "A required Visual Studio tool was not found: $tool"
    }
}

& $devShell -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
if ($LASTEXITCODE -ne 0) {
    throw "Visual Studio's developer shell failed ($LASTEXITCODE)."
}
$env:PATH = "$(Split-Path $clang);$(Split-Path $cmake);$(Split-Path $ninja);$env:PATH"
Write-Host "Visual Studio: $vsPath"
Write-Host "clang-cl: $clang"

$status = & git -C $repo submodule status
if ($LASTEXITCODE -ne 0) {
    throw "git submodule status failed ($LASTEXITCODE)."
}
if ($status | Where-Object { $_.TrimStart().StartsWith('-') }) {
    Write-Host 'Downloading submodules...'
    & git -C $repo submodule update --init --recursive --jobs 6
    if ($LASTEXITCODE -ne 0) {
        throw "git submodule update failed ($LASTEXITCODE)."
    }
}

$cache = Join-Path $build 'CMakeCache.txt'
if (-not (Test-Path $cache)) {
    New-Item -ItemType Directory -Force $build | Out-Null
    $clangFwd = $clang.Replace('\', '/')
    $cmakeArgs = @(
        '-S', $repo,
        '-B', $build,
        '-G', 'Ninja',
        '-DCMAKE_BUILD_TYPE=Release',
        '-DCMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE=ON',
        "-DCMAKE_C_COMPILER=$clangFwd",
        "-DCMAKE_CXX_COMPILER=$clangFwd",
        '-DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON'
    )
    $ccache = Get-Command ccache.exe -ErrorAction SilentlyContinue
    if ($ccache) {
        $cmakeArgs += "-DCMAKE_C_COMPILER_LAUNCHER=$($ccache.Source)"
        $cmakeArgs += "-DCMAKE_CXX_COMPILER_LAUNCHER=$($ccache.Source)"
    }
    Write-Host "Configuring in $build ..."
    & $cmake @cmakeArgs
    if ($LASTEXITCODE -ne 0) {
        throw "CMake configure failed ($LASTEXITCODE)."
    }
} else {
    Write-Host "Reusing CMake build folder $build ..."
}

Write-Host 'Building nhl24.exe with at most 6 jobs ...'
& $cmake --build $build --config Release --parallel 6
if ($LASTEXITCODE -ne 0) {
    throw "Build failed ($LASTEXITCODE)."
}

Write-Host 'Building launcher.exe ...'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repo 'launcher\build_launcher.ps1') -Out $build
if ($LASTEXITCODE -ne 0) {
    throw "Launcher build failed ($LASTEXITCODE)."
}

foreach ($name in 'nhl24.exe', 'launcher.exe') {
    $path = Join-Path $build $name
    if (-not (Test-Path $path)) {
        throw "$name was not built in $build"
    }
    $item = Get-Item $path
    Write-Host ("{0}: {1:N0} bytes" -f $item.Name, $item.Length)
}
$version = (Get-Item (Join-Path $build 'nhl24.exe')).VersionInfo
Write-Host ("nhl24.exe FileVersion {0}, ProductVersion {1}" -f $version.FileVersion, $version.ProductVersion)
