/*
 * PROJECT:     LiberNT Kernel
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     LoongArch64 IMPCTL1.STFILL processor errata helpers
 * COPYRIGHT:   Copyright 2026 LiberNT Contributors
 */

#pragma once

#define LA64_CSR_IMPCTL1                0x80
#define LA64_IMPCTL1_STFILL             (1ULL << 8)
#define LA64_PRID_LA464_MASK            0x00FFFFF0UL
#define LA64_PRID_LA464                 0x0014C010UL
#define LA64_PRID_LA664_MASK            0x00FFF000UL
#define LA64_PRID_LA664                 0x0014D000UL

typedef struct _KI_LA64_IMPCTL1_RESULT
{
    BOOLEAN Matched;
    BOOLEAN Wrote;
    BOOLEAN Verified;
    ULONG ProcessorId;
    ULONG64 Before;
    ULONG64 After;
} KI_LA64_IMPCTL1_RESULT, *PKI_LA64_IMPCTL1_RESULT;

typedef ULONG64 (*PKI_LA64_CSR_READ)(_In_opt_ PVOID Context);
typedef VOID (*PKI_LA64_CSR_WRITE)(_In_opt_ PVOID Context, _In_ ULONG64 Value);

static __inline
BOOLEAN
KiLa64IsLa464Prid(
    _In_ ULONG ProcessorId)
{
    return (ProcessorId & LA64_PRID_LA464_MASK) == LA64_PRID_LA464;
}

static __inline
BOOLEAN
KiLa64IsLa664Prid(
    _In_ ULONG ProcessorId)
{
    return (ProcessorId & LA64_PRID_LA664_MASK) == LA64_PRID_LA664;
}

static __inline
BOOLEAN
KiLa64NeedsImpctl1StfillClear(
    _In_ ULONG ProcessorId)
{
    return KiLa64IsLa464Prid(ProcessorId) || KiLa64IsLa664Prid(ProcessorId);
}

static __inline
ULONG64
KiLa64ComputeImpctl1Value(
    _In_ ULONG ProcessorId,
    _In_ ULONG64 CurrentImpCtl1)
{
    if (!KiLa64NeedsImpctl1StfillClear(ProcessorId))
        return CurrentImpCtl1;

    return CurrentImpCtl1 & ~LA64_IMPCTL1_STFILL;
}

static __inline
BOOLEAN
KiLa64ApplyImpctl1StfillWorkaround(
    _In_ ULONG ProcessorId,
    _In_opt_ PKI_LA64_CSR_READ ReadCsr,
    _In_opt_ PKI_LA64_CSR_WRITE WriteCsr,
    _In_opt_ PVOID Context,
    _Out_opt_ PKI_LA64_IMPCTL1_RESULT Result)
{
    KI_LA64_IMPCTL1_RESULT LocalResult;
    ULONG64 Before;
    ULONG64 Target;
    ULONG64 After;

    LocalResult.Matched = FALSE;
    LocalResult.Wrote = FALSE;
    LocalResult.Verified = FALSE;
    LocalResult.ProcessorId = ProcessorId;
    LocalResult.Before = 0;
    LocalResult.After = 0;

    if (!KiLa64NeedsImpctl1StfillClear(ProcessorId))
    {
        if (Result != NULL)
            *Result = LocalResult;
        return FALSE;
    }

    LocalResult.Matched = TRUE;
    if (ReadCsr == NULL || WriteCsr == NULL)
    {
        if (Result != NULL)
            *Result = LocalResult;
        return FALSE;
    }

    Before = ReadCsr(Context);
    Target = KiLa64ComputeImpctl1Value(ProcessorId, Before);
    LocalResult.Before = Before;
    LocalResult.After = Before;

    if (Target != Before)
    {
        WriteCsr(Context, Target);
        LocalResult.Wrote = TRUE;
        After = ReadCsr(Context);
        LocalResult.After = After;
    }
    else
    {
        After = Before;
    }

    LocalResult.Verified = ((After & LA64_IMPCTL1_STFILL) == 0);
    if (Result != NULL)
        *Result = LocalResult;

    return LocalResult.Verified;
}
