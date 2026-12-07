/*
 * Bionic host side of the native Vulkan bridge for hybrid processes under FEX
 * (guest side: guest_libvulkan.c). Loaded by FEX's fex:loadlib as
 * $FEX_THUNKHOSTLIBS/winevk-host.so on the first guest thread that opens libvulkan.so.1.
 *
 * - The host environment: every WINE_HYBRID_HOST_<NAME>=<value> variable is set as <NAME>
 *   in this (host) process only; the guest keeps its own environment, which has no Vulkan
 *   driver configured. LD_LIBRARY_PATH is applied to the linker as well.
 * - The app's Vulkan loader (libvulkan.so.1 with the wrapper ICD) is then opened and its
 *   entry points are handed to the guest. Each entry has a small descriptor; a guest call
 *   arrives with the x86-64 registers and stack in a frame and is made with the AArch64
 *   convention (generic: Vulkan commands take integers, pointers and up to a few floats).
 * - Guest pointers that the host must not use as such are replaced:
 *   VkAllocationCallbacks arguments become NULL (the driver allocates for itself),
 *   the guest's Xlib Display becomes a host connection to the same X server,
 *   and debug messenger/report callbacks (guest code) are replaced by a host function that
 *   drops the message, since a driver may call them from threads that are not guest threads.
 */
#define VK_USE_PLATFORM_XLIB_KHR
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint64_t u64;

/* Minimal Vulkan declarations (layouts as in vulkan_core.h / vulkan_xlib.h). */
typedef int VkResult;
typedef uint32_t VkBool32;
typedef void (*PFN_vkVoidFunction)(void);
typedef PFN_vkVoidFunction (*PFN_vkGetInstanceProcAddr)(void *instance, const char *name);
typedef PFN_vkVoidFunction (*PFN_vkGetDeviceProcAddr)(void *device, const char *name);
typedef struct { int sType; const void *pNext; } VkBaseInStructure;
#define VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT 1000011000
#define VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT 1000128004
typedef struct { int sType; const void *pNext; uint32_t flags; void *dpy; unsigned long window; } VkXlibSurfaceCreateInfoKHR;
typedef struct { int sType; const void *pNext; uint32_t flags, messageSeverity, messageType; void *pfnUserCallback; void *pUserData; } VkDebugUtilsMessengerCreateInfoEXT;
typedef struct { int sType; const void *pNext; uint32_t flags; void *pfnCallback; void *pUserData; } VkDebugReportCallbackCreateInfoEXT;

#include "alloc_table.h"

static void logmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logmsg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "winevk-host: ");
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

/* ---- calls from the guest ---- */

struct frame
{
    u64 entry;      /* struct entry * */
    u64 gpr[6];     /* rdi rsi rdx rcx r8 r9 */
    u64 xmm[8];
    u64 *stack;     /* x86-64 stack arguments */
    u64 ret;
};

struct entry
{
    void *fn;
    int allocator_index;   /* argument to replace with NULL, or -1 */
};

/* fn(x0..x7 = gpr[0..5], stack[0], stack[1]; d0..d7 = xmm; further arguments = stack[2..9]) */
u64 winevk_invoke(void *fn, const u64 *gpr, const u64 *xmm, const u64 *stack);
__asm__(".text\n.p2align 2\n.hidden winevk_invoke\nwinevk_invoke:\n"
        "    stp x29, x30, [sp, #-16]!\n"
        "    mov x29, sp\n"
        "    sub sp, sp, #64\n"
        "    mov x16, x0\n"
        "    mov x9, x1\n"
        "    mov x10, x3\n"
        "    ldp d0, d1, [x2]\n"
        "    ldp d2, d3, [x2, #16]\n"
        "    ldp d4, d5, [x2, #32]\n"
        "    ldp d6, d7, [x2, #48]\n"
        "    ldp x11, x12, [x10, #16]\n"
        "    stp x11, x12, [sp]\n"
        "    ldp x11, x12, [x10, #32]\n"
        "    stp x11, x12, [sp, #16]\n"
        "    ldp x11, x12, [x10, #48]\n"
        "    stp x11, x12, [sp, #32]\n"
        "    ldp x11, x12, [x10, #64]\n"
        "    stp x11, x12, [sp, #48]\n"
        "    ldp x0, x1, [x9]\n"
        "    ldp x2, x3, [x9, #16]\n"
        "    ldp x4, x5, [x9, #32]\n"
        "    ldp x6, x7, [x10]\n"
        "    blr x16\n"
        "    mov sp, x29\n"
        "    ldp x29, x30, [sp], #16\n"
        "    ret\n");

