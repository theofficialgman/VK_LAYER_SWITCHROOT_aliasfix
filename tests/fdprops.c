/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 theofficialgman
 */
// fdprops: checks vkGetMemoryFdPropertiesKHR for dma-bufs. Every buffer is asked about under its own fd number and a low one; every type in
// the answer must import. Expected: all memory types, without the HOST_COHERENT ones if the CPU caches the buffer; an error for other files.
#define _GNU_SOURCE
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#define DMA VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
#define SZ (1u << 20)
struct h { union { struct { union { uint32_t size; int fd; }; uint32_t handle; }; uint64_t size64; }; }; struct al { uint32_t handle, heap, flags, align; };
static VkDevice d; static VkPhysicalDeviceMemoryProperties mp; static int bad, n; static PFN_vkAllocateMemory vkAllocateMemory; static PFN_vkFreeMemory vkFreeMemory; static PFN_vkGetMemoryFdKHR vkGetMemoryFdKHR; static PFN_vkGetMemoryFdPropertiesKHR vkGetMemoryFdPropertiesKHR;
static void check(const char *w, int fd, int cached) { uint32_t want = 0; for (uint32_t i = 0; i < mp.memoryTypeCount; i++) { VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags; if (cached >= 0 && !(f & VK_MEMORY_PROPERTY_PROTECTED_BIT) && !(cached && (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))) want |= 1u << i; }
	int lo = fd > 100 && fcntl(fd, F_GETFD) >= 0 ? fcntl(fd, F_DUPFD, 0) : -1; for (int k = 0; k < 2; k++) { int f = k ? lo : fd; if (k && lo < 0) continue; VkMemoryFdPropertiesKHR o = {VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR, 0, 0xdead0000}; int r = vkGetMemoryFdPropertiesKHR(d, DMA, f, &o); uint32_t imp = 0;
		if (!r) for (uint32_t t = 0; t < mp.memoryTypeCount; t++) if (o.memoryTypeBits >> t & 1) { VkImportMemoryFdInfoKHR im = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, 0, DMA, dup(f)}; VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &im, SZ, t}; VkDeviceMemory m; if (!vkAllocateMemory(d, &a, 0, &m)) { imp |= 1u << t; vkFreeMemory(d, m, 0); } else close(im.fd); }
		int ok = cached < 0 ? r == VK_ERROR_INVALID_EXTERNAL_HANDLE : !r && o.memoryTypeBits == want && imp == want; n++; bad += !ok; printf("%-5s %-22s fd %4d: result %d, types %#x (expected %s%#x), imported as %#x\n", ok ? "ok" : "WRONG", w, f, r, o.memoryTypeBits, cached < 0 ? "an error, " : "", want, imp); }
	if (lo >= 0) close(lo); }
int main(void) { void *l = dlopen("libvulkan.so.1", RTLD_NOW); PFN_vkGetInstanceProcAddr g = dlsym(l, "vkGetInstanceProcAddr"); VkInstance in = 0;
#define I(f) PFN_##f f = (void *)g(in, #f)
#define D(f) f = (void *)vkGetDeviceProcAddr(d, #f)
	I(vkCreateInstance); VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1}; VkInstanceCreateInfo ic = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai}; if (vkCreateInstance(&ic, 0, &in)) return 2;
	I(vkEnumeratePhysicalDevices); I(vkCreateDevice); I(vkDestroyDevice); I(vkGetDeviceProcAddr); I(vkGetPhysicalDeviceMemoryProperties); VkPhysicalDevice p; uint32_t c = 1; vkEnumeratePhysicalDevices(in, &c, &p); vkGetPhysicalDeviceMemoryProperties(p, &mp);
	float pr = 1; VkDeviceQueueCreateInfo qc = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &pr}; const char *e[] = {"VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf"}; VkDeviceCreateInfo dc = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qc, .enabledExtensionCount = 2, .ppEnabledExtensionNames = e};
	int r = vkCreateDevice(p, &dc, 0, &d); if (r) { printf("no device with dma-buf support: %d\n", r); return r == VK_ERROR_EXTENSION_NOT_PRESENT ? 77 : 2; }
	D(vkAllocateMemory); D(vkFreeMemory); D(vkGetMemoryFdKHR); D(vkGetMemoryFdPropertiesKHR); char w[60];
	for (uint32_t t = 0; t < mp.memoryTypeCount; t++) { VkMemoryPropertyFlags f = mp.memoryTypes[t].propertyFlags; VkExportMemoryAllocateInfo ex = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, 0, DMA}; VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ex, SZ, t}; VkDeviceMemory m; int fd = -1; VkMemoryGetFdInfoKHR gi = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, 0, 0, DMA};
		if ((r = vkAllocateMemory(d, &a, 0, &m)) || (gi.memory = m, r = vkGetMemoryFdKHR(d, &gi, &fd))) { printf("type %u (flags %#x): no export, %d\n", t, f, r); continue; } sprintf(w, "Vulkan type %u (%#x)", t, f); check(w, fd, !!(f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)); close(fd); vkFreeMemory(d, m, 0); }
	int nm = open("/dev/nvmap", O_RDWR | O_CLOEXEC); static const char *cn[] = {"nvmap uncached", "nvmap write-combined", "nvmap inner cacheable", "nvmap cacheable"};
	for (int f = 0; f < 4; f++) { struct h x = {0}; x.size = SZ; if (ioctl(nm, _IOWR('N', 0, struct h), &x)) { perror("nvmap"); bad++; break; } struct al a = {x.handle, 1u << 30, f, 4096}; if (ioctl(nm, _IOW('N', 3, struct al), &a)) { perror("nvmap"); bad++; break; } struct h y = {0}; y.handle = a.handle; if (ioctl(nm, _IOWR('N', 15, struct h), &y)) { perror("nvmap"); bad++; break; } check(cn[f], y.fd, f >= 2); close(y.fd); ioctl(nm, _IO('N', 4), (unsigned long)a.handle); }
	int mf = memfd_create("x", 0); ftruncate(mf, SZ); check("memfd", mf, -1); check("closed fd", 900, -1); check("fd -1", -1, -1);
	vkDestroyDevice(d, 0); printf("fdprops: %d checks, %d wrong\n", n, bad); return !!bad; }
