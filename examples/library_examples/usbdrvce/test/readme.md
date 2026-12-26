### USB Test Demo

A debugging program for the USB API, not a starting point: see `host_echo` and
`device_echo` for that.

It prints the events that the library reports, with the current frame number and
cycle counter in the top row.

* **As host:** it configures a flash drive or a calculator that is plugged in,
  sends it a first command, and prints the answers as hexadecimal bytes.
* **As device:** it uses the calculator's default descriptors, sends 512 bytes of
  text to the host, and prints the end of everything that it receives.

Press any key to quit. The last line is the error code, where 0 means none.
