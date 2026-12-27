/* ud_launcher.c - Until Dawn PC Recompilation, EXPERIMENTAL optional launcher (PR2). Native Win32 + Direct2D + DirectWrite, no C
   runtime. Changes only display_mode, render_resolution, frame_rate_limit and game_dir in Config\settings.ini (and only what the
   user changes); starts UntilDawn.exe without arguments. Nothing from the game is inside this program: artwork is read from the
   player's own files at run time. */
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long long u64; typedef long long i64;
typedef unsigned short WCHAR; typedef void *HANDLE, *HWND, *HDC, *HINSTANCE, *HCURSOR, *HBITMAP, *HGDIOBJ, *HMENU, *HICON, *HBRUSH;
typedef long HRESULT; typedef int BOOL; typedef u64 WPARAM; typedef i64 LPARAM, LRESULT;
#define API __declspec(dllimport)
int _fltused = 0;
void *memset(void *d, int c, u64 n) { u8 *p = (u8 *)d; while (n--) *p++ = (u8)c; return d; }
void *memcpy(void *d, const void *s, u64 n) { u8 *p = (u8 *)d; const u8 *q = (const u8 *)s; while (n--) *p++ = *q++; return d; }
void *memmove(void *d, const void *s, u64 n) { u8 *p = (u8 *)d; const u8 *q = (const u8 *)s; if (p < q) while (n--) *p++ = *q++; else { p += n; q += n; while (n--) *--p = *--q; } return d; }
int memcmp(const void *a, const void *b, u64 n) { const u8 *p = a, *q = b; for (; n; n--, p++, q++) if (*p != *q) return *p - *q; return 0; }

/* ---- kernel32 / user32 / gdi32 / version / shell32 ---- */
typedef struct { u32 cbSize, style; LRESULT (*lpfnWndProc)(HWND, u32, WPARAM, LPARAM); int cbClsExtra, cbWndExtra; HINSTANCE hInstance; HICON hIcon; HCURSOR hCursor; HBRUSH hbrBackground; const WCHAR *lpszMenuName, *lpszClassName; HICON hIconSm; } WNDCLASSEXW;
typedef struct { int x, y; } POINT; typedef struct { HWND hwnd; u32 message; WPARAM wParam; LPARAM lParam; u32 time; POINT pt; u32 lPrivate; } MSG;
typedef struct { int left, top, right, bottom; } RECT;
typedef struct { HDC hdc; BOOL fErase; RECT rcPaint; BOOL fRestore, fIncUpdate; u8 rgbReserved[32]; } PAINTSTRUCT;
typedef struct { u32 biSize; int biWidth, biHeight; u16 biPlanes, biBitCount; u32 biCompression, biSizeImage; int biXPelsPerMeter, biYPelsPerMeter; u32 biClrUsed, biClrImportant; } BITMAPINFOHEADER;
typedef struct { BITMAPINFOHEADER h; u32 colors[4]; } BITMAPINFO;
typedef struct { u32 cb; WCHAR *a, *b, *c; u32 x, y, xs, ys, xc, yc, fill, flags; u16 show, cb2; u8 *r2; HANDLE i, o, e; } STARTUPINFOW;
typedef struct { HANDLE hp, ht; u32 pid, tid; } PROCESS_INFORMATION;
typedef struct { u32 attr; u64 ctime, atime, wtime; u32 sizehi, sizelo; } FILEATTR;
typedef struct { u32 cbSize, dwFlags; HWND hwnd; u32 hover; } TRACKMOUSEEVENT;
API HINSTANCE GetModuleHandleW(const WCHAR *); API u32 GetModuleFileNameW(HINSTANCE, WCHAR *, u32);
API HANDLE CreateFileW(const WCHAR *, u32, u32, void *, u32, u32, HANDLE); API BOOL ReadFile(HANDLE, void *, u32, u32 *, void *); API BOOL WriteFile(HANDLE, const void *, u32, u32 *, void *);
API BOOL CloseHandle(HANDLE); API BOOL GetFileSizeEx(HANDLE, i64 *); API BOOL GetFileAttributesExW(const WCHAR *, int, void *); API void ExitProcess(u32);
API WCHAR *GetCommandLineW(void); API HANDLE GetProcessHeap(void); API void *HeapAlloc(HANDLE, u32, u64); API BOOL HeapFree(HANDLE, u32, void *);
API BOOL CreateProcessW(const WCHAR *, WCHAR *, void *, void *, BOOL, u32, void *, const WCHAR *, STARTUPINFOW *, PROCESS_INFORMATION *);
API u16 RegisterClassExW(const WNDCLASSEXW *); API HWND CreateWindowExW(u32, const WCHAR *, const WCHAR *, u32, int, int, int, int, HWND, HMENU, HINSTANCE, void *);
API BOOL ShowWindow(HWND, int); API BOOL UpdateWindow(HWND); API BOOL GetMessageW(MSG *, HWND, u32, u32); API BOOL TranslateMessage(const MSG *); API LRESULT DispatchMessageW(const MSG *);
API LRESULT DefWindowProcW(HWND, u32, WPARAM, LPARAM); API void PostQuitMessage(int); API HCURSOR LoadCursorW(HINSTANCE, const WCHAR *); API HCURSOR SetCursor(HCURSOR);
API BOOL GetClientRect(HWND, RECT *); API BOOL InvalidateRect(HWND, const RECT *, BOOL); API HDC BeginPaint(HWND, PAINTSTRUCT *); API BOOL EndPaint(HWND, const PAINTSTRUCT *);
API u32 GetDpiForWindow(HWND); API u32 GetDpiForSystem(void); API BOOL SetProcessDpiAwarenessContext(HANDLE); API BOOL AdjustWindowRectExForDpi(RECT *, u32, BOOL, u32, u32);
API BOOL SetWindowPos(HWND, HWND, int, int, int, int, u32); API HDC GetDC(HWND); API int ReleaseDC(HWND, HDC); API BOOL PrintWindow(HWND, HDC, u32); API BOOL DestroyWindow(HWND);
API BOOL TrackMouseEvent(TRACKMOUSEEVENT *); API BOOL SystemParametersInfoW(u32, u32, void *, u32);
API HDC CreateCompatibleDC(HDC); API HBITMAP CreateDIBSection(HDC, const BITMAPINFO *, u32, void **, HANDLE, u32); API HGDIOBJ SelectObject(HDC, HGDIOBJ); API BOOL DeleteObject(HGDIOBJ); API BOOL DeleteDC(HDC);
API u32 GetFileVersionInfoSizeW(const WCHAR *, u32 *); API BOOL GetFileVersionInfoW(const WCHAR *, u32, u32, void *); API BOOL VerQueryValueW(const void *, const WCHAR *, void **, u32 *);
API WCHAR **CommandLineToArgvW(const WCHAR *, int *);
typedef struct { u32 a; u16 b, c; u8 d[8]; } GUID;
API HRESULT D2D1CreateFactory(u32, const GUID *, const void *, void **); API HRESULT DWriteCreateFactory(u32, const GUID *, void **);

API BOOL CreateDirectoryW(const WCHAR *, void *); API BOOL MoveFileExW(const WCHAR *, const WCHAR *, u32); API u32 GetACP(void);
API int MultiByteToWideChar(u32, u32, const char *, int, WCHAR *, int); API int WideCharToMultiByte(u32, u32, const WCHAR *, int, char *, int, const char *, int *);
API int MessageBoxW(HWND, const WCHAR *, const WCHAR *, u32);
API HRESULT CoInitializeEx(void *, u32); API HRESULT CoCreateInstance(const GUID *, void *, u32, const GUID *, void **); API void CoTaskMemFree(void *);
static void *mem(u64 n) { return HeapAlloc(GetProcessHeap(), 8 /* zero */, n ? n : 1); }
static void mfree(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }
static u32 wlen(const WCHAR *s) { u32 n = 0; while (s && s[n]) n++; return n; }
static void wcpy(WCHAR *d, const WCHAR *s, u32 cap) { u32 i = 0; while (s && s[i] && i + 1 < cap) { d[i] = s[i]; i++; } d[i] = 0; }
static void wcat(WCHAR *d, const WCHAR *s, u32 cap) { u32 n = wlen(d); wcpy(d + n, s, cap - n); }
static int wieq(const WCHAR *a, const WCHAR *b) { for (;; a++, b++) { WCHAR x = *a, y = *b; if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; if (x != y) return 0; if (!x) return 1; } }
static void a2w(WCHAR *d, const char *s, u32 cap) { u32 i = 0; while (s[i] && i + 1 < cap) { d[i] = (u8)s[i]; i++; } d[i] = 0; }   /* ASCII / Latin-1 only (settings values, SFO ids) */
static u8 *read_file(const WCHAR *p, u64 *n) {
    HANDLE h = CreateFileW(p, 0x80000000u, 1 | 2 | 4, 0, 3, 0x80, 0); if (h == (HANDLE)(i64)-1) return 0;
    i64 sz = 0; GetFileSizeEx(h, &sz); if (sz <= 0 || sz > (512ll << 20)) { CloseHandle(h); return 0; }
    u8 *b = (u8 *)mem((u64)sz + 1); u64 got = 0;
    while (got < (u64)sz) { u32 r = 0, c = (u64)sz - got > (1u << 30) ? (1u << 30) : (u32)((u64)sz - got); if (!ReadFile(h, b + got, c, &r, 0) || !r) break; got += r; }
    CloseHandle(h); if (got != (u64)sz) { mfree(b); return 0; } *n = got; return b;
}
static int write_file(const WCHAR *p, const void *b, u32 n) { HANDLE h = CreateFileW(p, 0x40000000u, 0, 0, 2, 0x80, 0); if (h == (HANDLE)(i64)-1) return 0; u32 w = 0; BOOL ok = WriteFile(h, b, n, &w, 0); CloseHandle(h); return ok && w == n; }

