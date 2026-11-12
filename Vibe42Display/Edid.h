/*
    Copyright (c) Vibe42, LLC

    Fixed EDID 1.4 base block for the Vibe42 virtual monitor.
    Vendor "VBX" (not registered in the UEFI PNP ID registry), product 0x0042, serial 0x00004201.
    Digital input, 53 x 30 cm (24 inch 16:9), preferred timing 1920x1080@60 (CEA-861 VIC 16), no extension blocks.
    The 0xFC descriptor holds at most 13 characters, so the monitor name is "Vibe42Display".
*/

#pragma once

namespace Vibe42Edid
{
    constexpr unsigned int BlockSize = 128;

    struct Block
    {
        unsigned char Data[BlockSize];
    };

    constexpr unsigned char Body[] =
    {
        // Header
        0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
        // Manufacturer "VBX", product 0x0042, serial 0x00004201
        0x58, 0x58, 0x42, 0x00, 0x01, 0x42, 0x00, 0x00,
        // Week unspecified, year 2026, EDID 1.4
        0x00, 0x24, 0x01, 0x04,
        // Digital 8 bpc DisplayPort, 53 x 30 cm, gamma 2.2, sRGB default + preferred timing is native
        0xA5, 0x35, 0x1E, 0x78, 0x06,
        // sRGB chromaticity
        0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54,
        // No established timings
        0x00, 0x00, 0x00,
        // Standard timings: 1920x1080, 1600x900, 1280x720 at 60 Hz
        0xD1, 0xC0, 0xA9, 0xC0, 0x81, 0xC0, 0x01, 0x01,
        0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
        // Detailed timing: 1920x1080@60, 148.5 MHz, 531 x 299 mm
        0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40, 0x58,
        0x2C, 0x45, 0x00, 0x13, 0x2B, 0x21, 0x00, 0x00, 0x1E,
        // Range limits: 48-75 Hz, 30-160 kHz, 300 MHz
        0x00, 0x00, 0x00, 0xFD, 0x00, 0x30, 0x4B, 0x1E, 0xA0,
        0x1E, 0x01, 0x0A, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        // Monitor name "Vibe42Display"
        0x00, 0x00, 0x00, 0xFC, 0x00, 'V', 'i', 'b', 'e',
        '4', '2', 'D', 'i', 's', 'p', 'l', 'a', 'y',
        // Serial string "00004201"
        0x00, 0x00, 0x00, 0xFF, 0x00, '0', '0', '0', '0',
        '4', '2', '0', '1', 0x0A, 0x20, 0x20, 0x20, 0x20,
        // No extension blocks
        0x00,
    };

    constexpr Block Make()
    {
        Block Result = {};
        unsigned int Sum = 0;
        for (unsigned int i = 0; i < BlockSize - 1; i++)
        {
            Result.Data[i] = Body[i];
            Sum += Body[i];
        }
        Result.Data[BlockSize - 1] = static_cast<unsigned char>((256u - (Sum % 256u)) % 256u);
        return Result;
    }

    constexpr Block Value = Make();

    constexpr unsigned int Sum(const Block& Edid)
    {
        unsigned int Total = 0;
        for (unsigned int i = 0; i < BlockSize; i++)
        {
            Total += Edid.Data[i];
        }
        return Total;
    }

    static_assert(sizeof(Body) == BlockSize - 1, "EDID body must be 127 bytes");
    static_assert(Sum(Value) % 256u == 0, "EDID checksum must make the block sum to zero");
    static_assert((Value.Data[8] | (Value.Data[9] << 8)) == 0x5858, "EDID manufacturer id must encode VBX");
    static_assert((Value.Data[10] | (Value.Data[11] << 8)) == 0x0042, "EDID product code must be 0x0042");
    static_assert(Value.Data[12] == 0x01 && Value.Data[13] == 0x42 && Value.Data[14] == 0 && Value.Data[15] == 0,
        "EDID serial number must be 0x00004201");
    static_assert(Value.Data[18] == 1 && Value.Data[19] == 4, "EDID version must be 1.4");
    static_assert(Value.Data[126] == 0, "EDID must not declare extension blocks");
}
