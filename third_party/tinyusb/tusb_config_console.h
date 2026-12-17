// TinyUSB configuration of our own build (see scripts/tinyusb.py): the configuration of the
// Arduino framework, but only with the serial console (CDC). Every other class and the USB host
// reserve static buffers (~29 KB of internal RAM) although this firmware never uses them.
#pragma once

#include "tusb_config.h"

// CFG_TUD_CDC stays as in the framework: the Arduino core is compiled against it.
#undef CFG_TUD_MSC
#define CFG_TUD_MSC 0
#undef CFG_TUD_HID
#define CFG_TUD_HID 0
#undef CFG_TUD_MIDI
#define CFG_TUD_MIDI 0
#undef CFG_TUD_AUDIO
#define CFG_TUD_AUDIO 0
#undef CFG_TUD_VIDEO
#define CFG_TUD_VIDEO 0
#undef CFG_TUD_DFU_RUNTIME
#define CFG_TUD_DFU_RUNTIME 0
#undef CFG_TUD_DFU
#define CFG_TUD_DFU 0
#undef CFG_TUD_VENDOR
#define CFG_TUD_VENDOR 0
#undef CFG_TUD_NCM
#define CFG_TUD_NCM 0

#undef CFG_TUH_ENABLED
#define CFG_TUH_ENABLED 0
#undef CFG_TUSB_RHPORT1_MODE