/* ---- PNG (zlib inflate + filters; 8-bit gray / RGB / RGBA / palette / gray+alpha, non-interlaced) ---- */
typedef struct { const u8 *p, *e; u32 bit, nb; int err; } Bits;
static u32 gb(Bits *s, u32 n) { while (s->nb < n) { if (s->p >= s->e) { s->err = 1; return 0; } s->bit |= (u32)*s->p++ << s->nb; s->nb += 8; } u32 v = s->bit & ((1u << n) - 1); s->bit >>= n; s->nb -= n; return v; }
typedef struct { u16 cnt[16], sym[288]; } Huff;
static void hbuild(Huff *h, const u8 *len, u32 n) { u16 off[16]; memset(h->cnt, 0, sizeof h->cnt); for (u32 i = 0; i < n; i++) h->cnt[len[i]]++; h->cnt[0] = 0; off[1] = 0; for (int i = 1; i < 15; i++) off[i + 1] = off[i] + h->cnt[i]; for (u32 i = 0; i < n; i++) if (len[i]) h->sym[off[len[i]]++] = (u16)i; }
static int hdec(Bits *s, const Huff *h) { int code = 0, first = 0, idx = 0; for (int l = 1; l < 16; l++) { code |= (int)gb(s, 1); int c = h->cnt[l]; if (code - c < first) return h->sym[idx + (code - first)]; idx += c; first += c; first <<= 1; code <<= 1; if (s->err) return -1; } return -1; }
static const u16 LB[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258}; static const u8 LE[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
static const u16 DB[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577}; static const u8 DE[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
static u8 *inflate_z(const u8 *src, u64 n, u64 want) {
    if (n < 2) return 0; Bits s = {src + 2, src + n, 0, 0, 0}; u8 *o = (u8 *)mem(want + 1); u64 op = 0; int last = 0;
    Huff *lh = (Huff *)mem(sizeof(Huff)), *dh = (Huff *)mem(sizeof(Huff));
    while (!last && !s.err) { last = (int)gb(&s, 1); u32 t = gb(&s, 2);
        if (t == 0) { s.bit = 0; s.nb = 0; if (s.e - s.p < 4) break; u32 L = s.p[0] | s.p[1] << 8; s.p += 4; if ((u64)(s.e - s.p) < L || op + L > want) break; memcpy(o + op, s.p, L); s.p += L; op += L; continue; }
        u8 len[320];
        if (t == 1) { u32 i = 0; for (; i < 144; i++) len[i] = 8; for (; i < 256; i++) len[i] = 9; for (; i < 280; i++) len[i] = 7; for (; i < 288; i++) len[i] = 8; hbuild(lh, len, 288); for (i = 0; i < 30; i++) len[i] = 5; hbuild(dh, len, 30); }
        else if (t == 2) { u32 hl = gb(&s, 5) + 257, hd = gb(&s, 5) + 1, hc = gb(&s, 4) + 4; static const u8 ord[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15}; u8 cl[19]; memset(cl, 0, 19);
            for (u32 i = 0; i < hc; i++) cl[ord[i]] = (u8)gb(&s, 3); Huff ch; hbuild(&ch, cl, 19); u32 i = 0;
            while (i < hl + hd && !s.err) { int sy = hdec(&s, &ch); if (sy < 0) { s.err = 1; break; } if (sy < 16) len[i++] = (u8)sy; else { u32 r = 0; u8 v = 0; if (sy == 16) { if (!i) { s.err = 1; break; } v = len[i - 1]; r = 3 + gb(&s, 2); } else if (sy == 17) r = 3 + gb(&s, 3); else r = 11 + gb(&s, 7); while (r-- && i < hl + hd) len[i++] = v; } }
            hbuild(lh, len, hl); hbuild(dh, len + hl, hd); }
        else { s.err = 1; break; }
        for (;;) { int sy = hdec(&s, lh); if (sy < 0) { s.err = 1; break; } if (sy < 256) { if (op >= want) { s.err = 1; break; } o[op++] = (u8)sy; continue; } if (sy == 256) break;
            sy -= 257; if (sy >= 29) { s.err = 1; break; } u32 L = LB[sy] + gb(&s, LE[sy]); int ds = hdec(&s, dh); if (ds < 0 || ds >= 30) { s.err = 1; break; } u32 D = DB[ds] + gb(&s, DE[ds]);
            if (D > op || op + L > want) { s.err = 1; break; } for (u32 k = 0; k < L; k++, op++) o[op] = o[op - D]; } }
    mfree(lh); mfree(dh); if (s.err || op != want) { mfree(o); return 0; } return o;
}
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static u8 *png_rgba(const u8 *f, u64 n, u32 *W, u32 *H) {   /* -> RGBA8, straight alpha */
    static const u8 sig[8] = {137,80,78,71,13,10,26,10}; if (n < 33 || memcmp(f, sig, 8)) return 0;
    u32 w = 0, h = 0, ct = 0, bd = 0, il = 0, np = 0; u8 pal[1024]; memset(pal, 255, sizeof pal); u8 *idat = 0; u64 ni = 0, cap = 0; u64 p = 8;
    while (p + 12 <= n) { u32 L = be32(f + p); const u8 *t = f + p + 4, *d = f + p + 8; if (p + 12 + L > n) break;
        if (!memcmp(t, "IHDR", 4)) { w = be32(d); h = be32(d + 4); bd = d[8]; ct = d[9]; il = d[12]; }
        else if (!memcmp(t, "PLTE", 4)) { np = L / 3; for (u32 i = 0; i < np && i < 256; i++) { pal[i * 4] = d[i * 3]; pal[i * 4 + 1] = d[i * 3 + 1]; pal[i * 4 + 2] = d[i * 3 + 2]; } }
        else if (!memcmp(t, "tRNS", 4) && ct == 3) { for (u32 i = 0; i < L && i < 256; i++) pal[i * 4 + 3] = d[i]; }
        else if (!memcmp(t, "IDAT", 4)) { if (ni + L > cap) { u64 nc = (ni + L) * 2; u8 *nb = (u8 *)mem(nc); if (idat) { memcpy(nb, idat, ni); mfree(idat); } idat = nb; cap = nc; } memcpy(idat + ni, d, L); ni += L; }
        else if (!memcmp(t, "IEND", 4)) break;
        p += 12 + L; }
    u32 ch = ct == 0 ? 1 : ct == 2 ? 3 : ct == 3 ? 1 : ct == 4 ? 2 : ct == 6 ? 4 : 0;
    if (!idat || !w || !h || w > 16384 || h > 16384 || bd != 8 || il || !ch) { mfree(idat); return 0; }
    u64 stride = (u64)w * ch, raw = (stride + 1) * h; u8 *z = inflate_z(idat, ni, raw); mfree(idat); if (!z) return 0;
    u8 *px = (u8 *)mem(stride * h), *prev = 0;
    for (u32 y = 0; y < h; y++) { u8 ft = z[y * (stride + 1)]; const u8 *in = z + y * (stride + 1) + 1; u8 *out = px + y * stride;
        for (u64 x = 0; x < stride; x++) { u32 a = x >= ch ? out[x - ch] : 0, b = prev ? prev[x] : 0, c = (prev && x >= ch) ? prev[x - ch] : 0, v = in[x];
            if (ft == 1) v += a; else if (ft == 2) v += b; else if (ft == 3) v += (a + b) / 2; else if (ft == 4) { int pp = (int)a + (int)b - (int)c, pa = pp > (int)a ? pp - (int)a : (int)a - pp, pb2 = pp > (int)b ? pp - (int)b : (int)b - pp, pc = pp > (int)c ? pp - (int)c : (int)c - pp; v += (pa <= pb2 && pa <= pc) ? a : pb2 <= pc ? b : c; }
            out[x] = (u8)v; }
        prev = out; }
    mfree(z); u8 *rgba = (u8 *)mem((u64)w * h * 4);
    for (u64 i = 0; i < (u64)w * h; i++) { const u8 *s2 = px + i * ch; u8 *d = rgba + i * 4;
        if (ch == 1 && ct == 3) memcpy(d, pal + s2[0] * 4, 4); else if (ch == 1) { d[0] = d[1] = d[2] = s2[0]; d[3] = 255; } else if (ch == 2) { d[0] = d[1] = d[2] = s2[0]; d[3] = s2[1]; }
        else if (ch == 3) { d[0] = s2[0]; d[1] = s2[1]; d[2] = s2[2]; d[3] = 255; } else memcpy(d, s2, 4); }
    mfree(px); *W = w; *H = h; return rgba;
}

/* ---- the menu logo texture: GCN 1D-thin tiling (8x8 blocks, Morton inside, tiles row-major) + BC7 (ud_bc7.c, project code) ---- */
#include "ud_bc7.c"
static u8 *logo_from_texture(const u8 *t, u64 n, u32 w, u32 h) {   /* -> RGBA8 w x h, straight alpha */
    u32 bw = (w + 3) / 4, bh = (h + 3) / 4, pbw = (bw + 7) & ~7u, pbh = (bh + 7) & ~7u; if (n < (u64)pbw * pbh * 16) return 0;
    u8 *o = (u8 *)mem((u64)w * h * 4), px[64]; u32 tw = pbw / 8;
    for (u32 i = 0; i < pbw * pbh; i++) { u32 tile = i / 64, e = i % 64;
        u32 x = (e & 1) | ((e >> 2) & 1) << 1 | ((e >> 4) & 1) << 2, y = ((e >> 1) & 1) | ((e >> 3) & 1) << 1 | ((e >> 5) & 1) << 2;
        u32 bx = (tile % tw) * 8 + x, by = (tile / tw) * 8 + y; if (bx >= bw || by >= bh) continue;
        bc7_decode_block(t + (u64)i * 16, px);
        for (u32 yy = 0; yy < 4; yy++) for (u32 xx = 0; xx < 4; xx++) { u32 X = bx * 4 + xx, Y = by * 4 + yy; if (X < w && Y < h) memcpy(o + ((u64)Y * w + X) * 4, px + (yy * 4 + xx) * 4, 4); } }
    return o;
}

/* ---- the menu logo in the player's own game files (found 21 Dec 22:40): GNF texture "frontend_i6d1.gnf" inside the Decima lump
   localcachepink\lumps\levels.game.thegame.leveldescription_lump_719c2cf3-0d42-686a-e2ad-5a6177add2eb.core (same file in CUSA02636 /
   CUSA00194 / CUSA00359 01.03). Lump = magic 0x83c110cb, chunk size, u64 total size, 16 bytes, u32 compressed size per chunk, then
   LZ4-block chunks (1 MB each uncompressed). The name is followed by the GNF ("GNF ", header 48 bytes incl. the 32-byte T#: BC7 = data
   format 41, width / height in word 2, tiling index 13 in word 3, data size in word 7), then the texture bytes exactly as the GPU holds
   them. Read only; nothing is written to the game folder. ---- */
static u32 le32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u64 lz4_block(const u8 *s, u64 n, u8 *o, u64 cap) {
    u64 i = 0, op = 0;
    while (i < n) { u32 t = s[i++]; u64 L = t >> 4; if (L == 15) { u8 b; do { if (i >= n) return 0; b = s[i++]; L += b; } while (b == 255); }
        if (i + L > n || op + L > cap) return 0; memcpy(o + op, s + i, L); i += L; op += L; if (i >= n) break;
        if (i + 2 > n) return 0; u64 d = s[i] | (u32)s[i + 1] << 8; i += 2; u64 M = t & 15; if (M == 15) { u8 b; do { if (i >= n) return 0; b = s[i++]; M += b; } while (b == 255); } M += 4;
        if (!d || d > op || op + M > cap) return 0; for (u64 k = 0; k < M; k++, op++) o[op] = o[op - d]; }
    return op;
}
static const char LOGO_NAME[] = "frontend_i6d1.gnf";
static u8 *logo_from_game(const WCHAR *gamedir, u32 *W, u32 *H, WCHAR *where, u32 wcap) {
    WCHAR p[700]; wcpy(p, gamedir, 700); wcat(p, L"\\localcachepink\\lumps\\levels.game.thegame.leveldescription_lump_719c2cf3-0d42-686a-e2ad-5a6177add2eb.core", 700);
    HANDLE h = CreateFileW(p, 0x80000000u, 1 | 2 | 4, 0, 3, 0x80, 0); if (h == (HANDLE)(i64)-1) return 0;
    u8 hd[32]; u32 r = 0; u8 *res = 0; u32 *cz = 0; u8 *cbuf = 0, *win = 0;
    if (!ReadFile(h, hd, 32, &r, 0) || r != 32 || le32(hd) != 0xcb10c183u /* bytes 83 c1 10 cb */) goto out;
    { u32 cs = le32(hd + 4); u64 tot = le32(hd + 8) | (u64)le32(hd + 12) << 32; if (cs < 4096 || cs > (16u << 20) || !tot) goto out;
      u32 nc = (u32)((tot + cs - 1) / cs); if (nc > 65536) goto out; cz = (u32 *)mem((u64)nc * 4); if (!ReadFile(h, cz, nc * 4, &r, 0) || r != nc * 4) goto out;
      u64 *co = (u64 *)mem((u64)nc * 8 + 8); u64 o = 32 + (u64)nc * 4; for (u32 i = 0; i < nc; i++) { co[i] = o; o += cz[i]; }
      cbuf = (u8 *)mem(cs + 1024); win = (u8 *)mem((u64)cs * 2 + 16);   /* window = two consecutive chunks (the GNF may straddle a chunk boundary) */
      u32 order0 = 164 < nc ? 164 : 0;   /* where it is in 01.03; every chunk is searched if it is not there */
      for (u32 k = 0; k < nc && !res; k++) { u32 c = (order0 + k) % nc; u64 got = 0;
        for (u32 j = 0; j < 2 && c + j < nc; j++) { u32 cc = c + j; if (cz[cc] > cs + 1024) goto next;
            struct { u64 internal, internalHigh; u32 offLo, offHi; HANDLE ev; } ov;   /* read at an offset (OVERLAPPED on a synchronous handle) */ memset(&ov, 0, sizeof ov); ov.offLo = (u32)co[cc]; ov.offHi = (u32)(co[cc] >> 32);
            if (!ReadFile(h, cbuf, cz[cc], &r, &ov) || r != cz[cc]) goto next;
            u64 n2 = lz4_block(cbuf, cz[cc], win + got, cs); if (!n2) goto next; got += n2;
            if (j == 0) { int seen = 0; for (u64 q = 0; q + sizeof LOGO_NAME <= got && !seen; q++) if (win[q] == 'f' && !memcmp(win + q, LOGO_NAME, sizeof LOGO_NAME)) seen = 1; if (!seen) break; } }
        for (u64 q = 0; q + sizeof LOGO_NAME <= got; q++) if (win[q] == 'f' && !memcmp(win + q, LOGO_NAME, sizeof LOGO_NAME)) {
            for (u64 g = q; g + 48 <= got && g < q + 1024; g++) if (!memcmp(win + g, "GNF ", 4)) { const u8 *t = win + g + 16; u32 w1 = le32(t + 4), w2 = le32(t + 8), w3 = le32(t + 12), sz = le32(t + 28);
                u32 fmt = (w1 >> 20) & 63, w = (w2 & 0x3fff) + 1, hh = ((w2 >> 14) & 0x3fff) + 1, tile = (w3 >> 20) & 31;
                if (fmt == 41 && tile == 13 && w <= 4096 && hh <= 4096 && g + 48 + sz <= got) { res = logo_from_texture(win + g + 48, sz, w, hh); if (res) { *W = w; *H = hh;
                    wcpy(where, L"game files: frontend_i6d1.gnf (Decima lump, LZ4)", wcap); } }
                break; }
            break; }
        next:; }
      mfree(co); }
out: mfree(cz); mfree(cbuf); mfree(win); CloseHandle(h); return res;
}
/* ---- conventional resampling: area average (box filter with fractional coverage) on premultiplied alpha -> BGRA premultiplied ---- */
static u8 *resample_bgra(const u8 *rgba, u32 sw, u32 sh, u32 stride_px, double sx0, double sy0, double sw2, double sh2, u32 dw, u32 dh) {
    u8 *o = (u8 *)mem((u64)dw * dh * 4); double fx = sw2 / dw, fy = sh2 / dh;
    for (u32 y = 0; y < dh; y++) { double y0 = sy0 + y * fy, y1 = y0 + fy;
        for (u32 x = 0; x < dw; x++) { double x0 = sx0 + x * fx, x1 = x0 + fx, acc[4] = {0, 0, 0, 0}, wsum = 0;
            for (int yy = (int)y0; yy < (int)(y1 + 0.999999) && yy < (int)sh; yy++) { if (yy < 0) continue; double wy = (yy + 1 < y1 ? yy + 1 : y1) - (yy > y0 ? yy : y0); if (wy <= 0) continue;
                for (int xx = (int)x0; xx < (int)(x1 + 0.999999) && xx < (int)sw; xx++) { if (xx < 0) continue; double wx = (xx + 1 < x1 ? xx + 1 : x1) - (xx > x0 ? xx : x0); if (wx <= 0) continue;
                    const u8 *s = rgba + ((u64)yy * stride_px + xx) * 4; double a = s[3] / 255.0, ww = wx * wy;
                    acc[0] += s[0] * a * ww; acc[1] += s[1] * a * ww; acc[2] += s[2] * a * ww; acc[3] += s[3] * ww; wsum += ww; } }
            u8 *d = o + ((u64)y * dw + x) * 4; if (wsum <= 0) continue;
            d[0] = (u8)(acc[2] / wsum + 0.5); d[1] = (u8)(acc[1] / wsum + 0.5); d[2] = (u8)(acc[0] / wsum + 0.5); d[3] = (u8)(acc[3] / wsum + 0.5); } }
    return o;
}

/* ---- Direct2D / DirectWrite (only the members used; vtable slots per d2d1.h / dwrite.h) ---- */
typedef struct { float r, g, b, a; } COLF; typedef struct { float x, y; } PT; typedef struct { float l, t, r, b; } RF; typedef struct { RF rc; float rx, ry; } RRF; typedef struct { u32 w, h; } SZU;
typedef struct { float m[6]; } MAT;
typedef struct { u32 fmt, alpha; } PIXF; typedef struct { u32 type; PIXF pf; float dpix, dpiy; u32 usage, minlevel; } RTPROPS;
typedef struct { HWND hwnd; SZU size; u32 present; } HWNDPROPS; typedef struct { PIXF pf; float dpix, dpiy; } BMPROPS;
typedef struct { u32 startCap, endCap, dashCap, lineJoin; float miter; u32 dashStyle; float dashOffset; } STROKEPROPS;
typedef struct { float opacity; MAT t; } BRUSHPROPS; typedef struct { u32 ex, ey, interp; } BMBRUSHPROPS;
typedef struct { float pos; COLF c; } GSTOP; typedef struct { PT a, b; } LGPROPS;
typedef struct { u32 granularity, delimiter, count; } TRIMMING;
typedef struct { float left, top, width, widthWS, height, lw, lh; u32 depth, lines; } TEXTMETRICS;
#define VT(o, i) ((*(void ***)(o))[i])
typedef void Obj;
static void rel(Obj *o) { if (o) ((u32 (*)(Obj *))VT(o, 2))(o); }
static const GUID IID_D2D1Factory = {0x06152247, 0x6f50, 0x465a, {0x92, 0x45, 0x11, 0x8b, 0xfd, 0x3b, 0x60, 0x07}};
static const GUID IID_DWFactory = {0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};
static Obj *g_d2d, *g_dw;
#define RT_CreateBitmap(rt, sz, src, pitch, pr, out) ((HRESULT (*)(Obj *, SZU, const void *, u32, const BMPROPS *, Obj **))VT(rt, 4))(rt, sz, src, pitch, pr, out)
#define RT_CreateBitmapBrush(rt, bm, bp, p, out) ((HRESULT (*)(Obj *, Obj *, const BMBRUSHPROPS *, const BRUSHPROPS *, Obj **))VT(rt, 7))(rt, bm, bp, p, out)
#define RT_CreateSolid(rt, c, out) ((HRESULT (*)(Obj *, const COLF *, const BRUSHPROPS *, Obj **))VT(rt, 8))(rt, c, 0, out)
#define RT_CreateStops(rt, s, n, out) ((HRESULT (*)(Obj *, const GSTOP *, u32, u32, u32, Obj **))VT(rt, 9))(rt, s, n, 0, 0, out)
#define RT_CreateLinear(rt, lp, st, out) ((HRESULT (*)(Obj *, const LGPROPS *, const BRUSHPROPS *, Obj *, Obj **))VT(rt, 10))(rt, lp, 0, st, out)
#define RT_DrawLine(rt, a, b, br, w, ss) ((void (*)(Obj *, PT, PT, Obj *, float, Obj *))VT(rt, 15))(rt, a, b, br, w, ss)
#define RT_FillRect(rt, r, br) ((void (*)(Obj *, const RF *, Obj *))VT(rt, 17))(rt, r, br)
#define RT_DrawRRect(rt, r, br, w) ((void (*)(Obj *, const RRF *, Obj *, float, Obj *))VT(rt, 18))(rt, r, br, w, 0)
#define RT_FillRRect(rt, r, br) ((void (*)(Obj *, const RRF *, Obj *))VT(rt, 19))(rt, r, br)
#define RT_DrawBitmap(rt, bm, d, op, im, s) ((void (*)(Obj *, Obj *, const RF *, float, u32, const RF *))VT(rt, 26))(rt, bm, d, op, im, s)
#define RT_DrawText(rt, s, n, tf, r, br, opt) ((void (*)(Obj *, const WCHAR *, u32, Obj *, const RF *, Obj *, u32, u32))VT(rt, 27))(rt, s, n, tf, r, br, opt, 0)
#define RT_DrawLayout(rt, p, tl, br) ((void (*)(Obj *, PT, Obj *, Obj *, u32))VT(rt, 28))(rt, p, tl, br, 0)
#define RT_SetTextAA(rt, m) ((void (*)(Obj *, u32))VT(rt, 34))(rt, m)
#define RT_PushClip(rt, r) ((void (*)(Obj *, const RF *, u32))VT(rt, 45))(rt, r, 0)
#define RT_PopClip(rt) ((void (*)(Obj *))VT(rt, 46))(rt)
#define RT_Clear(rt, c) ((void (*)(Obj *, const COLF *))VT(rt, 47))(rt, c)
#define RT_BeginDraw(rt) ((void (*)(Obj *))VT(rt, 48))(rt)
#define RT_EndDraw(rt) ((HRESULT (*)(Obj *, u64 *, u64 *))VT(rt, 49))(rt, 0, 0)
#define RT_SetDpi(rt, x, y) ((void (*)(Obj *, float, float))VT(rt, 51))(rt, x, y)
#define HRT_Resize(rt, sz) ((HRESULT (*)(Obj *, const SZU *))VT(rt, 58))(rt, sz)
#define DCRT_BindDC(rt, dc, r) ((HRESULT (*)(Obj *, HDC, const RECT *))VT(rt, 57))(rt, dc, r)
#define F_CreateStroke(f, p, out) ((HRESULT (*)(Obj *, const STROKEPROPS *, const float *, u32, Obj **))VT(f, 11))(f, p, 0, 0, out)
#define F_CreateHwndRT(f, p, h, out) ((HRESULT (*)(Obj *, const RTPROPS *, const HWNDPROPS *, Obj **))VT(f, 14))(f, p, h, out)
#define F_CreateDCRT(f, p, out) ((HRESULT (*)(Obj *, const RTPROPS *, Obj **))VT(f, 16))(f, p, out)
#define DW_CreateTextFormat(f, fam, wt, sz, out) ((HRESULT (*)(Obj *, const WCHAR *, Obj *, u32, u32, u32, float, const WCHAR *, Obj **))VT(f, 15))(f, fam, 0, wt, 0, 5, sz, L"en-us", out)
#define DW_CreateTextLayout(f, s, n, tf, w, h, out) ((HRESULT (*)(Obj *, const WCHAR *, u32, Obj *, float, float, Obj **))VT(f, 18))(f, s, n, tf, w, h, out)
#define DW_CreateEllipsis(f, tf, out) ((HRESULT (*)(Obj *, Obj *, Obj **))VT(f, 20))(f, tf, out)
#define TF_SetAlign(tf, a) ((HRESULT (*)(Obj *, u32))VT(tf, 3))(tf, a)
#define TF_SetPara(tf, a) ((HRESULT (*)(Obj *, u32))VT(tf, 4))(tf, a)
#define TF_SetWrap(tf, a) ((HRESULT (*)(Obj *, u32))VT(tf, 5))(tf, a)
#define TF_SetTrimming(tf, t, s) ((HRESULT (*)(Obj *, const TRIMMING *, Obj *))VT(tf, 9))(tf, t, s)
#define TL_GetMetrics(tl, m) ((HRESULT (*)(Obj *, TEXTMETRICS *))VT(tl, 60))(tl, m)
#define BR_SetColor(b, c) ((void (*)(Obj *, const COLF *))VT(b, 8))(b, c)

/* ---- application state ---- */
static WCHAR g_logosrc[120], g_install[520], g_gamedir[640], g_exe[560], g_title[16], g_appver[16], g_status[200], g_note[240];
static int g_game_ok, g_note_bad;
static u8 *g_pic, *g_logo; static u32 g_picw, g_pich, g_logow, g_logoh;
#define LOGO_SX 9
#define LOGO_SY 83
#define LOGO_SW 476
#define LOGO_SH 211
static const WCHAR *const g_pages[7] = {L"Home", L"Graphics", L"Gameplay", L"Controls", L"Languages", L"Mods", L"Settings"};
static int g_page, g_hover = -1; static HWND g_hwnd; static HCURSOR g_arrow, g_hand;
static COLF C(u32 rgb, float a) { COLF c = {((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a}; return c; }

/* The one version text the launcher can show (user 27 Dec 15:55 / 16:19): never taken from a file's version resource. CHANGE IT
   WITH EVERY RELEASE. */
#define UDL_RELEASE L"v0.6.0 Pre-Release 2"

/* ---- per render target resources ---- */
typedef struct { Obj *rt; float dpi; Obj *hlogo; u32 hlogow, hlogoh; Obj *br, *stroke, *tf15, *tf13, *tf12, *tf9, *tf27, *tf15b, *tfver, *ell, *grad, *gstops, *hero, *herobr, *logo; u32 herow, heroh, logow, logoh; } R;
static void res_free(R *r) { rel(r->br); rel(r->stroke); rel(r->tf15); rel(r->tf13); rel(r->tf12); rel(r->tf9); rel(r->tf27); rel(r->tf15b); rel(r->tfver); rel(r->ell); rel(r->grad); rel(r->gstops); rel(r->hero); rel(r->herobr); rel(r->logo); rel(r->hlogo);
    Obj *rt = r->rt; float d = r->dpi; memset(r, 0, sizeof *r); r->rt = rt; r->dpi = d; }
static Obj *tfmt(u32 wt, float sz) { Obj *t = 0; DW_CreateTextFormat(g_dw, L"Segoe UI", wt, sz, &t); return t; }
static void res_make(R *r) {
    COLF c = C(0xffffff, 1); RT_CreateSolid(r->rt, &c, &r->br);
    STROKEPROPS sp = {2, 2, 2, 2, 10.f, 0, 0}; F_CreateStroke(g_d2d, &sp, &r->stroke);
    r->tf15 = tfmt(400, 15); r->tf13 = tfmt(400, 13); r->tf12 = tfmt(400, 12); r->tf9 = tfmt(400, 9); r->tf27 = tfmt(500, 27); r->tf15b = tfmt(600, 16); r->tfver = tfmt(400, 13);
    Obj *all[7] = {r->tf15, r->tf13, r->tf12, r->tf9, r->tf27, r->tf15b, r->tfver}; for (int i = 0; i < 7; i++) if (all[i]) { TF_SetWrap(all[i], 1); TF_SetPara(all[i], 2); }
    if (r->tfver) { TF_SetAlign(r->tfver, 1); DW_CreateEllipsis(g_dw, r->tfver, &r->ell); TRIMMING tr = {1, 0, 0}; TF_SetTrimming(r->tfver, &tr, r->ell); }   /* long labels: ellipsis, full text in the tooltip */
    GSTOP st[2] = {{0.f, C(0x0b141a, 0x44 / 255.f)}, {0.7f, C(0x0b141a, 0.f)}}; RT_CreateStops(r->rt, st, 2, &r->gstops);
}
static void make_bitmap(R *r, const u8 *rgba, u32 w, u32 stride, double sx, double sy, double sw, double sh, float dw, float dh, Obj **out, u32 *pw, u32 *ph) {
    u32 W = (u32)(dw * r->dpi / 96.f + 0.5f), H = (u32)(dh * r->dpi / 96.f + 0.5f); if (!W || !H) return; (void)w;
    u8 *px = resample_bgra(rgba, (u32)(sx + sw + 0.5), (u32)(sy + sh + 0.5), stride, sx, sy, sw, sh, W, H);
    BMPROPS bp = {{87, 1}, r->dpi, r->dpi}; SZU sz = {W, H}; RT_CreateBitmap(r->rt, sz, px, W * 4, &bp, out); mfree(px); *pw = W; *ph = H;
}
/* layout (DIPs; prototype CSS) */
static float g_W = 1440.f, g_H = 900.f;   /* layout size in DIPs (client area): 1440x900 = APPROVED default (user 22 Dec 06:23); resizable, fits small displays */
#define WW g_W
#define WH g_H
#define HDR 84.f
#define FTR 43.f
#define NAVW 185.f
static RF rf(float l, float t, float r, float b) { RF x = {l, t, r, b}; return x; }
static float g_snap_s = 1.f;   /* device pixels per DIP of the target being drawn */
static float snap(float v) { float q = v * g_snap_s; float r = (float)(i64)(q + (q >= 0 ? .5f : -.5f)); return r / g_snap_s; }   /* bitmaps start on whole device pixels: no half-pixel resampling blur */
static PT pt(float x, float y) { PT p = {x, y}; return p; }
static void fill(R *r, RF a, u32 rgb, float al) { COLF c = C(rgb, al); BR_SetColor(r->br, &c); RT_FillRect(r->rt, &a, r->br); }
static void rrect(R *r, RF a, float rad, u32 fillc, u32 linec, int line) { RRF q = {a, rad, rad}; COLF c = C(fillc, 1); BR_SetColor(r->br, &c); RT_FillRRect(r->rt, &q, r->br);
    if (line) { RRF q2 = {{a.l + .5f, a.t + .5f, a.r - .5f, a.b - .5f}, rad, rad}; c = C(linec, 1); BR_SetColor(r->br, &c); RT_DrawRRect(r->rt, &q2, r->br, 1.f); } }
static void text(R *r, Obj *tf, const WCHAR *s, RF a, u32 rgb) { if (!tf || !s) return; COLF c = C(rgb, 1); BR_SetColor(r->br, &c); RT_DrawText(r->rt, s, wlen(s), tf, &a, r->br, 0); }
static float twidth(Obj *tf, const WCHAR *s, u32 n) { Obj *tl = 0; TEXTMETRICS m; memset(&m, 0, sizeof m); if (DW_CreateTextLayout(g_dw, s, n, tf, 4000.f, 200.f, &tl) < 0 || !tl) return 0; TL_GetMetrics(tl, &m); rel(tl); return m.widthWS; }
static float spaced(R *r, Obj *tf, const WCHAR *s, float x, RF a, float sp, u32 rgb, int draw) {   /* CSS letter-spacing: each character advanced by its width + sp */
    for (u32 i = 0; s[i]; i++) { float w = twidth(tf, s + i, 1); if (draw) text(r, tf, (WCHAR[2]){s[i], 0}, rf(x, a.t, x + w + 4, a.b), rgb); x += w + sp; } return x;
}
static float m_sin(float x) { const float PI = 3.14159265f; while (x > PI) x -= 2 * PI; while (x < -PI) x += 2 * PI; float x2 = x * x; return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72 * (1 - x2 / 110))))); }
static float m_sqrt(float x) { if (x <= 0) return 0; float r = x > 1 ? x : 1; for (int i = 0; i < 20; i++) r = 0.5f * (r + x / r); return r; }
static float m_cos(float x) { return m_sin(x + 1.57079633f); }
static float m_atan2(float y, float x) { const float PI = 3.14159265f; if (x == 0 && y == 0) return 0; float ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, a = ax > ay ? ay / ax : ax / ay, s2 = a * a;
    float r = ((-0.0464964749f * s2 + 0.15931422f) * s2 - 0.327622764f) * s2 * a + a; if (ay > ax) r = PI / 2 - r; if (x < 0) r = PI - r; if (y < 0) r = -r; return r; }
