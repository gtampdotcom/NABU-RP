#!/bin/bash
#########################################################################################################
## picoZ80 Development Environment Setup
## Copyright (c) 2019-2026 Philip Smart <info@eaw.app>
## Licensed under the GNU General Public License v3. See LICENSE-SOFTWARE.txt.
##
## This script sets up the complete build environment for the picoZ80 project.
## It can be run from any location — it will prompt for the installation directory.
##
## What it does:
##   1. Checks and installs required system packages (cmake, ARM toolchain, etc.)
##   2. Clones the picoZ80 repository and dependencies
##   3. Fetches and builds the Raspberry Pi Pico SDK (v2.x, develop branch)
##   4. Configures build scripts with the correct paths
##   5. Sets up Docker for ESP32 builds (optional)
##   6. Creates a shell environment file for future sessions
##
## Usage:
##   chmod +x setup_picoZ80.sh
##   ./setup_picoZ80.sh
##
## After setup, source the environment and build:
##   source ~/picoZ80_env.sh
##   build_tzpuPico.sh              # build all RP2350 targets
##   build_tzpuPico.sh sharp        # build Sharp targets only
##   build_tzpuPico.sh ALL          # build RP2350 + ESP32
#########################################################################################################

set -e

# ---------------------------------------------------------------------------
# Colours for output
# ---------------------------------------------------------------------------
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
CYAN='\033[0;36m'
NC='\033[0m' # No Color

info()  { echo -e "${CYAN}[INFO]${NC}  $*"; }
ok()    { echo -e "${GREEN}[OK]${NC}    $*"; }
warn()  { echo -e "${YELLOW}[WARN]${NC}  $*"; }
fail()  { echo -e "${RED}[FAIL]${NC}  $*"; exit 1; }
ask()   { echo -en "${YELLOW}$*${NC}"; }

# ---------------------------------------------------------------------------
# Detect OS
# ---------------------------------------------------------------------------
detect_os() {
    if [[ -f /etc/os-release ]]; then
        . /etc/os-release
        OS_ID="${ID}"
        OS_NAME="${PRETTY_NAME}"
    elif [[ "$(uname)" == "Darwin" ]]; then
        OS_ID="macos"
        OS_NAME="macOS $(sw_vers -productVersion 2>/dev/null)"
    else
        OS_ID="unknown"
        OS_NAME="Unknown"
    fi
    info "Detected OS: ${OS_NAME}"
}

# ---------------------------------------------------------------------------
# Check if a command exists
# ---------------------------------------------------------------------------
has_cmd() { command -v "$1" &>/dev/null; }