static void thunk_call(void *args)
{
    struct frame *f = args;
    struct entry *e = (struct entry *)f->entry;

    if (e->allocator_index >= 0) f->gpr[e->allocator_index] = 0;
    f->ret = winevk_invoke(e->fn, f->gpr, f->xmm, f->stack);
}

/* ---- the host Vulkan loader and the replaced entry points ---- */

static void *vulkan;
static int debug;
static PFN_vkGetInstanceProcAddr host_gipa;
static PFN_vkGetDeviceProcAddr host_gdpa;
static void *x11;
static void *host_display;
static pthread_mutex_t display_lock = PTHREAD_MUTEX_INITIALIZER;

static void *get_host_display(void)
{
    void *(*open_display)(const char *);

    pthread_mutex_lock(&display_lock);
    if (!host_display && x11 && (open_display = (void *(*)(const char *))dlsym(x11, "XOpenDisplay")))
    {
        host_display = open_display(getenv("DISPLAY"));
        logmsg("host X connection to %s: %p\n", getenv("DISPLAY"), host_display);
    }
    pthread_mutex_unlock(&display_lock);
    return host_display;
}

typedef VkResult (*PFN_create_xlib_surface)(void *, const VkXlibSurfaceCreateInfoKHR *, const void *, u64 *);
static VkResult host_vkCreateXlibSurfaceKHR(void *instance, const VkXlibSurfaceCreateInfoKHR *info, const void *allocator, u64 *surface)
{
    PFN_create_xlib_surface create = (PFN_create_xlib_surface)host_gipa(instance, "vkCreateXlibSurfaceKHR");
    VkXlibSurfaceCreateInfoKHR copy = *info;

    if (!create || !(copy.dpy = get_host_display())) return -3 /* VK_ERROR_INITIALIZATION_FAILED */;
    return create(instance, &copy, NULL, surface);
}

typedef VkBool32 (*PFN_xlib_support)(void *, uint32_t, void *, unsigned long);
static void *xlib_support_instance;
static VkBool32 host_vkGetPhysicalDeviceXlibPresentationSupportKHR(void *physical_device, uint32_t queue, void *dpy, unsigned long visual)
{
    PFN_xlib_support support = (PFN_xlib_support)host_gipa(xlib_support_instance, "vkGetPhysicalDeviceXlibPresentationSupportKHR");
    void *display = get_host_display();

    return support && display ? support(physical_device, queue, display, visual) : 0;
}

static VkBool32 drop_debug_message(void)
{
    return 0;
}

/* Replace guest callbacks in a create-info chain for the duration of a call, then restore them. */
#define MAX_CALLBACKS 8
struct saved_callbacks { void **slot[MAX_CALLBACKS]; void *value[MAX_CALLBACKS]; int count; };

static void replace_callbacks(const void *chain, struct saved_callbacks *saved)
{
    const VkBaseInStructure *s;
    void **slot;

    saved->count = 0;
    for (s = chain; s && saved->count < MAX_CALLBACKS; s = s->pNext)
    {
        if (s->sType == VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT)
            slot = &((VkDebugUtilsMessengerCreateInfoEXT *)s)->pfnUserCallback;
        else if (s->sType == VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT)
            slot = &((VkDebugReportCallbackCreateInfoEXT *)s)->pfnCallback;
        else continue;
        saved->slot[saved->count] = slot;
        saved->value[saved->count++] = *slot;
        *slot = (void *)drop_debug_message;
    }
}

static void restore_callbacks(struct saved_callbacks *saved)
{
    while (saved->count--) *saved->slot[saved->count] = saved->value[saved->count];
}

