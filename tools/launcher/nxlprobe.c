// SPDX-License-Identifier: MIT
// nxlprobe: the display + Vulkan self-check behind `<launcher> --check` (nxglue tools/launcher/port-launcher.sh.in; shipped in the SDK bundle as tools/launcher/nxlprobe). Owner 12-07 launcher-gen.
// Does what a port does at start, without the game: SDL3 video init on the target display, a HIDDEN 64x64 Vulkan window
// (never mapped, so nothing appears on the screen), a Vulkan instance with SDL's surface extensions, a surface, and per
// physical device: name, vendor:device, driver, whether it can present to that surface, and the surface colour spaces.
// SDL3 and the Vulkan loader are dlopen()ed (the same libSDL3.so.0 the game loads through LD_LIBRARY_PATH), so the probe
// needs no SDL/Vulkan libraries at build time and one binary runs on every OS of an arch.
//
// usage: nxlprobe [--list] [--want NAME|VVVV:DDDD] [--hdr]
//   --list   only enumerate Vulkan devices (no SDL, no window): one "dev <i> <vendor:device> <name>" line each; rc 0
//   --want   the device the port must get: first device in enumeration order (MESA_VK_DEVICE_SELECT puts its pick first)
//            must match by vendor:device hex or by a case-insensitive name substring
//   --hdr    an HDR10 (ST2084) or scRGB colour space must be offered on the surface
// Output: "probe <key> <value>" lines, last "probe result OK" or "probe result FAIL <reason>". rc 0 OK, 1 check failed, 3 NODISPLAY (no display session / no output:
// "probe result NODISPLAY ..."; a box state, not a launcher fault),
// 2 usage / library missing.
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef uint32_t VkFlags;
typedef int32_t VkResult;
typedef struct VkInstance_T *VkInstance;
typedef struct VkPhysicalDevice_T *VkPhysicalDevice;
typedef uint64_t VkSurfaceKHR;
typedef void (*PFN_vkVoidFunction)(void);
typedef PFN_vkVoidFunction (*PFN_vkGetInstanceProcAddr)(VkInstance, const char *);

#define VK_STRUCTURE_TYPE_APPLICATION_INFO 0
#define VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO 1
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 1000059001
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES 1000196000
#define VK_MAKE_API_VERSION(v, a, b, c) ((((uint32_t)(v)) << 29) | (((uint32_t)(a)) << 22) | (((uint32_t)(b)) << 12) | ((uint32_t)(c)))

typedef struct { int sType; const void *pNext; const char *pApplicationName; uint32_t applicationVersion;
                 const char *pEngineName; uint32_t engineVersion; uint32_t apiVersion; } VkApplicationInfo;
typedef struct { int sType; const void *pNext; VkFlags flags; const VkApplicationInfo *pApplicationInfo;
                 uint32_t enabledLayerCount; const char *const *ppEnabledLayerNames;
                 uint32_t enabledExtensionCount; const char *const *ppEnabledExtensionNames; } VkInstanceCreateInfo;
typedef struct { char extensionName[256]; uint32_t specVersion; } VkExtensionProperties;
// VkPhysicalDeviceProperties: only the head is read; the rest (limits, sparse props) is kept as opaque bytes, generously sized
typedef struct { uint32_t apiVersion, driverVersion, vendorID, deviceID; int deviceType; char deviceName[256];
                 uint8_t pipelineCacheUUID[16]; uint8_t rest[1024]; } VkPhysicalDeviceProperties;
typedef struct { int sType; void *pNext; VkPhysicalDeviceProperties properties; } VkPhysicalDeviceProperties2;
typedef struct { int sType; void *pNext; int driverID; char driverName[256]; char driverInfo[256]; uint8_t conformance[4]; }
    VkPhysicalDeviceDriverProperties;
typedef struct { int format; int colorSpace; } VkSurfaceFormatKHR;

typedef VkResult (*PFN_EnumExt)(const char *, uint32_t *, VkExtensionProperties *);
typedef VkResult (*PFN_CreateInstance)(const VkInstanceCreateInfo *, const void *, VkInstance *);
typedef void (*PFN_DestroyInstance)(VkInstance, const void *);
typedef VkResult (*PFN_EnumPD)(VkInstance, uint32_t *, VkPhysicalDevice *);
typedef void (*PFN_GetProps)(VkPhysicalDevice, VkPhysicalDeviceProperties *);
typedef void (*PFN_GetProps2)(VkPhysicalDevice, VkPhysicalDeviceProperties2 *);
typedef void (*PFN_GetQF)(VkPhysicalDevice, uint32_t *, void *);
typedef VkResult (*PFN_SurfSupport)(VkPhysicalDevice, uint32_t, VkSurfaceKHR, uint32_t *);
typedef VkResult (*PFN_SurfFormats)(VkPhysicalDevice, VkSurfaceKHR, uint32_t *, VkSurfaceFormatKHR *);
typedef void (*PFN_DestroySurface)(VkInstance, VkSurfaceKHR, const void *);