# ---------------------------------------------------------------------------
# Install system packages
# ---------------------------------------------------------------------------
install_packages() {
    echo ""
    info "Checking required packages..."

    local MISSING=()

    # Core build tools
    has_cmd cmake   || MISSING+=(cmake)
    has_cmd make    || MISSING+=(make)
    has_cmd git     || MISSING+=(git)
    has_cmd perl    || MISSING+=(perl)
    has_cmd python3 || MISSING+=(python3)
    has_cmd tar     || MISSING+=(tar)
    has_cmd rsync   || MISSING+=(rsync)

    # ARM cross-compiler
    if ! has_cmd arm-none-eabi-gcc; then
        case "${OS_ID}" in
            debian|ubuntu|raspbian) MISSING+=(gcc-arm-none-eabi) ;;
            fedora|rhel|centos)     MISSING+=(arm-none-eabi-gcc-cs arm-none-eabi-newlib) ;;
            arch|manjaro)           MISSING+=(arm-none-eabi-gcc arm-none-eabi-newlib) ;;
            macos)                  MISSING+=(arm-none-eabi-gcc) ;;
            *)                      MISSING+=(gcc-arm-none-eabi) ;;
        esac
    fi

    # C++ cross-compiler
    if ! has_cmd arm-none-eabi-g++; then
        case "${OS_ID}" in
            debian|ubuntu|raspbian) MISSING+=(g++-arm-none-eabi libnewlib-arm-none-eabi libstdc++-arm-none-eabi-newlib) ;;
        esac
    fi

    if [[ ${#MISSING[@]} -eq 0 ]]; then
        ok "All required packages are installed."
        return
    fi

    warn "Missing packages: ${MISSING[*]}"
    echo ""

    case "${OS_ID}" in
        debian|ubuntu|raspbian)
            info "Install with:"
            echo "  sudo apt update && sudo apt install -y ${MISSING[*]}"
            ask "Install now? [y/N] "
            read -r ans
            if [[ "$ans" == "y" || "$ans" == "Y" ]]; then
                sudo apt update && sudo apt install -y "${MISSING[@]}"
            else
                fail "Cannot continue without required packages."
            fi
            ;;
        fedora|rhel|centos)
            info "Install with:"
            echo "  sudo dnf install -y ${MISSING[*]}"
            ask "Install now? [y/N] "
            read -r ans
            if [[ "$ans" == "y" || "$ans" == "Y" ]]; then
                sudo dnf install -y "${MISSING[@]}"
            else
                fail "Cannot continue without required packages."
            fi
            ;;
        arch|manjaro)
            info "Install with:"
            echo "  sudo pacman -S --needed ${MISSING[*]}"
            ask "Install now? [y/N] "
            read -r ans
            if [[ "$ans" == "y" || "$ans" == "Y" ]]; then
                sudo pacman -S --needed "${MISSING[@]}"
            else
                fail "Cannot continue without required packages."
            fi
            ;;
        macos)
            if has_cmd brew; then
                # On macOS the ARM toolchain must be installed as a cask
                # (the formula 'arm-none-eabi-gcc' only gives binutils without newlib)
                local ARM_NEEDED=0
                local BREW_PKGS=()
                for pkg in "${MISSING[@]}"; do
                    if [[ "$pkg" == "arm-none-eabi-gcc" ]]; then
                        ARM_NEEDED=1
                    else
                        BREW_PKGS+=("$pkg")
                    fi
                done

                info "Install with Homebrew:"
                if [[ ${#BREW_PKGS[@]} -gt 0 ]]; then
                    echo "  brew install ${BREW_PKGS[*]}"
                fi
                if [[ $ARM_NEEDED -eq 1 ]]; then
                    echo "  brew install --cask gcc-arm-embedded"
                fi
                ask "Install now? [y/N] "
                read -r ans
                if [[ "$ans" == "y" || "$ans" == "Y" ]]; then
                    if [[ ${#BREW_PKGS[@]} -gt 0 ]]; then
                        brew install "${BREW_PKGS[@]}" 2>/dev/null || true
                    fi
                    if [[ $ARM_NEEDED -eq 1 ]]; then
                        brew install --cask gcc-arm-embedded
                    fi
                else
                    fail "Cannot continue without required packages."
                fi
            else
                fail "Homebrew not found. Install it from https://brew.sh then re-run this script."
            fi
            ;;
        *)
            echo ""
            echo "Please install the following packages manually:"
            echo "  ${MISSING[*]}"
            echo ""
            ask "Press Enter when done, or Ctrl-C to abort... "
            read -r
            ;;
    esac

    # Verify critical tools
    has_cmd cmake             || fail "cmake not found after install"
    has_cmd arm-none-eabi-gcc || fail "arm-none-eabi-gcc not found after install"
    has_cmd git               || fail "git not found after install"
    ok "All required packages installed."
}

# ---------------------------------------------------------------------------
# Check/setup Docker for ESP32 builds
# ---------------------------------------------------------------------------
setup_docker() {
    echo ""
    info "Checking Docker (optional -- for ESP32 firmware builds)..."

    if has_cmd docker; then
        if docker info &>/dev/null; then
            ok "Docker is installed and running."
        else
            warn "Docker is installed but not running."
            echo ""
            # On macOS with colima, the Docker socket may not be at the default
            # location. Check if colima is running and set DOCKER_HOST if needed.
            if [[ "${OS_ID}" == "macos" ]] && has_cmd colima; then
                local colima_socket="$HOME/.colima/default/docker.sock"
                if [[ -S "$colima_socket" ]]; then
                    export DOCKER_HOST="unix://$colima_socket"
                    info "Found colima socket, setting DOCKER_HOST"
                fi
                # Check again with the socket set
                if docker info &>/dev/null; then
                    ok "Docker is running via colima."
                else
                    info "Starting colima..."
                    colima start
                    # Wait for colima to be ready
                    local waited=0
                    while ! docker info &>/dev/null && [[ $waited -lt 90 ]]; do
                        sleep 3
                        waited=$((waited + 3))
                        echo -n "."
                    done
                    echo ""
                fi
            else
                info "Attempting to start Docker..."
                case "${OS_ID}" in
                    macos)
                        if [[ -d "/Applications/Docker.app" ]]; then
                            info "Starting Docker Desktop..."
                            open -a Docker
                        fi
                        ;;
                    *)
                        if has_cmd systemctl; then
                            sudo systemctl start docker 2>/dev/null
                        fi
                        ;;
                esac

                # Wait for Docker to become ready
                local waited=0
                while ! docker info &>/dev/null && [[ $waited -lt 90 ]]; do
                    sleep 3
                    waited=$((waited + 3))
                    echo -n "."
                done
                echo ""
            fi

            if docker info &>/dev/null; then
                ok "Docker is now running."
            else
                warn "Docker could not be started automatically."
                echo ""
                case "${OS_ID}" in
                    macos)
                        echo "  Start Docker manually:"
                        echo "    - Run: colima start (if using colima), or"
                        echo "    - Open Docker Desktop from Applications"
                        ;;
                    *)
                        echo "  Start Docker manually:"
                        echo "    sudo systemctl start docker"
                        echo "    sudo usermod -aG docker \$USER  (then log out and back in)"
                        ;;
                esac
                echo ""
                echo "  Then re-run this script, or pull the image manually:"
                echo "    docker pull espressif/idf:release-v5.4"
                echo ""
                return
            fi
        fi

        # Pre-pull the ESP-IDF image with retry
        ask "Pull the ESP-IDF Docker image (espressif/idf:release-v5.4)? This is ~4 GB. [y/N] "
        read -r ans
        if [[ "$ans" == "y" || "$ans" == "Y" ]]; then
            local max_attempts=3
            local attempt=1
            while [[ $attempt -le $max_attempts ]]; do
                info "Pulling espressif/idf:release-v5.4 (attempt $attempt of $max_attempts)..."
                if docker pull espressif/idf:release-v5.4; then
                    ok "ESP-IDF Docker image ready."
                    break
                else
                    warn "Download interrupted on attempt $attempt."
                    if [[ $attempt -lt $max_attempts ]]; then
                        info "Retrying in 5 seconds (already downloaded layers will be reused)..."
                        sleep 5
                    else
                        warn "Failed after $max_attempts attempts."
                        echo ""
                        echo "  The download may have been interrupted by a network issue."
                        echo "  You can retry manually at any time by running:"
                        echo ""
                        echo "    docker pull espressif/idf:release-v5.4"
                        echo ""
                        echo "  Docker will resume from where it left off."
                        echo ""
                    fi
                fi
                attempt=$((attempt + 1))
            done
        fi
    else
        warn "Docker is not installed."
        echo ""
        echo "  Docker is only needed for building the ESP32 firmware."
        echo "  You can still build the RP2350 firmware without it."
        echo ""
        echo "  To install Docker:"
        case "${OS_ID}" in
            debian|ubuntu|raspbian)
                echo "    curl -fsSL https://get.docker.com | sh"
                echo "    sudo usermod -aG docker \$USER"
                echo "    (log out and back in after adding to docker group)"
                ;;
            fedora|rhel|centos)
                echo "    sudo dnf install -y docker"
                echo "    sudo systemctl enable --now docker"
                echo "    sudo usermod -aG docker \$USER"
                ;;
            macos)
                echo "    Install Docker Desktop from https://www.docker.com/products/docker-desktop/"
                echo "    Or install colima:  brew install colima docker"
                ;;
            *)
                echo "    See https://docs.docker.com/engine/install/"
                ;;
        esac
        echo ""
        echo "  Alternatively, install the ESP-IDF SDK natively:"
        echo "    See https://docs.espressif.com/projects/esp-idf/en/v5.4/esp32s3/get-started/"
        echo ""
    fi
}

