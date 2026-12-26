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

.. contents:: :local:
   :depth: 3

Getting started
---------------

First decide which end of the cable the calculator is, because the two roles are programmed differently:

- **Host:** the calculator uses another device, such as a flash drive or a keyboard. It needs a USB OTG adapter. Start with `Your first host program`_.
- **Device:** the calculator is plugged into a computer, and a program there talks to it. Start with `Your first device program`_.

For a flash drive or a serial adapter, use :code:`msddrvce` or :code:`srldrvce` instead: they are built on this library and do the work below for you.

The two programs below are complete examples of the toolchain, in :code:`examples/library_examples/usbdrvce`.
They are written to talk to each other, and :code:`device_echo` can also be tried with a computer: its readme has a short Python script for that.

====================  ==============================================================
Example               What it is for
====================  ==============================================================
:code:`host_echo`     The place to start as host: find a device, configure it, exchange data
:code:`device_echo`   The place to start as device: descriptors, and answering the host
:code:`timer`         Timers that repeat, with your own data attached
:code:`device_tree`   Listing every connected device, including those behind hubs
:code:`link_library`  A small library that links two calculators, with either one as host
:code:`test`          A debugging program that prints every event; not a starting point
====================  ==============================================================

Your first host program
^^^^^^^^^^^^^^^^^^^^^^^

A host program goes through these steps:

1. :code:`usb_Init()` starts the library.
2. The program calls :code:`usb_HandleEvents()` in a loop. When a device is plugged in, the event callback gets :code:`USB_DEVICE_CONNECTED_EVENT` and resets the device.
3. When :code:`USB_DEVICE_ENABLED_EVENT` arrives, the device can be used. The program reads its descriptors to see what it is, and selects a configuration.
4. The program transfers data through the endpoints of that configuration.
5. :code:`usb_Cleanup()` gives USB back to the OS. Always call it before the program ends, even if :code:`usb_Init()` failed.

**Events.** The callback resets a new device, and remembers it once it is enabled:

.. literalinclude:: ../../examples/library_examples/usbdrvce/host_echo/src/main.c
    :language: c
    :start-after: /* [events] */
    :end-before: /* [events end] */

**Configuration.** Check what the device is, then configure it.
Only then do its endpoints exist, except for the control endpoint 0:

.. literalinclude:: ../../examples/library_examples/usbdrvce/host_echo/src/main.c
    :language: c
    :start-after: /* [configure] */
    :end-before: /* [configure end] */

**Transfers.** The blocking functions are the simplest: they return when the transfer is done.

.. literalinclude:: ../../examples/library_examples/usbdrvce/host_echo/src/main.c
    :language: c
    :start-after: /* [transfers] */
    :end-before: /* [transfers end] */

**Main loop.** The device can be unplugged at any moment, even in the middle of a transfer.
:code:`usb_RefDevice()` keeps its handle valid until the program is done with it:

.. literalinclude:: ../../examples/library_examples/usbdrvce/host_echo/src/main.c
    :language: c
    :start-after: /* [main] */
    :end-before: /* [main end] */

Your first device program
^^^^^^^^^^^^^^^^^^^^^^^^^

As a device, the calculator does not start anything itself: the host asks, and the program answers.

1. The program describes itself with descriptors, and passes them to :code:`usb_Init()`.
2. The host reads them and selects a configuration. The library answers those requests, and the callback gets :code:`USB_HOST_CONFIGURE_EVENT`.
3. The program queues transfers on its endpoints. They complete when the host sends or asks for data.
4. :code:`usb_Cleanup()` gives USB back to the OS.

**Descriptors.** These must be in RAM, and endpoint numbers must be 1 to 4:

.. literalinclude:: ../../examples/library_examples/usbdrvce/device_echo/src/main.c
    :language: c
    :start-after: /* [descriptors] */
    :end-before: /* [descriptors end] */

**Events.** Start when the host selects the configuration, each time it does:

.. literalinclude:: ../../examples/library_examples/usbdrvce/device_echo/src/main.c
    :language: c
    :start-after: /* [events] */
    :end-before: /* [events end] */

**Transfers.** Each callback queues the next transfer, so the echo keeps itself going:

.. literalinclude:: ../../examples/library_examples/usbdrvce/device_echo/src/main.c
    :language: c
    :start-after: /* [transfers] */
    :end-before: /* [transfers end] */

**Main loop.** Everything happens inside :code:`usb_HandleEvents()`:

.. literalinclude:: ../../examples/library_examples/usbdrvce/device_echo/src/main.c
    :language: c
    :start-after: /* [main] */
    :end-before: /* [main end] */

Directions are always named from the host's side: the calculator as a device receives on OUT endpoints and sends on IN endpoints.

Troubleshooting
---------------

.. list-table::
   :header-rows: 1
   :widths: 35 65

   * - What you see
     - What to check
   * - Nothing happens when a device is plugged in
     - The program must keep calling :code:`usb_HandleEvents()`, see `Polling, not interrupts`_. As host, it also needs an OTG adapter, and must reset the device when :code:`USB_DEVICE_CONNECTED_EVENT` arrives.
   * - :code:`USB_ERROR_SYSTEM`
     - :code:`usb_Init()` was not called or :code:`usb_Cleanup()` already was, or the program enabled timer 3 interrupts.
   * - :code:`USB_ERROR_INVALID_PARAM` from a transfer
     - The endpoint is probably :code:`NULL`: :code:`usb_GetDeviceEndpoint()` found none with that address. Did :code:`usb_SetConfiguration()` succeed, and does the address include :code:`USB_DEVICE_TO_HOST` for an IN endpoint?
   * - :code:`USB_ERROR_NO_MEMORY`
     - Too many transfers are queued at once, or the init flags give the library too little, see `Memory`_.
   * - A blocking transfer never returns
     - The other side has nothing to send, or does not take the data. The library waits for that without a limit. :code:`retries` of 0 also repeats errors for ever, see `Transfers and retries`_. If the program must stay responsive, use :code:`usb_ScheduleTransfer()`.
   * - As device, transfers are cancelled right after they are queued
     - The host selected the configuration again. Queue them again on the next :code:`USB_HOST_CONFIGURE_EVENT`, see `Events`_.
   * - As device, an endpoint never gets its data
     - Its number must be 1 to 4, see `Device role endpoint numbers`_.

:code:`usb_error_t` in the `API Documentation`_ explains every error value.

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
In the device role the calculator always runs at full speed: :code:`usb_Init()` forces it, as the TI OS does.
The hardware cannot do high speed: in a test with the force cleared, a PC's high-speed port could not enable the calculator at all, and it did not fall back to full speed.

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

Device role endpoint numbers
^^^^^^^^^^^^^^^^^^^^^^^^^^^^

In the descriptors given to :code:`usb_Init()`, number the endpoints 1 to 4 (addresses 0x01 to 0x04 and 0x81 to 0x84).
Higher numbers are not supported, and the library does not reject them.
This only concerns the calculator as a device: as host, it can use any endpoint number of the attached device.

**Cause.** The controller has four endpoint FIFOs, the buffers that packets pass through, and registers for endpoints 1 to 8 only.
When the host selects a configuration with more than two endpoints, the library gives endpoint *n* FIFO *n* - 1, so endpoints 5 and up have none.
It still computes their register addresses from the endpoint number, without a range check, and so writes to registers that belong to something else.
The controller itself starts with endpoints 5 to 8 pointing at endpoint 4's FIFO.

**What happens.** The library reports no error when the device is configured: the host's SET_CONFIGURATION succeeds, :code:`USB_HOST_CONFIGURE_EVENT` arrives, :code:`usb_GetDeviceEndpoint()` returns the endpoint, and transfers can be scheduled on it.
Then, depending on the number:

