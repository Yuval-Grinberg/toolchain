.. _srldrvce_h:

srldrvce.h
==========

.. code-block:: c

    #include <srldrvce.h>

The :code:`srldrvce` library adds support for reading and writing serial devices in host mode, as well as emulating a serial device in device mode.
This library is built on top of the :code:`usbdrvce` library - data that is not serial in nature, such as pictures, video, and audio, may be more suited to using the :code:`usbdrvce` library directly.

Currently this library is a work in progress, so some functionality may not behave as expected.
This means that future library versions may create backward-incompatible changes - however, the likelihood of this is rather low as long as you use the library in a reasonable manner.

.. tip::

    Be sure to look at the provided examples for guidance on how to use this library correctly.
    Hopefully in the future this page will include more documentation as the library becomes more complete.

.. contents:: :local:
   :depth: 3

Known issues
------------

These are known library behaviours. Until the library changes, write your program to handle them:

* After a serial device is unplugged, :code:`srl_Read` and :code:`srl_Write` return 249, not :code:`SRL_ERROR_DEVICE_DISCONNECTED` (-7).
  The error is stored as one byte of a larger field, so a check for a negative result misses it, and 249 looks like a byte count.
  Detect the disconnect with :code:`USB_DEVICE_DISCONNECTED_EVENT` in your USB event handler, and stop using the device (call :code:`srl_Close`) there.
* When a device is unplugged while it is open, the :code:`usb_HandleEvents` call that processes the unplug can return a non-zero value that is not a :code:`usb_error_t`.
  The library's internal transfer callbacks return their result in the wrong register.
  The :code:`USB_DEVICE_DISCONNECTED_EVENT` is still delivered, so handle the disconnect there, not through this return value.

API Documentation
-----------------

.. doxygenfile:: srldrvce.h
   :project: CE C/C++ Toolchain
