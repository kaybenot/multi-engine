#ifndef ME_CULLBITS_SLANG
#define ME_CULLBITS_SLANG
// Bit fields of the culling passes (culling.slang and the passes after it, src/GpuDriven.cpp): one bit per item (or draw) of a
// view that is kept. Counting the bits before an item gives its place among the kept ones, so what is drawn keeps the
// order of the CPU's lists on every run and every GPU; with an atomic counter the places would follow the GPU's threads, and
// where two surfaces have the same depth another one could win in every frame.
// A field of n bits: n / 32 words (rounded up), then how many bits are set in every 1024 (n / 1024 words, rounded up).

uint meBitWords(uint n) { return (n + 31) / 32; }
uint meBitFieldSize(uint n) { return meBitWords(n) + (n + 1023) / 1024; }

// How many of the bits [from, to) of the field at `field` are set. n: the field's size in bits; from <= to < n.
uint meCountBits(StructuredBuffer<uint> bits, uint field, uint n, uint from, uint to)
{
    uint word = from >> 5;
    const uint last = to >> 5;
    const uint head = 0xFFFFFFFFu << (from & 31), tail = (1u << (to & 31)) - 1u;
    if (word == last)
        return countbits(bits[field + word] & head & tail);
    uint count = countbits(bits[field + word] & head) + countbits(bits[field + last] & tail);
    ++word;
    const uint sums = field + meBitWords(n);
    while (word < last)
    {
        if ((word & 31) == 0 && word + 32 <= last)
        {
            count += bits[sums + (word >> 5)];
            word += 32;
        }
        else
        {
            count += countbits(bits[field + word]);
            ++word;
        }
    }
    return count;
}

#endif
