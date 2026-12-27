/* SPDX-License-Identifier: GPL-3.0-or-later
 * The PS5's USB library, which follows libusb 1.0. Declarations after
 * OpenOrbis Usbd.h and shadPS4 usbd.h. */
#ifndef GOLIVE_USBD_H
#define GOLIVE_USBD_H

#include <stddef.h>
#include <stdint.h>
#include <sys/time.h>

typedef struct usb_device usb_device;
typedef struct usb_handle usb_handle;
typedef struct { uint32_t length, actual; int status; } usb_packet;
typedef struct usb_transfer {
  usb_handle *handle;
  uint8_t flags, endpoint, type;
  uint32_t timeout;
  int status, length, actual;
  void (*callback)(struct usb_transfer *);
  void *user;
  uint8_t *buffer;
  int packet_count;
  usb_packet packets[];
} usb_transfer;
_Static_assert(offsetof(usb_transfer, callback) == 32 && offsetof(usb_transfer, packets) == 60 && sizeof(usb_packet) == 12, "libusb layout");
enum { USB_ISO = 1, USB_BULK = 2 };              /* type */
enum { USB_DONE, USB_FAILED, USB_LATE, USB_CANCELLED, USB_STALLED, USB_GONE, USB_TOO_MUCH }; /* status */

typedef struct {
  int (*init)(void);
  int (*list)(usb_device ***);
  void (*free_list)(usb_device **, int);
  int (*describe)(usb_device *, uint8_t[18]);    /* the USB device descriptor */
  int (*speed)(usb_device *);                    /* 3 is USB 2, 4 and up is USB 3 */
  int (*open)(usb_device *, usb_handle **);
  void (*close)(usb_handle *);
  int (*driver_active)(usb_handle *, int);
  int (*driver_detach)(usb_handle *, int);
  int (*claim)(usb_handle *, int);
  int (*release)(usb_handle *, int);
  int (*setting)(usb_handle *, int, int);
  int (*control)(usb_handle *, uint8_t, uint8_t, uint16_t, uint16_t, uint8_t *, int, uint32_t);
  usb_transfer *(*alloc)(int);
  int (*submit)(usb_transfer *);
  int (*cancel)(usb_transfer *);
  int (*events)(struct timeval *);
  int (*clear)(usb_handle *, uint8_t);           /* these two may be missing */
  int (*reset)(usb_handle *);
} usb_api;

/* NULL, or the name of what is missing. */
const char *usbd_load(usb_api *api);

#endif
