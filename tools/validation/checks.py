"""Check registry, input pathspecs, and check selection."""
from . import config, plans

VALIDATE_INPUTS = ('tools/validate.py', 'tools/validation')

# Per-check input pathspecs so unchanged subsystems reuse their last pass.
AUX_MOTOR_INPUTS = (
    'firmware/components/cascade', 'firmware/components/pid', 'firmware/components/velocity_estimator',
)
HOST_COMMON_INPUTS = (
    'host/superbuild', 'host/cmake', 'host/libdrivelink', 'host/config_yaml', 'host/vdev', 'host/cli', 'host/test',
    'protocol', 'hwcaps', 'firmware/components', 'aux_controller/common', 'firmware/test/uart_comm/protocol.py',
    'firmware/test/native/third_party/doctest', 'cmake', 'VERSION', 'LICENSE', 'NOTICE', *VALIDATE_INPUTS,
)
FW_PROJECT_INPUTS = (
    config.FW_S3, 'firmware/components', 'firmware/platforms/esp_idf', 'protocol', 'hwcaps',
    'cmake/DriveLinkVersion.cmake', 'tools/stamp_app_descriptor.py', 'VERSION', *VALIDATE_INPUTS,
)
FW_APP_INPUTS = (*FW_PROJECT_INPUTS, f':(exclude){config.FW_S3}/notices')