# ---------------------------------------------------------------------------
# Prompt for install directory
# ---------------------------------------------------------------------------
get_install_dir() {
    echo ""
    info "Choose the installation directory."
    echo "  The picoZ80 project and Pico SDK will be cloned here."
    echo "  A typical layout is:  <install_dir>/projects/tzpuPico/"
    echo "                        <install_dir>/pico-sdk/"
    echo ""
    ask "Install directory [${HOME}/pico]: "
    read -r PICO_ROOT
    PICO_ROOT="${PICO_ROOT:-${HOME}/pico}"

    # Expand ~ if present
    PICO_ROOT="${PICO_ROOT/#\~/$HOME}"

    # Remove trailing slash
    PICO_ROOT="${PICO_ROOT%/}"

    if [[ -d "${PICO_ROOT}/projects/tzpuPico/src" ]]; then
        ok "Existing picoZ80 installation detected at ${PICO_ROOT}"
        ask "Reconfigure build scripts for this location? [Y/n] "
        read -r ans
        if [[ "$ans" == "n" || "$ans" == "N" ]]; then
            fail "Setup cancelled."
        fi
        CLONE_REPO=0
    else
        CLONE_REPO=1
    fi

    # Output staging directory
    ask "Binary output staging directory [${PICO_ROOT}/output]: "
    read -r OUTPUT_DIR
    OUTPUT_DIR="${OUTPUT_DIR:-${PICO_ROOT}/output}"
    OUTPUT_DIR="${OUTPUT_DIR/#\~/$HOME}"
    OUTPUT_DIR="${OUTPUT_DIR%/}"
}

