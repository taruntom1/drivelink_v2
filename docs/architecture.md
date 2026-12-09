# DriveLink architecture

The ESP32-S3 owns the control loops, hardware and saved configuration. The host discovers the device's module and item descriptors at connect time. A new module implements its behavior in firmware and declares its interface in YAML. The generic host can then discover, read and control it through the existing services. [Firmware components](../firmware/README.md) · [Adding a module](adding-a-module.md)

```mermaid
flowchart LR
    ESP["ESP32-S3 core and modules"]
    Local["Direct GUI or CLI"]
    Agent["Linux agent"]
    Remote["Remote GUI or CLI"]
    ROS["ROS 2 hardware plugin"]
    Local <-->|"Serial"| ESP
    Agent <-->|"Serial"| ESP
    Remote <-->|"TCP"| Agent
    ROS <-->|"TCP"| Agent
```

- The **firmware core** owns layout, loop scheduling, safety and services such as groups, capture and test generation. The virtual device uses the same core with native platform backends and mock modules, so host workflows can run without a physical device. [Core](../firmware/components/core/README.md) · [Virtual device](../host/vdev/README.md)
- **libdrivelink** owns connections, request execution, typed services and discovered snapshots. The CLI formats their results, and the GUI uses them for device setup, monitoring and tuning. On a direct bench link the application opens serial itself. [Library](../host/libdrivelink/README.md) · [CLI](../host/cli/README.md) · [GUI](../host/gui/README.md)
- On the robot, the **agent** owns the device link so ROS and remote operator tools can share it. It arbitrates commands with a per-device lease, routes each client's groups and shares its device clock model. A ROS restart leaves the agent available to other clients. [Agent](../host/agent/README.md) · [Agent protocol](protocol/agent.md)
- The **ROS 2 hardware plugin** connects through the agent. It maps device instances to joints and sensors and keeps session I/O outside the real-time update loop. The bring-up package supplies the robot launch and controller configuration. [Hardware plugin](../host/ros/drivelink_hardware/README.md) · [Bring-up](../host/ros/drivelink_bringup/README.md)

See the [wire specifications](protocol/) for messages and device contracts, the [hardware checklist](../plans/hardware-checklist.md) for pending verification, and the [plan archive](../plans/archive/) for design decisions and implementation history.
