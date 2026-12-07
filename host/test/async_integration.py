"""Run the production async consumer on a fresh real-core vdev."""
import argparse
import subprocess

from bench import Vdev


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--probe', required=True)
    parser.add_argument('--vdev', required=True)
    args = parser.parse_args()
    with Vdev(args.vdev) as vdev:
        subprocess.run([args.probe, vdev.endpoint], check=True, timeout=35)


if __name__ == '__main__':
    main()
