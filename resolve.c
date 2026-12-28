/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 theofficialgman
 */
/* resolve.c: 4x multisample resolves through views whose format differs from the image's; aliasfix must give 0 wrong.
 *   glslangValidator -V resolve.vert -o vert.spv; glslangValidator -V resolve.frag -o frag.spv; gcc -O1 resolve.c -o resolve -lvulkan
 *   ./resolve [dyn|imageless] [ded] [sub] [split] [bench]
 * Half of each pixel's samples are (1, .25, 0, 1), the rest 0. Prints the bytes in the resolved image; only the view's format may matter.
 * dyn: dynamic rendering. imageless: imageless framebuffer. Otherwise an ordinary framebuffer.
 * ded: dedicated memory. sub: layer 2 of 4, and mip level 1 of the target. split: draw in one pass, resolve in a second one.
 * bench: 1920x1080, GPU time of a pass with clear, draw and resolve, and CPU time to record one. */
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define C(x) do { VkResult r_ = (x); if (r_) { printf("%s: %d\n", #x, r_); exit(1); } } while (0)
static VkDevice d; static VkPhysicalDevice pd;
static VkShaderModule mod(const char *p) { FILE *f = fopen(p, "rb"); static uint32_t b[65536]; size_t n = f ? fread(b, 1, sizeof b, f) : 0; if (!n) { printf("no %s\n", p); exit(1); } fclose(f);
  VkShaderModuleCreateInfo i = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, n, b }; VkShaderModule m; C(vkCreateShaderModule(d, &i, 0, &m)); return m; }
static int ded, sub, W = 16;
static VkDeviceMemory mem(VkMemoryRequirements q, unsigned want, VkImage img) { VkPhysicalDeviceMemoryProperties p; vkGetPhysicalDeviceMemoryProperties(pd, &p); unsigned i = 0; while (!(q.memoryTypeBits >> i & 1) || (p.memoryTypes[i].propertyFlags & want) != want) i++;
  VkMemoryDedicatedAllocateInfo di = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, 0, img }; VkMemoryAllocateInfo a = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, img && ded ? &di : 0, q.size, i }; VkDeviceMemory m; C(vkAllocateMemory(d, &a, 0, &m)); return m; }
static VkImage image(VkFormat f, int mut, int s, VkImageUsageFlags u, VkDeviceMemory *m) { int k = sub && s == 1 ? 2 : 1; VkImageCreateInfo i = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, 0, mut ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0, VK_IMAGE_TYPE_2D, f, { W * k, (W == 16 ? 16 : 1080) * k, 1 }, k, sub ? 4 : 1, s, 0, u }; VkImage g; C(vkCreateImage(d, &i, 0, &g));
  VkMemoryRequirements q; vkGetImageMemoryRequirements(d, g, &q); *m = mem(q, 1, g); C(vkBindImageMemory(d, g, *m, 0)); return g; }
