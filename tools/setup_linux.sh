#!/bin/sh
# The one list of Linux packages for DriveLink development and CI
# (Ubuntu 26.04: the WSL distro, the ubuntu:26.04 CI containers; the `agent`
# profile also on Ubuntu 24.04, where CI builds the packages without the GUI).
#
#   sudo sh tools/setup_linux.sh [base|agent|host|ros|ros-deb|guide|arm] (default: host)
#   sh tools/setup_linux.sh --check [base|agent|host|ros|ros-deb|guide|arm] report missing packages
#
#   base  compilers, CMake, Ninja, ccache, Python 3 and PyYAML: the generator and
#         firmware native tests (CI job native-tests)
#   agent the same package list as base, named for what it builds: the host
#         superbuild without the GUI, so drivelink-agent and its tests
#         (validate.py agent, CI job agent) and the 24.04 packages (deb)
#   host  base plus pytest and Ubuntu's Qt 6 (6.10, the GUI's API floor) for the host
#         superbuild with the GUI and its offscreen Qt Quick tests
#         (validate.py host-linux, CI job host-linux)
#   ros   base plus ROS 2 for drivelink_hardware (validate.py ros and
#         ros-jazzy, CI job ros): Lyrical on 26.04 (resolute), Jazzy on 24.04
#         (noble). Adds the ROS apt repository first when it is missing (its
#         key is checked against the published fingerprint); the ros:lyrical
#         and ros:jazzy images already have it.
#   ros-deb  base plus Bloom and Debian tools, in a disposable ROS build container.
#   guide Python 3 and PyYAML for tools/guide.py (install Node 22 separately,
#         then run: npm --prefix guide ci).
#   arm   base plus curl/xz-utils and the pinned Arm GNU Toolchain 14.3.rel1
#         (GCC 14.3.1, arm-none-eabi) in /opt/arm-gnu-toolchain-14.3.rel1.
#
# Packages already installed are skipped; nothing is removed or upgraded.
# ci.yml holds no package list; tools/ci.Dockerfile and tools/ros.Dockerfile
# hash this file to tag prebuilt GHCR CI images.
set -eu

check=0
if [ "${1:-}" = "--check" ]; then
    check=1
    shift
fi
profile=${1:-host}

base="build-essential cmake ninja-build ccache python3 python3-yaml git ca-certificates gnupg"
qt="qt6-base-dev qt6-base-dev-tools qt6-declarative-dev qt6-declarative-dev-tools \
qt6-svg-dev qt6-qpa-plugins libgl-dev \
qml6-module-qtquick qml6-module-qtquick-controls qml6-module-qtquick-templates \
qml6-module-qtquick-layouts qml6-module-qtquick-window qml6-module-qtqml-workerscript \
qml6-module-qtquick-dialogs qml6-module-qttest"

# The ROS distribution for this Ubuntu release (only these two are supported).
ros_distro() {
    codename=$(. /etc/os-release && echo "${VERSION_CODENAME:-}")
    case "$codename" in
        resolute) echo lyrical ;;
        noble) echo jazzy ;;
        *) echo "setup_linux.sh: ROS needs Ubuntu 26.04 (Lyrical) or 24.04 (Jazzy), not '$codename'" >&2; exit 2 ;;
    esac
}

case "$profile" in
    base|agent) wanted="$base" ;;
    host) wanted="$base $qt python3-pytest" ;;
    ros)
        distro=$(ros_distro)
        # ros-base: rclcpp, ament and launch; ros2-control/-controllers: the
        # hardware interface, controller_manager and the broadcasters;
        # ros-dev-tools: colcon and rosdep.
        wanted="$base curl ros-$distro-ros-base ros-$distro-ros2-control ros-$distro-ros2-controllers \
ros-$distro-ament-cmake-gtest ros-$distro-xacro ros-$distro-robot-state-publisher ros-dev-tools"
        ;;
    ros-deb)
        distro=$(ros_distro)
        wanted="$base python3-bloom python3-rosdep debhelper fakeroot \
ros-$distro-hardware-interface ros-$distro-controller-manager-msgs \
ros-$distro-diagnostic-msgs ros-$distro-pluginlib ros-$distro-rclcpp-lifecycle"
        ;;
    guide) wanted="python3 python3-yaml ca-certificates" ;;
    arm) wanted="$base curl xz-utils" ;;
    *) echo "usage: $0 [base|agent|host|ros|ros-deb|guide|arm]" >&2; exit 2 ;;
esac

arm_version="14.3.rel1"
arm_gcc_version="14.3.1"
arm_dir="/opt/arm-gnu-toolchain-$arm_version"

arm_toolchain_ok() {
    [ -x "$arm_dir/bin/arm-none-eabi-gcc" ] || return 1
    [ "$("$arm_dir/bin/arm-none-eabi-gcc" -dumpfullversion 2>/dev/null)" = "$arm_gcc_version" ]
}

missing=""
for package in $wanted; do
    if ! dpkg-query -W -f='${Status}' "$package" 2>/dev/null | grep -q 'install ok installed'; then
        missing="$missing $package"
    fi
done

