/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 theofficialgman
 */
// placed: VK_EXT_map_memory_placed, used the way Wine does for 32-bit programs. Memory is mapped at reserved addresses below 4 GB; the program and the
// GPU take turns writing it; the pages around it must stay as they were. Also ordinary maps on the same device, threads, and leaks.
#define _GNU_SOURCE
#include <vulkan/vulkan.h>
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#ifndef VK_EXT_map_memory_placed // headers before 1.3.277
#define VK_MEMORY_MAP_PLACED_BIT_EXT 1
#define VK_MEMORY_UNMAP_RESERVE_BIT_EXT 1
typedef struct { VkStructureType sType; void *pNext; VkBool32 memoryMapPlaced, memoryMapRangePlaced, memoryUnmapReserve; } VkPhysicalDeviceMapMemoryPlacedFeaturesEXT;
typedef struct { VkStructureType sType; void *pNext; VkDeviceSize minPlacedMemoryMapAlignment; } VkPhysicalDeviceMapMemoryPlacedPropertiesEXT;
typedef struct { VkStructureType sType; const void *pNext; void *pPlacedAddress; } VkMemoryMapPlacedInfoEXT;
#endif
#define PG 4096ul
#define CK(x) do { int r_ = (x); if (r_) { printf("WRONG %s = %d (line %d)\n", #x, r_, __LINE__); exit(2); } } while (0)
#define OK(x) do { if (!(x)) { __sync_fetch_and_add(&bad, 1); printf("WRONG: not true: %s (line %d)\n", #x, __LINE__); } } while (0)
static uint32_t bad; static VkDevice d; static VkQueue q; static VkCommandBuffer cb; static VkPhysicalDeviceMemoryProperties mp; static uint32_t co, nc = ~0u;
static PFN_vkMapMemory2KHR map2; static PFN_vkUnmapMemory2KHR unmap2;
static uint32_t pat(uint32_t s, uint32_t i) { uint32_t x = (i + 1) * 2654435761u ^ s; x ^= x >> 15; return x * 2246822519u; }
// The protection of a page, or 0 if nothing is mapped there
static char prot(void *p) { FILE *f = fopen("/proc/self/maps", "r"); char b[600], r = 0; while (fgets(b, sizeof b, f)) { unsigned long lo, hi; char m[5]; if (sscanf(b, "%lx-%lx %4s", &lo, &hi, m) == 3 && (unsigned long)p >= lo && (unsigned long)p < hi) { r = m[0]; break; } } fclose(f); return r; }
static int nfd(void) { int n = 0; DIR *x = opendir("/proc/self/fd"); while (readdir(x)) n++; closedir(x); return n; }
static int ndmabuf(void) { FILE *f = fopen("/proc/self/maps", "r"); char b[600]; int n = 0; while (fgets(b, sizeof b, f)) n += !!strstr(b, "dmabuf"); fclose(f); return n; }
// A reserved range below 4 GB
static void *low(size_t n) { static unsigned long at = 0x10000000; for (int i = 0; i < 4096; i++) { unsigned long a = __sync_fetch_and_add(&at, (n + 0xffff) & ~0xfffful); if (a + n > 0xf0000000) { at = 0x10000000; continue; } void *p = mmap((void *)a, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); if (p == (void *)a) return p; if (p != MAP_FAILED) munmap(p, n); } puts("WRONG: no room below 4 GB"); exit(2); }
static VkDeviceMemory alloc(VkDeviceSize n, uint32_t t) { VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, n, t}; VkDeviceMemory m; CK(vkAllocateMemory(d, &a, 0, &m)); return m; }
static void *place(VkDeviceMemory m, void *at) { VkMemoryMapPlacedInfoEXT p = {(VkStructureType)1000272002, 0, at}; VkMemoryMapInfoKHR i = {VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, &p, VK_MEMORY_MAP_PLACED_BIT_EXT, m, 0, VK_WHOLE_SIZE}; void *r = 0; CK(map2(d, &i, &r)); return r; }
static void unplace(VkDeviceMemory m, int reserve) { VkMemoryUnmapInfoKHR i = {VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR, 0, reserve ? VK_MEMORY_UNMAP_RESERVE_BIT_EXT : 0, m}; CK(unmap2(d, &i)); }
static VkBuffer mkbuf(VkDeviceSize n) { VkBufferCreateInfo c = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT}; VkBuffer b; CK(vkCreateBuffer(d, &c, 0, &b)); return b; }
static void copy(VkBuffer a, VkBuffer b, VkDeviceSize n) { VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; CK(vkBeginCommandBuffer(cb, &bi)); VkBufferCopy c = {0, 0, n}; vkCmdCopyBuffer(cb, a, b, 1, &c);
	VkMemoryBarrier m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT}; vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, 0, 0, 0); CK(vkEndCommandBuffer(cb)); VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb}; CK(vkQueueSubmit(q, 1, &s, 0)); CK(vkQueueWaitIdle(q)); }