// SDL3 (values from SDL3 3.2+ headers: SDL_INIT_VIDEO 0x20, SDL_WINDOW_HIDDEN 0x8, SDL_WINDOW_VULKAN 0x10000000)
typedef struct SDL_Window SDL_Window;
typedef int (*PFN_SDL_Init)(uint32_t);  // bool in SDL3; read as int (low byte)
typedef void (*PFN_SDL_Quit)(void);
typedef const char *(*PFN_SDL_GetError)(void);
typedef const char *(*PFN_SDL_GetCurrentVideoDriver)(void);
typedef SDL_Window *(*PFN_SDL_CreateWindow)(const char *, int, int, uint64_t);
typedef void (*PFN_SDL_DestroyWindow)(SDL_Window *);
typedef char const *const *(*PFN_SDL_VkExt)(uint32_t *);
typedef int (*PFN_SDL_VkSurf)(SDL_Window *, VkInstance, const void *, VkSurfaceKHR *);
typedef PFN_vkVoidFunction (*PFN_SDL_VkGIPA)(void);

static int fail(const char *why) { printf("probe result FAIL %s\n", why); return 1; }

static const char *cs_name(int cs) {
  switch (cs) {
  case 0: return "SRGB_NONLINEAR";
  case 1000104001: return "DISPLAY_P3_NONLINEAR";
  case 1000104002: return "EXTENDED_SRGB_LINEAR";
  case 1000104003: return "DISPLAY_P3_LINEAR";
  case 1000104004: return "DCI_P3_NONLINEAR";
  case 1000104005: return "BT709_LINEAR";
  case 1000104006: return "BT709_NONLINEAR";
  case 1000104007: return "BT2020_LINEAR";
  case 1000104008: return "HDR10_ST2084";
  case 1000104009: return "DOLBYVISION";
  case 1000104010: return "HDR10_HLG";
  case 1000104011: return "ADOBERGB_LINEAR";
  case 1000104012: return "ADOBERGB_NONLINEAR";
  case 1000104013: return "PASS_THROUGH";
  case 1000104014: return "EXTENDED_SRGB_NONLINEAR";
  default: return "OTHER";
  }
}

static int want_match(const char *want, const VkPhysicalDeviceProperties *p) {
  unsigned v, d;
  if (!want || !*want) return 1;
  if (sscanf(want, "%x:%x", &v, &d) == 2 && strlen(want) <= 9 && strchr(want, ':'))
    return p->vendorID == v && p->deviceID == d;
  // case-insensitive substring
  size_t n = strlen(want);
  for (const char *s = p->deviceName; *s; s++)
    if (strncasecmp(s, want, n) == 0) return 1;
  return 0;
}

static void *open_vulkan(void) {
  void *h = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_GLOBAL);
  return h ? h : dlopen("libvulkan.so", RTLD_NOW | RTLD_GLOBAL);
}

