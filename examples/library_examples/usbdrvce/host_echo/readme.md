### USB Host Echo Demo

The calculator as USB host: it waits for a device, checks that it is the one it
knows, configures it, sends two messages and checks that they come back.
A good first example to read. The `usbdrvce` documentation explains it step by
step.

You need a USB OTG adapter in this calculator, and a second calculator running
the `device_echo` example at the other end of the cable. Any other device gives
"Not an echo device". Press [clear] to quit.

This example was tested in the CEmu emulator only, not on a real calculator.