/* nav icons: the prototype's 24x24 SVG paths, flattened to line segments, drawn with round caps (stroke 1.6 in icon units) */
static void icon(R *r, const char *d, float ox, float oy, float sc) {
    float cx = 0, cy = 0, sx = 0, sy = 0; char cmd = 0; const char *p = d; COLF c = C(0x9bb2ba, 1); BR_SetColor(r->br, &c); float lw = 1.6f * sc;
    #define NUM() ({ while (*p == ' ' || *p == ',') p++; float v_ = 0, f_ = 0, sg_ = 1; if (*p == '-') { sg_ = -1; p++; } while (*p >= '0' && *p <= '9') v_ = v_ * 10 + (*p++ - '0'); if (*p == '.') { p++; f_ = .1f; while (*p >= '0' && *p <= '9') { v_ += (*p++ - '0') * f_; f_ *= .1f; } } sg_ * v_; })
    #define LN(x0, y0, x1, y1) RT_DrawLine(r->rt, pt(ox + (x0) * sc, oy + (y0) * sc), pt(ox + (x1) * sc, oy + (y1) * sc), r->br, lw, r->stroke)
    while (*p) { while (*p == ' ' || *p == ',') p++; if (!*p) break;
        if ((*p >= 'A' && *p <= 'Z')) cmd = *p++;
        if (cmd == 'M') { cx = NUM(); cy = NUM(); sx = cx; sy = cy; cmd = 'L'; }
        else if (cmd == 'L') { float x = NUM(), y = NUM(); LN(cx, cy, x, y); cx = x; cy = y; }
        else if (cmd == 'H') { float x = NUM(); LN(cx, cy, x, cy); cx = x; }
        else if (cmd == 'V') { float y = NUM(); LN(cx, cy, cx, y); cy = y; }
        else if (cmd == 'Z') { LN(cx, cy, sx, sy); cx = sx; cy = sy; cmd = 0; }
        else if (cmd == 'Q') { float qx = NUM(), qy = NUM(), x = NUM(), y = NUM(); float px = cx, py = cy; for (int k = 1; k <= 12; k++) { float t = k / 12.f, u = 1 - t, nx = u * u * cx + 2 * u * t * qx + t * t * x, ny = u * u * cy + 2 * u * t * qy + t * t * y; LN(px, py, nx, ny); px = nx; py = ny; } cx = x; cy = y; }
        else if (cmd == 'A') {   /* circular arcs only (the icons use rx = ry, no rotation) */
            float rx = NUM(); (void)NUM(); (void)NUM(); float la = NUM(), swp = NUM(), x = NUM(), y = NUM();
            float dx = (cx - x) / 2, dy = (cy - y) / 2, d2 = dx * dx + dy * dy, rr = rx * rx; if (d2 > rr) rr = d2; float k = m_sqrt((rr - d2) / (d2 > 1e-6f ? d2 : 1e-6f)); if (la == swp) k = -k;
            float ccx = (cx + x) / 2 - k * dy, ccy = (cy + y) / 2 + k * dx, rad = m_sqrt(rr);
            float a0 = m_atan2(cy - ccy, cx - ccx), a1 = m_atan2(y - ccy, x - ccx), da = a1 - a0; const float PI2 = 6.2831853f;
            if (swp != 0 && da < 0) da += PI2; if (swp == 0 && da > 0) da -= PI2;
            float px = cx, py = cy; for (int s2 = 1; s2 <= 24; s2++) { float a = a0 + da * s2 / 24.f, nx = ccx + rad * m_cos(a), ny = ccy + rad * m_sin(a); LN(px, py, nx, ny); px = nx; py = ny; } cx = x; cy = y; }
        else p++; }
    #undef NUM
    #undef LN
}
static const char *const g_icons[7] = {"M3 10 12 3 21 10 V21 H15 V14 H9 V21 H3 Z", "M3 4 H21 V16 H3 Z M8 21 H16 M12 16 V21", "M5 3 V21 M12 3 V21 M19 3 V21 M2 8 H8 M9 15 H15 M16 10 H22",
    "M7 7 H17 Q21 7 22 17 Q21 21 17 17 L15 15 H9 L7 17 Q3 21 2 17 Q3 7 7 7 M6 10 V14 M4 12 H8 M16 11 H17 M19 13 H20", "M3 5 H15 M9 2 V5 M5 8 Q8 14 14 16 M13 5 Q11 13 3 17 M14 21 L18 10 22 21 M16 17 H20",
    "M14.7 6.3 A4.5 4.5 0 0 0 8.8 12 L3.4 17.4 A2.2 2.2 0 0 0 6.6 20.6 L12 15.2 A4.5 4.5 0 0 0 17.7 9.3 L14.7 12.3 L11.7 9.3 Z",
    "M12 3 V6 M12 18 V21 M3 12 H6 M18 12 H21 M5 5 L8 8 M16 16 L19 19 M19 5 L16 8 M8 16 L5 19 M12 6 A6 6 0 1 0 12 18 A6 6 0 1 0 12 6 M12 10 A2 2 0 1 0 12 14 A2 2 0 1 0 12 10"};
