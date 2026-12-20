#########################################################################################################
## picoZ80 Development Environment Setup for Windows 10/11
## Copyright (c) 2019-2026 Philip Smart <info@eaw.app>
## Licensed under the GNU General Public License v3. See LICENSE-SOFTWARE.txt.
##
## This script sets up the complete build environment for the picoZ80 project on Windows.
## Run from an elevated (Administrator) PowerShell prompt.
##
## What it does:
##   1. Installs required tools via winget (Git, CMake, ARM toolchain, Python, Ninja, Perl)
##   2. Clones the picoZ80 repository and dependencies
##   3. Fetches and builds the Raspberry Pi Pico SDK (v2.x, develop branch)
##   4. Creates build batch files configured for the install location
##   5. Optionally installs Docker Desktop for ESP32 builds
##   6. Creates a persistent environment setup script
##
## Usage:
##   1. Open PowerShell as Administrator
##   2. Set-ExecutionPolicy -Scope Process -ExecutionPolicy Bypass
##   3. .\setup_picoZ80_windows.ps1
##
## After setup, open a NEW command prompt or PowerShell and run:
##   build_tzpuPico.bat              -- build all RP2350 targets
##   build_tzpuPico.bat sharp        -- build Sharp targets only
##   build_tzpuPico.bat ALL          -- build RP2350 + ESP32
##   build_tzpuPico.bat esp32        -- build ESP32 firmware only
#########################################################################################################

$ErrorActionPreference = "Stop"

# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------
function Write-Info  ($msg) { Write-Host "[INFO]  $msg" -ForegroundColor Cyan }
function Write-Ok    ($msg) { Write-Host "[OK]    $msg" -ForegroundColor Green }
function Write-Warn  ($msg) { Write-Host "[WARN]  $msg" -ForegroundColor Yellow }
function Write-Fail  ($msg) { Write-Host "[FAIL]  $msg" -ForegroundColor Red; exit 1 }

function Test-Cmd ($name) {
    return [bool](Get-Command $name -ErrorAction SilentlyContinue)
}

function Refresh-Path {
    $env:Path = [System.Environment]::GetEnvironmentVariable("Path", "Machine") + ";" +
                [System.Environment]::GetEnvironmentVariable("Path", "User")
}

