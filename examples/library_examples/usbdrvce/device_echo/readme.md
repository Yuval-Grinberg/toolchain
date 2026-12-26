### USB Device Echo Demo

The calculator as USB device: whatever the host sends to it, it sends back, up
to 64 bytes at a time. A good first example to read. The `usbdrvce`
documentation explains it step by step.

Plug the calculator into another calculator that runs the `host_echo` example,
or into a computer. Press [clear] to quit.

This example was tested on a TI-84 Plus CE (OS 5.8.1) plugged into a Linux
computer. The link to a second calculator was not tested.

#### Trying it from a computer

Install [Python](https://www.python.org) and
[PyUSB](https://github.com/pyusb/pyusb), start the example, plug the calculator
in, and run this script:

```python
import usb.core

device = usb.core.find(idVendor=0x1234, idProduct=0xDE0C)
if device is None:
    raise SystemExit("not found: is the example running?")
device.set_configuration()
device.write(0x02, b"Hello, calculator!")
print(bytes(device.read(0x81, 64)))
```

On Linux you may need to run it as root. On Windows, the device first needs the
WinUSB driver, which [Zadig](https://zadig.akeo.ie) can install.

The vendor and product IDs in this example are made up. Do not release a program
that uses them.
