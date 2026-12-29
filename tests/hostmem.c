/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 theofficialgman
 */
// hostmem: VK_EXT_external_memory_host. The program and the GPU take turns writing the same ordinary memory; a program that follows the rules
// (vkFlush/vkInvalidateMappedMemoryRanges for types that are not coherent) must never see old data. Whole and partial ranges, four kinds of memory.
#define _GNU_SOURCE
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#define FNS(X) X(vkGetDeviceQueue) X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkFlushMappedMemoryRanges) X(vkInvalidateMappedMemoryRanges) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdCopyBuffer) X(vkCmdPipelineBarrier) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkGetMemoryHostPointerPropertiesEXT)
#define X(n) static PFN_##n n;
FNS(X)
#undef X
#define HOST VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT
#define N 65536u
#define CK(x) do { int r_ = (x); if (r_) { printf("WRONG %s = %d (line %d)\n", #x, r_, __LINE__); fflush(stdout); _exit(2); } } while (0)
static VkDevice d; static VkQueue q; static VkCommandBuffer cb; static VkPhysicalDeviceMemoryProperties mp; static VkBuffer sb; static uint32_t *sp;
static uint32_t pat(uint32_t s, uint32_t i) { uint32_t x = (i + 1) * 2654435761u ^ s; x ^= x >> 15; return x * 2246822519u; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static VkBuffer mkbuf(int host) { VkExternalMemoryBufferCreateInfo e = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, 0, HOST}; VkBufferCreateInfo c = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, host ? &e : 0, 0, N * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT}; VkBuffer b; CK(vkCreateBuffer(d, &c, 0, &b)); return b; }
static void copy(VkBuffer a, VkBuffer b, uint32_t lo, uint32_t n) { VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; CK(vkBeginCommandBuffer(cb, &bi)); VkBufferCopy c = {lo * 4, lo * 4, n * 4}; vkCmdCopyBuffer(cb, a, b, 1, &c);
	VkMemoryBarrier m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT}; vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, 0, 0, 0); CK(vkEndCommandBuffer(cb)); VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb}; CK(vkQueueSubmit(q, 1, &s, 0)); CK(vkQueueWaitIdle(q)); }
int main(void) { void *l = dlopen("libvulkan.so.1", RTLD_NOW); PFN_vkGetInstanceProcAddr g = dlsym(l, "vkGetInstanceProcAddr"); VkInstance in = 0;
#define I(n) PFN_##n n = (void *)g(in, #n)
	I(vkCreateInstance); VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1}; VkInstanceCreateInfo ic = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai}; CK(vkCreateInstance(&ic, 0, &in));
	I(vkEnumeratePhysicalDevices); I(vkCreateDevice); I(vkGetDeviceProcAddr); I(vkGetPhysicalDeviceMemoryProperties); VkPhysicalDevice p; uint32_t c = 1; vkEnumeratePhysicalDevices(in, &c, &p); vkGetPhysicalDeviceMemoryProperties(p, &mp);
	float pr = 1; VkDeviceQueueCreateInfo qc = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &pr}; const char *e[] = {"VK_EXT_external_memory_host"}; VkDeviceCreateInfo dc = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qc, .enabledExtensionCount = 1, .ppEnabledExtensionNames = e};
	int r = vkCreateDevice(p, &dc, 0, &d); if (r) { printf("no VK_EXT_external_memory_host here: %d\n", r); return r == VK_ERROR_EXTENSION_NOT_PRESENT ? 77 : 2; }