# ---------------------------------------------------------------------------
# Check Administrator
# ---------------------------------------------------------------------------
$isAdmin = ([Security.Principal.WindowsPrincipal] [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)

if (-not $isAdmin) {
    Write-Warn "This script should be run as Administrator for package installation."
    Write-Host "  Right-click PowerShell -> 'Run as Administrator', then re-run this script."
    Write-Host ""
    $ans = Read-Host 'Continue anyway (tool installs may fail)? [y/N]'
    if ($ans -ne "y") { exit 0 }
}

Write-Host ""
Write-Host "===========================================================================" -ForegroundColor White
Write-Host "  picoZ80 Development Environment Setup for Windows" -ForegroundColor White
Write-Host "===========================================================================" -ForegroundColor White
Write-Host ""

# ---------------------------------------------------------------------------
# Check for winget -- offer to install it if missing
# ---------------------------------------------------------------------------

# Helper: find winget.exe even if it's not in PATH (WindowsApps is special)
function Find-Winget {
    # Check PATH first
    $w = Get-Command winget -ErrorAction SilentlyContinue
    if ($w) { return $w.Source }
    # Search the WindowsApps directory where MSIX packages are installed
    $candidates = Get-ChildItem 'C:\Program Files\WindowsApps\Microsoft.DesktopAppInstaller_*\winget.exe' -ErrorAction SilentlyContinue
    if ($candidates) { return $candidates[-1].FullName }  # latest version
    # Also check user-scoped install location
    $localCandidates = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WindowsApps\winget.exe" -ErrorAction SilentlyContinue
    if ($localCandidates) { return $localCandidates[0].FullName }
    return $null
}

$wingetPath = Find-Winget
$hasWinget = $null -ne $wingetPath

if (-not $hasWinget) {
    Write-Warn "winget is not installed on this system."
    Write-Host ""
    Write-Host "  winget can auto-install most tools. Without it you must install each" -ForegroundColor Yellow
    Write-Host "  tool manually from the download links shown below." -ForegroundColor Yellow
    Write-Host ""
    $ans = Read-Host 'Attempt to install winget from GitHub? [y/N]'
    if ($ans -eq "y") {
        Write-Info "Downloading winget installer..."
        # winget requires the VCLibs and UI.Xaml dependencies on Windows 10
        $depUrl1 = 'https://aka.ms/Microsoft.VCLibs.x64.14.00.Desktop.appx'
        $depUrl2 = 'https://github.com/nicehash/NiceHashQuickMiner/raw/main/Microsoft.UI.Xaml.2.8.appx'
        $wingetUrl = 'https://github.com/microsoft/winget-cli/releases/latest/download/Microsoft.DesktopAppInstaller_8wekyb3d8bbwe.msixbundle'
        $depFile1 = "$env:TEMP\VCLibs.appx"
        $depFile2 = "$env:TEMP\UIXaml.appx"
        $wingetFile = "$env:TEMP\winget.msixbundle"
        try {
            [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

            Write-Info "Downloading VCLibs dependency..."
            Invoke-WebRequest -Uri $depUrl1 -OutFile $depFile1 -UseBasicParsing
            Add-AppxPackage -Path $depFile1 -ErrorAction SilentlyContinue

            Write-Info "Downloading UI.Xaml dependency..."
            Invoke-WebRequest -Uri $depUrl2 -OutFile $depFile2 -UseBasicParsing
            Add-AppxPackage -Path $depFile2 -ErrorAction SilentlyContinue

            Write-Info "Downloading winget..."
            Invoke-WebRequest -Uri $wingetUrl -OutFile $wingetFile -UseBasicParsing
            Add-AppxPackage -Path $wingetFile

            # Find the installed winget.exe directly
            $wingetPath = Find-Winget
            $hasWinget = $null -ne $wingetPath
            if ($hasWinget) {
                Write-Ok "winget installed at: $wingetPath"
            } else {
                Write-Warn "winget package installed but winget.exe not found."
                Write-Warn "You may need to close this terminal and re-run the script."
            }
        } catch {
            Write-Warn "Failed to install winget: $_"
        }
        Remove-Item $depFile1, $depFile2, $wingetFile -ErrorAction SilentlyContinue
    }
} else {
    Write-Ok "winget found: $wingetPath"
}

# Wrapper function to call winget by full path
function Invoke-Winget {
    & $wingetPath @args
}

# ---------------------------------------------------------------------------
# Install required tools -- winget or manual download
# ---------------------------------------------------------------------------
Write-Info "Checking required tools..."
Write-Host ""

# Tool definitions: Name, command to check, winget ID, manual download URL
$tools = @(
    @{ Name = "Git";             Cmd = "git";    WingetId = "Git.Git";
       Url  = "https://git-scm.com/download/win";
       Note = "During install, choose 'Git from the command line and also from 3rd-party software'" },
    @{ Name = "CMake";           Cmd = "cmake";  WingetId = "Kitware.CMake";
       Url  = "https://cmake.org/download/";
       Note = "Choose the Windows x64 .msi installer. Check 'Add CMake to system PATH'" },
    @{ Name = "Ninja";           Cmd = "ninja";  WingetId = "Ninja-build.Ninja";
       Url  = "https://github.com/ninja-build/ninja/releases";
       Note = "Download ninja-win.zip, extract ninja.exe to C:\Windows or add to PATH" },
    @{ Name = "Python 3";        Cmd = "python"; WingetId = "Python.Python.3.12";
       Url  = "https://www.python.org/downloads/";
       Note = "Check 'Add Python to PATH' at the bottom of the installer" },
    @{ Name = "Strawberry Perl"; Cmd = "perl";   WingetId = "StrawberryPerl.StrawberryPerl";
       Url  = "https://strawberryperl.com/";
       Note = "Download the .msi installer, PATH is added automatically" }
)

$installed = @()
$needsManual = @()

foreach ($tool in $tools) {
    Refresh-Path
    if (Test-Cmd $tool.Cmd) {
        Write-Ok "$($tool.Name) is installed."
    } else {
        if ($hasWinget) {
            Write-Info "Installing $($tool.Name) via winget..."
            Invoke-Winget install --id $tool.WingetId --accept-source-agreements --accept-package-agreements --silent 2>$null
            Refresh-Path
            if (Test-Cmd $tool.Cmd) {
                $installed += $tool.Name
                Write-Ok "$($tool.Name) installed."
            } else {
                $needsManual += $tool
            }
        } else {
            $needsManual += $tool
        }
    }
}

# ARM cross-compiler -- always needs special handling
Refresh-Path
$armTool = @{
    Name = "ARM GNU Toolchain";  Cmd = "arm-none-eabi-gcc";
    WingetId = "Arm.GnuArmEmbeddedToolchain";
    Url  = "https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads";
    Note = "Choose: arm-gnu-toolchain-*-mingw-w64-i686-arm-none-eabi.exe`n    IMPORTANT: Check 'Add path to environment variable' during install"
}

if (Test-Cmd $armTool.Cmd) {
    Write-Ok "$($armTool.Name) is installed."
} else {
    if ($hasWinget) {
        Write-Info "Attempting to install ARM toolchain via winget..."
        Invoke-Winget install --id $armTool.WingetId --accept-source-agreements --accept-package-agreements --silent 2>$null
        Refresh-Path
    }
    if (-not (Test-Cmd $armTool.Cmd)) {
        $needsManual += $armTool
    } else {
        $installed += $armTool.Name
        Write-Ok "$($armTool.Name) installed."
    }
}

# Show manual install instructions for anything that failed
if ($needsManual.Count -gt 0) {
    Write-Host ""
    Write-Host "===========================================================================" -ForegroundColor Yellow
    Write-Host "  The following tools must be installed manually:" -ForegroundColor Yellow
    Write-Host "===========================================================================" -ForegroundColor Yellow
    Write-Host ""
    foreach ($tool in $needsManual) {
        Write-Host "  $($tool.Name)" -ForegroundColor White
        Write-Host "    Download: $($tool.Url)" -ForegroundColor Cyan
        Write-Host "    $($tool.Note)" -ForegroundColor Gray
        Write-Host ""
    }
    Write-Host "  After installing, close this terminal, open a new one, and re-run" -ForegroundColor Yellow
    Write-Host "  this setup script to continue." -ForegroundColor Yellow
    Write-Host ""
    $ans = Read-Host 'Press Enter to continue anyway, or Ctrl-C to install tools first'
}

# Refresh PATH after all installations
Refresh-Path

if ($installed.Count -gt 0) {
    Write-Info "Installed via winget: $($installed -join ', ')"
    Write-Warn "You may need to close and reopen this terminal for PATH changes to take effect."
}

# ---------------------------------------------------------------------------
# Prompt for install directory
# ---------------------------------------------------------------------------
Write-Host ""
Write-Info "Choose the installation directory."
Write-Host "  The picoZ80 project and Pico SDK will be cloned here."
Write-Host ""

$defaultDir = "$env:USERPROFILE\pico"
$picoRoot = Read-Host "Install directory [$defaultDir]"
if ([string]::IsNullOrWhiteSpace($picoRoot)) { $picoRoot = $defaultDir }
$picoRoot = $picoRoot.TrimEnd('\', '/')

$defaultOutput = "$picoRoot\output"
$outputDir = Read-Host "Binary output directory [$defaultOutput]"
if ([string]::IsNullOrWhiteSpace($outputDir)) { $outputDir = $defaultOutput }
$outputDir = $outputDir.TrimEnd('\', '/')

$cloneRepo = $true
if (Test-Path "$picoRoot\projects\tzpuPico\src") {
    Write-Ok "Existing picoZ80 installation detected at $picoRoot"
    $ans = Read-Host "Reconfigure build scripts for this location? [Y/n]"
    if ($ans -eq "n") { Write-Fail "Setup cancelled." }
    $cloneRepo = $false
}

# ---------------------------------------------------------------------------
# Clone repositories
# ---------------------------------------------------------------------------
if ($cloneRepo) {
    Write-Host ""
    Write-Info "Cloning picoZ80 project and dependencies..."

    if (-not (Test-Path $picoRoot)) { New-Item -ItemType Directory -Path $picoRoot -Force | Out-Null }
    Set-Location $picoRoot

    if (-not (Test-Path "projects\tzpuPico")) {
        Write-Info "Cloning picoZ80 repository..."
        git clone "https://git.eaw.app/eaw/pico.git" .
    }

    if (-not (Test-Path "pico-sdk")) {
        Write-Info "Cloning Pico SDK (develop branch)..."
        git clone "https://github.com/raspberrypi/pico-sdk.git" --branch develop
        Set-Location "pico-sdk"
        git submodule update --init
        Set-Location $picoRoot
    }
    Write-Ok "Pico SDK ready."

    if (-not (Test-Path "pico-examples")) {
        Write-Info "Cloning Pico Examples..."
        git clone "https://github.com/raspberrypi/pico-examples.git" --branch master
        Set-Location "pico-examples"
        git submodule update --init
        Set-Location $picoRoot
    }

    if (-not (Test-Path "pico-extras")) {
        Write-Info "Cloning Pico Extras..."
        git clone "https://github.com/raspberrypi/pico-extras.git"
        Set-Location "pico-extras"
        git submodule update --init
        Set-Location $picoRoot
    }

    # Note: the SDK does NOT need to be pre-built here. The picoZ80 project's
    # CMakeLists.txt uses pico_sdk_import.cmake which builds the required SDK
    # components automatically as part of the project build.
    Write-Ok "Pico SDK and dependencies ready."

    # Create required directories
    New-Item -ItemType Directory -Path "projects\versions" -Force | Out-Null
    New-Item -ItemType Directory -Path $outputDir -Force | Out-Null
    New-Item -ItemType Directory -Path "$outputDir\old" -Force | Out-Null
}

# Install board header
if (Test-Path "$picoRoot\picoZ80.h.tmpl") {
    Copy-Item "$picoRoot\picoZ80.h.tmpl" "$picoRoot\pico-sdk\src\boards\include\boards\picoZ80.h" -Force
    Write-Ok "Installed picoZ80 board header into SDK."
}

# Copy pico_sdk_import.cmake and pico_extras_import.cmake into the project.
# These files are in .gitignore so they don't arrive with the clone.
$projectDir = "$picoRoot\projects\tzpuPico"
$sdkImport = "$picoRoot\pico-sdk\external\pico_sdk_import.cmake"
$extrasImport = "$picoRoot\pico-extras\external\pico_extras_import.cmake"
if ((Test-Path $sdkImport) -and -not (Test-Path "$projectDir\pico_sdk_import.cmake")) {
    Copy-Item $sdkImport "$projectDir\pico_sdk_import.cmake" -Force
    Write-Ok "Copied pico_sdk_import.cmake into project."
}
if ((Test-Path $extrasImport) -and -not (Test-Path "$projectDir\pico_extras_import.cmake")) {
    Copy-Item $extrasImport "$projectDir\pico_extras_import.cmake" -Force
    Write-Ok "Copied pico_extras_import.cmake into project."
}

# ---------------------------------------------------------------------------
# Create Windows build batch file
# ---------------------------------------------------------------------------
Write-Host ""
Write-Info "Creating build scripts..."

# Use forward slashes in paths for CMake compatibility
$picoRootFwd = $picoRoot -replace '\\', '/'
$outputDirFwd = $outputDir -replace '\\', '/'

$buildBatContent = @"
@echo off
setlocal enabledelayedexpansion
REM #########################################################################
REM  picoZ80 Windows Build Script
REM  Generated by setup_picoZ80_windows.ps1
REM
REM  Usage:
REM    build_tzpuPico.bat                  - build all targets
REM    build_tzpuPico.bat sharp            - build SharpZ80 only
REM    build_tzpuPico.bat amstrad          - build AmstradZ80 only
REM    build_tzpuPico.bat tatung           - build TatungZ80 only
REM    build_tzpuPico.bat nabu             - build NabuZ80 only
REM    build_tzpuPico.bat base             - build BaseZ80 only
REM    build_tzpuPico.bat debug            - build all in debug mode
REM    build_tzpuPico.bat sharp debug      - build SharpZ80 in debug mode
REM    build_tzpuPico.bat ALL              - build RP2350 + ESP32
REM    build_tzpuPico.bat esp32            - build ESP32 firmware only
REM #########################################################################

REM Windows paths (backslashes) for cd, copy, mkdir etc.
set "PICO_WIN=$picoRoot"
set "PICO_PROJECT_WIN=%PICO_WIN%\projects\tzpuPico"
set "OUTPUT_DIR=$outputDir"

REM CMake paths (forward slashes) for SDK and toolchain resolution.
set "PICO_SDK_PATH=$picoRootFwd/pico-sdk"
set "PICO_EXTRAS_PATH=$picoRootFwd/pico-extras"

REM Ensure Git bash is in PATH (needed by CMake for version scripts)
if exist "C:\Program Files\Git\bin" set "PATH=C:\Program Files\Git\bin;%PATH%"

REM Parse arguments
set "TARGET_FILTER="
set "BUILD_TYPE="
set "BUILD_ESP32=0"
set "BUILD_RP2350=1"

:parse_args
if "%~1"=="" goto done_args
set "ARG=%~1"
call :lowercase ARG

if "!ARG!"=="amstrad" ( set "TARGET_FILTER=AmstradZ80"& shift& goto parse_args )
if "!ARG!"=="sharp"   ( set "TARGET_FILTER=SharpZ80"&   shift& goto parse_args )
if "!ARG!"=="tatung"  ( set "TARGET_FILTER=TatungZ80"&  shift& goto parse_args )
if "!ARG!"=="nabu"    ( set "TARGET_FILTER=NabuZ80"&    shift& goto parse_args )
if "!ARG!"=="base"    ( set "TARGET_FILTER=BaseZ80"&    shift& goto parse_args )
if "!ARG!"=="debug"   ( set "BUILD_TYPE=Debug"&         shift& goto parse_args )
if "!ARG!"=="all"     ( set "BUILD_ESP32=1"&            shift& goto parse_args )
if "!ARG!"=="esp32"   ( set "BUILD_ESP32=1"& set "BUILD_RP2350=0"& shift& goto parse_args )
if "!ARG!"=="esponly" ( set "BUILD_ESP32=1"& set "BUILD_RP2350=0"& shift& goto parse_args )

echo Unknown argument: %~1
echo Usage: %~nx0 [amstrad^|sharp^|tatung^|nabu^|base] [debug] [all^|esp32]
echo   all    - build all RP2350 targets and the ESP32 firmware
echo   esp32  - build only the ESP32 firmware ^(skip RP2350^)
exit /b 1

:done_args

if "!BUILD_RP2350!"=="0" (
    echo ****************************************************************************
    echo * Building tzpuPico -- ESP32 firmware only
    echo ****************************************************************************
) else (
    if defined TARGET_FILTER (
        echo ****************************************************************************
        echo * Building tzpuPico -- !TARGET_FILTER! only
        echo ****************************************************************************
    ) else (
        echo ****************************************************************************
        echo * Building tzpuPico -- all targets
        echo ****************************************************************************
    )
)
echo.

REM Skip the entire RP2350 build when only the ESP32 firmware was requested.
if "!BUILD_RP2350!"=="0" goto esp32_build

REM ---------------------------------------------------------------------------
REM The RP2350 host tools (pioasm, picotool) are NATIVE Windows executables and
REM must be built with the host toolchain. If this runs inside an active ESP-IDF
REM environment, CMake picks esp-clang/esp-cmake/esp-ninja and the host build
REM fails with "ld.lld: unable to find library -lkernel32" etc. Detect that
REM (cmake resolving into C:\Espressif) and stop with clear guidance.
REM ---------------------------------------------------------------------------
set "FIRST_CMAKE="
for /f "delims=" %%X in ('where cmake 2^>nul') do if not defined FIRST_CMAKE set "FIRST_CMAKE=%%X"
echo !FIRST_CMAKE! | findstr /I /C:"\Espressif\" >nul
if not errorlevel 1 (
    echo.
    echo ERROR: This shell is using the ESP-IDF toolchain ^(cmake resolves to C:\Espressif^).
    echo The RP2350 host tools cannot be built with esp-clang.
    echo.
    echo   Run build_tzpuPico.bat from a NORMAL Command Prompt -- NOT the ESP-IDF
    echo   PowerShell/CMD. You do not need to pre-activate ESP-IDF: the esp32 build
    echo   step activates it on its own via export.bat.
    echo.
    exit /b 5
)

REM Install board header into SDK
copy /Y "%PICO_WIN%\picoZ80.h.tmpl" "%PICO_WIN%\pico-sdk\src\boards\include\boards\picoZ80.h" >nul 2>&1

REM Prepare build directory
cd /d "%PICO_PROJECT_WIN%"
if exist build rmdir /s /q build
mkdir build
cd build

echo   Project dir: %PICO_PROJECT_WIN%
echo   SDK path:    %PICO_SDK_PATH%
echo   Extras path: %PICO_EXTRAS_PATH%
echo.

REM Configure with CMake + Ninja
REM PICO_SDK_PATH and PICO_EXTRAS_PATH are set as env vars with forward slashes.
REM pico_sdk_import.cmake reads them via $ENV{PICO_SDK_PATH}.
if "!BUILD_TYPE!"=="Debug" (
    cmake -G Ninja -DCMAKE_BUILD_TYPE=Debug -DPICO_COPY_TO_RAM=0 -DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=picoZ80 ..
) else (
    cmake -G Ninja -DPICO_COPY_TO_RAM=0 -DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=picoZ80 ..
)
if errorlevel 1 (
    echo CMAKE failure!
    exit /b 2
)

REM Build targets
if defined TARGET_FILTER (
    ninja !TARGET_FILTER!_0x10020000 !TARGET_FILTER!_0x10020000_DBGSH !TARGET_FILTER!_0x10520000 !TARGET_FILTER!_0x10520000_DBGSH
) else (
    ninja
)
if errorlevel 1 (
    echo Build failure!
    exit /b 3
)

cd /d "%PICO_PROJECT_WIN%"

REM Copy binaries to output
echo.
echo Copying binaries to output directory...
if not exist "%OUTPUT_DIR%" mkdir "%OUTPUT_DIR%"
if not exist "%OUTPUT_DIR%\old" mkdir "%OUTPUT_DIR%\old"
if not exist fw\uf2 mkdir fw\uf2
if not exist fw\bin mkdir fw\bin

REM Move old binaries to old/
move "%OUTPUT_DIR%\Base*.*"    "%OUTPUT_DIR%\old\" >nul 2>&1
move "%OUTPUT_DIR%\Sharp*.*"   "%OUTPUT_DIR%\old\" >nul 2>&1
move "%OUTPUT_DIR%\Amstrad*.*" "%OUTPUT_DIR%\old\" >nul 2>&1
move "%OUTPUT_DIR%\Tatung*.*"  "%OUTPUT_DIR%\old\" >nul 2>&1
move "%OUTPUT_DIR%\Nabu*.*"    "%OUTPUT_DIR%\old\" >nul 2>&1

REM Copy new binaries -- use call to a subroutine instead of dynamic labels
for /d %%M in (src\model\*) do call :copy_model "%%M"

echo.
dir /b fw\bin\*.bin 2>nul
dir /b fw\uf2\*.uf2 2>nul

REM ===========================================================================
REM ESP32 firmware build. Docker is preferred (pins ESP-IDF v5.4); fall back to
REM a native ESP-IDF install (export.bat) when Docker is not running.
REM ===========================================================================
:esp32_build
if not "!BUILD_ESP32!"=="1" goto build_complete

echo.
echo Building ESP32 firmware...
cd /d "%PICO_PROJECT_WIN%\esp32"

REM 1. Docker -- preferred. "docker info" succeeds only when the daemon is up.
docker info >nul 2>&1
if not errorlevel 1 (
    echo ESP32: building with Docker ^(espressif/idf:release-v5.4^).
    docker run --rm -v "%cd%":/project -w /project espressif/idf:release-v5.4 idf.py clean build
    if errorlevel 1 ( echo ESP32 build failure!& exit /b 4 )
    goto build_complete
)

REM 2. Native ESP-IDF fallback. A native install does NOT put idf.py on PATH;
REM    its export.bat must be called first to activate the environment. Search
REM    the common install locations for that export.bat.
set "IDF_EXPORT="

REM 2a. IDF_PATH already points at an install.
if defined IDF_PATH if exist "%IDF_PATH%\export.bat" set "IDF_EXPORT=%IDF_PATH%\export.bat"

REM 2b. Espressif Windows installer default: C:\Espressif\frameworks\esp-idf-vX.Y.Z
REM     (the installer roots IDF under <IDF_TOOLS_PATH>\frameworks; default C:\Espressif).
if not defined IDF_EXPORT for /d %%I in ("C:\Espressif\frameworks\esp-idf-v5.4*") do (
    if exist "%%I\export.bat" set "IDF_EXPORT=%%I\export.bat"
)

REM 2c. Manual / "Get Started" layout under the user profile.
if not defined IDF_EXPORT if exist "%USERPROFILE%\esp\v5.4\esp-idf\export.bat" set "IDF_EXPORT=%USERPROFILE%\esp\v5.4\esp-idf\export.bat"
if not defined IDF_EXPORT if exist "%USERPROFILE%\esp\esp-idf\export.bat"      set "IDF_EXPORT=%USERPROFILE%\esp\esp-idf\export.bat"

if defined IDF_EXPORT (
    echo ESP32: Docker not running -- activating native ESP-IDF via "!IDF_EXPORT!"
    REM export.bat needs IDF_TOOLS_PATH to find the Python env + tools. The
    REM installer normally sets it system-wide; default it to C:\Espressif when
    REM unset and that is where the tools live.
    if not defined IDF_TOOLS_PATH if exist "C:\Espressif\tools" set "IDF_TOOLS_PATH=C:\Espressif"
    REM export.bat derives the venv name from whatever 'python' is first on PATH.
    REM In a plain shell that may be a different version (e.g. system 3.12) than
    REM ESP-IDF's bundled Python (3.11), so it looks for a venv that does not
    REM exist ("idf5.4_py3.12_env not found"). Point IDF_PYTHON_ENV_PATH at the
    REM venv that IS installed so export.bat uses ESP-IDF's own Python.
    if not defined IDF_PYTHON_ENV_PATH for /d %%V in ("C:\Espressif\python_env\idf*_env") do set "IDF_PYTHON_ENV_PATH=%%V"
    if not defined IDF_PYTHON_ENV_PATH for /d %%V in ("%USERPROFILE%\.espressif\python_env\idf*_env") do set "IDF_PYTHON_ENV_PATH=%%V"
    call "!IDF_EXPORT!"
    idf.py clean build
    if errorlevel 1 ( echo ESP32 build failure!& exit /b 4 )
    goto build_complete
)

echo ESP32 build skipped: Docker is not running and no native ESP-IDF v5.4 was found.
echo   Start Docker Desktop, or install ESP-IDF v5.4 ^(Espressif Windows installer^).
exit /b 4

:build_complete
echo.
echo ****************************************************************************
echo * Build complete. Output in: %OUTPUT_DIR%
echo ****************************************************************************
exit /b 0

REM -------------------------------------------------------------------------
REM Subroutine: copy build output for one model directory
REM -------------------------------------------------------------------------
:copy_model
set "MODELDIR=%~1"
set "MODEL=%~nx1"

REM Skip if filtered and not matching
if defined TARGET_FILTER (
    if /I not "!MODEL!"=="!TARGET_FILTER!" exit /b 0
)

REM Skip directories without version.txt (e.g. old, Bootloader)
if not exist "%MODELDIR%\version.txt" exit /b 0

REM Copy .bin files
if exist "build\bin\model\!MODEL!" (
    for %%F in (build\bin\model\!MODEL!\*.bin) do (
        copy /Y "%%F" fw\bin\ >nul 2>&1
        copy /Y "%%F" "%OUTPUT_DIR%\" >nul 2>&1
        echo   Copied: %%~nxF
    )
    for %%F in (build\bin\model\!MODEL!\*.uf2) do (
        copy /Y "%%F" fw\uf2\ >nul 2>&1
        copy /Y "%%F" "%OUTPUT_DIR%\" >nul 2>&1
        echo   Copied: %%~nxF
    )
)
exit /b 0

REM -------------------------------------------------------------------------
REM Subroutine: lowercase a variable
REM -------------------------------------------------------------------------
:lowercase
for %%a in (a b c d e f g h i j k l m n o p q r s t u v w x y z) do set "%~1=!%~1:%%a=%%a!"
exit /b 0
"@

Set-Content -Path "$picoRoot\build_tzpuPico.bat" -Value $buildBatContent -Encoding ASCII
Write-Ok "Created: build_tzpuPico.bat"

# ---------------------------------------------------------------------------
# Create environment setup batch file
# ---------------------------------------------------------------------------
$envBat = @"
@echo off
REM picoZ80 Development Environment for Windows
REM Run this before building, or add to your system PATH permanently.

set PICO_PATH=$picoRoot
set PICO_SDK_PATH=$picoRootFwd/pico-sdk
set PICO_EXTRAS_PATH=$picoRootFwd/pico-extras
set PATH=%PICO_PATH%;%PATH%

REM Ensure Git bash is in PATH (needed by CMake for version scripts)
if exist "C:\Program Files\Git\bin" set PATH=C:\Program Files\Git\bin;%PATH%

echo picoZ80 environment loaded.
echo   PICO_PATH:  %PICO_PATH%
echo   SDK:        %PICO_SDK_PATH%
echo.
echo   Build commands:
echo     build_tzpuPico.bat              - build all RP2350 targets
echo     build_tzpuPico.bat sharp        - build Sharp targets only
echo     build_tzpuPico.bat amstrad      - build Amstrad targets only
echo     build_tzpuPico.bat tatung       - build Tatung targets only
echo     build_tzpuPico.bat nabu         - build NABU targets only
echo     build_tzpuPico.bat base         - build BaseZ80 targets only
echo     build_tzpuPico.bat debug        - build all in debug mode
echo     build_tzpuPico.bat ALL          - build RP2350 + ESP32
echo     build_tzpuPico.bat esp32        - build ESP32 firmware only
"@

Set-Content -Path "$picoRoot\picoZ80_env.bat" -Value $envBat -Encoding ASCII
Write-Ok "Created: picoZ80_env.bat"

# ---------------------------------------------------------------------------
# ESP32 build environment (optional)
# ---------------------------------------------------------------------------
Write-Host ""
if (-not $cloneRepo) {
    Write-Info "Skipping ESP32 setup -- existing installation reconfigured."
} else {
Write-Info "ESP32 build environment setup"

# Detect an existing native ESP-IDF install before offering to install one.
# Mirrors the detection in the generated build_tzpuPico.bat: IDF_PATH, then the
# Espressif Windows installer default (C:\Espressif\frameworks\esp-idf-vX.Y.Z),
# then the manual "Get Started" layout under the user profile.
$idfExport = $null
if ($env:IDF_PATH -and (Test-Path (Join-Path $env:IDF_PATH 'export.bat'))) {
    $idfExport = Join-Path $env:IDF_PATH 'export.bat'
}
if (-not $idfExport) {
    $idfDir = Get-ChildItem 'C:\Espressif\frameworks' -Directory -Filter 'esp-idf-v5.4*' -ErrorAction SilentlyContinue |
              Sort-Object Name -Descending | Select-Object -First 1
    if ($idfDir -and (Test-Path (Join-Path $idfDir.FullName 'export.bat'))) {
        $idfExport = Join-Path $idfDir.FullName 'export.bat'
    }
}
if (-not $idfExport) {
    foreach ($p in @("$env:USERPROFILE\esp\v5.4\esp-idf\export.bat", "$env:USERPROFILE\esp\esp-idf\export.bat")) {
        if (Test-Path $p) { $idfExport = $p; break }
    }
}

if ($idfExport) {
    Write-Ok "Native ESP-IDF v5.4 is already installed -- no action needed."
    Write-Host "    $idfExport" -ForegroundColor Gray
    Write-Host "  ESP32 builds will use it automatically:  build_tzpuPico.bat esp32" -ForegroundColor Gray
} else {
Write-Host ""
Write-Host "  The ESP32 firmware can be built using either:" -ForegroundColor White
Write-Host ""
Write-Host "    1) Docker Desktop -- runs the ESP-IDF toolchain in a container." -ForegroundColor Cyan
Write-Host "       No manual SDK setup needed, but Docker Desktop is a large install." -ForegroundColor Gray
Write-Host ""
Write-Host "    2) ESP-IDF native installer -- Espressif's own Windows installer" -ForegroundColor Cyan
Write-Host "       with a GUI setup wizard. Installs ESP-IDF v5.4, toolchain, and" -ForegroundColor Gray
Write-Host "       Python environment locally without Docker. ~1.5 GB download." -ForegroundColor Gray
Write-Host ""
Write-Host "    3) Skip -- you only need this for ESP32 builds. The RP2350 firmware" -ForegroundColor Cyan
Write-Host "       builds without either of these." -ForegroundColor Gray
Write-Host ""
$esp32Choice = Read-Host 'Choose ESP32 build method [1=Docker / 2=ESP-IDF native / 3=Skip]'

switch ($esp32Choice) {
    "1" {
        if (Test-Cmd "docker") {
            Write-Ok "Docker is already installed."
            $ans = Read-Host 'Pull the ESP-IDF Docker image now (~2 GB download)? [y/N]'
            if ($ans -eq "y") {
                Write-Info "Pulling espressif/idf:release-v5.4..."
                docker pull espressif/idf:release-v5.4
                Write-Ok "ESP-IDF Docker image ready."
            }
        } else {
            Write-Info "Installing Docker Desktop..."
            if ($hasWinget) {
                Invoke-Winget install --id Docker.DockerDesktop --accept-source-agreements --accept-package-agreements --silent 2>$null
                Write-Host ""
                Write-Warn "Docker Desktop installed. You must:"
                Write-Host "  1. Restart your PC" -ForegroundColor Yellow
                Write-Host "  2. Launch Docker Desktop and complete its setup" -ForegroundColor Yellow
                Write-Host "  3. Then run: docker pull espressif/idf:release-v5.4" -ForegroundColor Yellow
            } else {
                Write-Host ""
                Write-Host "  Download Docker Desktop from:" -ForegroundColor Yellow
                Write-Host "    https://www.docker.com/products/docker-desktop/" -ForegroundColor Cyan
                Write-Host "  After install, restart your PC and run:" -ForegroundColor Yellow
                Write-Host "    docker pull espressif/idf:release-v5.4" -ForegroundColor Cyan
            }
        }
    }
    "2" {
        $idfUrl = 'https://github.com/espressif/idf-installer/releases/download/offline-5.4.4/esp-idf-tools-setup-offline-5.4.4.exe'
        Write-Info "Opening the ESP-IDF v5.4 installer download in your browser..."
        Write-Host ""
        Write-Host "  Your browser will download: esp-idf-tools-setup-offline-5.4.4.exe" -ForegroundColor Cyan
        Write-Host "  This is ~1.5 GB -- your browser's download manager is much faster" -ForegroundColor Gray
        Write-Host "  than PowerShell for large files." -ForegroundColor Gray
        Write-Host ""
        Start-Process $idfUrl
        Write-Host ""
        Write-Host "  Once downloaded, run the installer. Recommended settings:" -ForegroundColor Yellow
        Write-Host "    - Accept default install location" -ForegroundColor Yellow
        Write-Host "    - The offline installer includes ESP-IDF v5.4 and all tools" -ForegroundColor Yellow
        Write-Host ""
        Write-Host "  After install, use the 'ESP-IDF PowerShell' shortcut from the" -ForegroundColor Cyan
        Write-Host "  Start Menu to build ESP32 firmware:" -ForegroundColor Cyan
        Write-Host "    cd $picoRoot\projects\tzpuPico\esp32" -ForegroundColor White
        Write-Host "    idf.py clean build" -ForegroundColor White
        Write-Host ""
        Read-Host "Press Enter to continue setup"
    }
    default {
        Write-Info "Skipping ESP32 build environment setup."
        Write-Host "  You can set this up later. The RP2350 build works without it." -ForegroundColor Gray
    }
}
}  # end else (no existing native ESP-IDF detected)
} # end if (-not $cloneRepo) skip

# ---------------------------------------------------------------------------
# Add to system PATH (optional)
# ---------------------------------------------------------------------------
Write-Host ""
$ans = Read-Host "Add $picoRoot to your system PATH permanently? [y/N]"
if ($ans -eq "y") {
    $currentPath = [System.Environment]::GetEnvironmentVariable("Path", "User")
    if ($currentPath -notlike "*$picoRoot*") {
        [System.Environment]::SetEnvironmentVariable('Path', "$currentPath;$picoRoot", 'User')
        Write-Ok "Added to user PATH. Open a new terminal for it to take effect."
    } else {
        Write-Ok "Already in PATH."
    }
}

# ---------------------------------------------------------------------------
# Verify
# ---------------------------------------------------------------------------
Write-Host ""
Write-Info "Verifying build environment..."

Refresh-Path
$errors = 0

if (-not (Test-Path "$picoRoot\pico-sdk"))               { Write-Warn "pico-sdk not found";          $errors++ }
if (-not (Test-Path "$picoRoot\projects\tzpuPico\src"))   { Write-Warn "picoZ80 source not found";    $errors++ }
if (-not (Test-Path "$picoRoot\build_tzpuPico.bat"))      { Write-Warn "build script not found";      $errors++ }
if (-not (Test-Path "$picoRoot\picoZ80.h.tmpl"))          { Write-Warn "board header not found";      $errors++ }
if (-not (Test-Cmd "cmake"))                              { Write-Warn "cmake not in PATH";           $errors++ }
if (-not (Test-Cmd "ninja"))                              { Write-Warn "ninja not in PATH";           $errors++ }
if (-not (Test-Cmd "arm-none-eabi-gcc"))                  { Write-Warn "ARM compiler not in PATH";    $errors++ }
if (-not (Test-Cmd "git"))                                { Write-Warn "git not in PATH";             $errors++ }
if (-not (Test-Cmd "perl"))                               { Write-Warn "perl not in PATH";            $errors++ }

if ($errors -eq 0) {
    Write-Ok "All checks passed."
} else {
    Write-Warn "$errors issues found. Close and reopen your terminal, then re-run to verify."
}

Write-Host ""
Write-Host "===========================================================================" -ForegroundColor White
Write-Host ""
Write-Host "  picoZ80 build environment is ready!" -ForegroundColor Green
Write-Host ""
Write-Host "  Project root:   $picoRoot" -ForegroundColor White
Write-Host "  Output dir:     $outputDir" -ForegroundColor White
Write-Host ""
Write-Host '  Quick start (open a NEW command prompt):' -ForegroundColor White
Write-Host "    picoZ80_env.bat                      -- set up environment" -ForegroundColor Cyan
Write-Host "    build_tzpuPico.bat                   -- build all RP2350 targets" -ForegroundColor Cyan
Write-Host "    build_tzpuPico.bat sharp             -- build Sharp targets only" -ForegroundColor Cyan
Write-Host "    build_tzpuPico.bat ALL               -- build RP2350 + ESP32" -ForegroundColor Cyan
Write-Host "    build_tzpuPico.bat esp32             -- build ESP32 firmware only" -ForegroundColor Cyan
Write-Host ""
Write-Host "===========================================================================" -ForegroundColor White