static RF nav_rect(int i) { float t = HDR + 20 + i * 50.f; return rf(12, t, NAVW - 1 - 12, t + 45); }
static RF hero_rect(void) {   /* 16:9 artwork as large as the main area allows (width and height), PLAY bar below; centred; 1100 wide = the prototype's 780 */
    float aw = WW - NAVW - 68, ah = WH - HDR - FTR - 28 - 28 - 22 - 52, w = aw, hh;
    if (w > ah * 16 / 9) w = ah * 16 / 9; if (WW <= 1100.f && w > 780.f) w = 780.f; if (w < 320) w = 320; hh = w * 9 / 16;
    float x = NAVW + 34 + (aw - w) / 2, blk = hh + 22 + 52, room = WH - HDR - FTR - 56, y = HDR + 28 + (room > blk ? (room - blk) / 2 : 0);
    if (WW <= 1100.f) y = HDR + 28;
    return rf(x, y, x + w, y + hh); }
static RF play_rect(void) { RF h = hero_rect(); return rf(h.r - 210, h.b + 22, h.r, h.b + 22 + 52); }
static void sfo_get(const u8 *s, u64 n, const char *key, WCHAR *out, u32 cap) {
    out[0] = 0; if (n < 20 || s[0] || s[1] != 'P' || s[2] != 'S' || s[3] != 'F') return; u32 kt = s[8] | s[9] << 8 | s[10] << 16 | (u32)s[11] << 24, dt = s[12] | s[13] << 8 | s[14] << 16 | (u32)s[15] << 24, ne = s[16] | s[17] << 8;
    for (u32 i = 0; i < ne && 20 + i * 16 + 16 <= n; i++) { const u8 *e = s + 20 + i * 16; u32 ko = e[0] | e[1] << 8, len = e[4] | e[5] << 8, doff = e[12] | e[13] << 8 | e[14] << 16 | (u32)e[15] << 24;
        const char *k = (const char *)s + kt + ko; u32 kl = 0; while (key[kl]) kl++; if (kt + ko + kl + 1 > n || memcmp(k, key, kl + 1)) continue;
        u32 j = 0; while (j < len && j + 1 < cap && dt + doff + j < n && s[dt + doff + j]) { out[j] = s[dt + doff + j]; j++; } out[j] = 0; return; }
}
/* ---- settings.ini: read and write exactly as the game reads it ----------------------------------------------------------------
   The game (ud_parse_ini): lines are trimmed; empty, ';', '#', '[' lines ignored; key = text before the first '='; keys are
   case-insensitive; the LAST line of a key wins; values are in the Windows ANSI code page. Saving reads the file again, replaces
   only the VALUE on the effective line of each setting the user changed (every other byte stays), or appends the line. */