#define X(n) n = (void *)vkGetDeviceProcAddr(d, #n);
	FNS(X)
	vkGetDeviceQueue(d, 0, 0, &q); VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT}; VkCommandPool cp; CK(vkCreateCommandPool(d, &pc, 0, &cp)); VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, cp, 0, 1}; CK(vkAllocateCommandBuffers(d, &ca, &cb));
	uint32_t co = 0; while (!(mp.memoryTypes[co].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) co++; sb = mkbuf(0); VkMemoryAllocateInfo ma = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, N * 4, co}; VkDeviceMemory sm; CK(vkAllocateMemory(d, &ma, 0, &sm)); CK(vkBindBufferMemory(d, sb, sm, 0)); CK(vkMapMemory(d, sm, 0, VK_WHOLE_SIZE, 0, (void **)&sp));
	static const char *kn[] = {"private", "shared", "tmpfs file", "disk file"}; uint32_t seed = 9, bad = 0; char fn[] = "/var/tmp/hostmemXXXXXX";
	for (int k = 0; k < 4; k++) { uint32_t *a; if (k < 2) a = mmap(0, N * 4, 3, MAP_ANONYMOUS | (k ? MAP_SHARED : MAP_PRIVATE), -1, 0); else { int f = k == 2 ? memfd_create("x", 0) : mkstemp(fn); if (k == 3) unlink(fn); if (ftruncate(f, N * 4)) return 2; a = mmap(0, N * 4, 3, MAP_SHARED, f, 0); }
		VkMemoryHostPointerPropertiesEXT o = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT}; CK(vkGetMemoryHostPointerPropertiesEXT(d, HOST, a, &o)); if (!o.memoryTypeBits) bad++; printf("%s memory: types %#x\n", kn[k], o.memoryTypeBits);
		for (uint32_t t = 0; t < mp.memoryTypeCount; t++) if (o.memoryTypeBits >> t & 1) { int coh = !!(mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT); uint32_t w[5] = {0}; volatile uint32_t *v = a;
			seed++; for (uint32_t i = 0; i < N; i++) v[i] = pat(seed, i); // written before the import, and not flushed after it: a program can't map the memory yet
			VkImportMemoryHostPointerInfoEXT im = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, 0, HOST, a}; VkMemoryAllocateInfo al = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &im, N * 4, t}; VkDeviceMemory m; CK(vkAllocateMemory(d, &al, 0, &m)); VkBuffer b = mkbuf(1); CK(vkBindBufferMemory(d, b, m, 0)); void *map; CK(vkMapMemory(d, m, 0, VK_WHOLE_SIZE, 0, &map)); if (map != a) puts("mapped at another address");
			memset(sp, 0, N * 4); copy(b, sb, 0, N); for (uint32_t i = 0; i < N; i++) w[0] += sp[i] != pat(seed, i); double tf = 0; int nf = 0;
			for (int it = 0; it < 40; it++) { int part = it & 1; uint32_t lo = part ? 16 * (rand() % (N / 32)) : 0, n = part ? 16 * (1 + rand() % (N / 32)) : N; VkMappedMemoryRange x = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, 0, m, lo * 4, part ? n * 4 : VK_WHOLE_SIZE}; uint32_t s = 0;
				for (uint32_t i = 0; i < N; i++) s += v[i]; (void)s; seed++; for (uint32_t i = lo; i < lo + n; i++) sp[i] = pat(seed, i); copy(sb, b, lo, n); double t0 = now(); if (!coh) CK(vkInvalidateMappedMemoryRanges(d, 1, &x)); if (!part) tf += now() - t0, nf++; for (uint32_t i = lo; i < lo + n; i++) w[1 + part] += v[i] != pat(seed, i);
				seed++; for (uint32_t i = lo; i < lo + n; i++) v[i] = pat(seed, i); if (!coh) CK(vkFlushMappedMemoryRanges(d, 1, &x)); __sync_synchronize(); memset(sp, 0, N * 4); copy(b, sb, lo, n); for (uint32_t i = lo; i < lo + n; i++) w[3 + part] += sp[i] != pat(seed, i); }
			int no = w[0] || w[1] || w[2] || w[3] || w[4]; bad += no; printf("%-5s   type %u (flags %#x): wrong before the first use %u, GPU->CPU %u, part %u, CPU->GPU %u, part %u | invalidate of 256 KiB %.3f ms\n", no ? "WRONG" : "ok", t, mp.memoryTypes[t].propertyFlags, w[0], w[1], w[2], w[3], w[4], tf / nf); fflush(stdout); vkFreeMemory(d, m, 0); vkDestroyBuffer(d, b, 0); }
		munmap(a, N * 4); }
	printf("hostmem: %u wrong\n", bad); fflush(stdout); _exit(!!bad); }
