/* Только для стенда ПК: assembly.h декодера Helix без ассемблера. В Helix для Windows — вставки MSVC x86
 * (__asm), у clang x64 их нет; здесь те же операции на C с 64-битными целыми. Стенд (tests/tgv_host.py)
 * кладёт этот файл вместо real/assembly.h в свою копию Helix; модуль ESP собирается с настоящим. */
#ifndef _ASSEMBLY_H
#define _ASSEMBLY_H

typedef long long Word64;

static __inline int MULSHIFT32(int x, int y) { return (int)(((long long)x * (long long)y) >> 32); }

static __inline int FASTABS(int x)
{
    int sign = x >> (sizeof(int) * 8 - 1);
    x ^= sign;
    x -= sign;
    return x;
}

static __inline int CLZ(int x)
{
    int n = 0;
    if (!x)
        return (int)(sizeof(int) * 8);
    while (!(x & 0x80000000)) {
        n++;
        x <<= 1;
    }
    return n;
}

static __inline Word64 MADD64(Word64 sum, int a, int b) { return sum + (long long)a * (long long)b; }
static __inline Word64 SHL64(Word64 x, int n) { return x << n; }
static __inline Word64 SAR64(Word64 x, int n) { return x >> n; }

#endif
