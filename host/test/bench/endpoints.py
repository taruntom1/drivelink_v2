"""Normalize endpoints and find a USB serial adapter by its serial number."""


def as_endpoint(port_or_endpoint):
    return port_or_endpoint if '://' in port_or_endpoint else f'serial://{port_or_endpoint}'


def is_serial(endpoint):
    return endpoint.startswith('serial://')


def is_vdev(info):
    return info['firmware_version'].endswith('-vdev')


def find_port(usb_serial):
    from serial.tools.list_ports import comports

    matches = [port.device for port in comports() if port.serial_number == usb_serial]
    if len(matches) > 1:
        raise AssertionError(('USB serial number matches multiple ports', usb_serial, matches))
    return matches[0] if matches else None
