/**
 * @file
 * @author Jacob "jacobly" Young
 *
 * This is a library for interfacing with the calculator's USB port.  It is very
 * low-level, similar to libusb, with the intention that higher-level libraries
 * can be built on top of it.
 * @warning This library requires general-purpose timer 2 (including its match
 * registers and interrupt), so TIMER2 things from
 * \c tice.h can't be used between calls to usb_Init() and usb_Cleanup().
 * However, this library exposes a safe way to read the timer 2 counter, which
 * is setup to count up with the CPU clock via usb_GetCycleCounter() et al.
 * @warning If you enable timer 3 interrupts via the interrupt controller the OS
 * will try to do USB stuff and corrupt this library's data.  As a safety
 * measure, many routines will return \c USB_ERROR_SYSTEM if this happens.
 */

#ifndef USBDRVCE_H
#define USBDRVCE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum usb_init_flags {
  USB_USE_C_HEAP        = 1 <<  0, /**< Use part of the default C heap.
                                        @warning Do not use this unless you
                                        changed your program's bss/heap to end
                                        at 0xD10000! The driver then uses
                                        0xD10000-0xD13EFF: set
                                        BSSHEAP_HIGH = 0xD10000 in the
                                        program's makefile (the default,
                                        0xD13FD8, overlaps that area). */
  USB_USE_OS_HEAP       = 1 <<  1, /**< Use the application heap area. */
#define USB_INIT_FLSZ(x) (((x) & 3) <<  2)
  USB_INIT_FLSZ_1024 = USB_INIT_FLSZ(0), /**< Init Frame List Size to 1024. */
  USB_INIT_FLSZ_512  = USB_INIT_FLSZ(1), /**< Init Frame List Size to  512. */
  USB_INIT_FLSZ_256  = USB_INIT_FLSZ(2), /**< Init Frame List Size to  256. */
  USB_INIT_FLSZ_0    = USB_INIT_FLSZ(3), /**< Disable Frame List.
                                              @warning This also disables
                                              support for periodic transfers
                                              and hubs! usb_SetConfiguration()
                                              of a configuration with an
                                              interrupt endpoint (every hub
                                              has one) then fails with
                                              USB_ERROR_SCHEDULE_FULL. */
#define USB_INIT_ASST(x) (((x) & 3) <<  8)
  USB_INIT_ASST_0 = USB_INIT_ASST(0), /**< Init Async Sched Sleep Timer to 0. */
  USB_INIT_ASST_1 = USB_INIT_ASST(1), /**< Init Async Sched Sleep Timer to 1. */
  USB_INIT_ASST_2 = USB_INIT_ASST(2), /**< Init Async Sched Sleep Timer to 2. */
  USB_INIT_ASST_3 = USB_INIT_ASST(3), /**< Init Async Sched Sleep Timer to 3. */
#define USB_INIT_EOF1(x) (((x) & 3) << 10)
  USB_INIT_EOF1_0 = USB_INIT_EOF1(0), /**< Init EOF 1 Timing to 0. */
  USB_INIT_EOF1_1 = USB_INIT_EOF1(1), /**< Init EOF 1 Timing to 1. */
  USB_INIT_EOF1_2 = USB_INIT_EOF1(2), /**< Init EOF 1 Timing to 2. */
  USB_INIT_EOF1_3 = USB_INIT_EOF1(3), /**< Init EOF 1 Timing to 3. */
#define USB_INIT_EOF2(x) (((x) & 3) << 12)
  USB_INIT_EOF2_0 = USB_INIT_EOF2(0), /**< Init EOF 2 Timing to 0. */
  USB_INIT_EOF2_1 = USB_INIT_EOF2(1), /**< Init EOF 2 Timing to 1. */
  USB_INIT_EOF2_2 = USB_INIT_EOF2(2), /**< Init EOF 2 Timing to 2. */
  USB_INIT_EOF2_3 = USB_INIT_EOF2(3), /**< Init EOF 2 Timing to 3. */
  USB_INIT_UNKNOWN = 1 << 15,
  USB_DEFAULT_INIT_FLAGS = USB_USE_OS_HEAP | USB_INIT_FLSZ_256 | USB_INIT_ASST_1
                         | USB_INIT_EOF1_3 | USB_INIT_EOF2_0 | USB_INIT_UNKNOWN,
} usb_init_flags_t;

typedef enum usb_event {
  /// \p event_data Pointer to the new usb_role_t state.
  USB_ROLE_CHANGED_EVENT,
  /// \p event_data The usb_device_t that was disconnected.
  USB_DEVICE_DISCONNECTED_EVENT,
  /// \p event_data The usb_device_t that was connected.
  USB_DEVICE_CONNECTED_EVENT,
  /// \p event_data The usb_device_t that was disabled.
  USB_DEVICE_DISABLED_EVENT,
  /// \p event_data The usb_device_t that was enabled.
  USB_DEVICE_ENABLED_EVENT,
  /// \p event_data The usb_device_t for the hub that stopped using bus power.
  USB_HUB_LOCAL_POWER_GOOD_EVENT,
  /// \p event_data The usb_device_t for the hub that started using bus power.
  USB_HUB_LOCAL_POWER_LOST_EVENT,
  /// \p event_data The usb_device_t that was resumed.
  USB_DEVICE_RESUMED_EVENT,
  /// \p event_data The usb_device_t that was suspended.
  USB_DEVICE_SUSPENDED_EVENT,
  /// \p event_data The usb_device_t that deactivated overcurrent condition.
  USB_DEVICE_OVERCURRENT_DEACTIVATED_EVENT,
  /// \p event_data The usb_device_t that activated overcurrent condition.
  USB_DEVICE_OVERCURRENT_ACTIVATED_EVENT,
  /// This event triggers when a host sends a control setup packet.  Return
  /// USB_IGNORE if you scheduled a response manually.  Return USB_SUCCESS
  /// to have standard requests handled automatically (You can modify the setup
  /// first, but that probably isn't useful).  The automatic handling answers
  /// GET_DESCRIPTOR (device, configuration and string), SET_ADDRESS,
  /// GET_CONFIGURATION, SET_CONFIGURATION, GET_STATUS and CLEAR_FEATURE(HALT),
  /// and STALLs everything else, including GET_INTERFACE, SET_INTERFACE,
  /// SET_DESCRIPTOR, SYNC_FRAME and class or vendor requests.  A device with
  /// alternate settings must answer GET_INTERFACE and SET_INTERFACE itself.
  /// \p event_data The usb_control_setup_t * that was sent by the host.
  USB_DEFAULT_SETUP_EVENT,
  /// This event triggers when the calculator is configured by a host.
  /// It can come more than once per connection: hosts often send
  /// SET_CONFIGURATION again (a PC's enumeration and then its driver or
  /// libusb each send one).  Each time, the library rebuilds the endpoints:
  /// transfers queued on the old ones complete with
  /// USB_TRANSFER_CANCELLED | USB_TRANSFER_NO_DEVICE, and endpoint handles
  /// from usb_GetDeviceEndpoint() before it are no longer valid.  Get the
  /// endpoints and queue transfers after the last configure event, e.g. when
  /// the host first uses them or sends a class or vendor request.
  /// \p event_data The const usb_configuration_descriptor_t * that was selected
  /// by the host.
  /// The library also lays out the controller's endpoint FIFOs then.  With
  /// one or two endpoints (besides the default control endpoint) in the
  /// configuration's alternate setting 0, each gets a FIFO with two 512-byte
  /// blocks, so the controller can take or send the next packet while the
  /// program handles one: the first endpoint FIFO 0, the second FIFO 2.  With
  /// more, endpoint n uses FIFO n-1 with one block, and only endpoints 1 to 4
  /// have a FIFO.  The FIFOn short packet interrupts below follow that layout.
  /// \warning Number the endpoints in your descriptors 1 to 4.  The library does
  /// not check this: with a higher number the configuration still succeeds, but
  /// transfers on that endpoint may never complete, its data may be lost or go
  /// to another endpoint, and other endpoints may stop working.  See "Device
  /// role endpoint numbers" under "Known limitations" in the documentation.
  USB_HOST_CONFIGURE_EVENT,
  /// The controller raised an interrupt of the device role.
  /// @note This and all the events below are raw interrupts, meant for debugging.
  /// They are dispatched for every enabled interrupt of their kind, in every
  /// build.  A callback that does not use them must still return USB_SUCCESS.
  USB_DEVICE_INTERRUPT,
  /// Raw interrupt: device role, control endpoint group.
  USB_DEVICE_CONTROL_INTERRUPT,
  /// Raw interrupt: device role, device group.
  USB_DEVICE_DEVICE_INTERRUPT,
  /// Raw interrupt: OTG group (role, plug and bus power changes).
  USB_OTG_INTERRUPT,
  /// Raw interrupt: host role group.
  USB_HOST_INTERRUPT,
  /// Raw interrupt: device role, error in a control transfer.
  USB_CONTROL_ERROR_INTERRUPT,
  /// Raw interrupt: device role, control transfer aborted.
  USB_CONTROL_ABORT_INTERRUPT,
  /// Raw interrupt: device role, short packet in FIFO 0.  See
  /// USB_HOST_CONFIGURE_EVENT for which endpoint uses it.
  USB_FIFO0_SHORT_PACKET_INTERRUPT,
  /// Raw interrupt: device role, short packet in FIFO 1.  See
  /// USB_HOST_CONFIGURE_EVENT for which endpoint uses it.
  USB_FIFO1_SHORT_PACKET_INTERRUPT,
  /// Raw interrupt: device role, short packet in FIFO 2.  See
  /// USB_HOST_CONFIGURE_EVENT for which endpoint uses it.
  USB_FIFO2_SHORT_PACKET_INTERRUPT,
  /// Raw interrupt: device role, short packet in FIFO 3.  See
  /// USB_HOST_CONFIGURE_EVENT for which endpoint uses it.
  USB_FIFO3_SHORT_PACKET_INTERRUPT,
  /// Raw interrupt: device role, isochronous error.
  USB_DEVICE_ISOCHRONOUS_ERROR_INTERRUPT,
  /// Raw interrupt: device role, isochronous abort.
  USB_DEVICE_ISOCHRONOUS_ABORT_INTERRUPT,
  /// Raw interrupt: device role, DMA finished.
  USB_DEVICE_DMA_FINISH_INTERRUPT,
  /// Raw interrupt: device role, DMA error.
  USB_DEVICE_DMA_ERROR_INTERRUPT,
  /// Never dispatched: usb_Init() leaves this interrupt disabled.
  USB_DEVICE_IDLE_INTERRUPT,
  /// Raw interrupt: device role, wakeup.
  USB_DEVICE_WAKEUP_INTERRUPT,
  /// Raw interrupt: OTG, session request as B device complete.
  USB_B_SRP_COMPLETE_INTERRUPT,
  /// Raw interrupt: OTG, session request detected as A device.
  USB_A_SRP_DETECT_INTERRUPT,
  /// Raw interrupt: OTG, bus power error as A device.
  USB_A_VBUS_ERROR_INTERRUPT,
  /// Never dispatched: usb_Init() leaves this interrupt disabled.
  USB_B_SESSION_END_INTERRUPT,
  /// Raw interrupt: OTG, overcurrent.
  USB_OVERCURRENT_INTERRUPT,
  /// Raw interrupt: host role, root port connection changed.
  USB_HOST_PORT_CONNECT_STATUS_CHANGE_INTERRUPT,
  /// Raw interrupt: host role, root port enabled or disabled.
  USB_HOST_PORT_ENABLE_DISABLE_CHANGE_INTERRUPT,
  /// Raw interrupt: host role, root port overcurrent changed.
  USB_HOST_PORT_OVERCURRENT_CHANGE_INTERRUPT,
  /// Raw interrupt: host role, root port resume.
  USB_HOST_PORT_FORCE_PORT_RESUME_INTERRUPT,
  /// Raw interrupt: host role, host system error.
  USB_HOST_SYSTEM_ERROR_INTERRUPT,
} usb_event_t;

