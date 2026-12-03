/*
 * dinput8.dll proxy for Resident Evil Revelations (Steam build 13298487, 32-bit, SteamDRM-wrapped). STAGE 1 SKELETON: not run yet.
 *
 * Placed next to rerev.exe it forwards DirectInput8Create and installs the mod. The exe on disk is never
 * modified and nothing here touches the Steam stub: this DLL is loaded by the exe's own import table (the Windows
 * loader maps it before the stub's entry point runs), we only patch import slots / COM vtables.
 * Unlike Revelations 2 the .text of rerev.exe is NOT encrypted on disk (entropy 6.41, the stub only covers .bind), so game
 * code can be read and patterns matched as soon as the DLL is loaded; still no game code is touched before the first
 * Present (inline hooks: logic-thread hook lt.c, updatePad probe.c). Test modes (window on monitor 2, background, mute, shots,
 * console, synthetic input) are driven by REV1_* environment variables and are all off in a player's game.
 *
 *   REV1_LOG=<file>   the mod's log (default rev1_coop.log next to the exe, rotated at start: rev1_coop.1..4.log;
 *                     a set REV1_LOG is appended to and never rotated)
 *   REV1_ANYEXE=1     install the hooks on an exe that is not the supported build (lab only)
 * Chain rule: a file dinput8_real.dll next to this DLL (a dinput8 wrapper the player renamed) is loaded instead of the system dinput8.dll
 * and gets the forwarded calls; never an Ultimate ASI Loader (it closes the game under that name; the installer runs it as winmm.dll) and
 * never a copy of this mod (chain_logic.h).
 */
#include <windows.h>
#include <tlhelp32.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "r1.h"
#include "chain_logic.h"
#include "variants.h"

typedef HRESULT (WINAPI *DirectInput8Create_t)(HINSTANCE, DWORD, REFIID, LPVOID *, LPUNKNOWN);
static DirectInput8Create_t real_DirectInput8Create;
static char log_path[MAX_PATH];
static CRITICAL_SECTION log_lock;
static int exe_ok;
static char exe_sha[65];
static int gate_consented;
static const char *gate_samelayout = "";   /* rel026: the id of a known build with the supported layout (variants.json kind "samelayout") */

void r1_log(const char *fmt, ...)
{
    if (!log_path[0])
        return;
    EnterCriticalSection(&log_lock);
    FILE *f = fopen(log_path, "a");
    if (f) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        fprintf(f, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        va_list ap;
        va_start(ap, fmt);
        vfprintf(f, fmt, ap);
        va_end(ap);
        fputc('\n', f);
        fclose(f);
    }
    LeaveCriticalSection(&log_lock);
}

int r1_env(const char *name, char *out, int size)
{
    DWORD n = GetEnvironmentVariableA(name, out, (DWORD)size);
    if (n == 0 || n >= (DWORD)size) {
        out[0] = 0;
        return 0;
    }
    return 1;
}

int r1_exe_ok(void) { return exe_ok; }
const char *r1_exe_sha(void) { return exe_sha; }
const char *r1_net_sha(void) { return gate_consented ? exe_sha : R1_NET_TAG_SHA; }
int r1_gate_consented(void) { return gate_consented; }

/* The player's consent for an exe of no known build: <exe folder>\coop\anyexe.txt holds a line "sha256=<this exe's hash>" (written by the installer after asking). Plain file calls: we are inside DllMain. */
static int consent_for(const char *sha)
{
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    char *slash = strrchr(path, '\\');
    if (!n || !slash || slash - path + 18 >= MAX_PATH) return 0;
    strcpy(slash + 1, "coop\\anyexe.txt");
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    char buf[1024];
    DWORD got = 0;
    int ok = 0;
    if (ReadFile(f, buf, sizeof buf - 1, &got, NULL)) {
        buf[got] = 0;
        for (char *p = buf; (p = strstr(p, "sha256=")) != NULL; p += 7) {
            if (_strnicmp(p + 7, sha, 64) == 0) { ok = 1; break; }
        }
    }
    CloseHandle(f);
    return ok;
}

int r1_safe_read(const void *addr, void *out, unsigned size)
{
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), addr, out, size, &got) && got == size;
}