static void data(uint32_t t, VkDeviceSize size) { // Wine's sequence, with the GPU
	size_t len = (size + PG - 1) & ~(PG - 1); uint32_t w = size / 4, e[4] = {0}; int coh = t == co; char *r = low(len + 2 * PG), *at = r + PG;
	CK(mprotect(r, PG, 3)); CK(mprotect(r + PG + len, PG, 3)); memset(r, 0x5a, PG); memset(r + PG + len, 0x5a, PG); // neighbours
	VkBuffer a = mkbuf(w * 4), b = mkbuf(w * 4); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(d, a, &rq); VkDeviceMemory m = alloc(size > rq.size ? size : rq.size, t), sm = alloc(rq.size, co);
	if (rq.size > size && ((rq.size + PG - 1) & ~(PG - 1)) != len) { printf("WRONG: size %lu needs %lu\n", (long)size, (long)rq.size); exit(2); }
	CK(vkBindBufferMemory(d, a, m, 0)); CK(vkBindBufferMemory(d, b, sm, 0)); uint32_t *s; CK(vkMapMemory(d, sm, 0, VK_WHOLE_SIZE, 0, (void **)&s)); VkMappedMemoryRange x = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, 0, m, 0, VK_WHOLE_SIZE};
	volatile uint32_t *v = place(m, at); OK((char *)v == at);
	for (int k = 0; k < 6; k++) { for (uint32_t i = 0; i < w; i++) v[i] = pat(k, i); if (!coh) CK(vkFlushMappedMemoryRanges(d, 1, &x)); __sync_synchronize(); copy(a, b, w * 4); for (uint32_t i = 0; i < w; i++) e[0] += s[i] != pat(k, i);
		for (uint32_t i = 0; i < w; i++) s[i] = pat(~k, i); __sync_synchronize(); copy(b, a, w * 4); if (!coh) CK(vkInvalidateMappedMemoryRanges(d, 1, &x)); for (uint32_t i = 0; i < w; i++) e[1] += v[i] != pat(~k, i);
		if (k == 2) { unplace(m, 1); OK(prot(at) == '-' && prot(at + len - PG) == '-'); char *o = low(len); v = place(m, o); OK((char *)v == o); for (uint32_t i = 0; i < w; i++) e[2] += v[i] != pat(~k, i); unplace(m, 0); OK(!prot(o) && !prot(o + len - PG)); OK(prot(at) == '-'); v = place(m, at); } }
	for (uint32_t i = 0; i < PG; i++) e[3] += r[i] != 0x5a || r[PG + len + i] != 0x5a;
	int f = size & 4096; if (f) unplace(m, 1); vkFreeMemory(d, m, 0); OK(f ? prot(at) == '-' : !prot(at)); OK(prot(r) == 'r' && prot(r + PG + len) == 'r'); // half of them: freed while mapped
	int no = e[0] || e[1] || e[2] || e[3]; bad += no; printf("%-5s type %u, %8lu bytes: CPU->GPU %u, GPU->CPU %u, after mapping elsewhere %u, neighbours %u\n", no ? "WRONG" : "ok", t, (long)size, e[0], e[1], e[2], e[3]);
	vkDestroyBuffer(d, a, 0); vkDestroyBuffer(d, b, 0); vkFreeMemory(d, sm, 0); munmap(r, len + 2 * PG); }