/**
 * What most functions return, and what callbacks return to the library.
 */
typedef enum usb_error {
  /// The call succeeded.  For a function that schedules a transfer, this only
  /// means that it was queued: its callback gets the result.
  USB_SUCCESS,
  /// Only returned by callbacks, never by the library.  See
  /// usb_event_callback_t and usb_transfer_callback_t for what it means there.
  USB_IGNORE,
  /// The library cannot run: usb_Init() was not called or usb_Cleanup() already
  /// was, timer 3 interrupts are enabled, or the usb controller reported a host
  /// system error.
  USB_ERROR_SYSTEM,
  /// An argument is not usable.  Often this is a NULL endpoint, because
  /// usb_GetDeviceEndpoint() found none with that address.  Also returned for a
  /// malformed descriptor, or one with an isochronous endpoint.
  USB_ERROR_INVALID_PARAM,
  /// An interrupt endpoint does not fit in the bus time that is left, or the
  /// frame list was disabled with USB_INIT_FLSZ_0.
  USB_ERROR_SCHEDULE_FULL,
  /// The device is not enabled, or was unplugged or disabled during the
  /// transfer.  Stop using it, and wait for the next device.
  USB_ERROR_NO_DEVICE,
  /// The library has no free memory block left.  Queue fewer transfers at once
  /// and handle events so that finished ones are freed, or give the library
  /// more memory with the usb_init_flags_t.
  USB_ERROR_NO_MEMORY,
  /// The call is not possible now: it needs the other role, the endpoint still
  /// has pending transfers, the device is behind a hub, or the transfer is
  /// isochronous.
  USB_ERROR_NOT_SUPPORTED,
  /// The device sent more than fits in the buffer.  Make receive buffers a
  /// multiple of the endpoint's maximum packet size.
  USB_ERROR_OVERFLOW,
  /// A blocking transfer still had transaction errors after \p retries
  /// attempts.  It does not mean that the device was slow: a device that has
  /// nothing to send is waited for without a limit.  More rarely, a transfer
  /// could not be queued because the controller did not respond within 20 ms.
  USB_ERROR_TIMEOUT,
  /// A blocking transfer was refused by the device with a STALL, or was
  /// cancelled.  For a control transfer, a STALL usually means that the device
  /// does not support the request.
  USB_ERROR_FAILED,
  /// The library never returns this by itself.  Callbacks can return values from
  /// here on for the program's own errors: they stop event handling, and the
  /// function that called the callback returns them unchanged.
  USB_USER_ERROR = 100,
} usb_error_t;

typedef enum usb_transfer_status {
  /**
   * The transfer completed successfully.
   * @note A transfer will complete when the end of a packet is detected, or the
   * buffer is full, whichever happens first.  Therefore just because a transfer
   * completes doesn't mean the entire buffer's worth of data was transferred.
   */
  USB_TRANSFER_COMPLETED  = 0,
  /**
   * The transfer stalled.  If this is a control transfer, then this request is
   * not supported, and any pending requests continue as normal.  Otherwise,
   * the endpoint's halt condition is automatically cleared and any pending
   * transfers are cancelled.
   */
  USB_TRANSFER_STALLED    = 1 << 0,
  /**
   * Lost the connection with the device.  It was probably unplugged.  This
   * always counts as a cancellation.
   */
  USB_TRANSFER_NO_DEVICE  = 1 << 1,
  /**
   * The results of the transaction were missed due to host hold-off.
   * @note This probably indicates a bug in this library.
   */
  USB_TRANSFER_HOST_ERROR = 1 << 2,
  /**
   * This is caused by multiple consecutive usb bus errors.  It is reasonable
   * in this case to keep retrying the transfer until some timeout condition
   * occurs.
   * @note In the device role, it also means that the host did not take or
   * give the data of a DMA within about 250 ms, or reset the bus during
   * it.  The calculator waits for a DMA with interrupts disabled, so it does
   * not respond for that long.
   */
  USB_TRANSFER_ERROR      = 1 << 3,
  /**
   * More bytes were received than can fit in the transfer buffer and were lost.
   * @note This can be avoided by ensuring that receive buffer lengths are
   * always a multiple of the endpoint's maximum packet length.
   */
  USB_TRANSFER_OVERFLOW   = 1 << 4,
  /**
   * The memory bus could not be accessed in a timely enough fashion to transfer
   * the data.
   * @note This probably means that non-default cpu speed or lcd parameters are
   * in effect.
   * @note In the device role, this is also how a DMA error is reported.
   */
  USB_TRANSFER_BUS_ERROR  = 1 << 5,
  /**
   * The transfer failed for some reason, usually indicated by another bit.
   */
  USB_TRANSFER_FAILED     = 1 << 6,
  /**
   * The transfer was cancelled.  In that case, any other set bits refer to the
   * transfer that caused the cancellation.  If no other bits are set, then it
   * was manually cancelled.
   */
  USB_TRANSFER_CANCELLED  = 1 << 7,
} usb_transfer_status_t;

typedef enum usb_device_flags {
  USB_IS_DISABLED = 1 << 0, /**< Device is disabled.                          */
  USB_IS_ENABLED  = 1 << 1, /**< Device is enabled.                           */
  USB_IS_DEVICE   = 1 << 2, /**< Device is not a hub.                         */
  USB_IS_HUB      = 1 << 3, /**< Device is a hub.
                                 @warning Only hubs with 1 to 7 downstream
                                 ports are supported. A hub with more ports
                                 is enabled and configured, but its ports
                                 are never monitored: no device attached to
                                 it ever connects, and there is no event or
                                 error. Multi-chip "10-port" hubs usually
                                 work, because each internal hub has at most
                                 7 ports.                                     */
} usb_device_flags_t;

typedef enum usb_find_device_flags {
  USB_SKIP_NONE     = 0,      /**< Return all devices                         */
  USB_SKIP_DISABLED = 1 << 0, /**< Don't return disabled devices.             */
  USB_SKIP_ENABLED  = 1 << 1, /**< Don't return enabled devices.              */
  USB_SKIP_DEVICES  = 1 << 2, /**< Don't return non-hubs.                     */
  USB_SKIP_HUBS     = 1 << 3, /**< Don't return hubs.                         */
  USB_SKIP_ATTACHED = 1 << 4, /**< Only return devices directly attached to
                                   any of the hubs through which \c from is
                                   connected.  This skips recursing over
                                   devices attached to other hubs.            */
} usb_find_device_flags_t;

