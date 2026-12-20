/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise LiberNT XDMA packets in a private AOSC DRM address space
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <loonggpu_drm.h>
#include "../lg110_packets.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define CALL(op, arg) do { if (ioctl(Fd, DRM_IOCTL_LOONGGPU_##op, &(arg)) < 0) { perror(#op); exit(1); } } while (0)
#define BLOCK (8u << 20)
#define FRAME (1920u * 1080u * 4u)
#define CAPACITY 4096u
#define GUARD 256u
#define PATTERN 0x13579bdfu
#define SENTINEL 0x5a5a5a5au

static int Fd;
static uint32_t Context, List;
static struct drm_loonggpu_bo_list_entry Entries[3];
static volatile uint32_t *Cpu[3];
static LG110_GPU_SPAN Span[3];

static void Allocate(unsigned Index, uint64_t Va)
{
    union drm_loonggpu_gem_create Create;
    union drm_loonggpu_gem_mmap Map = {0};
    struct drm_loonggpu_gem_va Bind = {0};
    memset(&Create, 0, sizeof(Create));
    Create.in.bo_size = BLOCK;
    Create.in.alignment = 65536;
    Create.in.domains = Index ? LOONGGPU_GEM_DOMAIN_VRAM : LOONGGPU_GEM_DOMAIN_GTT;
    Create.in.domain_flags = LOONGGPU_GEM_CREATE_CPU_ACCESS_REQUIRED;
    CALL(GEM_CREATE, Create);
    Entries[Index].bo_handle = Bind.handle = Map.in.handle = Create.out.handle;
    CALL(GEM_MMAP, Map);
    Cpu[Index] = mmap(NULL, BLOCK, PROT_READ | PROT_WRITE, MAP_SHARED, Fd, Map.out.addr_ptr);
    CHECK(Cpu[Index] != MAP_FAILED);
    Bind.operation = LOONGGPU_VA_OP_MAP;
    Bind.flags = LOONGGPU_VM_PAGE_READABLE | (Index ? LOONGGPU_VM_PAGE_WRITEABLE : LOONGGPU_VM_PAGE_EXECUTABLE);
    Bind.va_address = Va;
    Bind.map_size = BLOCK;
    CALL(GEM_VA, Bind);
    Span[Index].GpuVa = Va + (Index ? GUARD : 0);
    Span[Index].SizeBytes = Index ? BLOCK - 2 * GUARD : BLOCK;
    for (unsigned i = 0; i < BLOCK / 4; ++i)
        Cpu[Index][i] = SENTINEL;
}

static void Submit(const uint32_t *Words, size_t Count)
{
    struct drm_loonggpu_cs_chunk_ib Ib = {0};
    struct drm_loonggpu_cs_chunk Chunk = {0};
    uint64_t Address = (uintptr_t)&Chunk;
    union drm_loonggpu_cs Cs = {0};
    union drm_loonggpu_wait_cs Wait = {0};
    struct timespec Now;

    CHECK(Count && Count <= CAPACITY && !(Count % 8));
    for (size_t i = 0; i < Count; ++i)
        Cpu[0][i] = Words[i];
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (size_t i = 0; i < Count; ++i)
        CHECK(Cpu[0][i] == Words[i]);
    Ib.va_start = Span[0].GpuVa;
    Ib.ib_bytes = Count * 4;
    Ib.ip_type = LOONGGPU_HW_IP_DMA;
    Chunk.chunk_id = LOONGGPU_CHUNK_ID_IB;
    Chunk.length_dw = sizeof(Ib) / 4;
    Chunk.chunk_data = (uintptr_t)&Ib;
    Cs.in.ctx_id = Context;
    Cs.in.bo_list_handle = List;
    Cs.in.num_chunks = 1;
    Cs.in.chunks = (uintptr_t)&Address;
    CALL(CS, Cs);
    CHECK(Cs.out.handle != 0);
    CHECK(!clock_gettime(CLOCK_MONOTONIC, &Now));
    Wait.in.handle = Cs.out.handle;
    Wait.in.timeout = (Now.tv_sec + 2ULL) * 1000000000 + Now.tv_nsec;
    Wait.in.ctx_id = Context;
    Wait.in.ip_type = LOONGGPU_HW_IP_DMA;
    CALL(WAIT_CS, Wait);
    CHECK(Wait.out.status == 0);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    printf("XDMA header=%08x dwords=%zu fence=%" PRIu64 " complete\n", Words[0], Count, (uint64_t)Cs.out.handle);
}

static uint32_t Pixel(unsigned Offset)
{
    return PATTERN ^ ((Offset / 4) * 0x9e3779b9u);
}

static void CheckBuffers(unsigned Last, unsigned Bytes)
{
    for (unsigned Index = 1; Index <= 2; ++Index)
        for (unsigned i = 0; i < BLOCK; i += 4)
        {
            uint32_t Expected = Index <= Last && i >= GUARD && i < GUARD + Bytes ? PATTERN : SENTINEL;
            if (Last == 2 && i >= GUARD && i < GUARD + Bytes)
                Expected = Pixel(i - GUARD);
            uint32_t Actual = Cpu[Index][i / 4];
            if (Actual != Expected)
            {
                fprintf(stderr, "BO %u +%u: %08x expected %08x\n", Index, i, Actual, Expected);
                exit(1);
            }
        }
}

