.. _usbdrvce_h:

usbdrvce.h
==========

.. code-block:: c

    #include <usbdrvce.h>

The :code:`usbdrvce` library is used for interacting with the USB peripheral in either host or device mode.

Currently this library is a work in progress, so some functionality may not behave as expected.
In particular, the following items are known to not work:

- Isochronous transfers

Because of these limitations, future library versions may create backward-incompatible changes - however, the likelihood of this is rather low as long as you use the library in a reasonable manner.

.. tip::

    Be sure to look at the provided examples for guidance on how to use this library correctly.
    Hopefully in the future this page will include more documentation as the library becomes more complete.

.. contents:: :local:
   :depth: 3

How the library works
---------------------

Polling, not interrupts
^^^^^^^^^^^^^^^^^^^^^^^

The library installs no interrupt handler.
Nothing happens until the program calls :code:`usb_HandleEvents()`, :code:`usb_WaitForEvents()`, :code:`usb_WaitForInterrupt()`, :code:`usb_PollTransfers()` or a blocking function such as :code:`usb_Transfer()`.
These check the USB controller's interrupt status, handle what changed, and call the program's callbacks from there.
So a program must keep calling one of them for as long as it uses USB: a device that is plugged in is only noticed, and a scheduled transfer only completes, during such a call.

The library takes over timer 2, and uses it to time its delays and its timers (:code:`usb_StartTimer()`).
Timer 3 interrupts must stay disabled while it is initialized; most functions then return :code:`USB_ERROR_SYSTEM`.

Events
^^^^^^

The callback given to :code:`usb_Init()` receives every event, with its :code:`usb_event_t` and its data:

- :code:`USB_ROLE_CHANGED_EVENT` once from within :code:`usb_Init()`, and again whenever a cable that changes the role is plugged in or out.
- Device events (:code:`USB_DEVICE_CONNECTED_EVENT`, :code:`USB_DEVICE_ENABLED_EVENT`, :code:`USB_DEVICE_DISCONNECTED_EVENT` and so on) for every device: the one on the calculator's port and those behind hubs.
- In the device role, :code:`USB_DEFAULT_SETUP_EVENT` for every setup packet from the host, and :code:`USB_HOST_CONFIGURE_EVENT` when the host selects a configuration. A host may select it more than once (a PC usually does); each time the endpoints are rebuilt, queued transfers end with :code:`USB_TRANSFER_CANCELLED | USB_TRANSFER_NO_DEVICE`, and earlier endpoint handles become invalid.
- The raw interrupt events (:code:`USB_DEVICE_INTERRUPT` onwards) for every enabled interrupt of their kind, in every build. :code:`USB_DEVICE_IDLE_INTERRUPT` and :code:`USB_B_SESSION_END_INTERRUPT` are never dispatched, because :code:`usb_Init()` leaves those interrupts disabled.

The callback returns :code:`USB_SUCCESS`, or :code:`USB_IGNORE`, which means the same, to go on; it must do so for every event it does not handle.
For :code:`USB_DEFAULT_SETUP_EVENT`, :code:`USB_IGNORE` instead means that the callback has answered the request itself.
Any other value stops event handling, and the function that called the callback returns that value.

Roles
^^^^^

