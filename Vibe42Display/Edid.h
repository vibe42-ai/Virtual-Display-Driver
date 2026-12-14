/*
    Copyright (c) Vibe42, LLC

    EDID 1.4 base blocks for the Vibe42 virtual monitors: a fixed one for the main monitor, and one generated for the
    custody monitor from its size, physical size and serial number.

    Main monitor:
    Vendor "VBX" (not registered in the UEFI PNP ID registry), product 0x0042, serial 0x00004201.
    Digital input, 53 x 30 cm (24 inch 16:9), preferred timing 1920x1080@60 (CEA-861 VIC 16), no extension blocks.
    The 0xFC descriptor holds at most 13 characters, so the monitor name is "Vibe42Display".
*/

#pragma once

#include "Ioctl.h"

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

    constexpr unsigned int MainProduct = 0x0042;
    constexpr unsigned int CustodyProduct = 0x0043;

    // Offset of the detailed timing descriptor; its active size is 12 bits per axis.
    constexpr unsigned int TimingOffset = 54;
    constexpr unsigned int RefreshRate = 60;
    constexpr unsigned int HorizontalBlank = 160;
    constexpr unsigned int VerticalBlank = 45;

    constexpr unsigned int PixelClock10kHz(unsigned int Width, unsigned int Height)
    {
        return (Width + HorizontalBlank) * (Height + VerticalBlank) * RefreshRate / 10000u;
    }

    // The limits are those of the EDID fields: 12 bit sizes, a 16 bit pixel clock and a physical size of at most 255 cm,
    // where zero means unknown.
    constexpr bool IsValidCustody(const VIBE42_DISPLAY_CUSTODY& Custody)
    {
        return Custody.Width >= 640 && Custody.Width <= 4095
            && Custody.Height >= 480 && Custody.Height <= 4095
            && PixelClock10kHz(Custody.Width, Custody.Height) <= 0xFFFF
            && ((Custody.WidthMm == 0 && Custody.HeightMm == 0)
                || (Custody.WidthMm >= 10 && Custody.WidthMm <= 2550 && Custody.HeightMm >= 10 && Custody.HeightMm <= 2550))
            && Custody.SerialNumber != 0;
    }

    constexpr unsigned char Low(unsigned int Value12)
    {
        return static_cast<unsigned char>(Value12 & 0xFF);
    }

    constexpr unsigned char HighPair(unsigned int Upper, unsigned int Lower)
    {
        return static_cast<unsigned char>(((Upper >> 8) << 4) | (Lower >> 8));
    }

    constexpr Block MakeCustody(const VIBE42_DISPLAY_CUSTODY& Custody)
    {
        Block Result = Value;

        Result.Data[10] = Low(CustodyProduct);
        for (unsigned int i = 0; i < 4; i++)
        {
            Result.Data[12 + i] = static_cast<unsigned char>(Custody.SerialNumber >> (8 * i));
        }
        Result.Data[21] = static_cast<unsigned char>(Custody.WidthMm / 10);
        Result.Data[22] = static_cast<unsigned char>(Custody.HeightMm / 10);

        // No standard timings
        for (unsigned int i = 38; i < TimingOffset; i++)
        {
            Result.Data[i] = 0x01;
        }

        // Front porch 48 x 3, sync 32 x 5
        const unsigned int Clock = PixelClock10kHz(Custody.Width, Custody.Height);
        const unsigned char Timing[] =
        {
            static_cast<unsigned char>(Clock), static_cast<unsigned char>(Clock >> 8),
            Low(Custody.Width), Low(HorizontalBlank), HighPair(Custody.Width, HorizontalBlank),
            Low(Custody.Height), Low(VerticalBlank), HighPair(Custody.Height, VerticalBlank),
            48, 32, 0x35, 0x00,
            Low(Custody.WidthMm), Low(Custody.HeightMm), HighPair(Custody.WidthMm, Custody.HeightMm),
            0x00, 0x00, 0x1E,
        };
        for (unsigned int i = 0; i < sizeof(Timing); i++)
        {
            Result.Data[TimingOffset + i] = Timing[i];
        }

        // Range limits: 48-75 Hz, 30-255 kHz, 660 MHz
        Result.Data[80] = 0xFF;
        Result.Data[81] = 0x42;

        // Monitor name "Vibe42Window", serial string in hexadecimal
        constexpr unsigned char Name[] = { 'V', 'i', 'b', 'e', '4', '2', 'W', 'i', 'n', 'd', 'o', 'w', 0x0A };
        for (unsigned int i = 0; i < sizeof(Name); i++)
        {
            Result.Data[95 + i] = Name[i];
        }
        for (unsigned int i = 0; i < 8; i++)
        {
            const unsigned int Digit = (Custody.SerialNumber >> (28 - 4 * i)) & 0xF;
            Result.Data[113 + i] = static_cast<unsigned char>(Digit < 10 ? '0' + Digit : 'A' + Digit - 10);
        }

        unsigned int Total = 0;
        for (unsigned int i = 0; i < BlockSize - 1; i++)
        {
            Total += Result.Data[i];
        }
        Result.Data[BlockSize - 1] = static_cast<unsigned char>((256u - (Total % 256u)) % 256u);
        return Result;
    }

    constexpr unsigned int ProductOf(const unsigned char* Data)
    {
        return Data[10] | (Data[11] << 8);
    }

    constexpr unsigned int WidthOf(const unsigned char* Data)
    {
        return Data[TimingOffset + 2] | ((Data[TimingOffset + 4] & 0xF0) << 4);
    }

    constexpr unsigned int HeightOf(const unsigned char* Data)
    {
        return Data[TimingOffset + 5] | ((Data[TimingOffset + 7] & 0xF0) << 4);
    }

    constexpr VIBE42_DISPLAY_CUSTODY CustodySample = { 3840, 2160, 600, 340, 0x1234ABCD };
    constexpr Block CustodySampleEdid = MakeCustody(CustodySample);
    static_assert(IsValidCustody(CustodySample), "3840x2160 must fit the EDID fields");
    static_assert(Sum(CustodySampleEdid) % 256u == 0, "custody EDID checksum must make the block sum to zero");
    static_assert(ProductOf(CustodySampleEdid.Data) == CustodyProduct && ProductOf(Value.Data) == MainProduct,
        "the two monitors must differ in their product code");
    static_assert(WidthOf(CustodySampleEdid.Data) == 3840 && HeightOf(CustodySampleEdid.Data) == 2160,
        "the custody size must survive the EDID");
}
