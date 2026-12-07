/*
 * x86-64 guest side of the native Vulkan bridge for hybrid processes under FEX.
 *
 * Wine's win32u opens "libvulkan.so.1" and only looks up vkGetInstanceProcAddr and
 * vkGetDeviceProcAddr; every other Vulkan entry point comes from those two. This library
 * answers that dlopen in place of the Vulkan loader: it asks FEX to load the bionic host
 * library winevk-host.so (FEX's existing thunk library mechanism, fex:loadlib) and hands
 * out, for each host function, a small guest stub that passes the x86-64 register
 * arguments and the stack to the host function with the AArch64 calling convention.
 * Vulkan entry points take only integer, pointer and float arguments and return an
 * integer, so one generic stub serves all of them. No Vulkan driver runs in the guest.
 *
 * Built freestanding (no libc): x86_64-linux-gnu, -nostdlib -shared, soname libvulkan.so.1.
 */
typedef unsigned long u64;
typedef unsigned char u8;

#define EXPORT __attribute__((visibility("default")))

/* FEX thunk entry points: the 0F 3F instruction with the SHA-256 of the thunk name. The
 * argument pointer is in RDI; the instruction returns to the caller itself. */
#define THUNK(name, hash)                                                     \
    __attribute__((visibility("hidden"))) void name(void *args);             \
    __asm__(".text\n.globl " #name "\n.hidden " #name "\n" #name ":\n.byte 0x0f, 0x3f\n.byte " hash "\n");

THUNK(thunk_loadlib, "0x27, 0x7e, 0xb7, 0x69, 0x5b, 0xe9, 0xab, 0x12, 0x6e, 0xf7, 0x85, 0x9d, 0x4b, 0xc9, 0xa2, 0x44, "
                     "0x46, 0xcf, 0xbd, 0xb5, 0x87, 0x43, 0xef, 0x28, 0xa2, 0x65, 0xba, 0xfc, 0x89, 0x0f, 0x77, 0x80")
THUNK(thunk_call, "0x2b, 0x4e, 0x21, 0x4c, 0x4e, 0x05, 0xaf, 0x63, 0x3e, 0xd2, 0x79, 0x06, 0x6f, 0xe2, 0xe1, 0x0a, "
                  "0x01, 0x10, 0x33, 0x0c, 0xba, 0x3d, 0xe8, 0x6d, 0x00, 0x4a, 0x06, 0x61, 0xc8, 0xd3, 0xa1, 0xc9")
THUNK(thunk_gpa, "0x6d, 0xad, 0x8e, 0x63, 0xe6, 0xac, 0xbe, 0x8b, 0xcf, 0xad, 0x3b, 0xdf, 0x0b, 0x47, 0xf4, 0x72, "
                 "0xd1, 0xa6, 0xe3, 0x9f, 0xf1, 0x2f, 0xed, 0x66, 0xe6, 0x53, 0x26, 0x30, 0x6a, 0x07, 0xf6, 0x57")

/* Frame handed to the host (layout shared with winevk-host.c):
 *   0 host entry, 8..48 rdi rsi rdx rcx r8 r9, 56..112 xmm0-7 (low 64 bits),
 *   120 pointer to the stack arguments, 128 return value. */
__asm__(".text\n"
        ".hidden bridge_common\n"
        "bridge_common:\n"
        "    subq $152, %rsp\n"
        "    movq %r11, 0(%rsp)\n"
        "    movq %rdi, 8(%rsp)\n"
        "    movq %rsi, 16(%rsp)\n"
        "    movq %rdx, 24(%rsp)\n"
        "    movq %rcx, 32(%rsp)\n"
        "    movq %r8, 40(%rsp)\n"
        "    movq %r9, 48(%rsp)\n"
        "    movq %xmm0, 56(%rsp)\n"
        "    movq %xmm1, 64(%rsp)\n"
        "    movq %xmm2, 72(%rsp)\n"
        "    movq %xmm3, 80(%rsp)\n"
        "    movq %xmm4, 88(%rsp)\n"
        "    movq %xmm5, 96(%rsp)\n"
        "    movq %xmm6, 104(%rsp)\n"
        "    movq %xmm7, 112(%rsp)\n"
        "    leaq 160(%rsp), %rax\n"
        "    movq %rax, 120(%rsp)\n"
        "    movq %rsp, %rdi\n"
        "    call thunk_call\n"
        "    movq 128(%rsp), %rax\n"
        "    addq $152, %rsp\n"
        "    ret\n");
extern char bridge_common[];

static long sys6(long n, long a, long b, long c, long d, long e, long f)
{
    long r;
    register long r10 __asm__("r10") = d, r8 __asm__("r8") = e, r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return r;
}

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* One 16-byte stub per host entry: movabs $entry, %r11; jmp bridge_common. */
#define MAX_STUBS 8192
static u8 *stubs;
static u64 stub_entry[MAX_STUBS];
static unsigned int stub_count;
static volatile int stub_lock;
static int loaded;

static void *stub_for(u64 entry)
{
    unsigned int i;
    u8 *p;
    long rel;

    if (!entry || !stubs) return 0;
    while (__atomic_exchange_n(&stub_lock, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    for (i = 0; i < stub_count; i++) if (stub_entry[i] == entry) break;
    if (i == stub_count && stub_count < MAX_STUBS)
    {
        p = stubs + 16 * i;
        p[0] = 0x49; p[1] = 0xbb;
        for (int k = 0; k < 8; k++) p[2 + k] = (u8)(entry >> (8 * k));
        p[10] = 0xe9;
        rel = (long)(bridge_common - (char *)(p + 15));
        for (int k = 0; k < 4; k++) p[11 + k] = (u8)((unsigned long)rel >> (8 * k));
        stub_entry[i] = entry;
        stub_count++;
    }
    __atomic_store_n(&stub_lock, 0, __ATOMIC_RELEASE);
    return i < stub_count ? stubs + 16 * i : 0;
}

EXPORT void *vkGetInstanceProcAddr(void *instance, const char *name);
EXPORT void *vkGetDeviceProcAddr(void *device, const char *name);

static void *get_proc_addr(u64 kind, void *object, const char *name)
{
    struct { u64 kind; void *object; const char *name; u64 entry; } args = {kind, object, name, 0};

    if (!loaded || !name) return 0;
    if (streq(name, "vkGetInstanceProcAddr")) return (void *)vkGetInstanceProcAddr;
    if (streq(name, "vkGetDeviceProcAddr")) return (void *)vkGetDeviceProcAddr;
    thunk_gpa(&args);
    return stub_for(args.entry);
}

EXPORT void *vkGetInstanceProcAddr(void *instance, const char *name)
{
    return get_proc_addr(0, instance, name);
}

EXPORT void *vkGetDeviceProcAddr(void *device, const char *name)
{
    return get_proc_addr(1, device, name);
}

__attribute__((constructor)) static void init(void)
{
    struct { const char *name; u64 callbacks; } args = {"winevk", 0};
    long p = sys6(9 /* mmap */, 0, 16 * MAX_STUBS, 7 /* rwx */, 0x22 /* private|anon */, -1, 0);

    if (p < 0 && p > -4096) return;
    stubs = (u8 *)p;
    thunk_loadlib(&args);
    loaded = 1;
}
