### Link Library Demo

A small library (`linklib.c`, `linklib.h`) for sending data between calculators
over USB, and a demo program (`main.c`) that uses it. Both calculators run the
same program. The one with the USB OTG adapter is the host.

To use the library in your own program:

1. Copy `linklib.c` and `linklib.h` into its `src` directory.
2. Add `-DLINKLIB_KEY="\"<unique string>\""` to the `CFLAGS` in its makefile.
   Calculators only connect when their keys are the same, so a unique key keeps
   other programs out. Without one, the compiler warns, and the key is the time
   of the build: only copies of the same build can connect.
3. Queue transfers with `link_QueueRead()` and `link_QueueWrite()`, and call
   `link_Poll()` regularly: transfers only make progress in there.

There is no start or stop function: the library starts before `main()` and stops
after it. For the basics of USB, start with the `host_echo` and `device_echo`
examples.