static VkImageView view(VkImage g, VkFormat f, int s) { VkImageViewCreateInfo v = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, 0, 0, g, VK_IMAGE_VIEW_TYPE_2D, f, { 0 }, { 1, sub && s == 1, 1, sub ? 2 : 0, 1 } }; VkImageView w; C(vkCreateImageView(d, &v, 0, &w)); return w; }
enum { U = VK_FORMAT_R8G8B8A8_UNORM, S = VK_FORMAT_R8G8B8A8_SRGB, B = VK_FORMAT_B8G8R8A8_UNORM, BS = VK_FORMAT_B8G8R8A8_SRGB, R = VK_FORMAT_R32_UINT };
static const char *fn(int f) { return f == U ? "RGBA8" : f == S ? "RGBA8_SRGB" : f == B ? "BGRA8" : f == BS ? "BGRA8_SRGB" : "R32_UINT"; }
int main(int c, char **v) {
  int dyn = 0, imgless = 0, split = 0, bench = 0;
  for (int i = 1; i < c; i++) if (!strcmp(v[i], "dyn")) dyn = 1; else if (!strcmp(v[i], "imageless")) imgless = 1; else if (!strcmp(v[i], "ded")) ded = 1; else if (!strcmp(v[i], "sub")) sub = 1; else if (!strcmp(v[i], "split")) split = 1; else if (!strcmp(v[i], "bench")) bench = 1; else { printf("unknown: %s\n", v[i]); return 2; }
  if (bench) W = 1920;
  int H = bench ? 1080 : 16, N = bench ? 50 : 1, passes = split ? 2 : 1;
  VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 }; VkInstanceCreateInfo ii = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai }; VkInstance in; C(vkCreateInstance(&ii, 0, &in));
  uint32_t n = 1; vkEnumeratePhysicalDevices(in, &n, &pd); VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp); printf("%s, driver %u.%u.%u, %s\n", pp.deviceName, pp.driverVersion >> 22, pp.driverVersion >> 14 & 255, pp.driverVersion >> 6 & 255, dyn ? "dynamic rendering" : imgless ? "imageless framebuffer" : "framebuffer"); printf("%s%s%s\n", ded ? "dedicated memory " : "", sub ? "mip and layer " : "", split ? "two passes" : "");
  VkPhysicalDeviceImagelessFramebufferFeatures lf = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES, 0, 1 }; VkPhysicalDeviceDynamicRenderingFeatures df = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, 0, 1 }; float pr = 1; VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &pr }; VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, dyn ? (void *)&df : imgless ? (void *)&lf : 0, 0, 1, &qi }; C(vkCreateDevice(pd, &di, 0, &d)); VkQueue q; vkGetDeviceQueue(d, 0, 0, &q);
  PFN_vkCmdBeginRendering br = (void *)vkGetDeviceProcAddr(d, "vkCmdBeginRendering"); PFN_vkCmdEndRendering er = (void *)vkGetDeviceProcAddr(d, "vkCmdEndRendering");
  VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, 1024, VK_BUFFER_USAGE_TRANSFER_DST_BIT }; VkBuffer bf; C(vkCreateBuffer(d, &bi, 0, &bf)); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(d, bf, &rq); VkDeviceMemory bm = mem(rq, 6, 0); C(vkBindBufferMemory(d, bf, bm, 0)); unsigned char *o; C(vkMapMemory(d, bm, 0, 1024, 0, (void **)&o));
  VkPipelineLayoutCreateInfo li = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO }; VkPipelineLayout pl; C(vkCreatePipelineLayout(d, &li, 0, &pl)); VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, 2, 0 }; VkCommandPool cp; C(vkCreateCommandPool(d, &pi, 0, &cp)); VkCommandBufferAllocateInfo ci = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, cp, 0, 1 }; VkCommandBuffer cb; C(vkAllocateCommandBuffers(d, &ci, &cb));
  VkShaderModule vs = mod("vert.spv"), fs = mod("frag.spv");
  VkQueryPoolCreateInfo qc = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, 0, 0, VK_QUERY_TYPE_TIMESTAMP, 2 }; VkQueryPool qp; C(vkCreateQueryPool(d, &qc, 0, &qp));
  static const int T[][3] = { { U, U, U }, { S, S, S }, { U, U, S }, { S, S, U }, { B, B, BS }, { B, B, U }, { S, U, S }, { U, S, S }, { U, B, U }, { B, U, U }, { U, R, U }, { R, U, U }, { R, R, U } }; int bad = 0;
  printf("%-11s %-11s %-11s %-17s %-17s\n", "multisample", "target", "views", "bytes", "should be");
  for (unsigned k = 0; k < sizeof T / sizeof *T; k++) { VkFormat a = T[k][0], b = T[k][1], w = T[k][2]; VkDeviceMemory m[2];
    VkImage im = image(a, a != w, 4, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &m[0]), ir = image(b, b != w, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &m[1]); VkImageView vw[2] = { view(im, w, 4), view(ir, w, 1) };
    VkAttachmentDescription at[2] = { { 0, w, 4, VK_ATTACHMENT_LOAD_OP_CLEAR, 1, 2, 1, 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL }, { 0, w, 1, 2, 0, 2, 1, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL } }; VkAttachmentReference ar[2] = { { 0, 2 }, { 1, 2 } }; VkSubpassDescription sp = { .colorAttachmentCount = 1, .pColorAttachments = &ar[0], .pResolveAttachments = &ar[1] };
    VkSubpassDependency dp = { 0, ~0u, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT }; VkRenderPassCreateInfo ri = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, 0, 0, 2, at, 1, &sp, 1, &dp }; VkRenderPass rp[2] = { 0 }; VkFramebuffer fb[2] = { 0 };
    if (!dyn) for (int i = 0; i < passes; i++) { int last = i == passes - 1; ri.attachmentCount = last ? 2 : 1; sp.pResolveAttachments = last ? &ar[1] : 0; at[0].storeOp = last ? 1 : 0; at[0].loadOp = i ? 0 : 1; at[0].initialLayout = i ? 2 : 0; C(vkCreateRenderPass(d, &ri, 0, &rp[i]));
      VkFramebufferAttachmentImageInfo ai2[2] = { { VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENT_IMAGE_INFO, 0, a != w ? 8 : 0, 0x10, W, H, 1, 1, &w }, { VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENT_IMAGE_INFO, 0, b != w ? 8 : 0, 0x11, W, H, 1, 1, &w } }; VkFramebufferAttachmentsCreateInfo ac = { VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENTS_CREATE_INFO, 0, ri.attachmentCount, ai2 };
      VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, imgless ? (void *)&ac : 0, imgless ? 1 : 0, rp[i], ri.attachmentCount, vw, W, H, 1 }; if (imgless) fi.pAttachments = 0; C(vkCreateFramebuffer(d, &fi, 0, &fb[i])); }
    VkPipelineShaderStageCreateInfo st[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main" }, { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main" } };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO }; VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, 0, 0, 3 }; VkViewport vp = { 0, 0, W, H, 0, 1 }; VkRect2D sc = { { 0, 0 }, { W, H } };
    VkPipelineViewportStateCreateInfo e = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, 0, 0, 1, &vp, 1, &sc }; VkPipelineRasterizationStateCreateInfo f = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1 }; VkSampleMask sm = 3; VkPipelineMultisampleStateCreateInfo g = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, 0, 0, 4, 0, 0, &sm };
    VkPipelineColorBlendAttachmentState wa = { .colorWriteMask = 15 }; VkPipelineColorBlendStateCreateInfo h = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &wa }; VkPipelineRenderingCreateInfo pr2 = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, 0, 0, 1, &w };
    VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, dyn ? &pr2 : 0, 0, 2, st, &vi, &ia, 0, &e, &f, &g, 0, &h, 0, pl, rp[passes - 1] }; VkPipeline p; C(vkCreateGraphicsPipelines(d, 0, 1, &gi, 0, &p));
    VkCommandBufferBeginInfo bb = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; C(vkBeginCommandBuffer(cb, &bb)); VkClearValue cv[2] = { 0 }; VkImageSubresourceRange sr = { 1, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
    vkCmdResetQueryPool(cb, qp, 0, 2); vkCmdWriteTimestamp(cb, 0x2000, qp, 0); struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    if (dyn) { VkImageMemoryBarrier x[2] = { { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, 0, 0x100, 0, 2, 0, 0, im, sr }, { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, 0, 0x100, 0, 2, 0, 0, ir, sr } }; vkCmdPipelineBarrier(cb, 1, 0x400, 0, 0, 0, 0, 0, 2, x); }
    vkCmdBindPipeline(cb, 0, p); VkMemoryBarrier cc = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, 0x100, 0x180 };
    for (int n = 0; n < N; n++) for (int i = 0; i < passes; i++) { int last = i == passes - 1;
      if (dyn) { VkRenderingAttachmentInfo ra = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, 0, vw[0], 2, last ? VK_RESOLVE_MODE_AVERAGE_BIT : 0, last ? vw[1] : 0, 2, i ? 0 : 1, last ? 1 : 0, cv[0] }; VkRenderingInfo rn = { VK_STRUCTURE_TYPE_RENDERING_INFO, 0, 0, sc, 1, 0, 1, &ra }; br(cb, &rn); }
      else { VkRenderPassAttachmentBeginInfo ab = { VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO, 0, last ? 2 : 1, vw }; VkRenderPassBeginInfo rb = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, imgless ? &ab : 0, rp[i], fb[i], sc, 2, cv }; vkCmdBeginRenderPass(cb, &rb, 0); }
      if (!i) vkCmdDraw(cb, 3, 1, 0, 0);
      if (dyn) er(cb); else vkCmdEndRenderPass(cb);
      vkCmdPipelineBarrier(cb, 0x400, 0x400, 0, 1, &cc, 0, 0, 0, 0); }
    clock_gettime(CLOCK_MONOTONIC, &t1); vkCmdWriteTimestamp(cb, 0x2000, qp, 1);
    if (dyn) { VkImageMemoryBarrier x = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, 0x100, 0x800, 2, 6, 0, 0, ir, sr }; vkCmdPipelineBarrier(cb, 0x400, 0x1000, 0, 0, 0, 0, 0, 1, &x); }
    VkBufferImageCopy bc = { 0, 0, 0, { 1, sub, sub ? 2 : 0, 1 }, { 0, 0, 0 }, { 16, 16, 1 } }; memset(o, 0xee, 1024); vkCmdCopyImageToBuffer(cb, ir, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bf, 1, &bc); VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, 0x1000, 0x2000 }; vkCmdPipelineBarrier(cb, 0x1000, 0x4000, 0, 1, &mb, 0, 0, 0, 0); C(vkEndCommandBuffer(cb));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb }; C(vkQueueSubmit(q, 1, &si, 0)); C(vkQueueWaitIdle(q));
    if (bench) { uint64_t ts[2]; C(vkGetQueryPoolResults(d, qp, 0, 2, sizeof ts, ts, 8, 3)); if (k < 4) printf("%-11s %-11s %-11s GPU %7.1f us  CPU %6.2f us per pass\n", fn(a), fn(b), fn(w), (ts[1] - ts[0]) * pp.limits.timestampPeriod / 1e3 / N, ((t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3) / N); }
    int srgb = w == S || w == BS, bgr = w == B || w == BS; int x[4] = { srgb ? 188 : 128, srgb ? 99 : 32, 0, 128 }, y[4] = { x[bgr ? 2 : 0], x[1], x[bgr ? 0 : 2], x[3] }, ok = 1; const unsigned char *z = o + 4 * (16 * 8 + 8); for (int i = 0; i < 4; i++) ok &= abs(z[i] - y[i]) <= 1; bad += !ok;
    if (!bench || !ok) printf("%-11s %-11s %-11s %3d %3d %3d %3d   %3d %3d %3d %3d   %s\n", fn(a), fn(b), fn(w), z[0], z[1], z[2], z[3], y[0], y[1], y[2], y[3], ok ? "ok" : "WRONG");
    vkDestroyPipeline(d, p, 0); for (int i = 0; i < 2; i++) { vkDestroyFramebuffer(d, fb[i], 0); vkDestroyRenderPass(d, rp[i], 0); } vkDestroyImageView(d, vw[0], 0); vkDestroyImageView(d, vw[1], 0); vkDestroyImage(d, im, 0); vkDestroyImage(d, ir, 0); vkFreeMemory(d, m[0], 0); vkFreeMemory(d, m[1], 0); }
  printf("%d of %zu wrong\n", bad, sizeof T / sizeof *T); vkDestroyDevice(d, 0); return bad != 0; }