typedef enum usb_endpoint_flags {
  USB_MANUAL_TERMINATE = 0 << 0, /**< For transfers that are a multiple of
                                      the endpoint's maximum packet length,
                                      don't automatically terminate outgoing
                                      ones with a zero-length packet and
                                      don't require incoming ones to be
                                      terminated with a zero-length packet.
                                      @note This allows you to send or
                                      receive partial transfers in multiples
                                      of the endpoint's maximum packet
                                      length, but requires that transfers
                                      which are a multiple of the endpoint's
                                      maximum packet length to be manually
                                      terminated with an explicit zero-length
                                      transfer.                               */
  USB_AUTO_TERMINATE   = 1 << 0, /**< For transfers that are a multiple of
                                      the endpoint's maximum packet length,
                                      automatically terminate outgoing ones
                                      with a zero-length packet and require
                                      incoming ones to be terminated with a
                                      zero-length packet or fail with
                                      USB_TRANSFER_OVERFLOW.                  */
} usb_endpoint_flags_t;

typedef enum usb_role {
  USB_ROLE_HOST   = 0 << 4, /**< Acting as usb host.   */
  USB_ROLE_DEVICE = 1 << 4, /**< Acting as usb device. */
  USB_ROLE_A      = 0 << 5, /**< Plug A plugged in.    */
  USB_ROLE_B      = 1 << 5, /**< Plug B plugged in.    */
} usb_role_t;

typedef enum usb_speed {
  USB_SPEED_UNKNOWN = -1,
  USB_SPEED_FULL    = 0 << 4, /**<  12 Mb/s */
  USB_SPEED_LOW     = 1 << 4, /**< 1.5 Mb/s */
} usb_speed_t;

typedef enum usb_transfer_direction {
  USB_HOST_TO_DEVICE = 0 << 7,
  USB_DEVICE_TO_HOST = 1 << 7,
} usb_transfer_direction_t;

typedef enum usb_request_type {
  USB_STANDARD_REQUEST = 0 << 5,
  USB_CLASS_REQUEST    = 1 << 5,
  USB_VENDOR_REQUEST   = 2 << 5,
} usb_request_type_t;

typedef enum usb_recipient {
  USB_RECIPIENT_DEVICE,
  USB_RECIPIENT_INTERFACE,
  USB_RECIPIENT_ENDPOINT,
  USB_RECIPIENT_OTHER,
} usb_recipient_t;

typedef enum usb_request {
  USB_GET_STATUS_REQUEST,
  USB_CLEAR_FEATURE_REQUEST,
  USB_SET_FEATURE_REQUEST = 3,
  USB_SET_ADDRESS_REQUEST = 5,
  USB_GET_DESCRIPTOR_REQUEST,
  USB_SET_DESCRIPTOR_REQUEST,
  USB_GET_CONFIGURATION_REQUEST,
  USB_SET_CONFIGURATION_REQUEST,
  USB_GET_INTERFACE_REQUEST,
  USB_SET_INTERFACE_REQUEST,
  USB_SYNC_FRAME_REQUEST,
} usb_request_t;

typedef enum usb_feature {
  USB_ENDPOINT_HALT_FEATURE,
  USB_DEVICE_REMOTE_WAKEUP_FEATURE,
  USB_DEVICE_TEST_MODE_FEATURE,
} usb_feature_t;

typedef enum usb_device_status {
  USB_DEVICE_SELF_POWERED_STATUS  = 1 << 0,
  USB_DEVICE_REMOTE_WAKEUP_STATUS = 1 << 1,
} usb_device_status_t;

typedef enum usb_endpoint_status {
  USB_ENDPOINT_HALT_STATUS = 1 << 0,
} usb_endpoint_status_t;

typedef enum usb_descriptor_type {
  USB_DEVICE_DESCRIPTOR = 1,
  USB_CONFIGURATION_DESCRIPTOR,
  USB_STRING_DESCRIPTOR,
  USB_INTERFACE_DESCRIPTOR,
  USB_ENDPOINT_DESCRIPTOR,
  USB_HUB_DESCRIPTOR = 0x29,
} usb_descriptor_type_t;

typedef enum usb_class {
  USB_INTERFACE_SPECIFIC_CLASS,
  USB_AUDIO_CLASS,
  USB_COMM_CLASS,
  USB_HID_CLASS,
  USB_PHYSICAL_CLASS = 5,
  USB_IMAGE_CLASS,
  USB_PRINTER_CLASS,
  USB_STORAGE_CLASS,
  USB_HUB_CLASS,
  USB_CDC_DATA_CLASS,
  USB_SMART_CARD_CLASS,
  USB_CONTENT_SECURITY_CLASS,
  USB_VIDEO_CLASS,
  USB_PERSONAL_HEALTCARE_CLASS,
  USB_AUDIO_VIDEO_CLASS,
  USB_BILLBOARD_CLASS,
  USB_TYPE_C_BRIDGE_CLASS,
  USB_DIAGNOSTIC_DEVICE_CLASS = 0xDC,
  USB_WIRELESS_CONTROLLER_CLASS = 0xE0,
  USB_MISCELLANEOUS_CLASS = 0xEF,
  USB_APPLICATION_SPECIFIC_CLASS = 0xFE,
  USB_VENDOR_SPECIFIC_CLASS = 0xFF,
} usb_class_t;

typedef enum usb_configuration_attributes {
  USB_NO_REMOTE_WAKEUP         = 0 << 5,
  USB_REMOTE_WAKEUP            = 1 << 5,
  USB_BUS_POWERED              = 0 << 6,
  USB_SELF_POWERED             = 1 << 6,
  USB_CONFIGURATION_ATTRIBUTES = 1 << 7,
} usb_configuration_attributes_t;

typedef enum usb_usage_type {
  USB_DATA_ENDPOINT                   = 0 << 4,
  USB_FEEDBACK_ENDPOINT               = 1 << 4,
  USB_IMPLICIT_FEEDBACK_DATA_ENDPOINT = 2 << 4,
} usb_usage_type_t;

typedef enum usb_synchronization_type {
  USB_NO_SYNCHRONIZATION = 0 << 2,
  USB_ASYNCHRONOUS       = 1 << 2,
  USB_ADAPTIVE           = 2 << 2,
  USB_SYNCHRONOUS        = 3 << 2,
} usb_synchronization_type_t;

typedef enum usb_transfer_type {
  USB_UNKNOWN_TRANSFER = -1,
  USB_CONTROL_TRANSFER,
  USB_ISOCHRONOUS_TRANSFER,
  USB_BULK_TRANSFER,
  USB_INTERRUPT_TRANSFER,
} usb_transfer_type_t;

typedef struct usb_control_setup {
  uint8_t  bmRequestType;       /**< direction, type, and recipient           */
  uint8_t  bRequest;            /**< usb_request_t                            */
  uint16_t wValue;              /**< request specific                         */
  uint16_t wIndex;              /**< request specific                         */
  uint16_t wLength;             /**< transfer length                          */
} usb_control_setup_t;

typedef struct usb_descriptor {
  uint8_t  bLength;             /**< The length of this descriptor.           */
  uint8_t  bDescriptorType;     /**< A usb_descriptor_type_t.                 */
  uint8_t  data[];              /**< The rest of the descriptor               */
} usb_descriptor_t;

typedef struct usb_device_descriptor {
  uint8_t  bLength;             /**< 18                                       */
  uint8_t  bDescriptorType;     /**< USB_DEVICE_DESCRIPTOR                    */
  uint16_t bcdUSB;              /**< usb specification version                */
  uint8_t  bDeviceClass;        /**< usb_class_t                              */
  uint8_t  bDeviceSubClass;     /**< usb class specific                       */
  uint8_t  bDeviceProtocol;     /**< usb class specific                       */
  uint8_t  bMaxPacketSize0;     /**< 8, 16, 32, or 64                         */
  uint16_t idVendor;            /**< usb assigned vendor id                   */
  uint16_t idProduct;           /**< usb assigned product id                  */
  uint16_t bcdDevice;           /**< device version                           */
  uint8_t  iManufacturer;       /**< index of manufacturer string descriptor  */
  uint8_t  iProduct;            /**< index of product string descriptor       */
  uint8_t  iSerialNumber;       /**< index of serial number string descriptor */
  uint8_t  bNumConfigurations;  /**< how many valid configuration indices     */
} usb_device_descriptor_t;

typedef struct usb_device_qualifier_descriptor {
  uint8_t  bLength;             /**< 10                                       */
  uint8_t  bDescriptorType;     /**< 6 (device qualifier)                     */
  uint16_t bcdUSB;              /**< usb specification version                */
  uint8_t  bDeviceClass;        /**< usb_class_t                              */
  uint8_t  bDeviceSubClass;     /**< usb class specific                       */
  uint8_t  bDeviceProtocol;     /**< usb class specific                       */
  uint8_t  bMaxPacketSize0;     /**< 8, 16, 32, or 64                         */
  uint8_t  bNumConfigurations;  /**< how many valid configuration indices     */
  uint8_t  bReserved;           /**< must be 0                                */
} usb_device_qualifier_descriptor_t;