.. list-table::
   :header-rows: 1
   :widths: 15 85

   * - Endpoint
     - Effect
   * - 5 to 8, more than two endpoints
     - The program's transfers never complete: :code:`usb_Transfer()` blocks until the host resets or reconfigures the calculator, or the cable is unplugged.
       The host may not notice. A packet it sends is accepted into endpoint 4's FIFO: it is lost, or delivered to OUT endpoint 4 if the program uses that. A read returns the data of IN endpoint 4, if the program uses that.
       Endpoint *n* also sets the transfer type of FIFO *n* - 5, which belongs to endpoint *n* - 4, if that endpoint comes earlier in the descriptors.
   * - 5 to 8, one or two endpoints
     - These work, because the library then assigns FIFOs in descriptor order. Adding a third endpoint breaks them.
   * - 9 to 15, any number of endpoints
     - The controller does not answer the host, whose transfers fail at once. The program's transfers never complete, or with one or two endpoints, IN transfers can complete although the host gets nothing.
       Other endpoints can stop working too. For example, OUT 11 leaves endpoints 1 and 2 without a FIFO: they send nothing, and packets the host sends to them are accepted and lost. IN 9 as one of two endpoints does the same to the other one.
       IN endpoint *n* also overwrites the maximum packet size of OUT endpoint *n* - 8.

Selecting a configuration that only uses endpoints 1 to 4 makes those work again.

This was tested on a TI-84 Plus CE with OS 5.8.1, as a full-speed device on a Linux PC (:code:`epnum` and :code:`epnum-high` in :code:`test/usbdrvce`).
If a device that enumerates correctly never completes a transfer, or gets another endpoint's data, check its endpoint numbers first.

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
The PC sends (OUT) and reads (IN) bulk data; the calculator queues 4 KiB transfers and waits for each in a loop that calls :code:`usb_HandleEvents()` and times every call:

=================================================================================  ========  ==========
What                                                                               OUT       IN
=================================================================================  ========  ==========
256 KiB each way                                                                   588 KB/s  863 KB/s
256 KiB each way, the loop only calling :code:`usb_HandleEvents()`                 593 KB/s  930 KB/s
4 MiB each way                                                                     598 KB/s  874 KB/s
4 MiB each way, the program working between :code:`usb_HandleEvents()` calls       559 KB/s  795 KB/s
320x240 frames, 8 bits a pixel (76,800 bytes each)                                 12.1 fps  13.8 fps
=================================================================================  ========  ==========

The library is polled: it moves data only inside :code:`usb_HandleEvents()`.
One call moves every packet that is ready, in both directions, and keeps going while the host keeps sending, but starts no new work about 1 ms after it began (an OUT chain already running ends within about 0.5 ms more), so the program gets the CPU back.
Within a transfer, IN runs at the bus's rate (18 packets a frame on the PC tested) and OUT close to it; the gaps between 4 KiB transfers, where the program checks and refills its buffers, set the figures above.
A program that does its own work between calls keeps most of the stream (91 to 94 % of the rate without it, fourth row), but gets only 6 to 10 % of the work it does when idle: while data flows, each call takes up to about 1 ms.
A program that needs more of the CPU while streaming can call less often; the rate then drops with the calls.
Any time between calls stops the stream for that long: in CEmu, 2.6 ms of work between calls broke a stream.

Two endpoints or fewer in a configuration get two-block FIFOs, which let the controller take the next packet while the library moves the last one; configurations with more endpoints get one block each (see :code:`USB_HOST_CONFIGURE_EVENT`). The figures above are for two endpoints.

Testing
-------

The library has a runtime test suite in :code:`test/usbdrvce` of the toolchain's repository.
It runs each test program in CEmu against scripted USB devices and hosts, and can also run on a real calculator.
Its :code:`README.md` describes how to run it.

API Documentation
-----------------

.. doxygenfile:: usbdrvce.h
   :project: CE C/C++ Toolchain
