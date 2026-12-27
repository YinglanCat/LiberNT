/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Tests for memcpy, memmove, and memset alignment and overlap paths
 * COPYRIGHT:   Copyright 2026 Chenghao Liu <linkmecry@gmail.com>
 */

#include <apitest.h>
#include <string.h>

typedef void *(__cdecl *PFN_MEMCPY)(void *, const void *, size_t);
typedef void *(__cdecl *PFN_MEMMOVE)(void *, const void *, size_t);
typedef void *(__cdecl *PFN_MEMSET)(void *, int, size_t);

static PFN_MEMCPY p_memcpy;
static PFN_MEMMOVE p_memmove;
static PFN_MEMSET p_memset;

static unsigned char
pattern_byte(size_t index)
{
    return (unsigned char)(((index * 131u) + 17u) ^ 0x5Au);
}

static void
test_memcpy_alignments(void)
{
    static const size_t lengths[] = {
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 15, 16, 17, 23, 24, 31, 32, 33,
        39, 40, 47, 48, 63, 64, 65, 71, 72, 95, 96, 127, 128, 129, 255, 256, 263
    };
    unsigned char src_buf[512];
    unsigned char dst_buf[512];
    size_t dst_off, src_off, li, i;
    int mismatches = 0;

    for (dst_off = 0; dst_off < 8; dst_off++)
    {
        for (src_off = 0; src_off < 8; src_off++)
        {
            for (li = 0; li < _countof(lengths); li++)
            {
                size_t len = lengths[li];
                unsigned char *dst = dst_buf + 16 + dst_off;
                unsigned char *src = src_buf + 16 + src_off;
                void *ret;

                for (i = 0; i < sizeof(src_buf); i++)
                    src_buf[i] = pattern_byte(i + dst_off * 17 + src_off * 31 + len);
                for (i = 0; i < sizeof(dst_buf); i++)
                    dst_buf[i] = 0xCC;

                ret = p_memcpy(dst, src, len);
                if (ret != dst)
                {
                    mismatches++;
                    continue;
                }

                for (i = 0; i < 16 + dst_off; i++)
                {
                    if (dst_buf[i] != 0xCC)
                    {
                        mismatches++;
                        break;
                    }
                }
                for (i = 0; i < len; i++)
                {
                    if (dst[i] != src[i])
                    {
                        mismatches++;
                        break;
                    }
                }
                for (i = 16 + dst_off + len; i < sizeof(dst_buf); i++)
                {
                    if (dst_buf[i] != 0xCC)
                    {
                        mismatches++;
                        break;
                    }
                }
            }
        }
    }

    ok(mismatches == 0, "memcpy alignment matrix had %d mismatches\n", mismatches);
}

static void
test_memmove_overlap(void)
{
    static const size_t lengths[] = { 0, 1, 7, 8, 9, 15, 16, 31, 32, 33, 63, 64, 65, 131 };
    static const int deltas[] = { -73, -64, -33, -32, -31, -9, -8, -7, -1, 0, 1, 7, 8, 9, 31, 32, 33, 64, 73 };
    unsigned char buf[512];
    unsigned char expected[512];
    size_t base_off, li, di, i;
    int mismatches = 0;

    for (base_off = 0; base_off < 8; base_off++)
    {
        for (li = 0; li < _countof(lengths); li++)
        {
            size_t len = lengths[li];
            for (di = 0; di < _countof(deltas); di++)
            {
                int delta = deltas[di];
                size_t src_idx = 128 + base_off;
                size_t dst_idx = delta < 0 ? src_idx - (size_t)(-delta) : src_idx + (size_t)delta;
                void *ret;

                for (i = 0; i < sizeof(buf); i++)
                {
                    buf[i] = pattern_byte(i + li * 29 + di * 7);
                    expected[i] = buf[i];
                }

                if (delta < 0)
                {
                    for (i = 0; i < len; i++)
                        expected[dst_idx + i] = buf[src_idx + i];
                }
                else if (delta > 0)
                {
                    for (i = len; i > 0; i--)
                        expected[dst_idx + i - 1] = buf[src_idx + i - 1];
                }

                ret = p_memmove(buf + dst_idx, buf + src_idx, len);
                if (ret != buf + dst_idx || memcmp(buf, expected, sizeof(buf)) != 0)
                    mismatches++;
            }
        }
    }

    ok(mismatches == 0, "memmove overlap matrix had %d mismatches\n", mismatches);
}