typedef VkResult (*PFN_create_instance)(const VkBaseInStructure *, const void *, void **);
static VkResult host_vkCreateInstance(const VkBaseInStructure *info, const void *allocator, void **instance)
{
    PFN_create_instance create = (PFN_create_instance)host_gipa(NULL, "vkCreateInstance");
    struct saved_callbacks saved;
    VkResult res;

    replace_callbacks(info->pNext, &saved);
    res = create(info, NULL, instance);
    restore_callbacks(&saved);
    if (!res) xlib_support_instance = *instance;
    return res;
}

typedef VkResult (*PFN_create_callback)(void *, const VkBaseInStructure *, const void *, u64 *);
static VkResult create_debug_callback(const char *name, void *instance, const VkBaseInStructure *info, u64 *handle)
{
    PFN_create_callback create = (PFN_create_callback)host_gipa(instance, name);
    struct saved_callbacks saved;
    VkResult res;

    if (!create) return -7 /* VK_ERROR_EXTENSION_NOT_PRESENT */;
    replace_callbacks(info, &saved);
    res = create(instance, info, NULL, handle);
    restore_callbacks(&saved);
    return res;
}

static VkResult host_vkCreateDebugUtilsMessengerEXT(void *instance, const VkBaseInStructure *info, const void *allocator, u64 *handle)
{
    return create_debug_callback("vkCreateDebugUtilsMessengerEXT", instance, info, handle);
}

static VkResult host_vkCreateDebugReportCallbackEXT(void *instance, const VkBaseInStructure *info, const void *allocator, u64 *handle)
{
    return create_debug_callback("vkCreateDebugReportCallbackEXT", instance, info, handle);
}

static const struct { const char *name; void *fn; } replaced[] =
{
    {"vkCreateInstance", host_vkCreateInstance},
    {"vkCreateXlibSurfaceKHR", host_vkCreateXlibSurfaceKHR},
    {"vkGetPhysicalDeviceXlibPresentationSupportKHR", host_vkGetPhysicalDeviceXlibPresentationSupportKHR},
    {"vkCreateDebugUtilsMessengerEXT", host_vkCreateDebugUtilsMessengerEXT},
    {"vkCreateDebugReportCallbackEXT", host_vkCreateDebugReportCallbackEXT},
};

/* Entry descriptors, one per distinct host function; never freed (a few hundred). */
#define MAX_ENTRIES 8192
static struct entry entries[MAX_ENTRIES];
static unsigned int entry_count;
static pthread_mutex_t entry_lock = PTHREAD_MUTEX_INITIALIZER;

static int allocator_index(const char *name)
{
    int lo = 0, hi = sizeof(allocator_args) / sizeof(allocator_args[0]) - 1;

    while (lo <= hi)
    {
        int mid = (lo + hi) / 2, c = strcmp(name, allocator_args[mid].name);
        if (!c) return allocator_args[mid].index;
        if (c < 0) hi = mid - 1;
        else lo = mid + 1;
    }
    return -1;
}

static struct entry *entry_for(void *fn, const char *name)
{
    struct entry *e = NULL;
    unsigned int i;

    pthread_mutex_lock(&entry_lock);
    for (i = 0; i < entry_count; i++) if (entries[i].fn == fn) { e = &entries[i]; break; }
    if (!e && entry_count < MAX_ENTRIES)
    {
        e = &entries[entry_count++];
        e->fn = fn;
        e->allocator_index = allocator_index(name);
    }
    pthread_mutex_unlock(&entry_lock);
    return e;
}

static void thunk_gpa(void *args)
{
    struct { u64 kind; void *object; const char *name; u64 entry; } *a = args;
    void *fn = NULL;
    unsigned int i;

    a->entry = 0;
    if (!host_gipa) return;
    for (i = 0; i < sizeof(replaced) / sizeof(replaced[0]); i++)
        if (!strcmp(a->name, replaced[i].name)) fn = replaced[i].fn;
    /* a replaced entry is only offered where the host has the real one */
    if (fn && !(a->kind ? (void *)host_gdpa(a->object, a->name) : (void *)host_gipa(a->object, a->name))) fn = NULL;
    else if (!fn) fn = a->kind ? (void *)host_gdpa(a->object, a->name) : (void *)host_gipa(a->object, a->name);
    if (fn) a->entry = (u64)(uintptr_t)entry_for(fn, a->name);
    if (debug) logmsg("gpa %s %s -> %p entry %p allocator %d\n", a->kind ? "device" : "instance", a->name, fn, (void *)(uintptr_t)a->entry,
                      a->entry ? ((struct entry *)(uintptr_t)a->entry)->allocator_index : -2);
}