CHECKS = [
    config.Check('gen', 'generated files and Theme, generator tests, Python frame reference',
                 plans.plan_gen, reads_docs=True),
    config.Check('hil-unit', 'hardware-free bench library, pytest harness and runner tests',
                 plans.plan_hil_unit,
                 inputs=('host/test', 'tools/hil.py', 'tools/bench_fw.py', 'tools/wsl_serial.py',
                         'tools/tests/hil', 'tools/tests/test_bench_fw.py', 'tools/tests/test_wsl_serial.py',
                         *VALIDATE_INPUTS, 'docs/bench.example.toml',
                         'firmware/test/uart_comm', f'{config.FW_S3}/partitions.csv', 'protocol',
                         # the inventory test reads the S3 board's generated pin table
                         'hwcaps/defs/boards')),
    config.Check('guide', 'user guide build, search, links and unit tests', plans.plan_guide, reads_docs=True,
                 inputs=('guide', 'protocol/defs', 'tools/gen', 'tools/guide.py', 'tools/version.py',
                         'tools/setup_linux.sh', *VALIDATE_INPUTS, 'host/gui/theme', 'packaging/apt',
                         'VERSION', 'LICENSE', 'NOTICE')),
    config.Check('native', 'native unit tests (firmware/test/native)', plans.plan_native,
                 inputs=('firmware/test/native', 'firmware/components', 'firmware/platforms/stm32',
                         'protocol', 'hwcaps', 'aux_controller/common', 'aux_controller/test/support',
                         'tools/gen', 'tools/hwcaps', 'tools/setup_linux.sh', *VALIDATE_INPUTS)),
    config.Check('aux-native', 'aux firmware native tests (aux_controller/test/native)', plans.plan_aux_native,
                 inputs=('aux_controller', 'protocol', 'firmware/test/native/third_party/doctest',
                         *AUX_MOTOR_INPUTS,
                         'hwcaps', 'tools/hwcaps',
                         'cmake/DriveLinkVersion.cmake', 'VERSION', 'tools/setup_linux.sh', *VALIDATE_INPUTS)),
    config.Check('host-win', 'host build and tests, Qt MinGW', plans.plan_host_win, windows_only=True,
                 inputs=('host', ':(exclude)host/ros', ':(exclude)host/agent', 'protocol', 'hwcaps',
                         'firmware/components', 'aux_controller/common', 'firmware/test/uart_comm/protocol.py',
                         'firmware/test/native/third_party/doctest',
                         'cmake', 'VERSION', 'LICENSE', 'NOTICE', 'tools/setup_windows.py', *VALIDATE_INPUTS)),
    config.Check('installer', 'Release staging, self-contained smoke and Inno Setup installer',
                 plans.plan_installer, windows_only=True,
                 inputs=('host', ':(exclude)host/ros', ':(exclude)host/agent', ':(exclude)host/test',
                         'protocol', 'hwcaps', 'firmware/components', 'aux_controller/common', 'cmake',
                         'VERSION', 'LICENSE', 'NOTICE',
                         'tools/package_win.py', 'tools/package_common.py', 'tools/setup_windows.py',
                         'tools/version.py', *VALIDATE_INPUTS)),
    config.Check('host-linux', 'host build and tests, Linux (through WSL on Windows)', plans.plan_host_linux,
                 inputs=('host', ':(exclude)host/ros', 'protocol', 'hwcaps', 'firmware/components',
                         'aux_controller/common', 'firmware/test/uart_comm/protocol.py',
                         'firmware/test/native/third_party/doctest',
                         'cmake', 'VERSION', 'LICENSE', 'NOTICE', 'tools/setup_linux.sh', *VALIDATE_INPUTS),
                 locks=('linux-deps',)),
    config.Check('agent', 'agent build, unit and integration tests (through WSL on Windows)', plans.plan_agent,
                 inputs=(*HOST_COMMON_INPUTS, 'host/agent', 'tools/setup_linux.sh'),
                 locks=('linux-deps',)),
    config.Check('deb', 'Linux release, staged smoke and the .deb packages (through WSL on Windows)', plans.plan_deb,
                 inputs=('host', ':(exclude)host/ros', ':(exclude)host/test', 'protocol', 'hwcaps',
                         'firmware/components', 'aux_controller/common', 'cmake', 'VERSION', 'LICENSE', 'NOTICE',
                         'tools/package_linux.py', 'tools/package_common.py', 'tools/version.py',
                         'tools/setup_linux.sh', *VALIDATE_INPUTS),
                 locks=('linux-deps',), artifacts_dir='build/deb', artifacts_glob='*.deb'),
    config.Check('apt-repo', 'apt repository from the .deb packages, checked by apt (through WSL on Windows)',
                 plans.plan_apt_repo,
                 inputs=('host', ':(exclude)host/ros', ':(exclude)host/test', 'protocol', 'hwcaps',
                         'firmware/components', 'aux_controller/common', 'cmake', 'VERSION', 'LICENSE', 'NOTICE',
                         'packaging/apt', 'tools/package_linux.py', 'tools/package_common.py', 'tools/apt_repo.py',
                         'tools/version.py', 'tools/setup_linux.sh', *VALIDATE_INPUTS),
                 after=('deb',)),
    config.Check('ros', 'drivelink_hardware: colcon build and tests on ROS 2 (Lyrical through WSL on Windows)',
                 plans.plan_ros,
                 inputs=(*HOST_COMMON_INPUTS, 'host/agent', 'host/ros',
                         'tools/ros_check.sh', 'tools/ros.Dockerfile', 'tools/setup_linux.sh', 'tools/version.py'),
                 locks=('linux-deps',)),
    config.Check('ros-jazzy', 'drivelink_hardware: the ros check on ROS 2 Jazzy in Docker (ros:jazzy)',
                 plans.plan_ros_jazzy,
                 inputs=(*HOST_COMMON_INPUTS, 'host/agent', 'host/ros',
                         'tools/ros_check.sh', 'tools/ros.Dockerfile', 'tools/setup_linux.sh', 'tools/version.py'),
                 locks=('docker-ros-jazzy',)),
    config.Check('ros-deb', 'Bloom Debian packages for Jazzy and Lyrical in Docker', plans.plan_ros_deb,
                 inputs=('protocol', 'hwcaps', 'host/libdrivelink', 'host/ros', 'host/cmake/Dependencies.cmake',
                         'host/notices', 'cmake/DriveLinkVersion.cmake', 'VERSION', 'LICENSE', 'NOTICE',
                         'tools/package_ros.py', 'tools/ros_packages.py', 'tools/package_linux.py',
                         'tools/package_common.py', 'tools/apt_repo.py', 'tools/version.py',
                         'tools/setup_linux.sh', 'tools/ros.Dockerfile', *VALIDATE_INPUTS),
                 artifacts_dir='build/ros-debs', artifacts_glob='**/*.deb'),
    config.Check('ros-deb-install', 'install the signed ROS packages and run the packaged launch in Docker',
                 plans.plan_ros_deb_install,
                 inputs=('host', 'protocol', 'hwcaps', 'firmware/components', 'aux_controller/common', 'cmake',
                         'VERSION', 'LICENSE', 'NOTICE', 'packaging/apt',
                         'tools/package_linux.py', 'tools/package_ros.py', 'tools/ros_packages.py',
                         'tools/package_common.py', 'tools/apt_repo.py', 'tools/version.py',
                         'tools/setup_linux.sh', 'tools/ros.Dockerfile', *VALIDATE_INPUTS),
                 after=('deb', 'ros-deb'),
                 locks=('docker-ros-jazzy',)),
    # Each IDF app is built from inside its directory, so every relative path
    # (build dir, sdkconfig, defaults files) resolves against the app.
    config.Check('fw-s3', 'ESP32-S3 firmware build, zero warnings', plans.idf_build(config.FW_S3),
                 build_dir=config.ROOT / config.FW_S3 / 'build', inputs=FW_APP_INPUTS,
                 locks=(f'{config.FW_S3}/build',)),
    config.Check('fw-nolog', 'firmware build with console logs off, zero warnings',
                 plans.idf_build(config.FW_S3, *plans.NOLOG),
                 build_dir=config.ROOT / config.FW_S3 / 'build_variant', inputs=FW_APP_INPUTS),
    config.Check('fw-s3-hil-app', 'ESP32-S3 HIL test app build, zero warnings',
                 plans.idf_build('firmware/test/uart_comm'),
                 build_dir=config.ROOT / 'firmware/test/uart_comm/build',
                 inputs=('firmware/test/uart_comm', 'firmware/components', 'protocol',
                         'firmware/platforms/esp_idf/uart_comm', 'firmware/platforms/esp_idf/rtos_util',
                         'firmware/platforms/esp_idf/core_os/src/clock.cpp',
                         'cmake/DriveLinkVersion.cmake', 'VERSION', *VALIDATE_INPUTS)),
    config.Check('aux-s3', 'ESP32-S3 aux target builds (SPI and I2C board), zero warnings', plans.plan_aux_s3,
                 build_dir=config.ROOT / 'aux_controller/targets/esp32s3/build',
                 inputs=('aux_controller/targets/esp32s3', 'aux_controller/common', 'protocol', *AUX_MOTOR_INPUTS,
                         'firmware/platforms/esp_idf/motor_hal', 'firmware/platforms/esp_idf/rotary_encoder_hal',
                         'firmware/platforms/esp_idf/servo_hal', 'firmware/components/rtos_util',
                         'firmware/components/core_os/backend/freertos', 'firmware/platforms/esp_idf/rtos_util',
                         'firmware/components/core_os/include/core_os/clock.hpp',
                         'firmware/platforms/esp_idf/core_os/src/clock.cpp',
                         'cmake/DriveLinkVersion.cmake', 'VERSION', *VALIDATE_INPUTS)),
    config.Check('fw-s3-package', 'ESP32-S3 release package (merged image, parts, OTA app, notices)',
                 plans.plan_fw_package,
                 inputs=(*FW_PROJECT_INPUTS, 'LICENSE', 'NOTICE', 'tools/package_fw.py',
                         'tools/package_common.py', 'tools/version.py'),
                 locks=(f'{config.FW_S3}/build',)),
    config.Check('fw-h723', 'STM32H723 loader and firmware builds, zero warnings',
                 plans.plan_fw_h723,
                 build_dir=config.ROOT / config.FW_H723 / 'build',
                 inputs=(config.FW_H723, f':(exclude){config.FW_H723}/notices', 'firmware/platforms/stm32',
                         'vendor', 'hwcaps', 'cmake', 'VERSION', 'tools/setup_linux.sh', *VALIDATE_INPUTS)),
]


def check_pathspec(check):
    """The git pathspecs of the files a check covers (as `fingerprint` hashes them)."""
    roots = list(check.inputs) if check.inputs is not None else ['.']
    return [*roots, *(f':(exclude){path}' for path in config.NOT_CODE),
            *([] if check.reads_docs else config.DOCS)]


def select(mode, only, skip, windows=None):
    """The names to run, in order, and the names left out of a full run."""
    if windows is None:
        windows = config.WINDOWS
    here = [c.name for c in CHECKS if windows or not c.windows_only]
    unknown = [name for name in [*(only or []), *(skip or [])] if name not in here]
    if unknown:
        raise SystemExit(f"unknown check on this OS: {', '.join(unknown)} (have: {', '.join(here)})")
    quick = ['gen', 'hil-unit', 'native', 'aux-native', *(['host-win'] if windows else ['host-linux', 'agent'])]
    wanted = only or (quick if mode == 'quick' else here)
    chosen = [name for name in here if name in wanted and name not in (skip or [])]
    return chosen, [name for name in here if name not in chosen]
