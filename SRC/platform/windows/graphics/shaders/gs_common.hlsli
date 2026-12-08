// The swizzle and pixel access of gs_memory.cpp. `mem` is declared by the including shader.
static const uint CLUT_BASE = 4194304;
uint ldw(uint i) { return mem.Load((i & 0xFFFFF) << 2); }
void stw(uint i, uint v) { mem.Store((i & 0xFFFFF) << 2, v); }
void mergew(uint i, uint mask, uint v)
{
    uint a = (i & 0xFFFFF) << 2;
    uint o;
    mem.InterlockedAnd(a, ~mask, o);
    mem.InterlockedOr(a, v & mask, o);
}
uint block32(uint bx, uint by) { return (bx & 1) | ((by & 1) << 1) | (((bx >> 1) & 1) << 2) | (((by >> 1) & 1) << 3) | ((bx >> 2) << 4); }
uint block16(uint bx, uint by) { return (by & 1) | ((bx & 1) << 1) | (((by >> 1) & 1) << 2) | (((bx >> 1) & 1) << 3) | ((by >> 2) << 4); }
uint block16S(uint bx, uint by) { return (by & 1) | ((bx & 1) << 1) | (((by >> 2) & 1) << 2) | (((by >> 1) & 1) << 3) | (((bx >> 1) & 1) << 4); }
uint column32(uint x, uint y) { return (y >> 1) * 16 + (x >> 1) * 4 + (y & 1) * 2 + (x & 1); }
uint column16(uint x, uint y) { return (y >> 1) * 32 + ((x >> 1) & 3) * 8 + (y & 1) * 4 + (x & 1) * 2 + (x >> 3); }
uint column8(uint x, uint y)
{
    uint c = y >> 2, r = y & 3;
    uint k = (x & 7) ^ ((r >> 1) * 4) ^ ((c & 1) * 4);
    return c * 64 + (k & 1) * 4 + (k >> 1) * 16 + (x >> 3) * 2 + (r & 1) * 8 + (r >> 1);
}
uint column4(uint x, uint y)
{
    uint c = y >> 2, r = y & 3;
    uint k = (x & 7) ^ ((r >> 1) * 4) ^ ((c & 1) * 4);
    return c * 128 + (k & 1) * 8 + (k >> 1) * 32 + (x >> 3) * 2 + (r & 1) * 16 + (r >> 1);
}
bool is16(uint psm) { return psm == 0x02 || psm == 0x0A || psm == 0x32 || psm == 0x3A; }
uint pixelAddress(uint psm, uint bp, uint bw, uint x, uint y)
{
    x &= 2047;
    y &= 2047;
    uint bxor = psm >= 0x30 ? 0x18 : 0;
    uint l = 0; // 0 L32, 1 L16, 2 L16S, 3 L8, 4 L4
    if (psm == 0x02 || psm == 0x32) l = 1;
    else if (psm == 0x0A || psm == 0x3A) l = 2;
    else if (psm == 0x13) l = 3;
    else if (psm == 0x14) l = 4;
    // Page, block and in-block coordinates with constant shifts per layout (gs_memory.cpp's
    // info()). Observed: with the sizes held in variables and shifted by them, optimised shaders
    // put every odd page one page too far right on WARP; constant shifts do not.
    uint page, blk, col, upb;
    [branch] if (l == 0) {
        page = (y >> 5) * bw + (x >> 6);
        blk = block32((x >> 3) & 7, (y >> 3) & 3); col = column32(x & 7, y & 7); upb = 64;
    } else if (l == 1) {
        page = (y >> 6) * bw + (x >> 6);
        blk = block16((x >> 4) & 3, (y >> 3) & 7); col = column16(x & 15, y & 7); upb = 128;
    } else if (l == 2) {
        page = (y >> 6) * bw + (x >> 6);
        blk = block16S((x >> 4) & 3, (y >> 3) & 7); col = column16(x & 15, y & 7); upb = 128;
    } else if (l == 3) {
        page = (y >> 6) * (bw >> 1) + (x >> 7);
        blk = block32((x >> 4) & 7, (y >> 4) & 3); col = column8(x & 15, y & 15); upb = 256;
    } else {
        page = (y >> 7) * (bw >> 1) + (x >> 7);
        blk = block16((x >> 5) & 3, (y >> 4) & 7); col = column4(x & 31, y & 15); upb = 512;
    }
    uint block = (bp + page * 32 + (blk ^ bxor)) & 16383;
    return block * upb + col;
}
uint readPixel(uint psm, uint bp, uint bw, uint x, uint y)
{
    uint a = pixelAddress(psm, bp, bw, x, y);
    if (psm == 0x00 || psm == 0x30) return ldw(a);
    if (psm == 0x01 || psm == 0x31) return ldw(a) & 0xFFFFFF;
    if (is16(psm)) return (ldw(a >> 1) >> ((a & 1) * 16)) & 0xFFFF;
    if (psm == 0x13) return (ldw(a >> 2) >> ((a & 3) * 8)) & 0xFF;
    if (psm == 0x14) return (ldw(a >> 3) >> ((a & 7) * 4)) & 0xF;
    if (psm == 0x1B) return ldw(a) >> 24;
    if (psm == 0x24) return (ldw(a) >> 24) & 0xF;
    return ldw(a) >> 28;
}
// Pixels of the 32/24-bit layouts own their word; smaller ones share it with neighbours, which
// other threads may be writing at the same time, so those merge atomically.
void writePixel(uint psm, uint bp, uint bw, uint x, uint y, uint v)
{
    uint a = pixelAddress(psm, bp, bw, x, y);
    if (psm == 0x00 || psm == 0x30) stw(a, v);
    else if (psm == 0x01 || psm == 0x31) stw(a, (ldw(a) & 0xFF000000) | (v & 0xFFFFFF));
    else if (is16(psm)) { uint s = (a & 1) * 16; mergew(a >> 1, 0xFFFFu << s, v << s); }
    else if (psm == 0x13) { uint s = (a & 3) * 8; mergew(a >> 2, 0xFFu << s, v << s); }
    else if (psm == 0x14) { uint s = (a & 7) * 4; mergew(a >> 3, 0xFu << s, v << s); }
    else if (psm == 0x1B) mergew(a, 0xFF000000, v << 24);
    else if (psm == 0x24) mergew(a, 0x0F000000, v << 24);
    else mergew(a, 0xF0000000, v << 28);
}