/* ---- setup ---- */

static void apply_host_environment(void)
{
    static const char prefix[] = "WINE_HYBRID_HOST_";
    extern char **environ;
    char **copy, **e;
    size_t n = 0;

    for (e = environ; *e; e++) n++;
    copy = calloc(n + 1, sizeof(*copy));
    for (n = 0, e = environ; *e; e++) if (!strncmp(*e, prefix, sizeof(prefix) - 1)) copy[n++] = strdup(*e + sizeof(prefix) - 1);
    for (e = copy; *e; e++)
    {
        char *eq = strchr(*e, '=');
        if (!eq) continue;
        *eq = 0;
        if (eq[1]) setenv(*e, eq + 1, 1);
        else unsetenv(*e);
        free(*e);
    }
    free(copy);
    /* the guest's setting that hides every driver from a guest loader must not reach the host loader */
    if (!getenv("WINE_HYBRID_HOST_VK_DRIVER_FILES")) unsetenv("VK_DRIVER_FILES");

    if (getenv("LD_LIBRARY_PATH"))
    {
        void *dl = dlopen("libdl_android.so", RTLD_NOW);
        void (*update)(const char *) = dl ? (void (*)(const char *))dlsym(dl, "android_update_LD_LIBRARY_PATH") : NULL;
        if (update) update(getenv("LD_LIBRARY_PATH"));
        else logmsg("cannot update the linker's library path: %s\n", dlerror());
    }
}

struct export_entry { const uint8_t *sha256; void (*fn)(void *); };

static const uint8_t sha_call[32] = {0x2b, 0x4e, 0x21, 0x4c, 0x4e, 0x05, 0xaf, 0x63, 0x3e, 0xd2, 0x79, 0x06, 0x6f, 0xe2, 0xe1, 0x0a,
                                     0x01, 0x10, 0x33, 0x0c, 0xba, 0x3d, 0xe8, 0x6d, 0x00, 0x4a, 0x06, 0x61, 0xc8, 0xd3, 0xa1, 0xc9};
static const uint8_t sha_gpa[32] = {0x6d, 0xad, 0x8e, 0x63, 0xe6, 0xac, 0xbe, 0x8b, 0xcf, 0xad, 0x3b, 0xdf, 0x0b, 0x47, 0xf4, 0x72,
                                    0xd1, 0xa6, 0xe3, 0x9f, 0xf1, 0x2f, 0xed, 0x66, 0xe6, 0x53, 0x26, 0x30, 0x6a, 0x07, 0xf6, 0x57};
static struct export_entry exports[] = {{sha_call, thunk_call}, {sha_gpa, thunk_gpa}, {NULL, NULL}};

__attribute__((visibility("default"))) struct export_entry *fexthunks_exports_winevk(void)
{
    const char *lib;

    apply_host_environment();
    debug = getenv("WINEVK_DEBUG") != NULL;
    lib = getenv("WINE_HYBRID_VULKAN_LIBRARY");
    if (!lib || !*lib) lib = "libvulkan.so.1";
    if (!(vulkan = dlopen(lib, RTLD_NOW | RTLD_LOCAL)))
        logmsg("cannot open %s: %s\n", lib, dlerror());
    else
    {
        host_gipa = (PFN_vkGetInstanceProcAddr)dlsym(vulkan, "vkGetInstanceProcAddr");
        host_gdpa = (PFN_vkGetDeviceProcAddr)dlsym(vulkan, "vkGetDeviceProcAddr");
    }
    if (!(x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL))) logmsg("cannot open libX11.so.6: %s\n", dlerror());
    logmsg("loader %s %p, ICD files %s\n", lib, vulkan, getenv("VK_ICD_FILENAMES"));
    return exports;
}