# ---------------------------------------------------------------------------
# Clone repositories
# ---------------------------------------------------------------------------
clone_repos() {
    if [[ $CLONE_REPO -eq 0 ]]; then
        info "Skipping clone — using existing installation."
        return
    fi

    echo ""
    info "Cloning picoZ80 project and dependencies..."
    mkdir -p "${PICO_ROOT}"
    cd "${PICO_ROOT}"

    # Main project
    if [[ ! -d "projects/tzpuPico" ]]; then
        info "Cloning picoZ80 repository..."
        git clone https://git.eaw.app/eaw/pico.git .
    fi

    # Pico SDK
    if [[ ! -d "pico-sdk" ]]; then
        info "Cloning Pico SDK (develop branch)..."
        git clone https://github.com/raspberrypi/pico-sdk.git --branch develop
        cd pico-sdk
        git submodule update --init
        cd ..
    fi
    ok "Pico SDK ready."

    # Pico Examples
    if [[ ! -d "pico-examples" ]]; then
        info "Cloning Pico Examples..."
        git clone https://github.com/raspberrypi/pico-examples.git --branch master
        cd pico-examples
        git submodule update --init
        cd ..
    fi

    # Pico Extras
    if [[ ! -d "pico-extras" ]]; then
        info "Cloning Pico Extras..."
        git clone https://github.com/raspberrypi/pico-extras.git
        cd pico-extras
        git submodule update --init
        cd ..
    fi

    # Note: the SDK does NOT need to be pre-built here. The picoZ80 project's
    # CMakeLists.txt uses pico_sdk_import.cmake which builds the required SDK
    # components automatically as part of the project build.
    ok "Pico SDK and dependencies ready."

    # Create required directories
    mkdir -p projects/versions
    mkdir -p "${OUTPUT_DIR}"
    mkdir -p "${OUTPUT_DIR}/old"
}