/* ---- SHA-256 (the gate must not depend on bcrypt/advapi32 being loaded while the loader lock is held) ---- */
typedef struct { unsigned h[8]; unsigned long long len; unsigned char buf[64]; unsigned n; } sha_t;
static const unsigned K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha_block(sha_t *s, const unsigned char *p)
{
    unsigned w[64], a, b, c, d, e, f, g, h;
    for (int i = 0; i < 16; i++)
        w[i] = (unsigned)p[4 * i] << 24 | (unsigned)p[4 * i + 1] << 16 | (unsigned)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        unsigned s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        unsigned s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        unsigned t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        unsigned t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
    }
    s->h[0] += a, s->h[1] += b, s->h[2] += c, s->h[3] += d, s->h[4] += e, s->h[5] += f, s->h[6] += g, s->h[7] += h;
}

static void sha_init(sha_t *s)
{
    static const unsigned iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, iv, sizeof iv);
    s->len = 0, s->n = 0;
}

static void sha_update(sha_t *s, const unsigned char *p, unsigned long n)
{
    s->len += n;
    while (n) {
        unsigned take = 64 - s->n < n ? 64 - s->n : (unsigned)n;
        if (s->n == 0 && n >= 64) {
            sha_block(s, p);
            p += 64, n -= 64;
            continue;
        }
        memcpy(s->buf + s->n, p, take);
        s->n += take, p += take, n -= take;
        if (s->n == 64)
            sha_block(s, s->buf), s->n = 0;
    }
}

static void sha_final(sha_t *s, char *hex)
{
    unsigned long long bits = s->len * 8;
    unsigned char pad[72] = {0x80};
    unsigned padlen = (s->n < 56 ? 56 : 120) - s->n;
    for (int i = 0; i < 8; i++)
        pad[padlen + i] = (unsigned char)(bits >> (56 - 8 * i));
    sha_update(s, pad, padlen + 8);
    for (int i = 0; i < 8; i++)
        sprintf(hex + 8 * i, "%08x", s->h[i]);
}

static int hash_exe(char *hex)
{
    char path[MAX_PATH];
    static unsigned char buf[1 << 16];
    if (!GetModuleFileNameA(NULL, path, MAX_PATH))
        return 0;
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    sha_t s;
    sha_init(&s);
    DWORD got;
    while (ReadFile(f, buf, sizeof buf, &got, NULL) && got)
        sha_update(&s, buf, got);
    CloseHandle(f);
    sha_final(&s, hex);
    return 1;
}

/* ---- import table patching (with a table of what we patched: the stub/game may rewrite slots) ---- */
static struct { void **slot; void *hook; const char *dll, *func; } patched[64];
static int n_patched;

void *r1_patch_iat(const char *dll, const char *func, void *hook)
{
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress)
        return NULL;
    for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); d->Name; d++) {
        if (_stricmp((const char *)(base + d->Name), dll) != 0)
            continue;
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        void **slots = (void **)(base + d->FirstThunk);
        for (int i = 0; names[i].u1.AddressOfData; i++) {
            if (IMAGE_SNAP_BY_ORDINAL(names[i].u1.Ordinal)) {   /* "#2" asks for ordinal 2 (xinput1_3 is imported by ordinal) */
                if (func[0] != '#' || (unsigned)atoi(func + 1) != IMAGE_ORDINAL(names[i].u1.Ordinal))
                    continue;
            } else {
                IMAGE_IMPORT_BY_NAME *ibn = (IMAGE_IMPORT_BY_NAME *)(base + names[i].u1.AddressOfData);
                if (func[0] == '#' || strcmp((const char *)ibn->Name, func) != 0)
                    continue;
            }
            DWORD old;
            if (!VirtualProtect(&slots[i], sizeof(void *), PAGE_READWRITE, &old))
                return NULL;
            void *orig = slots[i];
            slots[i] = hook;
            VirtualProtect(&slots[i], sizeof(void *), old, &old);
            if (n_patched < 64)
                patched[n_patched].slot = &slots[i], patched[n_patched].hook = hook, patched[n_patched].dll = dll,
                patched[n_patched++].func = func;
            return orig;
        }
    }
    r1_log("import %s!%s not found in the exe", dll, func);
    return NULL;
}

void r1_iat_check(const char *when)
{
    int ok = 0, changed = 0;
    for (int i = 0; i < n_patched; i++) {
        if (*patched[i].slot == patched[i].hook) {
            ok++;
            continue;
        }
        changed++;
        r1_log("iat(%s): %s!%s slot changed to %p (hook %p)", when, patched[i].dll, patched[i].func, *patched[i].slot,
               patched[i].hook);
    }
    r1_log("iat(%s): %d of %d patched import slots intact, %d changed", when, ok, n_patched, changed);
}