typedef struct usb_configuration_descriptor {
  uint8_t  bLength;             /**< 9                                        */
  uint8_t  bDescriptorType;     /**< USB_CONFIGURATION_DESCRIPTOR             */
  uint16_t wTotalLength;        /**< total length of combined descriptors     */
  uint8_t  bNumInterfaces;      /**< how many interface descriptors follow    */
  uint8_t  bConfigurationValue; /**< value used to select this configuration  */
  uint8_t  iConfiguration;      /**< index of description string descriptor   */
  uint8_t  bmAttributes;        /**< usb_configuration_attributes_t           */
  uint8_t  bMaxPower;           /**< units of 2mA                             */
} usb_configuration_descriptor_t;
typedef struct usb_configuration_descriptor usb_other_speed_configuration_t;

typedef struct usb_interface_descriptor {
  uint8_t  bLength;             /**< 9                                        */
  uint8_t  bDescriptorType;     /**< USB_INTERFACE_DESCRIPTOR                 */
  uint8_t  bInterfaceNumber;    /**< zero-based interface index               */
  uint8_t  bAlternateSetting;   /**< value used to select this alt setting    */
  uint8_t  bNumEndpoints;       /**< how many endpoint descriptors follow     */
  uint8_t  bInterfaceClass;     /**< usb_class_t                              */
  uint8_t  bInterfaceSubClass;  /**< usb class specific                       */
  uint8_t  bInterfaceProtocol;  /**< usb class specific                       */
  uint8_t  iInterface;          /**< index of description string descriptor   */
} usb_interface_descriptor_t;

typedef struct usb_endpoint_descriptor {
  uint8_t  bLength;             /**< 7                                        */
  uint8_t  bDescriptorType;     /**< USB_ENDPOINT_DESCRIPTOR                  */
  uint8_t  bEndpointAddress;    /**< endpoint direction and number; in the
                                     calculator's own descriptors, only use
                                     numbers 1 to 4, see
                                     USB_HOST_CONFIGURE_EVENT                 */
  uint8_t  bmAttributes;        /**< usb_usage_type_t |
                                     usb_synchronization_type_t |
                                     usb_transfer_type_t                      */
  uint16_t wMaxPacketSize;      /**< transfer type specific                   */
  uint8_t  bInterval;           /**< transfer type specific                   */
} usb_endpoint_descriptor_t;

typedef struct usb_string_descriptor {
  uint8_t  bLength;             /**< byte length, not character length        */
  uint8_t  bDescriptorType;     /**< USB_STRING_DESCRIPTOR                    */
  wchar_t  bString[];           /**< UTF-16 string, no null termination       */
} usb_string_descriptor_t;

typedef struct usb_standard_descriptors {
  /// Pointer to device descriptor which must be in RAM
  const usb_device_descriptor_t *device;
  /// Pointer to array of device->bNumConfigurations pointers to complete
  /// configuration descriptors. Each one should point to
  /// \c {(*configurations)[i]->wTotalLength} bytes of RAM.
  const usb_configuration_descriptor_t *const *configurations;
  /// Pointer to array of langids, formatted like a string descriptor, with each
  /// wchar_t containing a langid, and which must be in RAM.
  const usb_string_descriptor_t *langids;
  /// Number of strings per langid.
  uint8_t numStrings;
  /// Pointer to array of \c {numStrings * (langids->bLength / 2 - 1)} pointers
  /// to string descriptors, each of which must be in RAM, starting with
  /// numStrings pointers for the first langid, then for the next langid, etc.
  const usb_string_descriptor_t *const *strings;
} usb_standard_descriptors_t;

typedef struct usb_device   *usb_device_t;   /**< opaque  device  handle */
typedef struct usb_endpoint *usb_endpoint_t; /**< opaque endpoint handle */

enum { USB_RETRY_FOREVER = 0xFFFFFFu };

#define /*usb_device_t */usb_RootHub(/*void*/)/*;*/ \
    ((usb_device_t)0xD13FE0u) /**< Root hub device */

/**
 * A pointer to \c usb_callback_data_t is passed to the \c usb_event_callback_t.
 * The default is void *, but this can be changed by doing:
 * \code
 * struct my_usb_callback_data; // declare the type first
 * #define usb_callback_data_t struct my_usb_callback_data
 * #include <usbdrvce.h>
 * \endcode
 */
#ifndef usb_callback_data_t
#define usb_callback_data_t void
#endif
/**
 * A pointer to \c usb_device_data_t can be associated with devices.
 * The default is void *, but this can be changed by doing:
 * \code
 * struct my_usb_device_data; // declare the type first
 * #define usb_device_data_t struct my_usb_device_data
 * #include <usbdrvce.h>
 * \endcode
 */
#ifndef usb_device_data_t
#define usb_device_data_t void
#endif
/**
 * A pointer to \c usb_endpoint_data_t can be associated with endpoints.
 * The default is void *, but this can be changed by doing:
 * \code
 * struct my_usb_endpoint_data; // declare the type first
 * #define usb_endpoint_data_t struct my_usb_endpoint_data
 * #include <usbdrvce.h>
 * \endcode
 */
#ifndef usb_endpoint_data_t
#define usb_endpoint_data_t void
#endif
/**
 * A pointer to \c usb_transfer_data_t is passed to \c usb_transfer_callback_t.
 * The default is void *, but this can be changed by doing:
 * \code
 * struct my_usb_transfer_data; // declare the type first
 * #define usb_transfer_data_t struct my_usb_transfer_data
 * #include <usbdrvce.h>
 * \endcode
 */
#ifndef usb_transfer_data_t
#define usb_transfer_data_t void
#endif

/**
 * Type of the function to be called when a usb device event occurs.
 * @param event Event type.
 * @param event_data Event specific data.
 * @param callback_data Opaque pointer passed to usb_Init().  By default is of
 * type void *, but that can be changed by doing:
 * \code
 * struct mystruct; // declare the type first
 * #define usb_callback_data_t struct mystruct
 * #include <usbdrvce.h>
 * \endcode
 * @return Return USB_SUCCESS (or USB_IGNORE, which means the same) to go on.
 * For USB_DEFAULT_SETUP_EVENT, USB_IGNORE instead means that the callback
 * answered the request itself.  Any other value stops event handling at once:
 * usb_HandleEvents() (or usb_WaitForEvents(), or the blocking function that
 * was waiting) returns that value.
 */
typedef usb_error_t (*usb_event_callback_t)(usb_event_t event, void *event_data,
                                            usb_callback_data_t *callback_data);

/**
 * Type of the function to be called when a transfer finishes.
 * @param endpoint The transfer endpoint.
 * @param status Status of the transfer.
 * @param data Opaque pointer passed to usb_Schedule*Transfer().  By default is
 * of type void *, but that can be changed by doing:
 * \code
 * struct mystruct; // declare the type first
 * #define usb_transfer_data_t struct mystruct
 * #include <usbdrvce.h>
 * \endcode
 * @param transferred The number of bytes transferred.
 * Only valid if \p status was USB_TRANSFER_COMPLETED.
 * @return Return USB_SUCCESS to free the transfer.  Return USB_IGNORE to
 * restart it, which is only possible if USB_TRANSFER_FAILED is set without
 * USB_TRANSFER_STALLED or USB_TRANSFER_CANCELLED (for example after
 * USB_TRANSFER_ERROR).  A restarted bulk or interrupt transfer goes
 * on from where the device stopped accepting data; a control transfer starts
 * again from its setup packet.  Return any other value to abort and return
 * from usb_HandleEvents() (or usb_WaitForEvents(), or the blocking function
 * that was waiting) with that value.
 */
typedef usb_error_t (*usb_transfer_callback_t)(usb_endpoint_t endpoint,
                                               usb_transfer_status_t status,
                                               size_t transferred,
                                               usb_transfer_data_t *data);

/**
 * This struct represents a timed callback.  It must be allocated by the user.
 * The only public member is handler, which must be initialized before use.
 * If you want to access other data from the callback, allocate a larger
 * struct with this struct as its first member and cast like in the usb_timer
 * example.
 */
typedef struct usb_timer usb_timer_t;

/**
 * Type of the function to be called when a timer expires.
 * It is called from usb_HandleEvents() (and so from usb_WaitForEvents() and
 * usb_WaitForInterrupt()), never from an interrupt. The timer is no longer
 * started when its handler runs, so the handler may start, repeat or stop it.
 * @param timer Timer pointer.
 * @return Return USB_SUCCESS or any other value to abort and return from
 * usb_HandleEvents() with that error.
 */
typedef usb_error_t (*usb_timer_callback_t)(usb_timer_t *timer);

struct usb_timer {
  uint32_t tick;     /**< private */
  usb_timer_t *next; /**< private */
  usb_timer_callback_t handler;
};