static void
test_memset_alignments(void)
{
    static const size_t lengths[] = { 0, 1, 2, 7, 8, 9, 15, 16, 17, 31, 32, 63, 64, 65, 127, 128, 135 };
    static const int values[] = { 0x00, 0x5A, 0xFF, -1, 0x1234AB };
    unsigned char buf[256];
    size_t off, li, vi, i;
    int mismatches = 0;

    for (off = 0; off < 8; off++)
    {
        for (li = 0; li < _countof(lengths); li++)
        {
            size_t len = lengths[li];
            for (vi = 0; vi < _countof(values); vi++)
            {
                unsigned char fill = (unsigned char)(values[vi] & 0xFF);
                unsigned char guard = (fill == 0xA5) ? 0x3C : 0xA5;
                unsigned char *dst = buf + 16 + off;
                void *ret;

                for (i = 0; i < sizeof(buf); i++)
                    buf[i] = guard;

                ret = p_memset(dst, values[vi], len);
                if (ret != dst)
                {
                    mismatches++;
                    continue;
                }

                for (i = 0; i < 16 + off; i++)
                {
                    if (buf[i] != guard)
                    {
                        mismatches++;
                        break;
                    }
                }
                for (i = 0; i < len; i++)
                {
                    if (dst[i] != fill)
                    {
                        mismatches++;
                        break;
                    }
                }
                for (i = 16 + off + len; i < sizeof(buf); i++)
                {
                    if (buf[i] != guard)
                    {
                        mismatches++;
                        break;
                    }
                }
            }
        }
    }

    ok(mismatches == 0, "memset alignment matrix had %d mismatches\n", mismatches);
}

