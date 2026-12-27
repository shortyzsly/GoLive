/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "usbd.h"
#include <dlfcn.h>

const char *usbd_load(usb_api *api) {
  void *lib = dlopen("libSceUsbd.sprx", RTLD_LAZY);
  if (!lib) lib = dlopen("/system/common/lib/libSceUsbd.sprx", RTLD_LAZY);
  if (!lib) return "libSceUsbd";
  const struct { void *to; const char *name; } wanted[] = {
    {&api->init, "sceUsbdInit"}, {&api->list, "sceUsbdGetDeviceList"}, {&api->free_list, "sceUsbdFreeDeviceList"},
    {&api->describe, "sceUsbdGetDeviceDescriptor"}, {&api->speed, "sceUsbdGetDeviceSpeed"}, {&api->open, "sceUsbdOpen"},
    {&api->close, "sceUsbdClose"}, {&api->driver_active, "sceUsbdKernelDriverActive"}, {&api->driver_detach, "sceUsbdDetachKernelDriver"},
    {&api->claim, "sceUsbdClaimInterface"}, {&api->release, "sceUsbdReleaseInterface"}, {&api->setting, "sceUsbdSetInterfaceAltSetting"},
    {&api->control, "sceUsbdControlTransfer"}, {&api->alloc, "sceUsbdAllocTransfer"}, {&api->submit, "sceUsbdSubmitTransfer"},
    {&api->cancel, "sceUsbdCancelTransfer"}, {&api->events, "sceUsbdHandleEventsTimeout"}};
  for (size_t i = 0; i < sizeof(wanted) / sizeof(*wanted); i++)
    if (!(*(void **)wanted[i].to = dlsym(lib, wanted[i].name))) return wanted[i].name;
  *(void **)&api->clear = dlsym(lib, "sceUsbdClearHalt");
  *(void **)&api->reset = dlsym(lib, "sceUsbdResetDevice");
  return NULL;
}