enum { K_MODE, K_RES, K_FPS, K_DIR, K_N };
static const char *const g_key[K_N] = {"display_mode", "render_resolution", "frame_rate_limit", "game_dir"};
static char g_file[K_N][1100], g_orig[K_N][1100], g_sel[K_N][1100];   /* file text; the choice it means; the user's choice */
static int g_present[K_N];
static const char *const g_opt_val[3][4] = {{"borderless", "windowed", 0, 0}, {"auto", "1080p", "1440p", "2160p"}, {"30", "60", 0, 0}};
static const WCHAR *const g_opt_txt[3][4] = {{L"Borderless", L"Windowed", 0, 0}, {L"Automatic", L"1080p", L"1440p", L"2160p"}, {L"30 FPS", L"60 FPS", 0, 0}};
static const int g_opt_n[3] = {2, 4, 2};
static int aeq(const char *a, const char *b) { for (;; a++, b++) { char x = *a, y = *b; if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; if (x != y) return 0; if (!x) return 1; } }
static void acpy(char *d, const char *s, u32 cap) { u32 i = 0; while (s[i] && i + 1 < cap) { d[i] = s[i]; i++; } d[i] = 0; }
static void ini_path(WCHAR *p, const WCHAR *tail) { wcpy(p, g_install, 600); wcat(p, L"\\Config", 600); wcat(p, tail, 600); }
/* the effective line of a key: value bytes [*vs, *ve) */
static int ini_find(const char *t, u64 n, const char *key, u64 *vs, u64 *ve) {
    int found = 0; u32 kl = 0; while (key[kl]) kl++;
    for (u64 i = 0; i < n;) {
        u64 e = i; while (e < n && t[e] != '\n') e++;
        u64 a = i; if (!i && n >= 3 && (u8)t[0] == 0xEF && (u8)t[1] == 0xBB && (u8)t[2] == 0xBF) a = 3;
        while (a < e && (t[a] == ' ' || t[a] == '\t' || t[a] == '\r')) a++;
        if (a < e && t[a] != ';' && t[a] != '#' && t[a] != '[') {
            u64 q = a; while (q < e && t[q] != '=') q++;
            if (q < e) { u64 kz = q; while (kz > a && (t[kz - 1] == ' ' || t[kz - 1] == '\t' || t[kz - 1] == '\r')) kz--;
                if (kz - a == kl) { u32 k = 0; while (k < kl) { char x = t[a + k]; if (x >= 'A' && x <= 'Z') x += 32; if (x != key[k]) break; k++; }
                    if (k == kl) { u64 s = q + 1; while (s < e && (t[s] == ' ' || t[s] == '\t')) s++; u64 z = e; while (z > s && (t[z - 1] == '\r' || t[z - 1] == ' ' || t[z - 1] == '\t')) z--; *vs = s; *ve = z; found = 1; } } } }
        i = e + 1;
    }
    return found;
}
/* what the game does with a value: an option of the list, or the value itself ("custom", kept) */
static void meaning(int k, const char *v, int present, char *out) {
    if (k == K_DIR) { acpy(out, v, 1100); return; }
    if (k == K_MODE) { acpy(out, !present || aeq(v, "borderless") || aeq(v, "fullscreen") ? "borderless" : "windowed", 1100); return; }
    if (k == K_RES) {
        if (!present || !*v || aeq(v, "auto")) { acpy(out, "auto", 1100); return; }
        if (aeq(v, "4k")) { acpy(out, "2160p", 1100); return; }
        for (int i = 1; i < 4; i++) if (aeq(v, g_opt_val[1][i])) { acpy(out, g_opt_val[1][i], 1100); return; }
        acpy(out, v, 1100); return;
    }
    acpy(out, !present || !*v ? "60" : v, 1100);
}
static int dirty(int k) { u32 i = 0; while (g_sel[k][i] && g_sel[k][i] == g_orig[k][i]) i++; return g_sel[k][i] != g_orig[k][i]; }
static int any_dirty(void) { for (int k = 0; k < K_N; k++) if (dirty(k)) return 1; return 0; }
static void load_settings(void) {
    WCHAR p[600]; ini_path(p, L"\\settings.ini"); u64 n = 0; char *t = (char *)read_file(p, &n);
    for (int k = 0; k < K_N; k++) { g_file[k][0] = 0; u64 s, e; g_present[k] = 0;
        if (t && ini_find(t, n, g_key[k], &s, &e)) { g_present[k] = 1; u64 l = e - s; if (l > 1099) l = 1099; memcpy(g_file[k], t + s, l); g_file[k][l] = 0; }
        meaning(k, g_file[k], g_present[k], g_orig[k]); acpy(g_sel[k], g_orig[k], 1100); }
    if (t) mfree(t);
}
static void note(const WCHAR *s, int bad) { wcpy(g_note, s, 240); g_note_bad = bad; }
static int save_settings(void) {
    if (!any_dirty()) return 1;
    WCHAR p[600], tmp[600], dir[600]; ini_path(p, L"\\settings.ini"); ini_path(tmp, L"\\settings.ini.launcher-tmp"); ini_path(dir, L"");
    u64 n = 0; char *t = (char *)read_file(p, &n); FILEATTR fa;
    if (!t && GetFileAttributesExW(p, 0, &fa) && (fa.sizelo || fa.sizehi)) { note(L"Could not read Config\\settings.ini - nothing was changed.", 1); return 0; }
    for (u64 i = 0; i < n; i++) if (!t[i]) { note(L"Config\\settings.ini is not a plain text file (UTF-16?) - nothing was changed.", 1); mfree(t); return 0; }
    u64 cap = n + 8192; char *b = (char *)mem(cap); u64 bn = 0;
    if (t) { memcpy(b, t, n); bn = n; mfree(t); }
    else { static const char h[] = "; Until Dawn (native PC build) - settings\r\n"; bn = sizeof h - 1; memcpy(b, h, bn); CreateDirectoryW(dir, 0); }
    int crlf = 0; for (u64 i = 0; i < bn; i++) if (b[i] == '\n') { crlf = i && b[i - 1] == '\r'; break; }
    for (int k = 0; k < K_N; k++) {
        if (!dirty(k)) continue;
        u64 vl = 0; while (g_sel[k][vl]) vl++; u64 s, e;
        if (ini_find(b, bn, g_key[k], &s, &e)) {
            /* "key =" with nothing after it: a space before the new value, as the template writes it */
            int sp = vl && s && b[s - 1] == '=';
            memmove(b + s + sp + vl, b + e, bn - e); if (sp) b[s] = ' '; memcpy(b + s + sp, g_sel[k], vl); bn = bn - (e - s) + vl + sp;
        } else {
            if (bn && b[bn - 1] != '\n') { if (crlf) b[bn++] = '\r'; b[bn++] = '\n'; }
            u64 kl = 0; while (g_key[k][kl]) kl++; memcpy(b + bn, g_key[k], kl); bn += kl; memcpy(b + bn, " = ", 3); bn += 3; memcpy(b + bn, g_sel[k], vl); bn += vl;
            if (crlf) b[bn++] = '\r'; b[bn++] = '\n';
        }
    }
    int ok = write_file(tmp, b, (u32)bn) && MoveFileExW(tmp, p, 1 | 8); mfree(b);
    if (!ok) { note(L"Could not save Config\\settings.ini (is the folder read-only?).", 1); return 0; }
    load_settings(); note(L"Settings saved.", 0); return 1;
}