/**
 * Initializes the usb driver.
 * @param handler Function to be called when a usb event happens.
 * @param data Opaque pointer to be passed to \p handler.
 * @param device_descriptors A pointer to the device descriptors to use, or
 * NULL to use the calculator's defaults.
 * @param flags Which areas of memory to use, the size of the frame list, and
 * controller timing.  Use USB_DEFAULT_INIT_FLAGS unless you need something else.
 * @return USB_SUCCESS if initialization succeeded.
 * @note This must be called before any other function, and can be called again
 * to cancel all transfers and disable all devices.
 * @note \p handler may be NULL.  usb_Init() calls it with
 * USB_ROLE_CHANGED_EVENT before returning.  With a cable plugged in, expect
 * USB_DEVICE_WAKEUP_INTERRUPT from the first
 * call to usb_HandleEvents().
 */
usb_error_t usb_Init(usb_event_callback_t handler, usb_callback_data_t *data,
                     const usb_standard_descriptors_t *device_descriptors,
                     usb_init_flags_t flags);

/**
 * Uninitializes the usb driver.
 * @note This must be called after calling usb_Init() and before the program
 * exits, even if usb_Init returns an error, or else TIOS gets angry.
 */
void usb_Cleanup(void);

/**
 * This calls any transfer callbacks that have triggered.
 * It is not necessary to call this function, because
 * completed transfers will trigger in any other event
 * dispatch function at the end of the frame.  However,
 * this function may be useful for polling for transfers
 * that may complete early in a frame, without having to wait
 * for the frame to end.  For reference, a frame lasts 1ms.
 * @return An error returned by a callback or USB_SUCCESS.
 */
usb_error_t usb_PollTransfers(void);

/**
 * Calls any device, transfer or timer callbacks that have triggered.
 *
 * The library is polled: in the device role, bulk and interrupt data move
 * only inside this call (and usb_WaitForEvents()).  One call moves every
 * packet that is ready, and keeps moving packets while the host sends or
 * reads more; it stops starting new work about 48000 CPU cycles (1 ms at
 * 48 MHz) after it began.  OUT packets that arrive back to back are moved
 * in chains of up to 9 with interrupts disabled (about 0.5 ms at the bus
 * rate), so one call can run up to about 1.5 ms.  While streaming, call it
 * again soon: any time spent between calls stops the stream for that long.
 * @return An error returned by a callback or USB_SUCCESS.
 * @warning Unlike most functions, this one, usb_WaitForEvents() and
 * usb_PollTransfers() do not check the driver's state, so they never return
 * USB_ERROR_SYSTEM, even after usb_Cleanup() or while timer 3 interrupts are
 * enabled.  After usb_Cleanup() their return value is meaningless (on hardware
 * it can be any value), so do not call them then.
 */
usb_error_t usb_HandleEvents(void);

/**
 * Waits for any device, transfer or timer events to occur, then calls their
 * associated callbacks.
 * @return An error returned by a callback or USB_SUCCESS.
 */
usb_error_t usb_WaitForEvents(void);

/**
 * Waits for any interrupt or usb event to occur, then calls any device,
 * transfer or timer callbacks that may have triggered.  Unlike
 * usb_WaitForEvents(), it also returns after an interrupt that has nothing to do
 * with usb, so a loop around it can do other things, such as read the keypad.
 * @return An error returned by a callback or USB_SUCCESS.
 */
usb_error_t usb_WaitForInterrupt(void);

/**
 * This function may be called to prevent \p device from being automatically
 * freed after its correspending \c USB_DEVICE_DISCONNECTED_EVENT returns.
 * This allows you to continue passing it to other API functions, although
 * many will error with \c USB_ERROR_NO_DEVICE.
 * @param device The device to increase the reference count of.
 * @return device
 */
usb_device_t usb_RefDevice(usb_device_t device);

/**
 * Once this function has been called the same number of times that
 * usb_RefDevice() was called on \p device and the event callback has returned
 * from processing a corresponding \c USB_DEVICE_DISCONNECTED_EVENT, \p device
 * becomes an invalid pointer and may no longer be passed to any API function.
 * @param device The device to decrease the reference count of.
 * @return NULL
 */
usb_device_t usb_UnrefDevice(usb_device_t device);

/**
 * Gets the hub that \p device is attached to, or NULL if \p device is the root
 * hub.
 * @param device Device to get the hub of.
 * @return The hub device or NULL.
 */
usb_device_t usb_GetDeviceHub(usb_device_t device);

/**
 * Sets the user data associated with \p device.
 * @param device Device to set the user data of.
 * @param data Data to set.
 */
void usb_SetDeviceData(usb_device_t device, usb_device_data_t *data);

/**
 * Gets the user data associated with \p device.
 * @param device Device to get the user data of.
 * @return The user data last set with \c usb_SetDeviceData.
 */
usb_device_data_t *usb_GetDeviceData(usb_device_t device);

/**
 * This returns the same flags that are used by usb_FindDevice() for a given
 * \p device.  Note that \c USB_SKIP_ATTACHED is not part of these flags.
 * @param device The device to get the flags of.
 * @return The \c usb_device_flags_t flags associated with \p device.
 */
usb_device_flags_t usb_GetDeviceFlags(usb_device_t device);

/**
 * Finds the next device connected through \p root after \p from satisfying
 * \p flags, or \c NULL if no more matching devices.
 *
 * To enumerate all devices, excluding all hubs:
 * \code
 * usb_device_t device = NULL;
 * while ((device = usb_FindDevice(NULL, device, USB_SKIP_HUBS))) {
 *   handle(device);
 * }
 * \endcode
 *
 * To enumerate all hubs and devices, including the root hub:
 * \code
 * usb_device_t device = NULL;
 * while ((device = usb_FindDevice(NULL, device, USB_SKIP_NONE))) {
 *   handle(device);
 * }
 * \endcode
 *
 * To enumerate all hubs and devices except the root hub:
 * \code
 * usb_device_t device = NULL; // same as using usb_RootHub()
 * while ((device = usb_FindDevice(usb_RootHub(), device, USB_SKIP_NONE))) {
 *   handle(device);
 * }
 * \endcode
 *
 * To enumerate all devices below a specific hub:
 * \code
 * usb_device_t device = NULL; // same as using hub
 * while ((device = usb_FindDevice(hub, device, USB_SKIP_NONE))) {
 *   handle(device);
 * }
 * \endcode
 *
 * To enumerate all disabled hubs directly attached to a specific hub:
 * \code
 * usb_device_t device = NULL; // must not use hub or else USB_SKIP_ATTACHED
 *                             // will skip all devices attached to hub!
 * while ((device = usb_FindDevice(hub, device, USB_SKIP_ENABLED |
 *                                 USB_SKIP_DEVICES | USB_SKIP_ATTACHED))) {
 *   handle(device);
 * }
 * \endcode
 * @param root Hub below which to limit search, or \c NULL to search all
 * devices including the root hub.
 * @param from The device to start the search from, or \c NULL to start from
 * \p root and include devices attached to root even with \c USB_SKIP_ATTACHED.
 * @param flags What kinds of devices to return.
 * @return The next device connected through \p root after \p from satisfying
 * \p flags or \c NULL if none.
 */
usb_device_t usb_FindDevice(usb_device_t root, usb_device_t from,
                            usb_find_device_flags_t flags);

/**
 * Performs a usb reset on a device. This triggers a device enabled event when
 * the reset is complete.
 * @note On the root port this blocks for about 265 ms; the enabled event comes
 * from a later usb_HandleEvents().  Behind a hub it returns at once.  Acting as
 * usb device, it returns USB_ERROR_NOT_SUPPORTED.
 * @param device The device to reset.
 * @return USB_SUCCESS if the reset was done or started, USB_ERROR_NOT_SUPPORTED
 * in the device role, USB_ERROR_NO_MEMORY, or another error.
 */
usb_error_t usb_ResetDevice(usb_device_t device);

/**
 * Forces a device to become disabled. This triggers a device disabled event
 * when it finishes.
 * @note Only the device on the root port can be disabled.  For a device behind
 * a hub this returns USB_ERROR_NOT_SUPPORTED.
 * @param device The device to disable.
 * @return USB_SUCCESS if the device was disabled, USB_ERROR_NOT_SUPPORTED if it is
 * behind a hub, or another error.
 */
usb_error_t usb_DisableDevice(usb_device_t device);

/**
 * Gets the usb address of a \p device, or 0 if disabled.
 * @param device The device to communicate with.
 * @return The usb address or 0.
 */
uint8_t usb_GetDeviceAddress(usb_device_t device);

/**
 * Gets the speed of a device, or USB_SPEED_UNKNOWN if unknown.
 * @param device The device to communicate with.
 * @return The \c usb_speed_t.
 */
int8_t usb_GetDeviceSpeed(usb_device_t device);

/**
 * Determines how large of a buffer would be required to receive the complete
 * configuration descriptor at \p index.
 * @note Blocks while the configuration descriptor is fetched.
 * @param device The device to communicate with.
 * @param index Which configuration descriptor to query.
 * @return The total length in bytes of the combined configuration descriptor or
 * 0 on error.
 */