if [ -z "$missing" ]; then
    if [ "$profile" = arm ] && ! arm_toolchain_ok; then
        if [ "$check" -eq 1 ] || [ "$(id -u)" -ne 0 ]; then
            echo "setup_linux.sh: missing Arm GNU Toolchain $arm_version ($arm_gcc_version) at $arm_dir" >&2
            echo "setup_linux.sh: run as root: sudo sh tools/setup_linux.sh arm" >&2
            exit 1
        fi
    else
        echo "setup_linux.sh: every '$profile' package is installed"
        if [ "$profile" = guide ] && { ! command -v node >/dev/null 2>&1 || ! command -v npm >/dev/null 2>&1; }; then
            echo "setup_linux.sh: note: guide builds also need Node.js 22 (node/npm) and 'npm --prefix guide ci'"
        fi
        exit 0
    fi
elif [ "$check" -eq 1 ] || [ "$(id -u)" -ne 0 ]; then
    echo "setup_linux.sh: missing:$missing" >&2
    echo "setup_linux.sh: run as root: sudo sh tools/setup_linux.sh $profile" >&2
    exit 1
fi

export DEBIAN_FRONTEND=noninteractive

# The ROS 2 apt repository (https://docs.ros.org), unless a source already names it.
ros_key=/usr/share/keyrings/ros-archive-keyring.gpg
ros_fingerprint=C1CF6E31E6BADE8868B172B4F42ED6FBAB17C654
if { [ "$profile" = ros ] || [ "$profile" = ros-deb ]; } &&
   ! grep -rqsE '^[^#]*packages\.ros\.org/ros2' /etc/apt/sources.list /etc/apt/sources.list.d/; then
    apt-get update
    apt-get install -y --no-install-recommends curl ca-certificates gnupg
    tmp=$(mktemp)
    curl -fsSL https://raw.githubusercontent.com/ros/rosdistro/master/ros.key -o "$tmp"
    # Refuse anything but exactly the ROS archive key (one primary key, its fingerprint).
    primaries=$(gpg --show-keys --with-colons "$tmp" | awk -F: '$1 == "pub" { want = 1; next } want && $1 == "fpr" { print $10; want = 0 }')
    if [ "$primaries" != "$ros_fingerprint" ]; then
        rm -f "$tmp"
        echo "setup_linux.sh: the downloaded ROS key is not $ros_fingerprint" >&2
        exit 1
    fi
    gpg --dearmor --yes -o "$ros_key" "$tmp"
    rm -f "$tmp"
    codename=$(. /etc/os-release && echo "$VERSION_CODENAME")
    cat > /etc/apt/sources.list.d/ros2.sources <<EOF
Types: deb
URIs: http://packages.ros.org/ros2/ubuntu
Suites: $codename
Components: main
Signed-By: $ros_key
EOF
    echo "setup_linux.sh: added the ROS 2 apt repository for $codename"
fi

if [ -n "$missing" ]; then
    apt-get update
    # shellcheck disable=SC2086 # word splitting of the package list is intended
    apt-get install -y --no-install-recommends $missing
    echo "setup_linux.sh: installed:$missing"
fi

if [ "$profile" = arm ] && ! arm_toolchain_ok; then
    host_arch=$(uname -m)
    case "$host_arch" in
        x86_64)
            arm_arch=x86_64
            arm_sha256=8f6903f8ceb084d9227b9ef991490413014d991874a1e34074443c2a72b14dbd
            ;;
        aarch64|arm64)
            arm_arch=aarch64
            arm_sha256=2d465847eb1d05f876270494f51034de9ace9abe87a4222d079f3360240184d3
            ;;
        *)
            echo "setup_linux.sh: unsupported architecture '$host_arch' for Arm GNU Toolchain" >&2
            exit 2
            ;;
    esac
    arm_url="https://armkeil.blob.core.windows.net/developer/Files/downloads/gnu/$arm_version/binrel/arm-gnu-toolchain-$arm_version-$arm_arch-arm-none-eabi.tar.xz"
    arm_tmp=$(mktemp)
    arm_stage=$(mktemp -d /opt/arm-gnu-toolchain-stage.XXXXXX)
    trap 'rm -rf "$arm_tmp" "$arm_stage"' EXIT
    curl -fsSL "$arm_url" -o "$arm_tmp"
    printf '%s  %s\n' "$arm_sha256" "$arm_tmp" | sha256sum -c -
    tar -xJf "$arm_tmp" -C "$arm_stage" --strip-components=1
    rm -f "$arm_tmp"
    rm -rf "$arm_dir"
    mv "$arm_stage" "$arm_dir"
    trap - EXIT
    if ! arm_toolchain_ok; then
        echo "setup_linux.sh: installed Arm toolchain at $arm_dir is not GCC $arm_gcc_version" >&2
        exit 1
    fi
    echo "setup_linux.sh: installed Arm GNU Toolchain $arm_version at $arm_dir"
fi

if [ "$profile" = guide ] && { ! command -v node >/dev/null 2>&1 || ! command -v npm >/dev/null 2>&1; }; then
    echo "setup_linux.sh: note: guide builds also need Node.js 22 (node/npm) and 'npm --prefix guide ci'"
fi