void *r1_patch_vtable(void *obj, int index, void *hook)
{
    void **vt = *(void ***)obj;
    DWORD old;
    if (vt[index] == hook || !VirtualProtect(&vt[index], sizeof(void *), PAGE_READWRITE, &old))
        return NULL;
    void *orig = vt[index];
    vt[index] = hook;
    VirtualProtect(&vt[index], sizeof(void *), old, &old);
    return orig;
}

/* ---- is the stub done? .text is encrypted until the Steam stub ran: measure bytes of a sample in its middle ---- */
static int text_sample(double *zero, double *x8b)
{
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (memcmp(sec->Name, ".text", 5) != 0 || sec->Misc.VirtualSize < 0x20000)
            continue;
        const unsigned char *p = base + sec->VirtualAddress + sec->Misc.VirtualSize / 2;
        static unsigned char copy[65536];
        if (!r1_safe_read(p, copy, sizeof copy))
            return 0;
        unsigned nz = 0, n8 = 0;
        for (unsigned k = 0; k < sizeof copy; k++)
            nz += copy[k] == 0, n8 += copy[k] == 0x8b;
        *zero = nz * 100.0 / sizeof copy, *x8b = n8 * 100.0 / sizeof copy;
        return 1;
    }
    return 0;
}

int r1_text_decrypted(void)
{
    double z, e;
    return text_sample(&z, &e) && z > 3.0 && e > 2.0;   /* code: ~12% zeros, ~6% 0x8B; random bytes: 0.4% each */
}

void r1_text_state(char *out, int size)
{
    double z, e;
    if (text_sample(&z, &e))
        snprintf(out, size, ".text sample: %.1f%% zero bytes, %.1f%% 0x8B -> %s", z, e, z > 3.0 && e > 2.0 ? "code" : "encrypted");
    else
        snprintf(out, size, ".text sample unreadable");
}