/* ---- the game folder ---------------------------------------------------------------------------------------------------------- */
static void sfo_get(const u8 *s, u64 n, const char *key, WCHAR *out, u32 cap);
static void resolve_dir(const char *v, WCHAR *out) {   /* as the game: empty = Game next to UntilDawn.exe; relative = to that folder */
    if (!v[0]) { wcpy(out, g_install, 640); wcat(out, L"\\Game", 640); return; }
    WCHAR w[640]; if (!MultiByteToWideChar(0, 0, v, -1, w, 640)) w[0] = 0;
    if ((w[0] && w[1] == ':') || (w[0] == '\\' && w[1] == '\\')) { wcpy(out, w, 640); return; }
    wcpy(out, g_install, 640); wcat(out, L"\\", 640); wcat(out, w, 640);
}
static int looks_like_game(const WCHAR *d, WCHAR *title, WCHAR *ver) {
    WCHAR p[700]; u64 n = 0; FILEATTR fa; title[0] = ver[0] = 0;
    wcpy(p, d, 700); wcat(p, L"\\eboot.bin", 700); if (!GetFileAttributesExW(p, 0, &fa)) return 0;
    wcpy(p, d, 700); wcat(p, L"\\sce_sys\\param.sfo", 700); u8 *s = read_file(p, &n); if (!s) return 0;
    sfo_get(s, n, "TITLE_ID", title, 16); sfo_get(s, n, "APP_VER", ver, 16); mfree(s); return title[0] != 0;
}
static void load_game(void) {   /* the chosen (not necessarily saved) folder: status, artwork and logo from the player's own files */
    resolve_dir(g_sel[K_DIR], g_gamedir); g_game_ok = looks_like_game(g_gamedir, g_title, g_appver);
    if (g_game_ok) { wcpy(g_status, L"Game files found: ", 200); wcat(g_status, g_title, 200); if (g_appver[0]) { wcat(g_status, L" \x00b7 version ", 200); wcat(g_status, g_appver, 200); } }
    else wcpy(g_status, L"Game files not found - choose the folder in Settings", 200);
    if (g_pic) { mfree(g_pic); g_pic = 0; } if (g_logo) { mfree(g_logo); g_logo = 0; }
    if (!g_game_ok) return;
    WCHAR p[700]; u64 n = 0; wcpy(p, g_gamedir, 700); wcat(p, L"\\sce_sys\\pic1.png", 700); u8 *s = read_file(p, &n); if (s) { g_pic = png_rgba(s, n, &g_picw, &g_pich); mfree(s); }
    g_logo = logo_from_game(g_gamedir, &g_logow, &g_logoh, g_logosrc, 120);
}
static void browse(void) {
    static const GUID clsid = {0xDC1C5A9C, 0xE88A, 0x4dde, {0xA5, 0xA1, 0x60, 0xF8, 0x2A, 0x20, 0xAE, 0xF7}};
    static const GUID iid = {0xd57c7288, 0xd4ad, 0x4768, {0xbe, 0x02, 0x9d, 0x96, 0x95, 0x32, 0xd9, 0x60}};
    Obj *d = 0; if (CoCreateInstance(&clsid, 0, 1, &iid, &d) < 0 || !d) { note(L"The folder window could not be opened.", 1); return; }
    u32 o = 0; ((HRESULT (*)(Obj *, u32 *))VT(d, 10))(d, &o); ((HRESULT (*)(Obj *, u32))VT(d, 9))(d, o | 0x20 | 0x40);
    ((HRESULT (*)(Obj *, const WCHAR *))VT(d, 17))(d, L"Choose your Until Dawn game folder (the one with eboot.bin)");
    Obj *it = 0;
    if (((HRESULT (*)(Obj *, HWND))VT(d, 3))(d, g_hwnd) >= 0 && ((HRESULT (*)(Obj *, Obj **))VT(d, 20))(d, &it) >= 0 && it) {
        WCHAR *w = 0;
        if (((HRESULT (*)(Obj *, u32, WCHAR **))VT(it, 5))(it, 0x80058000u, &w) >= 0 && w) {
            WCHAR t[16], v[16], def[640]; char a[1100]; int lossy = 0; u32 cp = GetACP();
            wcpy(def, g_install, 640); wcat(def, L"\\Game", 640);
            int len = WideCharToMultiByte(0, cp == 65001 ? 0 : 0x400, w, -1, a, 1000, 0, cp == 65001 ? 0 : &lossy);
            if (!looks_like_game(w, t, v)) note(L"That folder has no eboot.bin and sce_sys\\param.sfo - the game folder was not changed.", 1);
            else if (!len || lossy) note(L"The folder name has characters the game cannot read from settings.ini - please choose another path.", 1);
            else { if (wieq(w, def)) a[0] = 0; acpy(g_sel[K_DIR], a, 1100); load_game(); note(L"Game folder selected - press Save Settings.", 0); }
            CoTaskMemFree(w);
        }
        rel(it);
    }
    rel(d);
}