# ---------------------------------------------------------------------------
# Configure build scripts — rewrite hardcoded paths
# ---------------------------------------------------------------------------
configure_scripts() {
    echo ""
    info "Configuring build scripts for ${PICO_ROOT}..."

    local OLD_PICO_PATH="/dvlp/Projects/pico"
    local OLD_NAS_DST="/srv2/build"

    # List of scripts to patch
    local SCRIPTS=(
        "${PICO_ROOT}/build_tzpuPico.sh"
        "${PICO_ROOT}/get_and_build_sdk.sh"
    )

    for script in "${SCRIPTS[@]}"; do
        if [[ -f "$script" ]]; then
            # Replace the hardcoded PICO_PATH
            sed -i.bak \
                -e "s|export PICO_PATH=.*|export PICO_PATH=${PICO_ROOT}/|" \
                -e "s|export NAS_DST=.*|export NAS_DST=${OUTPUT_DIR}/|" \
                "$script"
            chmod +x "$script"
            ok "Configured: $(basename $script)"
        fi
    done

    # Install the custom board header into the SDK
    if [[ -f "${PICO_ROOT}/picoZ80.h.tmpl" ]]; then
        cp "${PICO_ROOT}/picoZ80.h.tmpl" \
           "${PICO_ROOT}/pico-sdk/src/boards/include/boards/picoZ80.h"
        ok "Installed picoZ80 board header into SDK."
    fi

    # Copy pico_sdk_import.cmake and pico_extras_import.cmake into the project.
    # These files are in .gitignore so they don't arrive with the clone.
    local PROJECT_DIR="${PICO_ROOT}/projects/tzpuPico"
    local SDK_IMPORT="${PICO_ROOT}/pico-sdk/external/pico_sdk_import.cmake"
    local EXTRAS_IMPORT="${PICO_ROOT}/pico-extras/external/pico_extras_import.cmake"
    if [[ -f "$SDK_IMPORT" && ! -f "$PROJECT_DIR/pico_sdk_import.cmake" ]]; then
        cp "$SDK_IMPORT" "$PROJECT_DIR/pico_sdk_import.cmake"
        ok "Copied pico_sdk_import.cmake into project."
    fi
    if [[ -f "$EXTRAS_IMPORT" && ! -f "$PROJECT_DIR/pico_extras_import.cmake" ]]; then
        cp "$EXTRAS_IMPORT" "$PROJECT_DIR/pico_extras_import.cmake"
        ok "Copied pico_extras_import.cmake into project."
    fi

    # Ensure required directories exist (even for existing installs)
    mkdir -p "${PICO_ROOT}/projects/versions"
    mkdir -p "${OUTPUT_DIR}"
    mkdir -p "${OUTPUT_DIR}/old"
}