/* ---- crash log ---- */
static LONG CALLBACK log_access_violation(EXCEPTION_POINTERS *x)
{
    static LONG seen;
    EXCEPTION_RECORD *r = x->ExceptionRecord;
    CONTEXT *c = x->ContextRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || InterlockedIncrement(&seen) > 6)
        return EXCEPTION_CONTINUE_SEARCH;
    BYTE *exe = (BYTE *)GetModuleHandleA(NULL);
    r1_log("AccessViolation at %p (exe+%lx) %s %p eax=%08lx ebx=%08lx ecx=%08lx edx=%08lx esi=%08lx edi=%08lx ebp=%08lx esp=%08lx",
           r->ExceptionAddress, (unsigned long)((BYTE *)r->ExceptionAddress - exe), r->ExceptionInformation[0] ? "write" : "read",
           (void *)r->ExceptionInformation[1], c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
    /* module list: names the DLL that owns an address outside the exe (owner run 2: 66AAE359 unidentified) */
    {
        HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
        if (sn != INVALID_HANDLE_VALUE) {
            MODULEENTRY32 me;
            me.dwSize = sizeof me;
            for (BOOL ok = Module32First(sn, &me); ok; ok = Module32Next(sn, &me)) {
                int hit = (BYTE *)r->ExceptionAddress >= me.modBaseAddr && (BYTE *)r->ExceptionAddress < me.modBaseAddr + me.modBaseSize;
                r1_log("  module %p +%lx %s%s", me.modBaseAddr, (unsigned long)me.modBaseSize, me.szExePath, hit ? "  <== fault address" : "");
            }
            CloseHandle(sn);
        }
    }
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(exe + ((IMAGE_DOS_HEADER *)exe)->e_lfanew);
    DWORD lo = (DWORD)exe, hi = lo + nt->OptionalHeader.SizeOfImage;
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    int n = 0;
    {   /* 0.3.0: which thread, and the return chain through ANY module (the 0.2.7 / 0.2.9 crashes inside steamclient.dll printed no frame: the callers were in this DLL, not the exe) */
        r1_log("  crashing thread %lu (stack %p .. %p), process %lu", GetCurrentThreadId(), (void *)c->Esp, tib->StackBase, GetCurrentProcessId());
        int m = 0, first = 0;
        HMODULE faultmod = NULL;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)r->ExceptionAddress, &faultmod);
        for (DWORD *q = (DWORD *)c->Esp; q < (DWORD *)tib->StackBase && m < 40; q++) {
            DWORD a = 0;
            if (!r1_safe_read(q, &a, 4) || a < 0x10000)
                continue;
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery((const void *)a, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
                !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
                continue;
            unsigned char pre[8];
            if (!r1_safe_read((const void *)(a - 8), pre, 8))
                continue;
            if (!(pre[3] == 0xE8 || (pre[6] == 0xFF && (pre[7] & 0x38) == 0x10) || (pre[5] == 0xFF && (pre[6] & 0x38) == 0x10) || (pre[2] == 0xFF && (pre[3] & 0x38) == 0x10)))
                continue;
            HMODULE hm = NULL;
            char mn[MAX_PATH] = "?";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &hm) && hm)
                GetModuleFileNameA(hm, mn, sizeof mn);
            const char *b = strrchr(mn, 92);
            r1_log("  frame [esp+%04x] %08lx %s+%lx%s", (unsigned)((BYTE *)q - (BYTE *)c->Esp), (unsigned long)a, b ? b + 1 : mn, (unsigned long)(a - (DWORD)hm),
                   hm && hm != faultmod && !first ? "  <== first caller outside the faulting module" : "");
            if (hm && hm != faultmod)
                first = 1;
            m++;
        }
    }
    for (DWORD *q = (DWORD *)c->Esp; q < (DWORD *)tib->StackBase && n < 24; q++) {
        DWORD a = *q;
        const unsigned char *p = (const unsigned char *)a;
        if (a < lo + 0x1006 || a >= hi)
            continue;
        if (p[-5] == 0xE8 || (p[-2] == 0xFF && (p[-1] & 0x38) == 0x10) || (p[-3] == 0xFF && (p[-2] & 0x38) == 0x10) ||
            (p[-6] == 0xFF && (p[-5] & 0x38) == 0x10)) {
            r1_log("  [esp+%04x] %08lx (exe+%lx)", (unsigned)((BYTE *)q - (BYTE *)c->Esp), (unsigned long)a, (unsigned long)(a - lo));
            n++;
        }
    }
    /* the engine's assertion routine 0x401370 (file, line, format, ...) ends in a deliberate write to address 0: its arguments sit above the vsnprintf frame; print the words and
     * what they point to when it is text (stage 6c: a real kill by the second human crashed here, the message names the singleton / pointer that was null) */
    if ((DWORD)((BYTE *)r->ExceptionAddress - exe) == 0x1396) {
        for (DWORD off = 0x390; off <= 0x3b0; off += 4) {
            DWORD v = 0;
            char t[100];
            memset(t, 0, sizeof t);
            if (!r1_safe_read((const void *)(c->Esp + off), &v, 4))
                break;
            if (v > 0x10000 && r1_safe_read((const void *)v, t, 96)) {
                int ok = 1, k = 0;
                for (; k < 96 && t[k]; k++)
                    if ((unsigned char)t[k] < 32 || (unsigned char)t[k] > 126)
                        ok = 0;
                t[95] = 0;
                if (!ok || k < 3)
                    t[0] = 0;
            } else
                t[0] = 0;
            r1_log("  assert word [esp+%03lx] = %08lx %s%s%s", (unsigned long)off, (unsigned long)v, t[0] ? "\"" : "", t, t[0] ? "\"" : "");
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

/* The game's own exits: code and caller in the log, so a start that ends without a word shows where it decided to. */
typedef void (WINAPI *ExitProcess_t)(UINT);
static ExitProcess_t real_ExitProcess;

void (*r1_on_exit)(void);   /* set by steam_install: closes the co-op link while Steam is still there (0.3.0) */

static void WINAPI hook_ExitProcess(UINT code)
{
    if (r1_on_exit)
        r1_on_exit();
    r1_log("ExitProcess(%u) on thread %lu, caller %p (exe+%lx)", code, GetCurrentThreadId(), __builtin_return_address(0),
           (unsigned long)((BYTE *)__builtin_return_address(0) - (BYTE *)GetModuleHandleA(NULL)));
    real_ExitProcess(code);
}

/* REV1_MULTI=1 (TEST copies only, never set for players): a second copy of the game on one PC. The game's own single-instance check
 * (0x9BD370, called from WinMain) creates the named mutex "sSkeletonMain" and returns 0 (WinMain -> 1, ExitProcess(1)) when it already
 * exists (ERROR_ALREADY_EXISTS), after restoring the first copy's window (FindWindowW L"BHRUE"). Only that one name is made unique per
 * process; the save mutex and everything else stay shared. In the game's .text, not in the Steam DRM stub (notes/two-copies.md). */
typedef HANDLE (WINAPI *CreateMutexA_t)(LPSECURITY_ATTRIBUTES, BOOL, LPCSTR);
static CreateMutexA_t real_CreateMutexA;

static HANDLE WINAPI hook_CreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL own, LPCSTR name)
{
    char u[64];
    if (name && strcmp(name, "sSkeletonMain") == 0) {
        snprintf(u, sizeof u, "sSkeletonMain-rev1-%lu", GetCurrentProcessId());
        r1_log("multi: CreateMutexA(\"%s\") renamed to \"%s\" (REV1_MULTI=1)", name, u);
        name = u;
    }
    return real_CreateMutexA(sa, own, name);
}

/* ---- log rotation (default log only): rev1_coop.log + .1 .. .4; a previous log under 4 KB is dropped ---- */
#define LOG_KEEP 5
static void log_rotate(const char *path)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &a))
        return;
    if (a.nFileSizeHigh == 0 && a.nFileSizeLow < 4096) {
        DeleteFileA(path);
        return;
    }
    size_t len = strlen(path);
    if (len < 5 || len + 4 >= MAX_PATH)
        return;
    char stem[MAX_PATH], from[MAX_PATH], to[MAX_PATH];
    memcpy(stem, path, len - 4);
    stem[len - 4] = 0;
    snprintf(to, sizeof to, "%s.%d.log", stem, LOG_KEEP - 1);
    DeleteFileA(to);
    for (int i = LOG_KEEP - 2; i >= 0; i--) {
        if (i == 0)
            snprintf(from, sizeof from, "%s", path);
        else
            snprintf(from, sizeof from, "%s.%d.log", stem, i);
        snprintf(to, sizeof to, "%s.%d.log", stem, i + 1);
        MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING);
    }
}