/* ---- pages -------------------------------------------------------------------------------------------------------------------- */
typedef struct { RF rc; int id; } Hit;
static Hit g_hit[40]; static int g_nhit;
enum { ID_NAV = 0, ID_PLAY = 20, ID_SAVE = 21, ID_BROWSE = 22, ID_OPT = 100 };   /* ID_OPT + 10 * setting + option (9 = the file's own value) */
static void button(R *r, RF b, const WCHAR *s, int id, int selected, int enabled) {
    int hov = enabled && g_hover == id;
    rrect(r, b, 5, selected ? 0x507c87 : hov ? 0x354b54 : 0x26343b, selected || hov ? 0x7fb0bb : 0x34434a, 1);
    u32 l = wlen(s); float tw = twidth(r->tf15, s, l);
    text(r, r->tf15, s, rf(b.l + (b.r - b.l - tw) / 2, b.t, b.r, b.b), !enabled ? 0x5f7077 : selected ? 0xf2f7f8 : 0xc7d1d4);
    if (enabled && g_nhit < 40) { g_hit[g_nhit].rc = b; g_hit[g_nhit].id = id; g_nhit++; }
}
static void save_bar(R *r, float y) {
    float x0 = NAVW + 34; button(r, rf(x0, y, x0 + 200, y + 48), L"Save Settings", ID_SAVE, 0, any_dirty());
    text(r, r->tf15, any_dirty() ? L"Unsaved changes" : g_note, rf(x0 + 220, y, WW - 34, y + 48), any_dirty() ? 0xc9a46b : g_note_bad ? 0xe08a7a : 0x9db5ad);
    if (any_dirty() && g_note[0]) text(r, r->tf13, g_note, rf(x0, y + 56, WW - 34, y + 84), g_note_bad ? 0xe08a7a : 0x93a5ac);
}
static void choice_row(R *r, float y, int k, const WCHAR *label, const WCHAR *hint) {
    float x = NAVW + 34; text(r, r->tf15, label, rf(x, y, x + 400, y + 30), 0xc7d1d4);
    int in_list = 0;
    for (int i = 0; i < g_opt_n[k]; i++) { int on = aeq(g_sel[k], g_opt_val[k][i]); button(r, rf(x, y + 34, x + 150, y + 74), g_opt_txt[k][i], ID_OPT + 10 * k + i, on, 1); x += 158; }
    for (int i = 0; i < g_opt_n[k]; i++) if (aeq(g_orig[k], g_opt_val[k][i])) in_list = 1;
    if (!in_list) { WCHAR w[80] = L"Custom: "; WCHAR v[48]; a2w(v, g_orig[k], 48); wcat(w, v, 80); button(r, rf(x, y + 34, x + 230, y + 74), w, ID_OPT + 10 * k + 9, !dirty(k), 1); }
    text(r, r->tf13, hint, rf(NAVW + 34, y + 76, WW - 34, y + 98), 0x93a5ac);
}
static void draw(R *r) {
    Obj *rt = r->rt; g_snap_s = r->dpi / 96.f; COLF bg = C(0x151e22, 1); RT_Clear(rt, &bg); RT_SetTextAA(rt, 2); g_nhit = 0;
    float bt = (HDR - (54.08f + 6 + 13.5f)) / 2;
    if (g_logo && !r->logo) make_bitmap(r, g_logo, g_logow, g_logow, LOGO_SX, LOGO_SY, LOGO_SW, LOGO_SH, 122.f, 122.f * LOGO_SH / LOGO_SW, &r->logo, &r->logow, &r->logoh);
    if (r->logo) { float lx = snap(28), ly = snap(bt); RF d = rf(lx, ly, lx + r->logow / g_snap_s, ly + r->logoh / g_snap_s); RT_DrawBitmap(rt, r->logo, &d, 1.f, 1, 0); }
    else { RF a = rf(28, bt, 28 + 200, bt + 54); spaced(r, r->tf27, L"UNTIL DAWN", 28, a, 3.f, 0xc7d1d4, 1); }
    spaced(r, r->tf9, L"PC RECOMPILATION", 28, rf(0, bt + 54.08f + 6, 0, bt + 54.08f + 6 + 13.5f), 2.3f, 0x93a5ac, 1);
    spaced(r, r->tf12, L"EXPERIMENTAL LAUNCHER", 300.f, rf(0, 0, 0, HDR), 2.f, 0xc9a46b, 1);
    text(r, r->tfver, UDL_RELEASE, rf(WW - 28 - 0.46f * (WW - 56), 0, WW - 28, HDR), 0x93a5ac);
    fill(r, rf(0, HDR - 1, WW, HDR), 0x34434a, 1);
    fill(r, rf(NAVW - 1, HDR, NAVW, WH - FTR), 0x34434a, 1);
    for (int i = 0; i < 7; i++) { RF b = nav_rect(i); int act = i == g_page;
        if (act) { rrect(r, b, 5, 0x30464e, 0, 0); { RF cl_ = rf(b.l, b.t, b.l + 3, b.b); RT_PushClip(rt, &cl_); } rrect(r, b, 5, 0x507c87, 0, 0); RT_PopClip(rt); }
        else if (i == g_hover) rrect(r, b, 5, 0x354b54, 0x507c87, 1);
        icon(r, g_icons[i], b.l + 13, b.t + (45 - 18) / 2.f, 18.f / 24.f);
        text(r, r->tf15, g_pages[i], rf(b.l + 13 + 18 + 12, b.t, b.r, b.b), act ? 0xd9e3e7 : 0xa4b4ba);
        g_hit[g_nhit].rc = b; g_hit[g_nhit].id = ID_NAV + i; g_nhit++; }
    RF main = rf(NAVW, HDR, WW, WH - FTR); RT_PushClip(rt, &main);
    if (g_page == 0) { RF h = hero_rect(); h.l = snap(h.l); h.t = snap(h.t); h.r = snap(h.r); h.b = snap(h.b);
        { u32 wantw = (u32)((h.r - h.l - 2) * r->dpi / 96.f + .5f); if (r->hero && r->herow != wantw) { rel(r->herobr); r->herobr = 0; rel(r->hero); r->hero = 0; } }
        if (g_pic && !r->hero) { double sa = (double)g_picw / g_pich, da = (h.r - h.l) / (double)(h.b - h.t), sx = 0, sy = 0, sw = g_picw, sh = g_pich;
            if (sa > da) { sw = g_pich * da; sx = (g_picw - sw) / 2; } else { sh = g_picw / da; sy = (g_pich - sh) / 2; }
            make_bitmap(r, g_pic, g_picw, g_picw, sx, sy, sw, sh, h.r - h.l - 2, h.b - h.t - 2, &r->hero, &r->herow, &r->heroh);
            if (r->hero) { BMBRUSHPROPS bb = {0, 0, 1}; BRUSHPROPS p = {1.f, {{1, 0, 0, 1, snap(h.l + 1), snap(h.t + 1)}}}; RT_CreateBitmapBrush(rt, r->hero, &bb, &p, &r->herobr); } }
        RRF q = {{h.l + 1, h.t + 1, h.r - 1, h.b - 1}, 4, 4};
        if (r->herobr) RT_FillRRect(rt, &q, r->herobr); else { COLF c = C(0x202c32, 1); BR_SetColor(r->br, &c); RT_FillRRect(rt, &q, r->br); text(r, r->tf15, L"Artwork from your game files appears here", rf(h.l + 30, h.t, h.r, h.b), 0x93a5ac); }
        RF pb = play_rect();
        text(r, r->tf15, g_game_ok ? L"\x2713" : L"\x2717", rf(h.l, pb.t, h.l + 20, pb.b), g_game_ok ? 0x9db5ad : 0xc9a46b);
        text(r, r->tf15, g_note_bad && g_note[0] ? g_note : g_status, rf(h.l + 24, pb.t, pb.l - 16, pb.b), g_game_ok && !g_note_bad ? 0x9db5ad : 0xc9a46b);
        button(r, pb, any_dirty() ? L"\x25B6  SAVE AND PLAY" : L"\x25B6  PLAY GAME", ID_PLAY, 0, 1); }
    else { float x0 = NAVW + 34, y = HDR + 28; text(r, r->tf27, g_pages[g_page], rf(x0, y, WW - 34, y + 40), 0xc7d1d4); y += 56;
        if (g_page == 1) {
            choice_row(r, y, K_MODE, L"Display Mode", L"Borderless fills the monitor. Alt+Enter switches while the game runs.");
            choice_row(r, y + 112, K_RES, L"Rendering Resolution", L"Automatic follows your monitor or window (recommended).");
            choice_row(r, y + 224, K_FPS, L"Frame Rate Limit", L"60 FPS is the default. It is a limit, not a guaranteed frame rate.");
            save_bar(r, y + 340); }
        else if (g_page == 6) { text(r, r->tf15, L"Game Folder", rf(x0, y, x0 + 400, y + 30), 0xc7d1d4);
            rrect(r, rf(x0, y + 34, WW - 34, y + 78), 5, 0x26343b, 0x34434a, 1); text(r, r->tf15, g_gamedir, rf(x0 + 14, y + 34, WW - 48, y + 78), 0xc7d1d4);
            button(r, rf(x0, y + 90, x0 + 200, y + 130), L"Browse...", ID_BROWSE, 0, 1);
            text(r, r->tf13, g_status, rf(x0 + 220, y + 90, WW - 34, y + 130), g_game_ok ? 0x9db5ad : 0xc9a46b);
            save_bar(r, y + 340); }
        else { text(r, r->tf27, L"Coming Soon", rf(x0, y + 8, WW - 34, y + 56), 0x93a5ac); } }
    RT_PopClip(rt);
    fill(r, rf(0, WH - FTR, WW, WH - FTR + 1), 0x34434a, 1);
    text(r, r->tf12, L"Until Dawn PC Recompilation", rf(24, WH - FTR, 400, WH), 0x93a5ac);
    { Obj *t = r->tf12; TF_SetAlign(t, 1); text(r, t, L"Experimental, optional launcher \x00b7 UntilDawn.exe also runs on its own", rf(WW - 600, WH - FTR, WW - 24, WH), 0x93a5ac); TF_SetAlign(t, 0); }
}