size_t usb_GetConfigurationDescriptorTotalLength(usb_device_t device,
                                                 uint8_t index);

/**
 * Gets the descriptor of a \p device of \p type at \p index.
 * @note Blocks while the descriptor is fetched.
 * @param device The device to communicate with.
 * @param type The \c usb_descriptor_type_t to fetch.
 * @param index Descriptor index to fetch.
 * @param descriptor Returns the fetched descriptor.
 * @param length The maximum number of bytes to receive.
 * The \p descriptor buffer must be at least this large.
 * @param transferred NULL or returns the number of bytes actually received.
 * @return USB_SUCCESS if the transfer succeeded.  USB_ERROR_FAILED usually means
 * that the device has no such descriptor, USB_ERROR_NO_DEVICE that it was
 * unplugged, and USB_ERROR_TIMEOUT that 10 attempts failed.  Can also return
 * USB_ERROR_OVERFLOW, USB_ERROR_NO_MEMORY or another error.
 */
usb_error_t usb_GetDescriptor(usb_device_t device, usb_descriptor_type_t type,
                              uint8_t index, void *descriptor, size_t length,
                              size_t *transferred);
/**
 * Macro of usb_GetDescriptor() using USB_DEVICE_DESCRIPTOR for the type.
 * @see usb_GetDescriptor()
 */
#define /*usb_error_t */                                                       \
usb_GetDeviceDescriptor(/*usb_device_t */device,                               \
                        /*usb_device_descriptor_t **/descriptor,               \
                        /*size_t */length, /*size_t **/transferred)            \
    usb_GetDescriptor(device, USB_DEVICE_DESCRIPTOR, 0, descriptor, length,    \
                      transferred)
/**
 * Macro of usb_GetDescriptor() using USB_CONFIGURATION_DESCRIPTOR for the type.
 * @see usb_GetDescriptor()
 */
#define /*usb_error_t */                                                       \
usb_GetConfigurationDescriptor(/*usb_device_t */device, /*uint8_t */index,     \
                               /*usb_configuration_descriptor_t **/descriptor, \
                               /*size_t */length, /*size_t **/transferred)     \
    usb_GetDescriptor(device, USB_CONFIGURATION_DESCRIPTOR, index, descriptor, \
                      length, transferred)

/**
 * Changes the descriptor at \p index.
 * @note Blocks while the descriptor is changed.
 * @note Devices do not usually support this.
 * @param device The device to communicate with.
 * @param type The \c usb_descriptor_type_t to change.
 * @param index The descriptor index to change.
 * @param descriptor The new descriptor.
 * @param length The number of bytes in the new descriptor.
 * The \p descriptor buffer must be this large.
 * @return USB_SUCCESS if the transfer succeeded, or an error as for
 * usb_GetDescriptor().
 */
usb_error_t usb_SetDescriptor(usb_device_t device, usb_descriptor_type_t type,
                              uint8_t index, const void *descriptor,
                              size_t length);
/**
 * Macro of usb_SetDescriptor() using USB_DEVICE_DESCRIPTOR for the type.
 * @see usb_SetDescriptor()
 */
#define /*usb_error_t */                                                       \
usb_SetDeviceDescriptor(/*usb_device_t */device,                               \
                        /*usb_device_descriptor_t **/descriptor,               \
                        /*size_t */length)                                     \
    usb_SetDescriptor(device, USB_DEVICE_DESCRIPTOR, 0, descriptor, length)
/**
 * Macro of usb_SetDescriptor() using USB_CONFIGURATION_DESCRIPTOR for the type.
 * @see usb_SetDescriptor()
 */
#define /*usb_error_t */                                                       \
usb_SetConfigurationDescriptor(/*usb_device_t */device, /*uint8_t */index,     \
                               /*usb_configuration_descriptor_t **/descriptor, \
                               /*size_t */length)                              \
    usb_SetDescriptor(device, USB_CONFIGURATION_DESCRIPTOR, index, descriptor, \
                      length)

/**
 * Gets the string descriptor at \p index and \p langid.
 * @note Blocks while the descriptor is fetched.
 * @param device The device to communicate with.
 * @param index Descriptor index to fetch.
 * @param langid Language ID to fetch.
 * @param descriptor Returns the fetched descriptor.
 * @param length The number of bytes to transfer.
 * The \p descriptor buffer must be at least this large.
 * @param transferred NULL or returns the number of bytes actually received.
 * @return USB_SUCCESS if the transfer succeeded, or an error as for
 * usb_GetDescriptor().
 */
usb_error_t usb_GetStringDescriptor(usb_device_t device, uint8_t index,
                                    uint16_t langid,
                                    usb_string_descriptor_t *descriptor,
                                    size_t length, size_t *transferred);

/**
 * Sets the string descriptor at \p index and \p langid.
 * @note Blocks while the descriptor is changed.
 * @note Devices do not usually support this.
 * @param device The device to communicate with.
 * @param index Descriptor index to change.
 * @param langid Language ID to change.
 * @param descriptor The new descriptor.
 * @param length The number of bytes to transfer.
 * The \p descriptor buffer must be this large.
 * @return USB_SUCCESS if the transfer succeeded, or an error as for
 * usb_GetDescriptor().
 */
usb_error_t usb_SetStringDescriptor(usb_device_t device, uint8_t index,
                                    uint16_t langid,
                                    const usb_string_descriptor_t *descriptor,
                                    size_t length);

/**
 * Gets the currently active configuration of a device.
 * @param device The device to communicate with.
 * @param index Returns the current configuration value, or 0 if unconfigured.
 * @return USB_SUCCESS if the transfer succeeded, or an error as for
 * usb_GetDescriptor().
 */
usb_error_t usb_GetConfiguration(usb_device_t device, uint8_t *index);

/**
 * Selects the configuration specified by the \p configuration_descriptor.
 * This must be called before pipes other than the default control pipe can be
 * accessed.  Calling this function invalidates all \c usb_endpoint_t pointers
 * corresponding with \p device except for any referring to its default control
 * pipe.
 * @param device The device to communicate with.
 * @param descriptor A complete combined configuration descriptor fetched with
 * usb_GetDescriptor().
 * @param length The total length of the configuration descriptor.
 * @return USB_SUCCESS if the transfer succeeded.  USB_ERROR_INVALID_PARAM means
 * that the descriptor is malformed or has an isochronous endpoint, and
 * USB_ERROR_SCHEDULE_FULL that an interrupt endpoint does not fit.  Otherwise an
 * error as for usb_GetDescriptor().
 */
usb_error_t
usb_SetConfiguration(usb_device_t device,
                     const usb_configuration_descriptor_t *descriptor,
                     size_t length);

/**
 * Gets the current alternate setting in use on the specified interface.
 * @param device The device to communicate with.
 * @param interface Interface index to query.
 * @param alternate_setting Returns the alternate setting in use.
 * @return USB_SUCCESS if the transfer succeeded, or an error as for
 * usb_GetDescriptor().
 */
usb_error_t usb_GetInterface(usb_device_t device, uint8_t interface,
                             uint8_t *alternate_setting);

/**
 * Sets the alternate setting to use for its corresponding interface.  Calling
 * this function invalidates any \p usb_endpoint_t pointers corresponding with
 * the endpoints that were part of the previously selected alternate setting.
 * @param device The device to communicate with.
 * @param descriptor The interface descriptor describing the alternate
 * setting to select within a configuration descriptor.
 * @param length The remaining length of the configuration descriptor after
 * the beginning of the \p interface_descriptor.
 * @return USB_SUCCESS if the transfer succeeded, or an error as for
 * usb_SetConfiguration().
 */
usb_error_t usb_SetInterface(usb_device_t device,
                             const usb_interface_descriptor_t *descriptor,
                             size_t length);

/**
 * Sets halt condition on \p endpoint.  This is only supported by bulk and
 * interrupt endpoints.  If acting as usb host, this may only be called if there
 * are no pending transfers, and returns USB_ERROR_NOT_SUPPORTED otherwise.  If
 * acting as usb device, this also has the side effect of asynchronously
 * cancelling all pending transfers to \p endpoint (their callbacks get
 * USB_TRANSFER_CANCELLED | USB_TRANSFER_STALLED).  While a device-role OUT
 * endpoint is halted, data the host sends to it is answered with STALL and
 * discarded: a transfer scheduled on it in the meantime receives only data
 * sent after the halt is cleared.
 * @param endpoint The endpoint to set the halt condition of.
 * @return USB_SUCCESS if it succeeded, USB_ERROR_INVALID_PARAM if it is not a bulk
 * or interrupt endpoint, USB_ERROR_NOT_SUPPORTED if transfers are pending (host
 * role), or an error as for usb_GetDescriptor().
 */
usb_error_t usb_SetEndpointHalt(usb_endpoint_t endpoint);