# ---------------------------------------------------------------------------
# Create shell environment file
# ---------------------------------------------------------------------------
create_env_file() {
    echo ""
    local ENV_FILE="${HOME}/picoZ80_env.sh"

    info "Creating environment file: ${ENV_FILE}"

    cat > "${ENV_FILE}" << ENVEOF
# picoZ80 Development Environment
# Source this file:  source ~/picoZ80_env.sh

export PICO_PATH="${PICO_ROOT}/"
export PICO_SDK_PATH="\${PICO_PATH}pico-sdk/"
export PICO_SDK_EXAMPLE_PATH="\${PICO_PATH}pico-examples/"
export PICO_SDK_PROJECTS_PATH="\${PICO_PATH}projects/"

# Add build script to PATH
export PATH="\${PICO_PATH}:\${PATH}"

# macOS: gcc-arm-embedded cask installs to /Applications but doesn't add to PATH
if [[ -d /Applications/ArmGNUToolchain ]]; then
    for d in /Applications/ArmGNUToolchain/*/arm-none-eabi/bin; do
        export PATH="\$d:\$PATH"
        break
    done
fi

# ESP-IDF command runner. The project targets ESP-IDF v5.4, so the pinned
# Docker image is PREFERRED; a native ESP-IDF install is used only as a
# fallback when Docker is unavailable (version-checked, since a developer's
# native idf.py may be a different release).
# NOTE: named docker_idf54 (not idf54) so it never collides with a developer's
# own idf54 shell alias — a function and an alias of the same name conflict.
docker_idf54() {
    # 1. Docker — preferred (pins ESP-IDF v5.4 regardless of host setup).
    if command -v docker &>/dev/null && docker info &>/dev/null; then
        # Attach a TTY only when one is present; "docker run -it" without a TTY
        # (piped / non-interactive) aborts with "the input device is not a TTY".
        local docker_tty=""
        [ -t 1 ] && docker_tty="-t"
        # As the calling user (files stay theirs, not root's); HOME=/tmp gives the IDF tools a writable
        # home; dialout / plugdev (when the host has them) keep flashing over USB working.
        local docker_groups=""
        for g in dialout plugdev; do
            local gid; gid="\$(getent group "\$g" 2>/dev/null | cut -d: -f3)"
            [ -n "\$gid" ] && docker_groups="\$docker_groups --group-add \$gid"
        done
        docker run --rm --privileged -u "\$(id -u):\$(id -g)" -e HOME=/tmp \${docker_groups} \\
            --volume /dev:/dev --volume /sys:/sys:ro --volume /dev/bus/usb:/dev/bus/usb \\
            -v "\$PWD":/project -w /project \${docker_tty} \\
            espressif/idf:release-v5.4 "\$@"
        return \$?
    fi

    # 2. Native ESP-IDF fallback — activate it if not already on PATH. Honour
    #    IDF_PATH first, then the common install locations.
    if ! command -v idf.py &>/dev/null; then
        local _e
        for _e in "\${IDF_PATH:+\${IDF_PATH}/export.sh}" \\
                  "\${HOME}/esp/esp-idf/export.sh" \\
                  "\${HOME}/esp/v5.4/esp-idf/export.sh" \\
                  "\${HOME}/esp-idf/export.sh" \\
                  "/opt/esp-idf/export.sh"; do
            [ -n "\$_e" ] && [ -f "\$_e" ] || continue
            echo "ESP32: Docker unavailable — using native ESP-IDF (\$_e)"
            source "\$_e" >/dev/null 2>&1
            command -v idf.py &>/dev/null && break
        done
    fi
    if command -v idf.py &>/dev/null; then
        local _ver; _ver="\$(idf.py --version 2>/dev/null)"
        case "\$_ver" in
            *v5.4*) ;;
            *) echo "WARNING: native ESP-IDF is '\${_ver:-unknown}', but the project targets v5.4." ;;
        esac
        "\$@"
        return \$?
    fi

    # 3. Neither route available.
    echo "ESP32: neither Docker nor a native ESP-IDF v5.4 was found."
    echo "  Preferred — install/start Docker: https://docs.docker.com/engine/install/"
    echo "  Or install ESP-IDF v5.4 natively: https://docs.espressif.com/projects/esp-idf/en/v5.4/esp32s3/get-started/"
    return 1
}

# Shortcut: build ESP32 firmware from the esp32 directory
build_esp32() {
    local esp_dir="\${PICO_PATH}projects/tzpuPico/esp32"
    if [[ ! -d "\$esp_dir" ]]; then
        echo "ESP32 project directory not found: \$esp_dir"
        return 1
    fi
    cd "\$esp_dir"
    docker_idf54 idf.py clean build
    cd -
}

echo "picoZ80 environment loaded."
echo "  PICO_PATH:  \${PICO_PATH}"
echo "  SDK:        \${PICO_SDK_PATH}"
echo ""
echo "  Build commands:"
echo "    build_tzpuPico.sh              — build all RP2350 targets"
echo "    build_tzpuPico.sh sharp        — build Sharp targets only"
echo "    build_tzpuPico.sh amstrad      — build Amstrad targets only"
echo "    build_tzpuPico.sh tatung       — build Tatung targets only"
echo "    build_tzpuPico.sh nabu         — build NABU targets only"
echo "    build_tzpuPico.sh base         — build BaseZ80 targets only"
echo "    build_tzpuPico.sh DEBUG        — build all in debug mode"
echo "    build_tzpuPico.sh ALL          — build RP2350 + ESP32"
echo "    build_esp32                    — build ESP32 firmware only"
echo "    docker_idf54 idf.py menuconfig   — run any ESP-IDF v5.4 command (Docker/native)"
ENVEOF

    # Guarantee clean LF line endings. If this setup script was ever checked out
    # with CRLF (e.g. via a Windows git clone), the heredoc above would carry the
    # CRs into the env file, and sourcing it then fails with a confusing
    # "syntax error near unexpected token" on the first function definition.
    # tr is portable across macOS (BSD) and Linux (GNU), unlike `sed -i`.
    if command -v tr >/dev/null 2>&1; then
        tr -d '\r' < "${ENV_FILE}" > "${ENV_FILE}.tmp" && mv "${ENV_FILE}.tmp" "${ENV_FILE}"
    fi

    ok "Environment file created: ${ENV_FILE}"
    echo ""
    echo "  Add to your shell profile (~/.bashrc or ~/.zshrc):"
    echo ""
    echo "    source ~/picoZ80_env.sh"
    echo ""
}

# ---------------------------------------------------------------------------
# Verify the build environment
# ---------------------------------------------------------------------------
verify_setup() {
    echo ""
    info "Verifying build environment..."
    local ERRORS=0

    # Check critical paths
    [[ -d "${PICO_ROOT}/pico-sdk" ]]                 || { warn "pico-sdk not found";          ERRORS=$((ERRORS+1)); }
    [[ -d "${PICO_ROOT}/projects/tzpuPico/src" ]]    || { warn "picoZ80 source not found";    ERRORS=$((ERRORS+1)); }
    [[ -f "${PICO_ROOT}/build_tzpuPico.sh" ]]        || { warn "build script not found";      ERRORS=$((ERRORS+1)); }
    [[ -f "${PICO_ROOT}/picoZ80.h.tmpl" ]]           || { warn "board header not found";      ERRORS=$((ERRORS+1)); }
    [[ -d "${PICO_ROOT}/pico-extras" ]]              || { warn "pico-extras not found";       ERRORS=$((ERRORS+1)); }
    [[ -d "${OUTPUT_DIR}" ]]                         || { warn "output dir not found";        ERRORS=$((ERRORS+1)); }

    # Check tools
    has_cmd cmake             || { warn "cmake not found";             ERRORS=$((ERRORS+1)); }
    has_cmd arm-none-eabi-gcc || { warn "ARM cross-compiler not found"; ERRORS=$((ERRORS+1)); }
    has_cmd perl              || { warn "perl not found";              ERRORS=$((ERRORS+1)); }

    if [[ $ERRORS -eq 0 ]]; then
        ok "All checks passed."
    else
        warn "${ERRORS} issue(s) found — review the warnings above."
    fi

    echo ""
    echo "==========================================================================="
    echo ""
    echo "  picoZ80 build environment is ready!"
    echo ""
    echo "  Project root:   ${PICO_ROOT}"
    echo "  Output dir:     ${OUTPUT_DIR}"
    echo "  Environment:    source ~/picoZ80_env.sh"
    echo ""
    echo "  Quick start:"
    echo "    source ~/picoZ80_env.sh"
    echo "    build_tzpuPico.sh                # build all RP2350 targets"
    echo "    build_tzpuPico.sh sharp           # build Sharp targets only"
    echo "    build_tzpuPico.sh ALL             # build RP2350 + ESP32"
    echo ""
    echo "==========================================================================="
}

# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------
echo ""
echo "==========================================================================="
echo "  picoZ80 Development Environment Setup"
echo "==========================================================================="
echo ""

detect_os
install_packages
get_install_dir
clone_repos
configure_scripts
setup_docker
create_env_file
verify_setup