static void CheckRectangle(uint32_t *Words)
{
    const unsigned SrcPitch = 4096, DstPitch = 7680, Width = 640 * 4, Height = 359;
    const unsigned SrcStart = 21 * SrcPitch + 16 * 4, DstStart = 95 * DstPitch + 82 * 4;
    LG110_GPU_SPAN Src = Span[1], Dst = Span[2];
    Src.GpuVa += SrcStart;
    Src.SizeBytes -= SrcStart;
    Dst.GpuVa += DstStart;
    Dst.SizeBytes -= DstStart;
    Submit(Words, Lg110BuildXdmaCopyRect(Words, CAPACITY, Dst, DstPitch, Src, SrcPitch, Width, Height));
    for (unsigned i = 0; i < BLOCK; i += 4)
    {
        unsigned Offset = i - GUARD;
        unsigned Row = (Offset - DstStart) / DstPitch, Column = (Offset - DstStart) % DstPitch;
        uint32_t Expected = Offset < FRAME ? Pixel(Offset) : SENTINEL;
        CHECK(Cpu[1][i / 4] == Expected);
        if (Offset >= DstStart && Row < Height && Column < Width)
            Expected = Pixel(SrcStart + Row * SrcPitch + Column);
        CHECK(Cpu[2][i / 4] == Expected);
    }
    printf("PASS: %ux%u rectangle, pitches %u -> %u, both BOs and guards verified\n",
           Width / 4, Height, SrcPitch, DstPitch);
}

int main(int argc, char **argv)
{
    struct drm_loonggpu_info_device Device = {0};
    struct drm_loonggpu_info_hw_ip Dma = {0};
    struct drm_loonggpu_info Info = {0};
    union drm_loonggpu_ctx Ctx = {0};
    union drm_loonggpu_bo_list Bos = {0};
    uint32_t Words[CAPACITY] = {0};
    const unsigned Bytes = FRAME;
    const uint64_t Base = 0x10000000;
    setvbuf(stdout, NULL, _IONBF, 0);
    CHECK(argc == 1 || (argc == 2 && !strcmp(argv[1], "--submit")));
    Fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    CHECK(Fd >= 0);
    Info.query = LOONGGPU_INFO_DEV_INFO;
    Info.return_size = sizeof(Device);
    Info.return_pointer = (uintptr_t)&Device;
    CALL(INFO, Info);
    Info.query = LOONGGPU_INFO_HW_IP_INFO;
    Info.query_hw_ip.type = LOONGGPU_HW_IP_DMA;
    Info.return_size = sizeof(Dma);
    Info.return_pointer = (uintptr_t)&Dma;
    CALL(INFO, Info);
    printf("GPU=%04x rev=%02x VA=[%llx,%llx) align=%u DMA rings=%x IB align=%u/%u\n",
           Device.device_id, Device.pci_rev, (unsigned long long)Device.virtual_address_offset,
           (unsigned long long)Device.virtual_address_max, Device.virtual_address_alignment,
           Dma.available_rings, Dma.ib_start_alignment, Dma.ib_size_alignment);
    CHECK(Device.device_id == 0x7a25 && Device.pci_rev == 1 && (Dma.available_rings & 1));
    CHECK(Dma.ib_start_alignment == 256 && Dma.ib_size_alignment == 8);
    CHECK(Device.virtual_address_offset <= Base && Device.virtual_address_max >= Base + 6 * BLOCK);
    CHECK(Device.virtual_address_alignment && BLOCK % Device.virtual_address_alignment == 0);
    Ctx.in.op = LOONGGPU_CTX_OP_ALLOC_CTX;
    Ctx.in.priority = LOONGGPU_CTX_PRIORITY_NORMAL;
    CALL(CTX, Ctx);
    Context = Ctx.out.alloc.ctx_id;
    for (unsigned i = 0; i < 3; ++i)
        Allocate(i, Base + 2 * BLOCK * i);
    Bos.in.operation = LOONGGPU_BO_LIST_OP_CREATE;
    Bos.in.bo_number = 3;
    Bos.in.bo_info_size = sizeof(Entries[0]);
    Bos.in.bo_info_ptr = (uintptr_t)Entries;
    CALL(BO_LIST, Bos);
    List = Bos.out.list_handle;
    CheckBuffers(0, Bytes);
    puts("private BO maps and residency list ready");
    if (argc == 2)
    {
        Submit(Words, Lg110BuildXdmaFill(Words, CAPACITY, Span[1], PATTERN, Bytes));
        CheckBuffers(1, Bytes);
        for (unsigned i = 0; i < Bytes; i += 4)
            Cpu[1][(i + GUARD) / 4] = Pixel(i);
        Submit(Words, Lg110BuildXdmaCopy(Words, CAPACITY, Span[2], Span[1], Bytes));
        CheckBuffers(2, Bytes);
        printf("PASS: %u bytes filled and copied, all guards intact\n", Bytes);
        CheckRectangle(Words);
    }
    for (unsigned i = 0; i < 3; ++i)
        CHECK(!munmap((void *)Cpu[i], BLOCK));
    return close(Fd) != 0;
}