The calculator is the USB **host** when a USB OTG adapter (or a cable with a micro-A plug) is in its port, and a USB **device** otherwise, for example when it is plugged into a computer.
:code:`usb_GetRole()` returns the current role.
As host, the calculator powers the bus, and enumerates the device on its port and any devices behind hubs: the program sees them connect, resets them with :code:`usb_ResetDevice()`, and configures them.
As device, it presents the descriptors given to :code:`usb_Init()` (TI's own ones by default); the host enumerates it.

Memory
^^^^^^

The library keeps all its state in fixed areas of RAM, chosen with the :code:`usb_init_flags_t` passed to :code:`usb_Init()`:

- Always: the OS's USB area, 0xD13FD8 to 0xD177B7.
- With :code:`USB_USE_C_HEAP`: 0xD10000 to 0xD13EFF, which by default is part of the program's bss and heap. Only use it if the program's makefile sets :code:`BSSHEAP_HIGH = 0xD10000`.
- With :code:`USB_USE_OS_HEAP`: the OS's application heap.

Devices, transfers and the like come from 32 byte blocks; endpoints from 64 byte blocks.
When none is left, the function that needed one returns :code:`USB_ERROR_NO_MEMORY`.
The Performance section below gives how many blocks each takes.

Transfers and retries
^^^^^^^^^^^^^^^^^^^^^

A blocking transfer (:code:`usb_Transfer()`, :code:`usb_ControlTransfer()` and the like) handles events while it waits, so callbacks can run during it.
Its :code:`retries` argument is the number of attempts in all: :code:`1` means no retry.
:code:`0` and :code:`USB_RETRY_FOREVER` both retry until the transfer succeeds, so a device that keeps failing makes the call wait for ever.
Only transaction errors are retried.

A scheduled transfer (:code:`usb_ScheduleTransfer()` and the like) returns at once, and its callback runs from a later call to :code:`usb_HandleEvents()`.
After a transaction error, the callback may return :code:`USB_IGNORE` to try again: a bulk or interrupt transfer goes on from where the device stopped accepting data, and a control transfer starts again from its setup packet.

Known limitations
-----------------

Isochronous transfers
^^^^^^^^^^^^^^^^^^^^^

Isochronous endpoints are not supported.
:code:`usb_SetConfiguration()` returns :code:`USB_ERROR_INVALID_PARAM` if the default setting (alternate setting 0) of an interface has one, so the other endpoints of that configuration cannot be used either.

Speed
^^^^^

:code:`usb_speed_t` describes full and low speed only.
In the device role the calculator always runs at full speed.

CPU speed
^^^^^^^^^

The library's delays assume that the CPU runs at 48 MHz, the default.
At 6 MHz they last 8 times as long: enumerating a device then takes more than 2 seconds instead of about 280 ms.

Blocking reset
^^^^^^^^^^^^^^

:code:`usb_ResetDevice()` on the device on the calculator's port blocks for about 265 ms, then returns; the :code:`USB_DEVICE_ENABLED_EVENT` follows from a later call to :code:`usb_HandleEvents()`.
Behind a hub, it returns at once.
:code:`usb_DisableDevice()` only works on the device on the calculator's port.

Device role standard requests
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

When :code:`USB_DEFAULT_SETUP_EVENT` returns :code:`USB_SUCCESS`, the library answers the standard requests that a device with one setting per interface needs, and STALLs the rest.
It does not answer GET_INTERFACE or SET_INTERFACE: a device with alternate settings must answer them in its callback.

Disabled frame list
^^^^^^^^^^^^^^^^^^^

With :code:`USB_INIT_FLSZ_0`, interrupt endpoints, and so hubs, cannot be used: :code:`usb_SetConfiguration()` of a configuration with an interrupt endpoint returns :code:`USB_ERROR_SCHEDULE_FULL`.

Hubs with more than 7 ports
^^^^^^^^^^^^^^^^^^^^^^^^^^^

Only hubs with 1 to 7 downstream ports are supported.
A hub with more ports is enabled and configured, but the library never monitors its ports: no device attached to it ever connects, and there is no event or error.
Multi-chip "10-port" hubs usually work, because each internal hub has at most 7 ports.

Performance
-----------

These figures come from the library's test suite, run in CEmu at 48 MHz unless stated otherwise.
Real hardware can differ, mostly in the time a device takes to answer.

.. include:: usbdrvce-perf.txt

Throughput with the calculator as a device, measured on a TI-84 Plus CE (OS 5.8.1) plugged into a PC's full-speed port, with this library (December 2026).
The PC sends (OUT) and reads (IN) bulk data in 4 KiB transfers on the calculator's side:

============================================================================  ========  ========
What                                                                          OUT       IN
============================================================================  ========  ========
256 KiB each way, the PC queueing the whole stream                            261 KB/s  310 KB/s
4 MiB each way                                                                260 KB/s  304 KB/s
4 MiB each way, the program working between :code:`usb_HandleEvents()` calls  164 KB/s  180 KB/s
320x240 frames, 8 bits a pixel (76,800 bytes each)                            4.2 fps   4.5 fps
============================================================================  ========  ========

In the device role the library moves one 64-byte packet per FIFO interrupt, from :code:`usb_HandleEvents()`, so the calculator sets the rate, not the PC: about a quarter of the bus.
A program that does its own work between calls (about 0.16 ms each time) still does 41 to 50 % of the work it does when idle, and the stream runs at 60 to 65 % of the rate without it (third row).
While streaming, call :code:`usb_HandleEvents()` at least every few hundred microseconds: in CEmu, 2.6 ms of work between calls broke a stream.

Testing
-------

The library has a runtime test suite in :code:`test/usbdrvce` of the toolchain's repository.
It runs each test program in CEmu against scripted USB devices and hosts, and can also run on a real calculator.
Its :code:`README.md` describes how to run it.

API Documentation
-----------------

.. doxygenfile:: usbdrvce.h
   :project: CE C/C++ Toolchain