/* ---- window ------------------------------------------------------------------------------------------------------------------- */
static R g_r; static u32 g_dpi = 96, g_style;
static void ensure_rt(void) {
    if (g_r.rt) return; RECT rc; GetClientRect(g_hwnd, &rc);
    RTPROPS p = {0, {0, 0}, (float)g_dpi, (float)g_dpi, 0, 0}; HWNDPROPS h = {g_hwnd, {(u32)(rc.right - rc.left), (u32)(rc.bottom - rc.top)}, 0};
    if (F_CreateHwndRT(g_d2d, &p, &h, &g_r.rt) >= 0) { g_r.dpi = (float)g_dpi; res_make(&g_r); }
}
static void paint(void) { ensure_rt(); if (!g_r.rt) return; RT_BeginDraw(g_r.rt); draw(&g_r); if (RT_EndDraw(g_r.rt) == (HRESULT)0x8899000Cu) { res_free(&g_r); rel(g_r.rt); g_r.rt = 0; } }
static void redraw(void) { res_free(&g_r); if (g_r.rt) res_make(&g_r); InvalidateRect(g_hwnd, 0, 0); }   /* (artwork may have changed) */
static int hit(int x, int y) { float fx = x * 96.f / g_dpi, fy = y * 96.f / g_dpi;
    for (int i = 0; i < g_nhit; i++) { RF b = g_hit[i].rc; if (fx >= b.l && fx < b.r && fy >= b.t && fy < b.b) return g_hit[i].id; } return -1; }
static void play(void) {
    FILEATTR fa;
    if (!GetFileAttributesExW(g_exe, 0, &fa)) { note(L"UntilDawn.exe was not found next to the launcher.", 1); return; }
    if (!g_game_ok) { note(L"Game files not found - choose the folder in Settings.", 1); return; }
    if (!save_settings()) return;
    STARTUPINFOW si; PROCESS_INFORMATION pi; memset(&si, 0, sizeof si); si.cb = sizeof si; memset(&pi, 0, sizeof pi); WCHAR cmd[600] = L"\""; wcat(cmd, g_exe, 600); wcat(cmd, L"\"", 600);
    /* no arguments: the game starts exactly as when UntilDawn.exe is opened directly */
    if (CreateProcessW(g_exe, cmd, 0, 0, 0, 0, 0, g_install, &si, &pi)) { CloseHandle(pi.hp); CloseHandle(pi.ht); PostQuitMessage(0); }
    else note(L"UntilDawn.exe could not be started.", 1);
}
static void click(int id) {
    if (id >= ID_NAV && id < ID_NAV + 7) { g_page = id - ID_NAV; g_note[0] = 0; g_note_bad = 0; }
    else if (id == ID_PLAY) play();
    else if (id == ID_SAVE) { if (save_settings()) { load_game(); redraw(); } }
    else if (id == ID_BROWSE) { browse(); redraw(); }
    else if (id >= ID_OPT) { int k = (id - ID_OPT) / 10, i = (id - ID_OPT) % 10; acpy(g_sel[k], i == 9 ? g_orig[k] : g_opt_val[k][i], 1100); g_note[0] = 0; g_note_bad = 0; }
    g_hover = -1; InvalidateRect(g_hwnd, 0, 0);
}
static LRESULT wndproc(HWND h, u32 m, WPARAM w, LPARAM l) {
    switch (m) {
    case 0x000F: { PAINTSTRUCT ps; BeginPaint(h, &ps); paint(); EndPaint(h, &ps); return 0; }
    case 0x0005: { u32 pw = (u32)(l & 0xffff), ph = (u32)((l >> 16) & 0xffff); if (pw && ph) { g_W = pw * 96.f / g_dpi; g_H = ph * 96.f / g_dpi; }
        if (g_r.rt) { SZU s = {pw, ph}; HRT_Resize(g_r.rt, &s); } InvalidateRect(h, 0, 0); return 0; }
    case 0x0024: { RECT mr = {0, 0, (int)(960 * g_dpi / 96), (int)(600 * g_dpi / 96)}; AdjustWindowRectExForDpi(&mr, g_style, 0, 0, g_dpi); POINT *mm = (POINT *)l; mm[3].x = mr.right - mr.left; mm[3].y = mr.bottom - mr.top; return 0; }
    case 0x02E0: { g_dpi = (u32)(w & 0xffff); RECT *nr = (RECT *)l; res_free(&g_r); rel(g_r.rt); g_r.rt = 0;
        SetWindowPos(h, 0, nr->left, nr->top, nr->right - nr->left, nr->bottom - nr->top, 0x0004 | 0x0010); InvalidateRect(h, 0, 0); return 0; }
    case 0x0006: if ((w & 0xffff) != 0) { if (!any_dirty()) { load_settings(); load_game(); redraw(); } } return 0;
    case 0x0200: { int i = hit((short)(l & 0xffff), (short)((l >> 16) & 0xffff)); if (i != g_hover) { g_hover = i; InvalidateRect(h, 0, 0); }
        SetCursor(i >= 0 ? g_hand : g_arrow); TRACKMOUSEEVENT t = {sizeof t, 2, h, 0}; TrackMouseEvent(&t); return 0; }
    case 0x02A3: if (g_hover >= 0) { g_hover = -1; InvalidateRect(h, 0, 0); } return 0;
    case 0x0201: { int i = hit((short)(l & 0xffff), (short)((l >> 16) & 0xffff)); if (i >= 0) click(i); return 0; }
    case 0x0020: if ((l & 0xffff) == 1) { SetCursor(g_hover >= 0 ? g_hand : g_arrow); return 1; } break;
    case 0x0014: return 1;
    case 0x0010: if (any_dirty()) { int a = MessageBoxW(h, L"Save your changed settings before closing?", L"Until Dawn Launcher", 3 | 0x20);
            if (a == 2) return 0; if (a == 6 && !save_settings()) { InvalidateRect(h, 0, 0); return 0; } } break;
    case 0x0002: PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}
void Start(void) {
    SetProcessDpiAwarenessContext((HANDLE)(i64)-4);
    CoInitializeEx(0, 2);
    GetModuleFileNameW(0, g_install, 520); { u32 n = wlen(g_install); while (n && g_install[n - 1] != '\\') n--; if (n) g_install[n - 1] = 0; }
    wcpy(g_exe, g_install, 560); wcat(g_exe, L"\\UntilDawn.exe", 560);
    if (D2D1CreateFactory(0, &IID_D2D1Factory, 0, (void **)&g_d2d) < 0 || DWriteCreateFactory(0, &IID_DWFactory, (void **)&g_dw) < 0) ExitProcess(10);
    load_settings(); load_game();
    HINSTANCE hi = GetModuleHandleW(0); g_arrow = LoadCursorW(0, (const WCHAR *)(u64)32512); g_hand = LoadCursorW(0, (const WCHAR *)(u64)32649);
    WNDCLASSEXW wc; memset(&wc, 0, sizeof wc); wc.cbSize = sizeof wc; wc.lpfnWndProc = wndproc; wc.hInstance = hi; wc.hCursor = g_arrow; wc.lpszClassName = L"UntilDawnLauncher"; RegisterClassExW(&wc);
    u32 style = 0x00CF0000u; g_style = style;
    { RECT wa; if (SystemParametersInfoW(0x30, 0, &wa, 0)) { u32 sd = GetDpiForSystem(); float aw = (wa.right - wa.left) * 96.f / sd * 0.92f, ah = (wa.bottom - wa.top) * 96.f / sd * 0.92f;
        if (g_W > aw) { g_H = g_H * aw / g_W; g_W = aw; } if (g_H > ah) { g_W = g_W * ah / g_H; g_H = ah; } if (g_W < 960) g_W = 960; if (g_H < 600) g_H = 600; } }
    g_dpi = GetDpiForSystem(); RECT rc = {0, 0, (int)(WW * g_dpi / 96.f + .5f), (int)(WH * g_dpi / 96.f + .5f)}; AdjustWindowRectExForDpi(&rc, style, 0, 0, g_dpi);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"Until Dawn \x2014 Launcher (Experimental)", style, (int)0x80000000, (int)0x80000000, rc.right - rc.left, rc.bottom - rc.top, 0, 0, hi, 0);
    if (!g_hwnd) ExitProcess(11);
    u32 wd = GetDpiForWindow(g_hwnd); if (wd && wd != g_dpi) { g_dpi = wd; RECT r2 = {0, 0, (int)(WW * g_dpi / 96.f + .5f), (int)(WH * g_dpi / 96.f + .5f)}; AdjustWindowRectExForDpi(&r2, style, 0, 0, g_dpi); SetWindowPos(g_hwnd, 0, 0, 0, r2.right - r2.left, r2.bottom - r2.top, 0x0002 | 0x0004 | 0x0010); }
    ShowWindow(g_hwnd, 1); UpdateWindow(g_hwnd);
    MSG m; while (GetMessageW(&m, 0, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    ExitProcess(0);
}