/**
 * Clears halt condition on \p endpoint.  This is only supported by bulk and
 * interrupt endpoints.  If acting as usb host, this may only be called if there
 * are no pending transfers, and returns USB_ERROR_NOT_SUPPORTED otherwise.  If
 * any non-control transfer stalls, this is called
 * automatically, so you only need to call this if you need to clear an endpoint
 * halt for a reason other than a stalled transfer. This function blocks until
 * the halt condition is cleared.  If acting as usb device, the halt is
 * also cleared when the host sends CLEAR_FEATURE(ENDPOINT_HALT); either way
 * the endpoint's data toggle is reset and its FIFO is emptied.
 * @param endpoint The endpoint to clear the halt condition of.
 * @return USB_SUCCESS if it succeeded, USB_ERROR_INVALID_PARAM if it is not a bulk
 * or interrupt endpoint, USB_ERROR_NOT_SUPPORTED if transfers are pending (host
 * role), or an error as for usb_GetDescriptor().
 */
usb_error_t usb_ClearEndpointHalt(usb_endpoint_t endpoint);

/**
 * Gets the endpoint of a \p device with a given \p address, or NULL if that
 * address is unused.
 * @param device Device to get the endpoint of.
 * @param address Address of the endpoint to get.
 * @return The specified endpoint or NULL.
 */
usb_endpoint_t usb_GetDeviceEndpoint(usb_device_t device, uint8_t address);

/**
 * Gets the device that \p endpoint is connected to.
 * @param endpoint Endpoint to get the device of.
 * @return The device for an \p endpoint.
 */
usb_device_t usb_GetEndpointDevice(usb_endpoint_t endpoint);

/**
 * Sets the user data associated with \p endpoint.
 * @param endpoint Endpoint to set the user data of.
 * @param data Data to set.
 */
void usb_SetEndpointData(usb_endpoint_t endpoint, usb_endpoint_data_t *data);

/**
 * Gets the user data associated with \p endpoint.
 * @param endpoint Endpoint to get the user data of.
 * @return The user data last set with \c usb_SetEndpointData.
 */
usb_endpoint_data_t *usb_GetEndpointData(usb_endpoint_t endpoint);

/**
 * Gets the address of an endpoint.
 * @param endpoint The endpoint to get the address of.
 * @return The address of an \p endpoint or 0xFF on error.
 */
uint8_t usb_GetEndpointAddress(usb_endpoint_t endpoint);

/**
 * Gets the transfer type of an endpoint.
 * @param endpoint The endpoint to get the transfer type of.
 * @return The \c usb_transfer_type of an endpoint.
 */
int8_t usb_GetEndpointTransferType(usb_endpoint_t endpoint);

/**
 * Gets the maximum packet size of an endpoint.
 * @param endpoint The endpoint to get the maximum packet size of.
 * @return The \c wMaxPacketSize of an \p endpoint, or 0 for a NULL endpoint.
 */
size_t usb_GetEndpointMaxPacketSize(usb_endpoint_t endpoint);

/**
 * Gets the interval of an endpoint.
 * @param endpoint The endpoint to get the interval of.
 * @return The actual \c bInterval of an \p endpoint, which is rounded down to
 * the nearest power of two from the descriptor, or 0 for asynchronous
 * endpoints.
 */
uint8_t usb_GetEndpointInterval(usb_endpoint_t endpoint);

/**
 * Sets the flags for an endpoint.
 * @param endpoint The endpoint to set the flags of.
 * @param flags The \c usb_endpoint_flags_t to set.
 */
void usb_SetEndpointFlags(usb_endpoint_t endpoint, usb_endpoint_flags_t flags);

/**
 * Gets the flags for an endpoint.
 * @param endpoint The endpoint to get the flags of.
 * @return The \c usb_endpoint_flags_t values last set with
 *         \c usb_SetEndpointFlags, or 0 for a NULL endpoint. The type is
 *         \c uint8_t because the library returns the flags in one byte;
 *         compare it with the \c usb_endpoint_flags_t constants.
 */
uint8_t usb_GetEndpointFlags(usb_endpoint_t endpoint);

/**
 * Returns the current role the usb hardware is operating in.
 * @return The \c usb_role_t of the current role.
 */
usb_role_t usb_GetRole(void);

/**
 * Returns the current 11-bit frame number, as last broadcast by the current
 * host, multiplied by 8.  This value ranges from 0x0000 to 0x3FF8, increases by
 * 8 every 1 ms, is truncated to 14 bits, and is synchronized with the host usb
 * clock.
 * @warning The bottom 3 bits are usually 0, but this is not guaranteed because
 * random mmio writes could affect those bits.
 * @note If the hardware supported high speed usb, the lower 3 bits would be the
 * microframe number.
 * @return usb_frame_number << 3
 */
unsigned usb_GetFrameNumber(void);

/**
 * Schedules a transfer to the pipe connected to \p endpoint, in the direction
 * indicated by \p setup->bmRequestType, using \p buffer as the data buffer,
 * \p setup->wLength as the buffer length, and then waits for it to complete.
 * If acting as usb host and using a control pipe, \p setup is used as the setup
 * packet, otherwise all fields not mentioned above are ignored.
 * @param endpoint The endpoint to communicate with, which also specifies the
 * direction for non-control transfers.
 * @param setup Indicates the transfer direction and buffer length.  If acting
 * as usb host and using a control pipe, also used as the setup packet to send.
 * @param buffer Data to transfer that must reside in RAM and have room for at
 * least \p setup->wLength bytes.
 * @param retries How many times to try the transfer in all before giving up with
 * USB_ERROR_TIMEOUT: 1 means no retry.  0 and USB_RETRY_FOREVER both retry
 * until the transfer succeeds.  Only transaction errors are retried; a STALL
 * or a cancellation returns USB_ERROR_FAILED at once, a disconnect
 * USB_ERROR_NO_DEVICE and an overflow USB_ERROR_OVERFLOW.
 * @param transferred NULL or returns the number of bytes actually received.
 * @return USB_SUCCESS if the transfer succeeded or an error.
 */
usb_error_t
usb_ControlTransfer(usb_endpoint_t endpoint, const usb_control_setup_t *setup,
                    void *buffer, unsigned retries, size_t *transferred);

/**
 * Schedules a control transfer to the default control pipe of \p device, in the
 * direction indicated by \p setup->bmRequestType, using \p buffer as the data
 * buffer, \p setup->wLength as the buffer length, and then waits for it to
 * complete.  If acting as usb host, \p setup is used as the setup packet,
 * otherwise all fields not mentioned above are ignored.
 * @param device The device to communicate with.
 * @param setup Indicates the transfer direction and buffer length.  If acting
 * as usb host, also used as the setup packet to send.
 * @param buffer Data to transfer that must reside in RAM and be at least
 * setup->wLength bytes.
 * @param retries How many times to try the transfer in all before giving up with
 * USB_ERROR_TIMEOUT: 1 means no retry.  0 and USB_RETRY_FOREVER both retry
 * until the transfer succeeds.  Only transaction errors are retried; a STALL
 * or a cancellation returns USB_ERROR_FAILED at once, a disconnect
 * USB_ERROR_NO_DEVICE and an overflow USB_ERROR_OVERFLOW.
 * @param transferred NULL or returns the number of bytes actually received.
 * @return USB_SUCCESS if the transfer succeeded or an error.
 */
#define /*usb_error_t */                                                 \
usb_DefaultControlTransfer(/*usb_device_t */device,                      \
                           /*const usb_control_setup_t **/setup,         \
                           /*void **/buffer, /*unsigned */retries,       \
                           /*size_t **/transferred)/*;*/                 \
    usb_ControlTransfer(usb_GetDeviceEndpoint(device, 0), setup, buffer, \
                        retries, transferred)

/**
 * Schedules a transfer to the pipe connected to \p endpoint, using \p length as
 * the buffer length, and waits for it to complete. If acting as usb host and
 * using a control pipe, uses the beginning of \p buffer as the setup packet to
 * send, its \c bmRequestType for the transfer direction, and the rest of
 * \p buffer as the data buffer.  Otherwise, uses \p endpoint for transfer
 * direction and  the whole \p buffer as the data buffer.
 * @param endpoint The endpoint to communicate with, which also specifies the
 * direction for non-control transfers.
 * @param buffer Data to transfer that must reside in RAM.  When acting as usb
 * host and using a control pipe, starts with a \c usb_control_setup_t.
 * @param length Number of bytes to transfer.  The \p buffer must be at least
 * this large.  However, this is ignored for control transfers when acting as
 * usb host where the \c wLength of the setup packet is used instead.
 * @param retries How many times to try the transfer in all before giving up with
 * USB_ERROR_TIMEOUT: 1 means no retry.  0 and USB_RETRY_FOREVER both retry
 * until the transfer succeeds.  Only transaction errors are retried; a STALL
 * or a cancellation returns USB_ERROR_FAILED at once, a disconnect
 * USB_ERROR_NO_DEVICE and an overflow USB_ERROR_OVERFLOW.
 * @param transferred NULL or returns the number of bytes actually received.
 * NULL means don't return anything.
 * @return USB_SUCCESS if the transfer succeeded or an error.
 */
usb_error_t usb_Transfer(usb_endpoint_t endpoint, void *buffer, size_t length,
                         unsigned retries, size_t *transferred);