int main(int argc, char **argv) {
  const char *want = NULL; int need_hdr = 0, list_only = 0;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--want") && i + 1 < argc) want = argv[++i];
    else if (!strcmp(argv[i], "--hdr")) need_hdr = 1;
    else if (!strcmp(argv[i], "--list")) list_only = 1;
    else { fprintf(stderr, "usage: nxlprobe [--list] [--want NAME|VVVV:DDDD] [--hdr]\n"); return 2; }
  }
  setvbuf(stdout, NULL, _IOLBF, 0);

  void *sdl = NULL; PFN_vkGetInstanceProcAddr gipa = NULL;
  SDL_Window *win = NULL;
  PFN_SDL_GetError sdl_err = NULL; PFN_SDL_DestroyWindow sdl_destroy = NULL; PFN_SDL_Quit sdl_quit = NULL;
  char const *const *sdl_ext = NULL; uint32_t n_sdl_ext = 0;

  if (!list_only) {
    sdl = dlopen("libSDL3.so.0", RTLD_NOW | RTLD_GLOBAL);
    if (!sdl) { printf("probe sdl missing (%s)\n", dlerror()); return fail("libSDL3.so.0 not found (LD_LIBRARY_PATH / package lib/)"), 2; }
    PFN_SDL_Init sdl_init = (PFN_SDL_Init)dlsym(sdl, "SDL_Init");
    sdl_quit = (PFN_SDL_Quit)dlsym(sdl, "SDL_Quit");
    sdl_err = (PFN_SDL_GetError)dlsym(sdl, "SDL_GetError");
    PFN_SDL_GetCurrentVideoDriver sdl_drv = (PFN_SDL_GetCurrentVideoDriver)dlsym(sdl, "SDL_GetCurrentVideoDriver");
    PFN_SDL_CreateWindow sdl_cw = (PFN_SDL_CreateWindow)dlsym(sdl, "SDL_CreateWindow");
    sdl_destroy = (PFN_SDL_DestroyWindow)dlsym(sdl, "SDL_DestroyWindow");
    PFN_SDL_VkExt sdl_vkext = (PFN_SDL_VkExt)dlsym(sdl, "SDL_Vulkan_GetInstanceExtensions");
    PFN_SDL_VkGIPA sdl_gipa = (PFN_SDL_VkGIPA)dlsym(sdl, "SDL_Vulkan_GetVkGetInstanceProcAddr");
    if (!sdl_init || !sdl_err || !sdl_drv || !sdl_cw || !sdl_vkext || !sdl_gipa) return fail("libSDL3 lacks a needed symbol"), 2;
    if (!(sdl_init(0x20u) & 0xff)) { printf("probe sdl_error %s\n", sdl_err()); printf("probe result NODISPLAY SDL_Init(VIDEO) failed: no display session or no output on it\n"); return 3; }
    printf("probe video_driver %s\n", sdl_drv() ? sdl_drv() : "?");
    win = sdl_cw("nxlprobe", 64, 64, 0x8ull | 0x10000000ull);
    if (!win) { printf("probe sdl_error %s\n", sdl_err()); return fail("SDL_CreateWindow(hidden, vulkan) failed"); }
    printf("probe window ok (hidden 64x64, never shown)\n");
    sdl_ext = sdl_vkext(&n_sdl_ext);
    gipa = (PFN_vkGetInstanceProcAddr)sdl_gipa();
    if (!gipa) { printf("probe sdl_error %s\n", sdl_err()); return fail("SDL found no Vulkan loader"); }
  } else {
    void *vk = open_vulkan();
    if (!vk) return fail("libvulkan.so.1 not found"), 2;
    gipa = (PFN_vkGetInstanceProcAddr)dlsym(vk, "vkGetInstanceProcAddr");
    if (!gipa) return fail("vkGetInstanceProcAddr missing"), 2;
  }

  // instance: SDL's surface extensions + colourspace + properties2
  PFN_EnumExt enum_ext = (PFN_EnumExt)gipa(NULL, "vkEnumerateInstanceExtensionProperties");
  PFN_CreateInstance create = (PFN_CreateInstance)gipa(NULL, "vkCreateInstance");
  if (!enum_ext || !create) return fail("Vulkan loader incomplete");
  uint32_t n_ie = 0; enum_ext(NULL, &n_ie, NULL);
  VkExtensionProperties *ie = calloc(n_ie ? n_ie : 1, sizeof *ie); enum_ext(NULL, &n_ie, ie);
  int has_cs = 0, has_p2 = 0;
  for (uint32_t i = 0; i < n_ie; i++) {
    if (!strcmp(ie[i].extensionName, "VK_EXT_swapchain_colorspace")) has_cs = 1;
    if (!strcmp(ie[i].extensionName, "VK_KHR_get_physical_device_properties2")) has_p2 = 1;
  }
  const char *exts[16]; uint32_t ne = 0;
  for (uint32_t i = 0; i < n_sdl_ext && ne < 12; i++) exts[ne++] = sdl_ext[i];
  if (has_cs) exts[ne++] = "VK_EXT_swapchain_colorspace";
  if (has_p2) exts[ne++] = "VK_KHR_get_physical_device_properties2";
  VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "nxlprobe", 1, "nxglue", 1, VK_MAKE_API_VERSION(0, 1, 1, 0) };
  VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, ne, exts };
  VkInstance inst = NULL; VkResult r = create(&ici, NULL, &inst);
  if (r != 0) { printf("probe vk_create_instance %d\n", r); return fail("vkCreateInstance failed"); }
  printf("probe instance ok (surface exts %u, swapchain_colorspace %s)\n", n_sdl_ext, has_cs ? "yes" : "no");

  VkSurfaceKHR surf = 0;
  if (!list_only) {
    PFN_SDL_VkSurf sdl_surf = (PFN_SDL_VkSurf)dlsym(sdl, "SDL_Vulkan_CreateSurface");
    if (!sdl_surf || !(sdl_surf(win, inst, NULL, &surf) & 0xff)) { printf("probe sdl_error %s\n", sdl_err()); return fail("SDL_Vulkan_CreateSurface failed"); }
    printf("probe surface ok\n");
  }

  PFN_EnumPD enum_pd = (PFN_EnumPD)gipa(inst, "vkEnumeratePhysicalDevices");
  PFN_GetProps get_props = (PFN_GetProps)gipa(inst, "vkGetPhysicalDeviceProperties");
  PFN_GetProps2 get_props2 = (PFN_GetProps2)gipa(inst, has_p2 ? "vkGetPhysicalDeviceProperties2KHR" : "vkGetPhysicalDeviceProperties2");
  PFN_GetQF get_qf = (PFN_GetQF)gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
  PFN_SurfSupport surf_support = (PFN_SurfSupport)gipa(inst, "vkGetPhysicalDeviceSurfaceSupportKHR");
  PFN_SurfFormats surf_formats = (PFN_SurfFormats)gipa(inst, "vkGetPhysicalDeviceSurfaceFormatsKHR");
  PFN_DestroySurface destroy_surf = (PFN_DestroySurface)gipa(inst, "vkDestroySurfaceKHR");
  PFN_DestroyInstance destroy = (PFN_DestroyInstance)gipa(inst, "vkDestroyInstance");
  uint32_t n_pd = 0; enum_pd(inst, &n_pd, NULL);
  if (!n_pd) return fail("Vulkan sees no GPU");
  VkPhysicalDevice *pd = calloc(n_pd, sizeof *pd); enum_pd(inst, &n_pd, pd);
  printf("probe devices %u\n", n_pd);

  int rc = 0; const char *why = NULL;
  for (uint32_t i = 0; i < n_pd; i++) {
    VkPhysicalDeviceProperties p; memset(&p, 0, sizeof p); get_props(pd[i], &p);
    char drv[520] = "?";
    if (get_props2) {
      VkPhysicalDeviceDriverProperties dp; memset(&dp, 0, sizeof dp); dp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
      VkPhysicalDeviceProperties2 p2; memset(&p2, 0, sizeof p2); p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2; p2.pNext = &dp;
      get_props2(pd[i], &p2);
      if (dp.driverName[0]) snprintf(drv, sizeof drv, "%s %s", dp.driverName, dp.driverInfo);
    }
    printf("dev %u %04x:%04x %s | driver %s\n", i, p.vendorID, p.deviceID, p.deviceName, drv);
    if (i == 0) {
      printf("probe gpu %04x:%04x %s\n", p.vendorID, p.deviceID, p.deviceName);
      if (!want_match(want, &p)) { rc = 1; why = "first Vulkan device is not the wanted GPU"; }
      else if (want) printf("probe want ok (%s)\n", want);
    }
    if (list_only || i != 0) continue;
    uint32_t nq = 0; get_qf(pd[i], &nq, NULL);
    uint32_t can = 0;
    for (uint32_t q = 0; q < nq && !can; q++) { uint32_t s = 0; if (surf_support(pd[i], q, surf, &s) == 0 && s) can = 1; }
    printf("probe present %s\n", can ? "yes" : "no");
    if (!can) { rc = 1; why = why ? why : "GPU cannot present to the window surface"; continue; }
    uint32_t nf = 0; surf_formats(pd[i], surf, &nf, NULL);
    VkSurfaceFormatKHR *sf = calloc(nf ? nf : 1, sizeof *sf); surf_formats(pd[i], surf, &nf, sf);
    int hdr = 0; char line[2048]; size_t o = 0; line[0] = 0;
    for (uint32_t f = 0; f < nf; f++) {
      const char *n = cs_name(sf[f].colorSpace);
      if (sf[f].colorSpace == 1000104008 || sf[f].colorSpace == 1000104002) hdr = 1;
      if (!strstr(line, n) && o + strlen(n) + 2 < sizeof line) o += (size_t)snprintf(line + o, sizeof line - o, "%s%s", o ? "," : "", n);
    }
    printf("probe colour_spaces %s\n", line[0] ? line : "(none)");
    printf("probe hdr %s\n", hdr ? "offered" : "not-offered");
    if (need_hdr && !hdr) { rc = 1; why = why ? why : "hdr=on but no HDR colour space on this display"; }
    free(sf);
  }
  if (surf && destroy_surf) destroy_surf(inst, surf, NULL);
  if (destroy) destroy(inst, NULL);
  if (win && sdl_destroy) sdl_destroy(win);
  if (sdl_quit) sdl_quit();
  if (rc) return fail(why);
  printf("probe result OK\n");
  return 0;
}
