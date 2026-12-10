# DriveLink v2

DriveLink is a robot motion stack for the ESP32-S3. The firmware runs motor control and reads encoder and inertial sensor feedback in configurable loops. Over a serial link (UART), the device describes its modules, the values they expose, and the commands they accept. Host tools use those descriptions to discover and work with new module types.

To install a release and operate a device, start with the [user guide](https://drivelinkorg.github.io/drivelink_v2/). To build or test from source, start with the [development guide](docs/development.md).

**Hardware status.** Bare-board and partial BNO055 checks have run. The [hardware checklist](plans/hardware-checklist.md) tracks remaining motor, IMU, Pi and robot verification. The [hardware log](plans/hardware-log.md) records completed runs.

## Repository map

| Area | What lives there |
|---|---|
| [Firmware](firmware/README.md) | ESP-IDF 5.5.2 application, control loops, hardware drivers, and firmware tests. |
| [Shared protocol](protocol/README.md) | C++20 frame scanner and wire codecs, plus headers generated from the [protocol definitions](protocol/defs/). |
| [Host](host/README.md) | C++23 library, CLI, virtual device, desktop GUI, Linux agent, and ROS 2 integration. |
| [User guide](guide/CLAUDE.md) | Astro 5 + Starlight documentation site, inline SVG diagrams, components, and build checks. |
| [Wire specifications](docs/protocol/) | Message formats and device behavior. See [adding a module type](docs/adding-a-module.md) for the extension workflow. |
| [Tools](tools/) | Definition generation, guide build/check/combine, validation, packaging, and bench builds. |
| [Architecture](docs/architecture.md) | How the firmware, host and robot integrations fit together. |
| [Plans](plans/) | Pending hardware checks, the bench log and archived plans. |

## Validation

Before opening a pull request, run the checks for the areas it touches from the repository root, for example:

```bash
python tools/validate.py --only gen native fw-s3 fw-nolog
```

CI is the gate: on a pull request it runs the jobs the change touches (the `ci:full` label runs every job), and all of them must pass before a merge. Locally, `--only` and `quick` are for iterating; `python tools/validate.py full` runs every check but is never required. See [which checks to run](docs/development.md#checks-before-a-pr), the [validation matrix and prerequisites](docs/development.md#validation-toolsvalidatepy) and [repository rules](CLAUDE.md).

## Licence

DriveLink is licensed under the Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE). Contributions are accepted under the same licence.