/**
 * Macro duplicate of the usb_Transfer() function with the same arguments.
 * @see usb_Transfer()
 */
#define usb_BulkTransfer usb_Transfer
/**
 * Macro duplicate of the usb_Transfer() function with the same arguments.
 * @see usb_Transfer()
 */
#define usb_InterruptTransfer usb_Transfer
/**
 * Macro duplicate of the usb_Transfer() function with the same arguments.
 * @see usb_Transfer()
 */
#define usb_IsochronousTransfer usb_Transfer

/**
 * Schedules a transfer to the pipe connected to \p endpoint, in the direction
 * indicated by \p setup->bmRequestType, using \p buffer as the data buffer, and
 * \p setup->wLength as the buffer length.  If acting as usb host and using a
 * control pipe, \p setup is used as the setup packet, otherwise all fields not
 * mentioned above are ignored.
 * @param endpoint The endpoint to communicate with, which also specifies the
 * direction for non-control transfers.
 * @param setup Indicates the transfer direction and buffer length.  If acting
 * as usb host and using a control pipe, also used as the setup packet to send.
 * @param buffer Data to transfer that must reside in RAM.  This buffer must
 * remain valid until the callback is called i.e. it cannot be modified or
 * freed.
 * @param handler Function to be called when the transfer finishes.
 * @param data Opaque pointer to be passed to the \p handler.
 * @return USB_SUCCESS if the transfer was scheduled.  USB_ERROR_INVALID_PARAM
 * usually means that \p endpoint is NULL, USB_ERROR_NO_DEVICE that the device is
 * no longer enabled, and USB_ERROR_NO_MEMORY that too many transfers are pending.
 */
usb_error_t
usb_ScheduleControlTransfer(usb_endpoint_t endpoint,
                            const usb_control_setup_t *setup, void *buffer,
                            usb_transfer_callback_t handler,
                            usb_transfer_data_t *data);

/**
 * Schedules a control transfer to the default control pipe of \p device, in
 * the direction indicated by \p setup->bmRequestType, using \p buffer as the
 * data buffer, and \p setup->wLength as the buffer length.  If acting as usb
 * host, \p setup is used as the setup packet, otherwise all fields not
 * mentioned above are ignored.
 * @param device The device to communicate with.
 * @param setup Indicates the transfer direction and buffer length.  If acting
 * as usb host, also used as the setup packet to send.
 * @param buffer Data to transfer that must reside in RAM.  This buffer must
 * remain valid until the callback is called i.e. it cannot be modified or
 * freed.
 * @param handler Function to be called when the transfer finishes.
 * @param data Opaque pointer to be passed to the \p handler.
 * @return USB_SUCCESS if the transfer was scheduled or an error.
 */
#define /*usb_error_t */                                                       \
usb_ScheduleDefaultControlTransfer(/*usb_device_t */device,                    \
                                   /*const usb_control_setup_t **/setup,       \
                                   /*void **/buffer,                           \
                                   /*usb_transfer_callback_t */handler,        \
                                   /*usb_transfer_data_t **/data)/*;*/         \
  usb_ScheduleControlTransfer(usb_GetDeviceEndpoint(device, 0), setup, buffer, \
                              handler, data)

/**
 * If endpoint is not a control endpoint, schedules a transfer of the endpoint's
 * transfer type.  If the endpoint is a control endpoint, schedules a control
 * transfer interpreting the beginning of buffer as the \c usb_control_setup_t
 * and using the rest of the buffer as the transfer buffer.
 * @param endpoint The endpoint to communicate with, which also specifies the
 * direction for non-control transfers.
 * @param buffer Data to transfer that must reside in RAM.  When acting as usb
 * host and using a control pipe, starts with a \c usb_control_setup_t.  This
 * buffer must remain valid until the callback is called i.e. it cannot be
 * modified or freed.
 * @param length Number of bytes to transfer.  The \p buffer must be at least
 * this large.  However, this is ignored for control transfers when acting as
 * usb host where the \c wLength of the setup packet is used instead.
 * @param handler Function to be called when the transfer finishes.
 * @param data Opaque pointer to be passed to the \p handler.
 * @return USB_SUCCESS if the transfer was scheduled.  USB_ERROR_INVALID_PARAM
 * usually means that \p endpoint is NULL, USB_ERROR_NO_DEVICE that the device is
 * no longer enabled, and USB_ERROR_NO_MEMORY that too many transfers are pending.
 */
usb_error_t
usb_ScheduleTransfer(usb_endpoint_t endpoint, void *buffer, size_t length,
                     usb_transfer_callback_t handler,
                     usb_transfer_data_t *data);
/**
 * Macro duplicate of the usb_ScheduleTransfer() function with the same arguments.
 * @see usb_ScheduleTransfer()
 */
#define usb_ScheduleBulkTransfer usb_ScheduleTransfer
/**
 * Macro duplicate of the usb_ScheduleTransfer() function with the same arguments.
 * @see usb_ScheduleTransfer()
 */
#define usb_ScheduleInterruptTransfer usb_ScheduleTransfer
/**
 * Macro duplicate of the usb_ScheduleTransfer() function with the same arguments.
 * @see usb_ScheduleTransfer()
 */
#define usb_ScheduleIsochronousTransfer usb_ScheduleTransfer

/* Timer Functions */

/**
 * Converts milliseconds to cpu cycles.
 * @return ms * 48000
 */
uint32_t usb_MsToCycles(uint16_t ms);
/* @cond */
#define /*uint32_t */usb_MsToCycles(/*uint16_t */ms)                    \
    (__builtin_constant_p(ms) ? (ms) * UINT32_C(48000) : usb_MsToCycles(ms))
/* @endcond */

/**
 * Stops a timer. Does nothing if the timer is not started.
 * @note May be called from within \c timer->handler itself.
 * @param timer The timer to stop.
 */
void usb_StopTimer(usb_timer_t *timer);

/**
 * Starts a timer that expires \p timeout_ms after calling this function.
 * @note May be called from within \c timer->handler itself.
 * @param timer A user allocated struct with \c timer->handler already initialized.
 * @param timeout_ms Timeout in milliseconds.
 */
#define /*void */usb_StartTimerMs(/*usb_timer_t **/timer,        \
                                  /*uint16_t */timeout_ms)/*;*/  \
    usb_StartTimerCycles(timer, usb_MsToCycles(timeout_ms))

/**
 * Starts a timer that expires \p timeout_ms after it last expired.
 * @note May be called from within \c timer->handler itself.
 * @param timer A user allocated struct with \c timer->handler already initialized.
 * @param timeout_ms Repeat interval in milliseconds.
 */
#define /*void */usb_RepeatTimerMs(/*usb_timer_t **/timer,       \
                                   /*uint16_t */timeout_ms)/*;*/ \
    usb_RepeatTimerCycles(timer, usb_MsToCycles(timeout_ms))

/**
 * Starts a timer that expires \p timeout_cycles after calling this function.
 * A timer that is already started is restarted.
 *
 * Expired timers call their handler from usb_HandleEvents(). Between events,
 * usb_WaitForEvents() and usb_WaitForInterrupt() wake up when the first timer
 * expires: they use timer 2's match 1 interrupt for this.
 * @note May be called from within \c timer->handler itself.
 * @note Timers count CPU cycles of timer 2, so the timeout is
 * at most 2^31 cycles (about 44 seconds at 48 MHz). The millisecond macros
 * assume 48 MHz: at 6 MHz a timer takes 8 times longer.
 * @note The timer struct must stay valid until it expires or is stopped, and
 * all timers are forgotten by usb_Cleanup().
 * @param timer A user allocated struct with \c timer->handler already initialized.
 * @param timeout_cycles Timeout in cpu cycles.
 */
void usb_StartTimerCycles(usb_timer_t *timer, uint32_t timeout_cycles);

/**
 * Starts a timer that expires \p interval_cycles after it last expired.
 * Each call starts one expiry: to keep repeating, call it again from the
 * handler. Because each expiry counts from the previous one, the period does
 * not drift with the time the handler takes. If that time is already past,
 * the timer expires at the next usb_HandleEvents().
 * @note May be called from within \c timer->handler itself.
 * @note The timer must have been started with usb_StartTimerCycles() (or
 * usb_StartTimerMs()) before, so that it has a time it last expired.
 * @param timer A user allocated struct with \c timer->handler already initialized.
 * @param interval_cycles Repeat interval in cpu cycles.
 */
void usb_RepeatTimerCycles(usb_timer_t *timer, uint32_t interval_cycles);

/**
 * Returns a counter that increments once every cpu cycle, or 48000 times every
 * millisecond.  This counter overflows every 90 seconds or so.
 * @return Cpu cycle counter.
 */
uint32_t usb_GetCycleCounter(void);

/**
 * Returns a counter that increments once every 256 cpu cycles, or 375 times
 * every 2 milliseconds.  This is the high 24 bits of the same counter returned
 * by usb_GetCycleCounter().
 * @return Cpu cycle counter >> 8.
 */
uint24_t usb_GetCounter(void);

#ifdef __cplusplus
}
#endif

#endif /* USBDRVCE_H */
