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

static VOID
TestProcessVm(VOID)
{
    static ULONGLONG Staging[7][2048];
    const ULONGLONG Root = (1ULL << 48) + 0x100000;
    LG110_VM_RUN Runs[] = {
        {0x1ffc000, 0x200000, 0x8000, FALSE},
        {0xffffc0000ULL, 0x300000, 0x40000, TRUE},
        {0x1000000000ULL, 0x400000, 0x4000, FALSE}
    };
    PULONGLONG Table = &Staging[0][0];
    ULONG Bytes = sizeof(Staging);

    memset(Staging, 0xff, sizeof(Staging));
    HOST_CHECK(Lg110StageProcessVm(Table, Bytes - 16384, Root, Runs, 3) == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(Table[0] == MAXULONGLONG && Staging[5][2047] == MAXULONGLONG);
    HOST_CHECK(Lg110StageProcessVm(Table, Bytes, Root, Runs, 3) == STATUS_SUCCESS);
    HOST_CHECK(Table[0] == Root + 0x4001 && Table[1] == Root + 0x14001 && !Table[2]);
    HOST_CHECK(Staging[1][0] == Root + 0x8001 && Staging[1][1] == Root + 0xc001);
    HOST_CHECK(Staging[1][2047] == Root + 0x10001 && Staging[5][0] == Root + 0x18001);
    HOST_CHECK(!Staging[2][2046] && Staging[2][2047] == 0x200001 && Staging[3][0] == 0x204001);
    HOST_CHECK(!Staging[4][2031] && Staging[4][2032] == 0x300009 && Staging[4][2047] == 0x33c009);
    HOST_CHECK(Staging[6][0] == 0x400001 && !Staging[6][1] && !Staging[6][2047]);
    Runs[2].GpuVa -= 16384;
    HOST_CHECK(Lg110StageProcessVm(Table, Bytes, Root, Runs, 3) == STATUS_INVALID_PARAMETER);
    Runs[2].GpuVa = (1ULL << 40) - (1u << 20);
    HOST_CHECK(Lg110StageProcessVm(Table, Bytes, Root, Runs, 3) == STATUS_INVALID_PARAMETER);
    Runs[2].GpuVa -= 16384;
    Runs[2].Dma = 0x204000;
    HOST_CHECK(Lg110StageProcessVm(Table, Bytes, Root, Runs, 3) == STATUS_INVALID_PARAMETER);
    Runs[2].Dma = 1ULL << 40;
    HOST_CHECK(Lg110StageProcessVm(Table, Bytes, Root, Runs, 3) == STATUS_INVALID_PARAMETER);
    Runs[2].Dma -= 16384;
    HOST_CHECK(Lg110StageProcessVm(Table, Bytes, Root, Runs, 3) == STATUS_SUCCESS);
    HOST_CHECK(Staging[0][15] == Root + 0x14001 && Staging[5][2047] == Root + 0x18001);
    HOST_CHECK(Staging[6][1983] == 0xffffffc001ULL && !Staging[6][1984]);
    HOST_CHECK(Lg110StageProcessVm(Table, Bytes, 0x4000, Runs, 3) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageProcessVm(Table, Bytes, Root + 4, Runs, 3) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageProcessVm(Table, Bytes, Root, (LG110_VM_RUN *)Table, 1) == STATUS_INVALID_PARAMETER);
    Runs[0].GpuVa = 0;
    HOST_CHECK(Lg110StageProcessVm(Table, Bytes, Root, Runs, 3) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Staging[6][1983] == 0xffffffc001ULL);
}

static VOID
TestWddmVm(VOID)
{
    static ULONGLONG Pages[8][512];
    const ULONGLONG Root = (1ULL << 48) + 0x101000;
    LG110_VM_RUN Runs[] = {
        {0x3ffff000, 0x201000, 8192, FALSE},
        {(1ULL << 40) - 0x101000, 0x321000, 4096, TRUE}
    };
    PULONGLONG Table = Pages[0];

    memset(Pages, 0xa5, sizeof(Pages));
    HOST_CHECK(Lg110StageProcessVmEx(8192, Table, sizeof(Pages), Root, Runs, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110StageProcessVmEx(4096, Table, sizeof(Pages) - 4096, Root, Runs, 2) == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(Pages[0][0] == 0xa5a5a5a5a5a5a5a5ULL && Pages[7][511] == Pages[0][0]);
    HOST_CHECK(Lg110StageProcessVmEx(4096, Table, sizeof(Pages), Root, Runs, 2) == STATUS_SUCCESS);
    HOST_CHECK(Pages[0][0] == Root + 0x2001 && Pages[0][1] == Root + 0x4001 && !Pages[0][2]);
    HOST_CHECK(Pages[1][511] == Root + 0x6001 && !Pages[1][510]);
    HOST_CHECK(Pages[2][511] == Root + 0x3001 && Pages[3][511] == 0x201001);
    HOST_CHECK(Pages[4][0] == Root + 0x5001 && Pages[5][0] == 0x202001);
    HOST_CHECK(Pages[6][511] == Root + 0x7001 && Pages[7][255] == 0x321009 && !Pages[7][256]);
    Runs[1].Dma = 0x202000;
    HOST_CHECK(Lg110StageProcessVmEx(4096, Table, sizeof(Pages), Root, Runs, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Pages[7][255] == 0x321009);
}

int
main(void)
{
    TestProcessVm();
    TestWddmVm();
    TestEncoding();
    TestApertures();
    TestRejection();
    return HOST_CHECK_DONE();
}
