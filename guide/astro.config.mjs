import { defineConfig } from 'astro/config';
import starlight from '@astrojs/starlight';

export default defineConfig({
  site: 'https://drivelinkorg.github.io',
  base: '/drivelink_v2',
  trailingSlash: 'always',
  integrations: [
    starlight({
      title: 'DriveLink',
      description:
        'ESP32-S3 motion control stack — self-describing firmware, desktop app, Linux agent, CLI, and ROS 2 integration.',
      logo: {
        src: './src/assets/drivelink-logo.svg',
        alt: 'DriveLink',
      },
      favicon: '/favicon.svg',
      social: [
        {
          icon: 'github',
          label: 'GitHub',
          href: 'https://github.com/drivelinkorg/drivelink_v2',
        },
      ],
      editLink: {
        baseUrl: 'https://github.com/drivelinkorg/drivelink_v2/edit/main/guide/',
      },
      customCss: [
        './src/styles/gui-tokens.css',
        './src/styles/custom.css',
      ],
      components: {
        Footer: './src/components/Footer.astro',
      },
      sidebar: [
        {
          label: 'Get DriveLink',
          items: [
            { label: 'Start here', slug: 'start' },
            { label: 'Downloads', slug: 'downloads' },
            { label: 'Install from apt', slug: 'apt' },
            { label: 'Flash in the browser', slug: 'flash' },
          ],
        },
        {
          label: 'Concepts',
          items: [
            { label: 'Firmware and serial', slug: 'concepts/firmware' },
            { label: 'Modules, instances, and loops', slug: 'concepts/modules' },
            { label: 'Actuators, encoders, and controllers', slug: 'concepts/control' },
            { label: 'IMU', slug: 'concepts/imu' },
            { label: 'Arming and faults', slug: 'concepts/safety' },
            { label: 'Saving and reverting', slug: 'concepts/saving' },
            { label: 'Agent, leases, and tokens', slug: 'concepts/agent' },
            { label: 'ROS 2 in five minutes', slug: 'concepts/ros' },
            { label: 'Wire protocol and self-description', slug: 'concepts/protocol' },
            { label: 'Glossary', slug: 'concepts/glossary' },
          ],
        },
        {
          label: 'PC Bench',
          items: [
            { label: 'Install the app', slug: 'pc/install' },
            { label: 'Connect and tour', slug: 'pc/connect' },
            { label: 'Wire the bench', slug: 'pc/wire' },
            { label: 'Build the layout', slug: 'pc/layout' },
            { label: 'Device settings', slug: 'pc/settings' },
            { label: 'Configure from a file', slug: 'pc/config' },
            { label: 'First spin', slug: 'pc/first-spin' },
            { label: 'Monitor', slug: 'pc/monitor' },
            { label: 'Tune and identify', slug: 'pc/tune' },
            { label: 'Add and calibrate the IMU', slug: 'pc/imu' },
            { label: 'Add and calibrate an RC servo', slug: 'pc/servo' },
            { label: 'Update firmware', slug: 'pc/update' },
          ],
        },
        {
          label: 'Pi Robot',
          items: [
            { label: 'Prepare the Raspberry Pi', slug: 'pi/prepare' },
            { label: 'Wire the Pi to the ESP', slug: 'pi/wire' },
            { label: 'Install the agent and add the device', slug: 'pi/agent' },
            { label: 'Connect the desktop app over the LAN', slug: 'pi/connect' },
            { label: 'Share the device safely', slug: 'pi/control' },
            { label: 'Upgrade or remove the agent', slug: 'pi/maintenance' },
          ],
        },
        {
          label: 'ROS 2 Robot',
          items: [
            { label: 'Install ROS 2 and DriveLink', slug: 'ros/install' },
            { label: 'Start the two-wheel example', slug: 'ros/example' },
            { label: 'Drive with the keyboard', slug: 'ros/drive' },
            { label: 'Describe your own robot', slug: 'ros/robot' },
            { label: 'Diagnose and recover the ROS drive', slug: 'ros/recover' },
          ],
        },
        {
          label: 'Reference',
          items: [
            { label: 'Reference build', slug: 'reference/bench' },
            { label: 'Module types and parameters', slug: 'reference/modules' },
            { label: 'Status, fault, and diagnostic codes', slug: 'reference/codes' },
            { label: 'Desktop app screens', slug: 'reference/gui' },
            { label: 'Agent configuration, service, and network', slug: 'reference/agent' },
            { label: 'ROS 2 hardware and launch reference', slug: 'reference/ros' },
            { label: 'CLI (drivelink-cli)', slug: 'reference/cli' },
            { label: 'Virtual device (drivelink-vdev)', slug: 'reference/vdev' },
            { label: 'Packages, versions, and limits', slug: 'reference/packages' },
          ],
        },
        {
          label: 'Support',
          items: [
            { label: 'Troubleshooting and FAQ', slug: 'troubleshooting' },
            { label: 'About DriveLink', slug: 'about' },
          ],
        },
      ],
    }),
  ],
});
