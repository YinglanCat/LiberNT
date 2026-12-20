/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Validate and stage the AOSC LG100 command processor image
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "lg110.h"
#include <rsna_sha256.h>

C_ASSERT(LG110_CP_BYTES <= 0x10000 && LG110_CP_BYTES % sizeof(ULONG) == 0);

NTSTATUS
Lg110PrepareCp(const UCHAR *Image, SIZE_T Bytes, ULONG *Words, ULONG Capacity, ULONG *WordCount)
{
    static const UCHAR Expected[RSNA_SHA256_DIGEST_LEN] = {
        0x02, 0x6f, 0x8d, 0xe8, 0xbf, 0x47, 0xe8, 0xd5, 0x39, 0xb0, 0xe2, 0xb3, 0x0b, 0x01, 0x18, 0x69,
        0x61, 0xc6, 0xd4, 0xcc, 0x24, 0xa4, 0x9e, 0x26, 0x4f, 0x24, 0x0f, 0x61, 0xa0, 0x03, 0x03, 0x1a
    };
    UCHAR Digest[RSNA_SHA256_DIGEST_LEN];
    ULONG Index;

    if (!WordCount)
        return STATUS_INVALID_PARAMETER;
    *WordCount = 0;
    if (!Image || !Words || ((ULONG_PTR)Words & (sizeof(ULONG) - 1)))
        return STATUS_INVALID_PARAMETER;
    if (Bytes != LG110_CP_BYTES)
        return STATUS_INVALID_IMAGE_FORMAT;
    if (Capacity < LG110_CP_WORDS)
        return STATUS_BUFFER_TOO_SMALL;

    RtlMoveMemory(Words, Image, Bytes);
    RsnaSha256(Words, Bytes, Digest);
    for (Index = 0; Index < sizeof(Digest); ++Index)
    {
        if (Digest[Index] != Expected[Index])
        {
            RtlZeroMemory(Words, Bytes);
            return STATUS_INVALID_IMAGE_HASH;
        }
    }
    *WordCount = LG110_CP_WORDS;
    return STATUS_SUCCESS;
}
