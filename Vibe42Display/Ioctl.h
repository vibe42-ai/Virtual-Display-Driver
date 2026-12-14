/*
    Copyright (c) Vibe42, LLC

    Control interface shared by the Vibe42Display driver and the Vibe42 secure desktop service.
    All requests are METHOD_BUFFERED. The driver has two independent monitors:
      * the main monitor, with a fixed EDID and mode list, controlled by PLUG and UNPLUG;
      * the custody monitor, whose only mode, physical size and serial number come from PLUG_CUSTODY.
    Only PLUG_CUSTODY takes input (VIBE42_DISPLAY_CUSTODY). All four requests are idempotent: PLUG_CUSTODY keeps the
    current monitor when it is already plugged. They fail with STATUS_DEVICE_NOT_READY (Win32 ERROR_NOT_READY) until
    the adapter is ready.
*/

#ifndef VIBE42_DISPLAY_IOCTL_H
#define VIBE42_DISPLAY_IOCTL_H

#ifndef CTL_CODE
#include <winioctl.h>
#endif

#include <guiddef.h>

#define VIBE42_DISPLAY_DEVICE_TYPE 0xA042

// 0xA0426000
#define IOCTL_VIBE42_DISPLAY_GET_STATE \
    CTL_CODE(VIBE42_DISPLAY_DEVICE_TYPE, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)

// 0xA042A004
#define IOCTL_VIBE42_DISPLAY_PLUG \
    CTL_CODE(VIBE42_DISPLAY_DEVICE_TYPE, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS)

// 0xA042A008
#define IOCTL_VIBE42_DISPLAY_UNPLUG \
    CTL_CODE(VIBE42_DISPLAY_DEVICE_TYPE, 0x802, METHOD_BUFFERED, FILE_WRITE_ACCESS)

// 0xA042A00C
#define IOCTL_VIBE42_DISPLAY_PLUG_CUSTODY \
    CTL_CODE(VIBE42_DISPLAY_DEVICE_TYPE, 0x803, METHOD_BUFFERED, FILE_WRITE_ACCESS)

// 0xA042A010
#define IOCTL_VIBE42_DISPLAY_UNPLUG_CUSTODY \
    CTL_CODE(VIBE42_DISPLAY_DEVICE_TYPE, 0x804, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define VIBE42_DISPLAY_PROTOCOL_VERSION 1u

#define VIBE42_DISPLAY_STATE_ADAPTER_READY 0x00000001u
#define VIBE42_DISPLAY_STATE_PLUGGED       0x00000002u
// Always set by drivers that have the custody monitor.
#define VIBE42_DISPLAY_STATE_CUSTODY       0x00000004u
#define VIBE42_DISPLAY_STATE_CUSTODY_PLUGGED 0x00000008u

// Output of IOCTL_VIBE42_DISPLAY_GET_STATE, 8 bytes, little endian.
typedef struct _VIBE42_DISPLAY_STATE
{
    unsigned int ProtocolVersion;
    unsigned int Flags;
} VIBE42_DISPLAY_STATE, *PVIBE42_DISPLAY_STATE;

// Input of IOCTL_VIBE42_DISPLAY_PLUG_CUSTODY, 20 bytes, little endian. See Vibe42Edid::IsValidCustody for the limits.
typedef struct _VIBE42_DISPLAY_CUSTODY
{
    unsigned int Width;
    unsigned int Height;
    // The OS derives the default scale from the resolution and the physical size.
    unsigned int WidthMm;
    unsigned int HeightMm;
    // Part of the monitor identity under which the OS remembers the layout, mode and scale.
    unsigned int SerialNumber;
} VIBE42_DISPLAY_CUSTODY, *PVIBE42_DISPLAY_CUSTODY;

#endif

// Outside the include guard so that a translation unit can include this header again after <initguid.h>.
// {1f229c35-7704-4c08-8587-0fd047dd122c}
DEFINE_GUID(GUID_DEVINTERFACE_VIBE42_DISPLAY,
    0x1f229c35, 0x7704, 0x4c08, 0x85, 0x87, 0x0f, 0xd0, 0x47, 0xdd, 0x12, 0x2c);