/* What a dinput8_real.dll beside us is (chain_logic.h), from its bytes: read with plain file calls (we are inside DllMain under the loader lock), nothing of it runs. */
static int judge_chain_file(const char *path)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return CHAIN_LOAD;   /* (LoadLibrary says why) */
    LARGE_INTEGER size;
    int verdict = CHAIN_LOAD;
    if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < (64 << 20)) {
        DWORD n = (DWORD)size.QuadPart, got = 0;
        unsigned char *buf = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, n);
        if (buf) {
            if (ReadFile(f, buf, n, &got, NULL) && got == n)
                verdict = chain_judge(buf, n, "RE Revelations co-op proxy");
            HeapFree(GetProcessHeap(), 0, buf);
        }
    }
    CloseHandle(f);
    return verdict;
}

/* The DLL that gets the forwarded call: dinput8_real.dll beside us (chain rule), else the system one. */
static void load_real_dinput8(HINSTANCE self)
{
    char path[MAX_PATH];
    HMODULE h = NULL;
    DWORD n = GetModuleFileNameA(self, path, MAX_PATH);
    char *slash = strrchr(path, '\\');
    if (n && slash && slash - path + 18 < MAX_PATH) {
        strcpy(slash + 1, "dinput8_real.dll");
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
            int verdict = judge_chain_file(path);
            if (verdict == CHAIN_SKIP_UAL)
                r1_log("chain: dinput8_real.dll is an Ultimate ASI Loader: not loaded (under that name it shows \"This library isn't supported.\" "
                       "and closes the game); the co-op installer runs such a loader as winmm.dll. Forwarding to the system dinput8.dll");
            else if (verdict == CHAIN_SKIP_COOP)
                r1_log("chain: dinput8_real.dll is a copy of this mod: not loaded (it would forward to itself). Forwarding to the system dinput8.dll");
            else {
                h = LoadLibraryA(path);
                r1_log("chain: dinput8_real.dll %s", h ? "loaded" : "FAILED to load");
            }
        }
    }
    if (!h) {
        UINT m = GetSystemDirectoryA(path, MAX_PATH);
        if (m == 0 || m + 13 >= MAX_PATH)
            return;
        strcpy(path + m, "\\dinput8.dll");
        h = LoadLibraryA(path);
    }
    if (h)
        real_DirectInput8Create = (DirectInput8Create_t)GetProcAddress(h, "DirectInput8Create");
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&log_lock);
        if (!r1_env("REV1_LOG", log_path, MAX_PATH)) {
            DWORD n = GetModuleFileNameA(NULL, log_path, MAX_PATH);
            char *slash = strrchr(log_path, '\\');
            if (n && slash && slash - log_path + 16 < MAX_PATH) {
                strcpy(slash + 1, "rev1_coop.log");
                log_rotate(log_path);
            } else
                log_path[0] = 0;
        }
        r1_log("RE Revelations co-op proxy %s loaded (pid %lu), before the Steam stub runs", R1_VERSION, GetCurrentProcessId());
        char st[160];
        r1_text_state(st, sizeof st);
        r1_log("at load: %s", st);
        load_real_dinput8(inst);
        AddVectoredExceptionHandler(1, log_access_violation);
        real_ExitProcess = (ExitProcess_t)r1_patch_iat("KERNEL32.dll", "ExitProcess", (void *)hook_ExitProcess);
        char v[8];
        if (r1_env("REV1_MULTI", v, sizeof v) && v[0] == '1') {
            real_CreateMutexA = (CreateMutexA_t)r1_patch_iat("KERNEL32.dll", "CreateMutexA", (void *)hook_CreateMutexA);
            r1_log("multi: REV1_MULTI=1, CreateMutexA hook %s", real_CreateMutexA ? "installed" : "NOT installed (import not found)");
        }
        const char *gate_why = "";
        if (hash_exe(exe_sha)) {
            exe_ok = strcmp(exe_sha, R1_EXE_SHA256) == 0;
            if (!exe_ok) {
                for (int i = 0; i < R1_N_VARIANTS; i++)
                    if (strcmp(exe_sha, r1_variants[i].sha256) == 0) {
                        if (strcmp(r1_variants[i].kind, "samelayout") == 0 && strcmp(R1_BUILD_ID, "steam-13298487") == 0) {   /* only the supported build's own DLL (a ported DLL has other addresses) */
                            /* rel026: a build with the supported build's code layout (a third exe seen in a player's logs: every address the hooks use matched). This DLL
                             * runs on it; every patch still compares its own bytes first and refuses on a mismatch (fail closed). Same network tag as the supported build. */
                            exe_ok = 1;
                            gate_samelayout = r1_variants[i].id;
                        } else
                            gate_why = r1_variants[i].id;
                        break;
                    }
                if (!exe_ok && !gate_why[0] && consent_for(exe_sha)) { exe_ok = 1; gate_consented = 1; }
            }
        }
        if (!exe_ok && !gate_why[0] && r1_env("REV1_ANYEXE", v, sizeof v) && v[0] == '1') {
            exe_ok = 1;
            r1_log("gate: REV1_ANYEXE=1, hooks installed on an unsupported exe");
        }
        if (gate_why[0] && !exe_ok)
            r1_log("gate: this exe is the known build %s, which needs its own dinput8.dll (this one is for %s): forwarding only", gate_why, R1_BUILD_ID);
        r1_log("gate: exe sha256 %s -> %s", exe_sha[0] ? exe_sha : "(unreadable)",
               exe_ok ? (gate_consented ? "UNKNOWN build, running by the player's consent (every check fails closed)" : gate_samelayout[0] ? "known build with the supported layout (every patch checks its bytes, fail closed)" : R1_BUILD_LABEL) : "UNSUPPORTED, forwarding only");
        if (exe_ok) {
            testmode_install();
            d3d_install();
            steam_install();
            console_install();
            mute_install();
        }
    }
    return TRUE;
}

__declspec(dllexport) HRESULT WINAPI DirectInput8Create(HINSTANCE inst, DWORD ver, REFIID riid, LPVOID *out, LPUNKNOWN outer)
{
    static LONG first;
    if (InterlockedIncrement(&first) == 1) {
        /* The game itself calls this, so its stub is done: nothing in .text is encrypted any more. */
        char st[160];
        r1_text_state(st, sizeof st);
        r1_log("first DirectInput8Create (the game's own start-up code is running): %s", st);
        r1_iat_check("first DirectInput8Create");
    }
    if (!real_DirectInput8Create)
        return E_FAIL;
    HRESULT hr = real_DirectInput8Create(inst, ver, riid, out, outer);
    if (SUCCEEDED(hr) && out && exe_ok)
        testmode_wrap_dinput(*out);
    return hr;
}
