/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Check LG110 GART leaf encoding, aperture limits and failure atomicity
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../vm.h"
#include <hostrt.h>

static VOID
TestEncoding(VOID)
{
    const ULONGLONG Pages[] = {0x1234568000ULL, 0x4000, 0xffffffc000ULL};
    ULONGLONG Entries[] = {11, 22, 33, 44, 55};
    LG110_GART_STAGING Table = {Entries, 5, 16384, 40};

    HOST_CHECK(Lg110StageGartPtes(&Table, 0x4000, Pages, 3, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Entries[0] == 11 && Entries[4] == 55);
    HOST_CHECK(Entries[1] == 0x1234568009ULL);
    HOST_CHECK(Entries[2] == 0x4009);
    HOST_CHECK(Entries[3] == 0xffffffc009ULL);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0x4000, Pages, 3, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Entries[1] == 0x1234568001ULL);
    HOST_CHECK(Entries[2] == 0x4001);
    HOST_CHECK(Entries[3] == 0xffffffc001ULL);
    HOST_CHECK(Entries[0] == 11 && Entries[4] == 55);
}

static VOID
TestApertures(VOID)
{
    static ULONGLONG Entries[32768];
    const ULONGLONG Pages[] = {0xfffff000, 0x1000};
    const ULONGLONG LargePages[] = {0xffffc000, 0x8000};
    LG110_GART_STAGING Table = {Entries, RTL_NUMBER_OF(Entries), 4096, 32};

    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Pages, 2, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Entries[0] == 0xfffff001 && Entries[1] == 0x1001);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0x07fff000, Pages, 1, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Entries[32767] == 0xfffff009);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0x07fff000, Pages, 2, FALSE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0x08000000, Pages, 1, FALSE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Entries[32767] == 0xfffff009);

    Table.GpuPageBytes = 16384;
    HOST_CHECK(Lg110StageGartPtes(&Table, 0x0fffc000, Pages, 1, TRUE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0x0fffc000, LargePages, 1, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Entries[16383] == 0xffffc001);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0x0fffc000, LargePages, 2, TRUE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0x10000000, LargePages, 1, TRUE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Entries[16383] == 0xffffc001 && Entries[16384] == 0);
}

static VOID
TestRejection(VOID)
{
    ULONGLONG Pages[] = {0x8000, 0x4001};
    ULONGLONG Entries[] = {0x4000, 0x8000, 0xc000};
    LG110_GART_STAGING Table = {Entries, 3, 16384, 40};

    HOST_CHECK(Lg110StageGartPtes(NULL, 0, Pages, 1, FALSE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, NULL, 1, FALSE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Pages, 0, FALSE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Pages, MAXULONG, FALSE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Pages, 1, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0x1000, Pages, 1, FALSE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageGartPtes(&Table, 1ULL << 32, Pages, 1, FALSE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0x8000, Pages, 2, FALSE) == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0xc000, Pages, 1, FALSE) == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Entries + 1, 2, FALSE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0x4000, Entries, 2, FALSE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Pages, 2, TRUE) == STATUS_INVALID_PARAMETER);
    Pages[1] = 1ULL << 40;
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Pages, 2, TRUE) == STATUS_INVALID_PARAMETER);
    Pages[1] = 1ULL << 48;
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Pages, 2, TRUE) == STATUS_INVALID_PARAMETER);
    Table.DmaBits = 32;
    Pages[1] = 1ULL << 32;
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Pages, 2, TRUE) == STATUS_INVALID_PARAMETER);
    Table.DmaBits = 64;
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Pages, 1, TRUE) == STATUS_INVALID_PARAMETER);
    Table.DmaBits = 40;
    Table.GpuPageBytes = 8192;
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Pages, 1, TRUE) == STATUS_INVALID_PARAMETER);
    Table.GpuPageBytes = 4096;
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, (const ULONGLONG *)((const UCHAR *)Pages + 1), 1, TRUE) ==
               STATUS_INVALID_PARAMETER);
    Table.Entries = (ULONGLONG *)((UCHAR *)Entries + 1);
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Pages, 1, TRUE) == STATUS_INVALID_PARAMETER);
    Table.Entries = NULL;
    HOST_CHECK(Lg110StageGartPtes(&Table, 0, Pages, 1, TRUE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Entries[0] == 0x4000 && Entries[1] == 0x8000 && Entries[2] == 0xc000);
}

int
main(void)
{
    TestEncoding();
    TestApertures();
    TestRejection();
    return HOST_CHECK_DONE();
}