static void
test_memcpy_page_boundary(void)
{
    unsigned char *src_pages;
    unsigned char *dst_pages;
    unsigned char *src_data;
    unsigned char *dst_data;
    SYSTEM_INFO system_info;
    SIZE_T page_size;
    SIZE_T data_size;
    DWORD old_prot = 0;
    BOOL prot_ok;
    size_t src_off, dst_off, len, i;
    int mismatches = 0;

    GetSystemInfo(&system_info);
    page_size = system_info.dwPageSize;
    ok(page_size >= 4096, "Unexpected dwPageSize %lu\n", (unsigned long)page_size);
    if (page_size < 4096)
        return;

    data_size = 2 * page_size;
    src_pages = VirtualAlloc(NULL, 4 * page_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    dst_pages = VirtualAlloc(NULL, 4 * page_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    ok(src_pages != NULL && dst_pages != NULL, "VirtualAlloc failed\n");
    if (!src_pages || !dst_pages)
    {
        if (src_pages) VirtualFree(src_pages, 0, MEM_RELEASE);
        if (dst_pages) VirtualFree(dst_pages, 0, MEM_RELEASE);
        return;
    }

    prot_ok = VirtualProtect(src_pages, page_size, PAGE_NOACCESS, &old_prot) &&
              VirtualProtect(src_pages + 3 * page_size, page_size, PAGE_NOACCESS, &old_prot) &&
              VirtualProtect(dst_pages, page_size, PAGE_NOACCESS, &old_prot) &&
              VirtualProtect(dst_pages + 3 * page_size, page_size, PAGE_NOACCESS, &old_prot);
    ok(prot_ok, "VirtualProtect guard pages failed\n");
    if (!prot_ok)
    {
        VirtualFree(src_pages, 0, MEM_RELEASE);
        VirtualFree(dst_pages, 0, MEM_RELEASE);
        return;
    }

    src_data = src_pages + page_size;
    dst_data = dst_pages + page_size;

    for (i = 0; i < data_size; i++)
        src_data[i] = pattern_byte(i ^ 0xA3u);

    ok(p_memcpy(dst_pages, src_pages, 0) == dst_pages, "memcpy len=0 return mismatch\n");
    ok(p_memmove(dst_pages, src_pages, 0) == dst_pages, "memmove len=0 return mismatch\n");
    ok(p_memset(dst_pages, 0x5A, 0) == dst_pages, "memset len=0 return mismatch\n");

    for (src_off = 0; src_off < 8; src_off++)
    {
        for (dst_off = 0; dst_off < 8; dst_off++)
        {
            for (len = 0; len <= 96; len++)
            {
                unsigned char *src = src_data + src_off;
                unsigned char *dst = dst_data + dst_off;
                memset(dst_data, 0xCC, 128);
                if (p_memcpy(dst, src, len) != dst)
                    mismatches++;
                for (i = 0; i < len; i++)
                {
                    if (dst[i] != src[i])
                    {
                        mismatches++;
                        break;
                    }
                }
            }
        }
    }

    for (src_off = 0; src_off < 8; src_off++)
    {
        for (dst_off = 0; dst_off < 8; dst_off++)
        {
            for (len = 1; len <= 96; len++)
            {
                unsigned char *src = src_data + page_size - 32 + src_off;
                unsigned char *dst = dst_data + page_size - 32 + dst_off;
                memset(dst_data + page_size - 48, 0xCC, 160);
                if (p_memcpy(dst, src, len) != dst)
                    mismatches++;
                for (i = 0; i < len; i++)
                {
                    if (dst[i] != src[i])
                    {
                        mismatches++;
                        break;
                    }
                }
            }
        }
    }

    for (len = 1; len <= 96; len++)
    {
        unsigned char *src = src_data + data_size - len;
        for (dst_off = 0; dst_off < 8; dst_off++)
        {
            unsigned char *dst = dst_data + data_size - len - dst_off;
            memset(dst_data + data_size - 128, 0xCC, 128);
            if (p_memcpy(dst, src, len) != dst)
                mismatches++;
            for (i = 0; i < len; i++)
            {
                if (dst[i] != src[i])
                {
                    mismatches++;
                    break;
                }
            }
        }
    }

    {
        static const int ov_deltas[] = { -17, -8, -1, 1, 8, 17 };
        size_t di;

        for (di = 0; di < ARRAY_SIZE(ov_deltas); di++)
        {
            int delta = ov_deltas[di];
            size_t base_positions[3];
            size_t bi;

            base_positions[0] = (delta < 0) ? (size_t)(-delta) : 0;
            base_positions[1] = page_size - 32;
            base_positions[2] = data_size - 96 - ((delta > 0) ? (size_t)delta : 0);

            for (bi = 0; bi < 3; bi++)
            {
                for (len = 1; len <= 96; len++)
                {
                    size_t src_pos = base_positions[bi];
                    size_t dst_pos = delta < 0 ? src_pos - (size_t)(-delta) : src_pos + (size_t)delta;

                    memcpy(dst_data, src_data, data_size);
                    if (p_memmove(dst_data + dst_pos, dst_data + src_pos, len) != dst_data + dst_pos)
                        mismatches++;
                    for (i = 0; i < len; i++)
                    {
                        if (dst_data[dst_pos + i] != src_data[src_pos + i])
                        {
                            mismatches++;
                            break;
                        }
                    }
                }
            }
        }
    }

    for (len = 0; len <= 96; len++)
    {
        unsigned char *dst_head = dst_data;
        unsigned char *dst_cross = dst_data + page_size - (len / 2);
        unsigned char *dst_tail = dst_data + data_size - len;
        if (p_memset(dst_head, 0x3D, len) != dst_head)
            mismatches++;
        for (i = 0; i < len; i++)
        {
            if (dst_head[i] != 0x3D)
            {
                mismatches++;
                break;
            }
        }
        if (p_memset(dst_cross, 0x5B, len) != dst_cross)
            mismatches++;
        for (i = 0; i < len; i++)
        {
            if (dst_cross[i] != 0x5B)
            {
                mismatches++;
                break;
            }
        }
        if (p_memset(dst_tail, 0x7E, len) != dst_tail)
            mismatches++;
        for (i = 0; i < len; i++)
        {
            if (dst_tail[i] != 0x7E)
            {
                mismatches++;
                break;
            }
        }
    }

    ok(mismatches == 0, "memcpy page-boundary guard tests had %d mismatches\n", mismatches);
    VirtualFree(src_pages, 0, MEM_RELEASE);
    VirtualFree(dst_pages, 0, MEM_RELEASE);
}

START_TEST(memcpy)
{
    HMODULE hMod = GetModuleHandleA(TEST_DLL_NAME);
    ok(hMod != NULL, "GetModuleHandleA(%s) failed\n", TEST_DLL_NAME);
    if (!hMod)
        return;

    p_memcpy = (PFN_MEMCPY)GetProcAddress(hMod, "memcpy");
    p_memmove = (PFN_MEMMOVE)GetProcAddress(hMod, "memmove");
    p_memset = (PFN_MEMSET)GetProcAddress(hMod, "memset");
    ok(p_memcpy != NULL && p_memmove != NULL && p_memset != NULL,
       "Missing exports in %s (%p %p %p)\n", TEST_DLL_NAME, p_memcpy, p_memmove, p_memset);
    if (!p_memcpy || !p_memmove || !p_memset)
        return;

    test_memcpy_alignments();
    test_memmove_overlap();
    test_memset_alignments();
    test_memcpy_page_boundary();
}