static void ordinary(uint32_t t) { VkDeviceMemory m = alloc(1 << 20, t); uint32_t *p, *o; CK(vkMapMemory(d, m, 0, VK_WHOLE_SIZE, 0, (void **)&p)); for (uint32_t i = 0; i < 1 << 18; i++) p[i] = pat(5, i); vkUnmapMemory(d, m); // ordinary maps keep working
	CK(vkMapMemory(d, m, 12288 + 64, 4096, 0, (void **)&o)); for (uint32_t i = 0; i < 1024; i++) bad += o[i] != pat(5, i + 3088); VkMappedMemoryRange x = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, 0, m, 12288 + 64, 4096}; CK(vkFlushMappedMemoryRanges(d, 1, &x)); CK(vkInvalidateMappedMemoryRanges(d, 1, &x)); vkUnmapMemory(d, m);
	VkMemoryMapInfoKHR i = {VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, 0, 0, m, 0, VK_WHOLE_SIZE}; CK(map2(d, &i, (void **)&p)); OK(p[77] == pat(5, 77)); unplace(m, 1); OK(prot(p) == '-'); munmap(p, 1 << 20); vkFreeMemory(d, m, 0); } // reserving works for these too

static volatile int stop;
static void *noise(void *z) { unsigned s = (long)z; while (!stop) { size_t n = (1 + rand_r(&s) % 64) * PG; volatile char *p = mmap(0, n, 3, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (p == MAP_FAILED) continue; for (size_t i = 0; i < n; i += PG) p[i] = i / PG; sched_yield(); for (size_t i = 0; i < n; i += PG) if (p[i] != (char)(i / PG)) __sync_fetch_and_add(&bad, 1); munmap((void *)p, n); } return 0; }
static void *worker(void *z) { unsigned s = 100 + (long)z; for (int k = 0; k < 400; k++) { size_t n = (1 + rand_r(&s) % 64) * PG; uint32_t t = nc != ~0u && (k & 1) ? nc : co; void *at = low(n); VkDeviceMemory m = alloc(n, t); volatile uint32_t *v = place(m, at); OK((void *)v == at); for (size_t i = 0; i < n / 4; i += 512) v[i] = pat(s, i); for (size_t i = 0; i < n / 4; i += 512) if (v[i] != pat(s, i)) __sync_fetch_and_add(&bad, 1);
	if (k % 3) { unplace(m, 1); vkFreeMemory(d, m, 0); munmap(at, n); } else vkFreeMemory(d, m, 0); } return 0; }

int main(void) { setvbuf(stdout, 0, _IOLBF, 0); VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1}; VkInstanceCreateInfo ic = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai}; VkInstance in; CK(vkCreateInstance(&ic, 0, &in));
	VkPhysicalDevice p; uint32_t c = 1, n = 0; vkEnumeratePhysicalDevices(in, &c, &p); vkGetPhysicalDeviceMemoryProperties(p, &mp); CK(vkEnumerateDeviceExtensionProperties(p, 0, &n, 0)); VkExtensionProperties *e = calloc(n, sizeof *e); uint32_t all = n; CK(vkEnumerateDeviceExtensionProperties(p, 0, &n, e)); OK(n == all);
	int have = 0, has2 = 0; for (uint32_t i = 0; i < n; i++) { have += !strcmp(e[i].extensionName, "VK_EXT_map_memory_placed"); has2 |= !strcmp(e[i].extensionName, "VK_KHR_map_memory2"); } if (!has2) { puts("no VK_KHR_map_memory2 here, so no VK_EXT_map_memory_placed either"); return 77; } OK(have == 1); if (!have) return 1;
	n = 3; OK(vkEnumerateDeviceExtensionProperties(p, 0, &n, e) == VK_INCOMPLETE && n == 3);
	VkPhysicalDeviceMapMemoryPlacedFeaturesEXT pf = {(VkStructureType)1000272000}; VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &pf}; vkGetPhysicalDeviceFeatures2(p, &f2); OK(pf.memoryMapPlaced && pf.memoryUnmapReserve && !pf.memoryMapRangePlaced);
	VkPhysicalDeviceMapMemoryPlacedPropertiesEXT pp = {(VkStructureType)1000272001}; VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &pp}; vkGetPhysicalDeviceProperties2(p, &p2); OK(pp.minPlacedMemoryMapAlignment == PG);
	float pr = 1; VkDeviceQueueCreateInfo qc = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &pr}; const char *en[] = {"VK_KHR_map_memory2", "VK_EXT_map_memory_placed", "VK_EXT_external_memory_host"}; VkDeviceCreateInfo dc = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qc, .enabledExtensionCount = 3, .ppEnabledExtensionNames = en};
	CK(vkCreateDevice(p, &dc, 0, &d)); OK(f2.pNext == &pf && dc.pNext == &f2); map2 = (void *)vkGetDeviceProcAddr(d, "vkMapMemory2KHR"); unmap2 = (void *)vkGetDeviceProcAddr(d, "vkUnmapMemory2KHR"); vkGetDeviceQueue(d, 0, 0, &q);
	VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT}; VkCommandPool cp; CK(vkCreateCommandPool(d, &pc, 0, &cp)); VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, cp, 0, 1}; CK(vkAllocateCommandBuffers(d, &ca, &cb));
	while (!(mp.memoryTypes[co].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) co++; for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((mp.memoryTypes[i].propertyFlags & 6) == VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) nc = i;
	static const VkDeviceSize sz[] = {256, 5000, 65536, (1 << 20) + 4096, 4 << 20, 32 << 20}; data(co, 65536); int fd0 = nfd(), mm0 = ndmabuf();
	for (int k = 0; k < 6; k++) { data(co, sz[k]); if (nc != ~0u) data(nc, sz[k]); }
	uint32_t was = bad; ordinary(co); if (nc != ~0u) ordinary(nc); printf("ordinary maps: %u wrong\n", bad - was);
	was = bad; void *own = mmap(0, 65536, 3, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), *mapped; PFN_vkGetMemoryHostPointerPropertiesEXT hp = (void *)vkGetDeviceProcAddr(d, "vkGetMemoryHostPointerPropertiesEXT"); VkMemoryHostPointerPropertiesEXT ho = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT}; CK(hp(d, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, own, &ho));
	VkImportMemoryHostPointerInfoEXT im = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, 0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, own}; VkMemoryAllocateInfo al = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &im, 65536, __builtin_ctz(ho.memoryTypeBits)}; VkDeviceMemory hm; CK(vkAllocateMemory(d, &al, 0, &hm)); CK(vkMapMemory(d, hm, 0, VK_WHOLE_SIZE, 0, &mapped)); OK(mapped == own); vkUnmapMemory(d, hm); vkFreeMemory(d, hm, 0); OK(prot(own) == 'r'); munmap(own, 65536); printf("the program's own memory: %u wrong\n", bad - was);
	was = bad; enum { MANY = 1500 }; static VkDeviceMemory mm[MANY]; static uint32_t *mv[MANY]; for (int i = 0; i < MANY; i++) { mm[i] = alloc(65536, co); mv[i] = place(mm[i], low(65536)); mv[i][9] = i; mv[i][16383] = ~i; } for (int i = 0; i < MANY; i++) OK(mv[i][9] == i && mv[i][16383] == ~i); for (int i = 0; i < MANY; i++) { unplace(mm[i], 1); vkFreeMemory(d, mm[i], 0); munmap(mv[i], 65536); } printf("%d at once: %u wrong\n", MANY, bad - was);
	was = bad; pthread_t t[6]; for (long i = 0; i < 6; i++) pthread_create(&t[i], 0, i < 3 ? worker : noise, (void *)i); for (int i = 0; i < 3; i++) pthread_join(t[i], 0); stop = 1; for (int i = 3; i < 6; i++) pthread_join(t[i], 0); printf("threads: %u wrong\n", bad - was);
	int fd1 = nfd(), mm1 = ndmabuf(); OK(fd1 <= fd0 + 1 && mm1 <= mm0 + 2); printf("open files %d -> %d, driver mappings %d -> %d\n", fd0, fd1, mm0, mm1);
	vkDestroyCommandPool(d, cp, 0); vkDestroyDevice(d, 0); vkDestroyInstance(in, 0); printf("placed: %u wrong\n", bad); return !!bad; }
