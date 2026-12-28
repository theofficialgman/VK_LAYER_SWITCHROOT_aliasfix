/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 theofficialgman
 */
/* VK_LAYER_SWITCHROOT_aliasfix: works around corruption on Tegra X1 when images/buffers with different storage formats share memory.
 *
 * The GPU's 256 KiB L2 cache can keep stale data when memory is reused in another storage format inside one queue submission. Barriers do
 * not clean it; filling 256 KiB of unrelated memory pushes it out. This layer does that fill (~27 us) only where such reuse can happen:
 *   - an UNDEFINED transition (barrier or render pass) of an image that overlaps a "risky" neighbour, and
 *   - a global/buffer barrier or a transfer that hands memory from an image to an overlapping buffer.
 * An overlap is risky if it is image<->image with D16, X8_D24, D16S8, D24S8 or D32S8 on one side and a different format or sample count, or
 * image<->buffer (linear images count as buffers). Programs without such overlaps get no extra GPU commands.
 *
 * The layer also turns off r35's clear of every image whose old contents are discarded (driver option __GL_0xbc1a2e=0), which costs speed.
 * An existing __GL_0xbc1a2e value is respected; ALIASFIX_WIPE=1 leaves the driver default.
 *
 * It also answers vkGetMemoryFdPropertiesKHR for dma-bufs. r36's driver uses the fd number as one of its own object handles, so it fails for
 * the numbers nvmap gives out on this kernel (1024 and up) and describes an unrelated object for low ones.
 *
 * VK_EXT_external_memory_host: the CPU caches a program's own memory and this GPU cannot see that cache. The driver offers a coherent memory
 * type for it all the same, and its vkFlush/vkInvalidateMappedMemoryRanges do nothing for such imports. The layer offers only the types that
 * are not coherent and does the cache maintenance in those two functions. (nvmap cleans the cache once, at the import.)
 *
 * It also repairs the physical device list of a device group, which Vulkan loaders before 1.3.277 can pass on wrongly when a layer is active.
 *
 * It also makes multisample resolves at the end of a render pass (or dynamic rendering) use the format of the views. The driver draws in that
 * format but resolves in the images' own formats, so colours come out wrong when they differ (sRGB view of a UNORM image, for example). Where
 * such a resolve can happen, the layer gives the driver a view of a second image, which has the view's format and shares the memory.
 *
 * Environment: ALIASFIX_BUFFERS=0 ignore buffers; ALIASFIX_RESOLVE=0 leave resolves alone; ALIASFIX_KB=n fill size (256); ALIASFIX_STATS=1 print counts at device destruction;
 *              ALIASFIX_DISABLE_FILL=1 detect but do not fill; ALIASFIX_ANY=1 also run on other GPUs (for testing).
 *
 * Not covered by the resolve fix: swapchain images, images with external memory or a DRM modifier, sparse images.
 * Not covered by the fills: sparse memory; one allocation imported twice; memory reused by a buffer after only a render pass dependency (no barrier)
 * and then used by a shader; overlaps created after the command buffer using them was recorded. */
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>
#include <atomic>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <cerrno>
#include <map>
#include <memory>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#define EXPORT extern "C" __attribute__((visibility("default")))
#define NAME "VK_LAYER_SWITCHROOT_aliasfix"
typedef std::lock_guard<std::mutex> Lock;

/* Functions used or wrapped: X(name) core only, K(name) also has a KHR alias. */
#define FUNCS(X, K) X(DestroyDevice) X(CreateImage) X(DestroyImage) X(BindImageMemory) K(BindImageMemory2) X(CreateBuffer) X(DestroyBuffer) \
  X(BindBufferMemory) K(BindBufferMemory2) X(FreeMemory) X(CreateImageView) X(DestroyImageView) X(CreateRenderPass) K(CreateRenderPass2) \
  X(DestroyRenderPass) X(CreateFramebuffer) X(DestroyFramebuffer) X(BeginCommandBuffer) X(FreeCommandBuffers) X(CmdPipelineBarrier) \
  K(CmdPipelineBarrier2) X(CmdWaitEvents) K(CmdWaitEvents2) X(CmdBeginRenderPass) K(CmdBeginRenderPass2) X(CmdEndRenderPass) \
  K(CmdEndRenderPass2) K(CmdBeginRendering) K(CmdEndRendering) X(CmdDispatch) X(CmdDispatchIndirect) K(CmdDispatchBase) \
  X(CmdCopyBuffer) K(CmdCopyBuffer2) X(CmdCopyImage) K(CmdCopyImage2) X(CmdBlitImage) K(CmdBlitImage2) X(CmdCopyBufferToImage) \
  K(CmdCopyBufferToImage2) X(CmdCopyImageToBuffer) K(CmdCopyImageToBuffer2) X(CmdResolveImage) K(CmdResolveImage2) X(CmdClearColorImage) \
  X(CmdClearDepthStencilImage) X(CmdFillBuffer) X(CmdUpdateBuffer) X(CmdCopyQueryPoolResults) X(CmdExecuteCommands)

/* How to make a second image like this one in another format; only kept for images that may have colour attachment views of other formats. */
struct Like { VkImageCreateInfo ci; bool list; std::vector<VkFormat> fmts; std::vector<uint32_t> fam; std::map<VkFormat, VkImage> twins; };
struct Img { VkFormat fmt; VkSampleCountFlagBits samples; bool linear, track, risk; VkDeviceMemory mem; VkDeviceSize lo, hi; std::unique_ptr<Like> like; };
/* ci: only for views whose format differs from the image's. twin: the same view of the second image, made at the first resolve. */
struct View { VkImage img; std::unique_ptr<VkImageViewCreateInfo> ci; VkImageUsageFlags usage; VkImageView twin; bool tried; };
struct Buf { VkDeviceSize size; bool risk; VkDeviceMemory mem; VkDeviceSize lo, hi; };
struct Mem { std::vector<VkImage> imgs; std::vector<VkBuffer> bufs; };
struct Fb { std::vector<VkImageView> views; };
/* any: GPU work since the last fill. img: work that may touch an image since the last fill. */
struct Cmd { bool any = true, img = true, pass = false; };

struct Dev {
  void *key; VkDevice h; PFN_vkGetDeviceProcAddr gdpa; VkPhysicalDeviceMemoryProperties mp;
#define P(n) PFN_vk##n n;
  FUNCS(P, P) P(GetImageMemoryRequirements) P(GetBufferMemoryRequirements) P(AllocateMemory) P(GetMemoryFdPropertiesKHR) \
  P(GetMemoryHostPointerPropertiesEXT) P(FlushMappedMemoryRanges) P(InvalidateMappedMemoryRanges)
#undef P
  std::map<VkDeviceMemory, std::pair<char *, VkDeviceSize>> host; std::atomic<int> nHost{0}; /* memory imported from a pointer; under mu */
  int nvmap = -1; /* /dev/nvmap, only open if the device can import fds */
  std::mutex mu; /* protects everything below except the atomics */
  std::unordered_map<VkImage, Img> imgs; std::unordered_map<VkBuffer, Buf> bufs; std::unordered_map<VkDeviceMemory, Mem> mems;
  std::unordered_map<VkImageView, View> views; std::unordered_map<VkRenderPass, std::vector<uint32_t>> passes;
  std::unordered_map<VkFramebuffer, Fb> fbs; std::unordered_map<VkCommandBuffer, Cmd> cmds;
  VkBuffer fill = VK_NULL_HANDLE; VkDeviceMemory fillMem = VK_NULL_HANDLE;
  std::atomic<int> riskImg{0}, riskBuf{0}, nOther{0}; /* nOther: views with ci */ std::atomic<bool> haveCmds{false};
  std::atomic<long> nImg{0}, nBuf{0}; long peakImg = 0, peakBuf = 0, nTwin = 0;
};
struct Inst { void *key; VkInstance h; PFN_vkGetInstanceProcAddr gipa; };
static std::mutex gMu; static std::vector<Inst> insts;
static std::atomic<Dev *> devs[16];
static bool envOn(const char *n, bool def) { const char *e = getenv(n); return e && *e ? *e != '0' : def; }
static const bool optBuf = envOn("ALIASFIX_BUFFERS", true), optStats = envOn("ALIASFIX_STATS", false), optAny = envOn("ALIASFIX_ANY", false),
                  optNoFill = envOn("ALIASFIX_DISABLE_FILL", false), optWipe = envOn("ALIASFIX_WIPE", false), optResolve = envOn("ALIASFIX_RESOLVE", true);
#define WIPE_ENV "__GL_0xbc1a2e"
static VkDeviceSize fillSize() { const char *e = getenv("ALIASFIX_KB"); long k = e ? atol(e) : 0; return (VkDeviceSize)(k > 0 ? k : 256) << 10; }
static const VkDeviceSize optSize = fillSize();
static void *keyOf(const void *h) { return *(void *const *)h; }
static Dev *dev(const void *h) { void *k = keyOf(h); for (auto &a : devs) { Dev *d = a.load(std::memory_order_acquire); if (d && d->key == k) return d; } return nullptr; }

/* ---- which objects overlap ---- */
static bool fixedDepth(VkFormat f) { return f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_X8_D24_UNORM_PACK32 || f == VK_FORMAT_D16_UNORM_S8_UINT || f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT; }
static bool riskyPair(const Img &a, const Img &b) {
  if (a.linear && b.linear) return false;
  if (a.linear != b.linear) return optBuf;
  return (fixedDepth(a.fmt) || fixedDepth(b.fmt)) && (a.fmt != b.fmt || a.samples != b.samples);
}
template <class A, class B> static bool overlap(const A &a, const B &b) { return a.lo < b.hi && b.lo < a.hi; }
static void makeFill(Dev *d) {
  if (d->fill || optNoFill) return;
  VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; ci.size = optSize; ci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VkBuffer b; if (d->CreateBuffer(d->h, &ci, nullptr, &b)) return;
  VkMemoryRequirements r; d->GetBufferMemoryRequirements(d->h, b, &r);
  VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, r.size, ~0u};
  for (uint32_t t = 0; t < d->mp.memoryTypeCount; t++) if ((r.memoryTypeBits >> t & 1) && (d->mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) { ai.memoryTypeIndex = t; break; }
  VkDeviceMemory m;
  if (ai.memoryTypeIndex == ~0u || d->AllocateMemory(d->h, &ai, nullptr, &m)) { d->DestroyBuffer(d->h, b, nullptr); return; }
  if (d->BindBufferMemory(d->h, b, m, 0)) { d->DestroyBuffer(d->h, b, nullptr); d->FreeMemory(d->h, m, nullptr); return; }
  d->fillMem = m; d->fill = b;
}
static void mark(Dev *d, Img &i) { if (!i.risk) { i.risk = true; makeFill(d); d->peakImg = std::max<long>(d->peakImg, ++d->riskImg); } }
static void mark(Dev *d, Buf &b) { if (!b.risk) { b.risk = true; makeFill(d); d->peakBuf = std::max<long>(d->peakBuf, ++d->riskBuf); } }
static void bindImg(Dev *d, VkImage h, VkDeviceMemory m, VkDeviceSize off) {
  if (!m) return;
  Lock l(d->mu); auto it = d->imgs.find(h); if (it == d->imgs.end() || !it->second.track) return;
  VkMemoryRequirements r; d->GetImageMemoryRequirements(d->h, h, &r);
  Img &i = it->second; i.mem = m; i.lo = off; i.hi = off + r.size; Mem &M = d->mems[m];
  for (VkImage o : M.imgs) { Img &j = d->imgs[o]; if (overlap(i, j) && riskyPair(i, j)) { mark(d, i); mark(d, j); } }
  if (optBuf && !i.linear) for (VkBuffer o : M.bufs) { Buf &b = d->bufs[o]; if (overlap(i, b)) { mark(d, i); mark(d, b); } }
  M.imgs.push_back(h);
}
static void bindBuf(Dev *d, VkBuffer h, VkDeviceMemory m, VkDeviceSize off) {
  if (!m || !optBuf) return;
  Lock l(d->mu); auto it = d->bufs.find(h); if (it == d->bufs.end()) return;
  Buf &b = it->second; b.mem = m; b.lo = off; b.hi = off + b.size; Mem &M = d->mems[m];
  for (VkImage o : M.imgs) { Img &i = d->imgs[o]; if (!i.linear && overlap(i, b)) { mark(d, i); mark(d, b); } }
  M.bufs.push_back(h);
}
template <class T> static void drop(std::vector<T> &v, T x) { auto i = std::find(v.begin(), v.end(), x); if (i != v.end()) { *i = v.back(); v.pop_back(); } }

/* ---- command buffer state and the fill ---- */
static bool risky(Dev *d) { return d->riskImg.load(std::memory_order_acquire) > 0; }
/* State for a command buffer; make=true only where we know we are outside a render pass. */
static Cmd *cmd(Dev *d, VkCommandBuffer c, bool make) {
  Lock l(d->mu); auto it = d->cmds.find(c); if (it != d->cmds.end()) return &it->second;
  if (!make) return nullptr;
  d->haveCmds = true; return &d->cmds[c];
}
static void work(Dev *d, VkCommandBuffer c, bool image) { if (!d->haveCmds.load(std::memory_order_relaxed)) return; if (Cmd *s = cmd(d, c, false)) { s->any = true; s->img |= image; } }
static void pass(Dev *d, VkCommandBuffer c, bool in) { if (!d->haveCmds.load(std::memory_order_relaxed)) return; if (Cmd *s = cmd(d, c, false)) { s->pass = in; s->any = s->img = true; } }
static void flush(Dev *d, VkCommandBuffer c, Cmd *s, std::atomic<long> &n) {
  n++; s->any = s->img = false;
  if (!d->fill) return;
  const VkAccessFlags all = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, all, all};
  d->CmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
  d->CmdFillBuffer(c, d->fill, 0, optSize, 0);
  d->CmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
}
static bool imgRisk(Dev *d, VkImage i) { Lock l(d->mu); auto it = d->imgs.find(i); return it != d->imgs.end() && it->second.risk; }
static bool bufRisk(Dev *d, VkBuffer b) { if (!d->riskBuf.load()) return false; Lock l(d->mu); auto it = d->bufs.find(b); return it != d->bufs.end() && it->second.risk; }
static void toImage(Dev *d, VkCommandBuffer c) { Cmd *s = cmd(d, c, true); if (s->any && !s->pass) flush(d, c, s, d->nImg); }
static void toBuffer(Dev *d, VkCommandBuffer c, bool outside) { Cmd *s = cmd(d, c, outside); if (s && s->img && !s->pass) flush(d, c, s, d->nBuf); }
template <class I, class B> static void barrier(Dev *d, VkCommandBuffer c, uint32_t nm, uint32_t nb, const B *b, uint32_t ni, const I *im) {
  if (!risky(d)) return;
  for (uint32_t i = 0; i < ni; i++) if (im[i].oldLayout == VK_IMAGE_LAYOUT_UNDEFINED && im[i].newLayout != VK_IMAGE_LAYOUT_UNDEFINED && imgRisk(d, im[i].image)) return toImage(d, c);
  if (!d->riskBuf.load()) return;
  bool t = nm > 0; for (uint32_t i = 0; i < nb && !t; i++) t = bufRisk(d, b[i].buffer);
  if (t) toBuffer(d, c, false);
}
static void transferBuf(Dev *d, VkCommandBuffer c, VkBuffer a, VkBuffer b) { if (risky(d) && (bufRisk(d, a) || (b && bufRisk(d, b)))) toBuffer(d, c, true); }
static void beginPass(Dev *d, VkCommandBuffer c, const VkRenderPassBeginInfo *bi) {
  if (!risky(d)) return;
  const VkRenderPassAttachmentBeginInfo *im = nullptr;
  for (auto *p = (const VkBaseInStructure *)bi->pNext; p; p = p->pNext) if (p->sType == VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO) im = (const VkRenderPassAttachmentBeginInfo *)p;
  bool hit = false;
  { Lock l(d->mu); auto rp = d->passes.find(bi->renderPass);
    if (rp != d->passes.end()) { auto fb = d->fbs.find(bi->framebuffer);
      for (uint32_t a : rp->second) {
        VkImageView v = im && im->attachmentCount ? (a < im->attachmentCount ? im->pAttachments[a] : VK_NULL_HANDLE) : fb != d->fbs.end() && a < fb->second.views.size() ? fb->second.views[a] : VK_NULL_HANDLE;
        auto vi = d->views.find(v); if (vi == d->views.end()) continue;
        auto ii = d->imgs.find(vi->second.img); if (ii != d->imgs.end() && ii->second.risk) { hit = true; break; } } } }
  if (hit) toImage(d, c);
}

/* ---- resolves through views of another format ---- */
static std::unique_ptr<Like> likeOf(const VkImageCreateInfo *ci) {
  if (!optResolve || !(ci->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) || !(ci->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || ci->tiling != VK_IMAGE_TILING_OPTIMAL) return nullptr;
  if (ci->flags & (VK_IMAGE_CREATE_DISJOINT_BIT | VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT | VK_IMAGE_CREATE_PROTECTED_BIT)) return nullptr;
  std::unique_ptr<Like> l(new Like()); l->ci = *ci; l->ci.pNext = nullptr;
  for (auto *b = (const VkBaseInStructure *)ci->pNext; b; b = b->pNext) {
    if (b->sType != VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) return nullptr;
    auto *f = (const VkImageFormatListCreateInfo *)b; l->list = true; l->fmts.assign(f->pViewFormats, f->pViewFormats + f->viewFormatCount); }
  if (ci->sharingMode == VK_SHARING_MODE_CONCURRENT) l->fam.assign(ci->pQueueFamilyIndices, ci->pQueueFamilyIndices + ci->queueFamilyIndexCount);
  l->ci.pQueueFamilyIndices = l->fam.data(); return l; }
/* The image of format f on i's memory, or null if the driver would lay it out differently. Called with mu held, like the next two. */
static VkImage twinImage(Dev *d, VkImage h, Img &i, VkFormat f) {
  Like &l = *i.like; auto it = l.twins.find(f); if (it != l.twins.end()) return it->second;
  VkImage &t = l.twins[f]; t = VK_NULL_HANDLE; if (!i.mem) { l.twins.erase(f); return VK_NULL_HANDLE; }
  VkImageCreateInfo ci = l.ci; ci.format = f; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImageFormatListCreateInfo fl = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, nullptr, (uint32_t)l.fmts.size(), l.fmts.data()}; if (l.list) ci.pNext = &fl;
  VkImage n; if (d->CreateImage(d->h, &ci, nullptr, &n)) return VK_NULL_HANDLE;
  VkMemoryRequirements a, b; d->GetImageMemoryRequirements(d->h, h, &a); d->GetImageMemoryRequirements(d->h, n, &b);
  if (a.size != b.size || a.alignment != b.alignment || a.memoryTypeBits != b.memoryTypeBits || d->BindImageMemory(d->h, n, i.mem, i.lo)) { d->DestroyImage(d->h, n, nullptr); return VK_NULL_HANDLE; }
  d->nTwin++; return t = n; }
static VkImageView twinView(Dev *d, VkImageView v) {
  auto it = d->views.find(v); if (it == d->views.end() || !it->second.ci) return v;
  View &w = it->second; if (w.tried) return w.twin ? w.twin : v;
  auto im = d->imgs.find(w.img); if (im == d->imgs.end() || !im->second.like) return v;
  w.tried = true; VkImageViewCreateInfo ci = *w.ci; ci.image = twinImage(d, w.img, im->second, ci.format); if (!ci.image) return v;
  VkImageViewUsageCreateInfo u = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, nullptr, w.usage}; if (w.usage) ci.pNext = &u;
  if (d->CreateImageView(d->h, &ci, nullptr, &w.twin)) w.twin = VK_NULL_HANDLE;
  return w.twin ? w.twin : v; }
/* Attachments of a framebuffer. Only a mix of multisampled and single-sample images can resolve. True if a view was replaced. */
static bool twinViews(Dev *d, uint32_t n, const VkImageView *v, std::vector<VkImageView> &o) {
  if (!n || !d->nOther.load(std::memory_order_acquire)) return false;
  Lock l(d->mu); bool one = false, many = false, other = false, hit = false;
  for (uint32_t k = 0; k < n; k++) { auto it = d->views.find(v[k]); if (it == d->views.end()) { one = true; continue; } /* a swapchain image */
    other |= !!it->second.ci; auto im = d->imgs.find(it->second.img); if (im == d->imgs.end() || im->second.samples == VK_SAMPLE_COUNT_1_BIT) one = true; else many = true; }
  if (!one || !many || !other) return false;
  o.assign(v, v + n); for (auto &x : o) { VkImageView t = twinView(d, x); hit |= t != x; x = t; }
  return hit; }
/* The begin info of an imageless framebuffer with replaced views. Chains with a structure we do not know are left alone. */
struct PassInfo { VkRenderPassBeginInfo bi; VkRenderPassAttachmentBeginInfo at; VkDeviceGroupRenderPassBeginInfo dg; VkRenderPassSampleLocationsBeginInfoEXT sl; std::vector<VkImageView> v; };
static const VkRenderPassBeginInfo *twinPass(Dev *d, const VkRenderPassBeginInfo *bi, PassInfo &p) {
  if (!bi->pNext || !d->nOther.load(std::memory_order_acquire)) return bi;
  p.bi = *bi; const void **tail = &p.bi.pNext; bool hit = false;
  for (auto *b = (const VkBaseInStructure *)bi->pNext; b; b = b->pNext) {
#define COPY(m, T) { p.m = *(const T *)b; *tail = &p.m; tail = &p.m.pNext; }
    if (b->sType == VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO) { COPY(at, VkRenderPassAttachmentBeginInfo) if (twinViews(d, p.at.attachmentCount, p.at.pAttachments, p.v)) { p.at.pAttachments = p.v.data(); hit = true; } }
    else if (b->sType == VK_STRUCTURE_TYPE_DEVICE_GROUP_RENDER_PASS_BEGIN_INFO) COPY(dg, VkDeviceGroupRenderPassBeginInfo)
    else if (b->sType == VK_STRUCTURE_TYPE_RENDER_PASS_SAMPLE_LOCATIONS_BEGIN_INFO_EXT) COPY(sl, VkRenderPassSampleLocationsBeginInfoEXT)
    else return bi;
#undef COPY
  }
  return hit ? &p.bi : bi; }
static const VkRenderingInfo *twinRendering(Dev *d, const VkRenderingInfo *r, VkRenderingInfo &o, std::vector<VkRenderingAttachmentInfo> &at) {
  if (!d->nOther.load(std::memory_order_acquire)) return r;
  bool res = false, hit = false; for (uint32_t k = 0; k < r->colorAttachmentCount; k++) res |= r->pColorAttachments[k].resolveMode && r->pColorAttachments[k].resolveImageView && r->pColorAttachments[k].imageView;
  if (!res) return r;
  at.assign(r->pColorAttachments, r->pColorAttachments + r->colorAttachmentCount); Lock l(d->mu);
  for (auto &a : at) if (a.resolveMode && a.resolveImageView && a.imageView) { VkImageView x = twinView(d, a.imageView), y = twinView(d, a.resolveImageView); hit |= x != a.imageView || y != a.resolveImageView; a.imageView = x; a.resolveImageView = y; }
  if (!hit) return r;
  o = *r; o.pColorAttachments = at.data(); return &o; }

/* ---- wrapped functions ---- */
#define W(r, n) static VKAPI_ATTR r VKAPI_CALL w##n
#define A const VkAllocationCallbacks *ac
W(VkResult, CreateImage)(VkDevice h, const VkImageCreateInfo *ci, A, VkImage *o) { Dev *d = dev(h); VkResult r = d->CreateImage(h, ci, ac, o); if (r == VK_SUCCESS) { Lock l(d->mu); d->imgs[*o] = {ci->format, ci->samples, ci->tiling == VK_IMAGE_TILING_LINEAR, !(ci->flags & (VK_IMAGE_CREATE_DISJOINT_BIT | VK_IMAGE_CREATE_SPARSE_BINDING_BIT)), false, VK_NULL_HANDLE, 0, 0, likeOf(ci)}; } return r; }
W(void, DestroyImage)(VkDevice h, VkImage i, A) { Dev *d = dev(h); std::unique_ptr<Like> like; { Lock l(d->mu); auto it = d->imgs.find(i); if (it != d->imgs.end()) { if (it->second.risk) d->riskImg--; auto m = d->mems.find(it->second.mem); if (m != d->mems.end()) drop(m->second.imgs, i); like = std::move(it->second.like); d->imgs.erase(it); } } if (like) for (auto &t : like->twins) if (t.second) d->DestroyImage(h, t.second, nullptr); d->DestroyImage(h, i, ac); }
W(VkResult, CreateBuffer)(VkDevice h, const VkBufferCreateInfo *ci, A, VkBuffer *o) { Dev *d = dev(h); VkResult r = d->CreateBuffer(h, ci, ac, o); if (r == VK_SUCCESS && optBuf && !(ci->flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT)) { Lock l(d->mu); d->bufs[*o] = {ci->size, false, VK_NULL_HANDLE, 0, 0}; } return r; }
W(void, DestroyBuffer)(VkDevice h, VkBuffer b, A) { Dev *d = dev(h); { Lock l(d->mu); auto it = d->bufs.find(b); if (it != d->bufs.end()) { if (it->second.risk) d->riskBuf--; auto m = d->mems.find(it->second.mem); if (m != d->mems.end()) drop(m->second.bufs, b); d->bufs.erase(it); } } d->DestroyBuffer(h, b, ac); }
W(void, FreeMemory)(VkDevice h, VkDeviceMemory m, A) { Dev *d = dev(h); { Lock l(d->mu); if (d->nHost) { d->host.erase(m); d->nHost = (int)d->host.size(); } auto it = d->mems.find(m); if (it != d->mems.end()) { for (VkImage i : it->second.imgs) d->imgs[i].mem = VK_NULL_HANDLE; for (VkBuffer b : it->second.bufs) d->bufs[b].mem = VK_NULL_HANDLE; d->mems.erase(it); } } d->FreeMemory(h, m, ac); }
W(VkResult, BindImageMemory)(VkDevice h, VkImage i, VkDeviceMemory m, VkDeviceSize o) { Dev *d = dev(h); VkResult r = d->BindImageMemory(h, i, m, o); if (r == VK_SUCCESS) bindImg(d, i, m, o); return r; }
W(VkResult, BindImageMemory2)(VkDevice h, uint32_t n, const VkBindImageMemoryInfo *b) { Dev *d = dev(h); VkResult r = d->BindImageMemory2(h, n, b); if (r == VK_SUCCESS) for (uint32_t k = 0; k < n; k++) bindImg(d, b[k].image, b[k].memory, b[k].memoryOffset); return r; }
W(VkResult, BindBufferMemory)(VkDevice h, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { Dev *d = dev(h); VkResult r = d->BindBufferMemory(h, b, m, o); if (r == VK_SUCCESS) bindBuf(d, b, m, o); return r; }
W(VkResult, BindBufferMemory2)(VkDevice h, uint32_t n, const VkBindBufferMemoryInfo *b) { Dev *d = dev(h); VkResult r = d->BindBufferMemory2(h, n, b); if (r == VK_SUCCESS) for (uint32_t k = 0; k < n; k++) bindBuf(d, b[k].buffer, b[k].memory, b[k].memoryOffset); return r; }
W(VkResult, CreateImageView)(VkDevice h, const VkImageViewCreateInfo *ci, A, VkImageView *o) {
  Dev *d = dev(h); VkResult r = d->CreateImageView(h, ci, ac, o); if (r != VK_SUCCESS) return r;
  View v = {}; v.img = ci->image; Lock l(d->mu); auto im = d->imgs.find(ci->image);
  if (im != d->imgs.end() && im->second.like && ci->format != im->second.fmt && ci->subresourceRange.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) {
    bool ok = true;
    for (auto *b = (const VkBaseInStructure *)ci->pNext; b; b = b->pNext) if (b->sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO) v.usage = ((const VkImageViewUsageCreateInfo *)b)->usage; else ok = false;
    if (ok && (!v.usage || (v.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))) { v.ci.reset(new VkImageViewCreateInfo(*ci)); v.ci->pNext = nullptr; d->nOther++; } }
  d->views[*o] = std::move(v); return r; }
W(void, DestroyImageView)(VkDevice h, VkImageView v, A) { Dev *d = dev(h); VkImageView t = VK_NULL_HANDLE; { Lock l(d->mu); auto it = d->views.find(v); if (it != d->views.end()) { t = it->second.twin; if (it->second.ci) d->nOther--; d->views.erase(it); } } if (t) d->DestroyImageView(h, t, nullptr); d->DestroyImageView(h, v, ac); }
static bool undefStencil(const void *p) { for (auto *b = (const VkBaseInStructure *)p; b; b = b->pNext) if (b->sType == VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_STENCIL_LAYOUT) return ((const VkAttachmentDescriptionStencilLayout *)b)->stencilInitialLayout == VK_IMAGE_LAYOUT_UNDEFINED; return false; }
static bool undefStencil(const VkAttachmentDescription &) { return false; }
static bool undefStencil(const VkAttachmentDescription2 &a) { return undefStencil(a.pNext); }
template <class CI> static void notePass(Dev *d, const CI *ci, VkRenderPass p) { std::vector<uint32_t> v; for (uint32_t k = 0; k < ci->attachmentCount; k++) if (ci->pAttachments[k].initialLayout == VK_IMAGE_LAYOUT_UNDEFINED || undefStencil(ci->pAttachments[k])) v.push_back(k); Lock l(d->mu); d->passes[p] = std::move(v); }
W(VkResult, CreateRenderPass)(VkDevice h, const VkRenderPassCreateInfo *ci, A, VkRenderPass *o) { Dev *d = dev(h); VkResult r = d->CreateRenderPass(h, ci, ac, o); if (r == VK_SUCCESS) notePass(d, ci, *o); return r; }
W(VkResult, CreateRenderPass2)(VkDevice h, const VkRenderPassCreateInfo2 *ci, A, VkRenderPass *o) { Dev *d = dev(h); VkResult r = d->CreateRenderPass2(h, ci, ac, o); if (r == VK_SUCCESS) notePass(d, ci, *o); return r; }
W(void, DestroyRenderPass)(VkDevice h, VkRenderPass p, A) { Dev *d = dev(h); { Lock l(d->mu); d->passes.erase(p); } d->DestroyRenderPass(h, p, ac); }
W(VkResult, CreateFramebuffer)(VkDevice h, const VkFramebufferCreateInfo *ci, A, VkFramebuffer *o) {
  Dev *d = dev(h); VkFramebufferCreateInfo n = *ci; std::vector<VkImageView> tv; if (!(ci->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) && twinViews(d, ci->attachmentCount, ci->pAttachments, tv)) n.pAttachments = tv.data();
  VkResult r = d->CreateFramebuffer(h, &n, ac, o); if (r == VK_SUCCESS) { Fb f; if (!(ci->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) && ci->attachmentCount) f.views.assign(ci->pAttachments, ci->pAttachments + ci->attachmentCount); Lock l(d->mu); d->fbs[*o] = std::move(f); } return r; }
W(void, DestroyFramebuffer)(VkDevice h, VkFramebuffer f, A) { Dev *d = dev(h); { Lock l(d->mu); d->fbs.erase(f); } d->DestroyFramebuffer(h, f, ac); }
W(VkResult, BeginCommandBuffer)(VkCommandBuffer c, const VkCommandBufferBeginInfo *bi) {
  Dev *d = dev(c); bool k = risky(d);
  if (k || d->haveCmds.load()) { Lock l(d->mu); if (k) { Cmd &s = d->cmds[c]; s = Cmd(); s.pass = bi->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT; d->haveCmds = true; } else d->cmds.erase(c); }
  return d->BeginCommandBuffer(c, bi); }
W(void, FreeCommandBuffers)(VkDevice h, VkCommandPool p, uint32_t n, const VkCommandBuffer *c) { Dev *d = dev(h); if (d->haveCmds.load()) { Lock l(d->mu); for (uint32_t k = 0; k < n; k++) d->cmds.erase(c[k]); } d->FreeCommandBuffers(h, p, n, c); }
#define C VkCommandBuffer c
W(void, CmdPipelineBarrier)(C, VkPipelineStageFlags s, VkPipelineStageFlags t, VkDependencyFlags f, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i) { Dev *d = dev(c); barrier(d, c, nm, nb, b, ni, i); d->CmdPipelineBarrier(c, s, t, f, nm, m, nb, b, ni, i); }
W(void, CmdPipelineBarrier2)(C, const VkDependencyInfo *p) { Dev *d = dev(c); barrier(d, c, p->memoryBarrierCount, p->bufferMemoryBarrierCount, p->pBufferMemoryBarriers, p->imageMemoryBarrierCount, p->pImageMemoryBarriers); d->CmdPipelineBarrier2(c, p); }
W(void, CmdWaitEvents)(C, uint32_t n, const VkEvent *e, VkPipelineStageFlags s, VkPipelineStageFlags t, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i) { Dev *d = dev(c); barrier(d, c, nm, nb, b, ni, i); d->CmdWaitEvents(c, n, e, s, t, nm, m, nb, b, ni, i); }
W(void, CmdWaitEvents2)(C, uint32_t n, const VkEvent *e, const VkDependencyInfo *p) { Dev *d = dev(c); for (uint32_t k = 0; k < n; k++) barrier(d, c, p[k].memoryBarrierCount, p[k].bufferMemoryBarrierCount, p[k].pBufferMemoryBarriers, p[k].imageMemoryBarrierCount, p[k].pImageMemoryBarriers); d->CmdWaitEvents2(c, n, e, p); }
W(void, CmdBeginRenderPass)(C, const VkRenderPassBeginInfo *b, VkSubpassContents s) { Dev *d = dev(c); beginPass(d, c, b); pass(d, c, true); PassInfo p; d->CmdBeginRenderPass(c, twinPass(d, b, p), s); }
W(void, CmdBeginRenderPass2)(C, const VkRenderPassBeginInfo *b, const VkSubpassBeginInfo *s) { Dev *d = dev(c); beginPass(d, c, b); pass(d, c, true); PassInfo p; d->CmdBeginRenderPass2(c, twinPass(d, b, p), s); }
W(void, CmdEndRenderPass)(C) { Dev *d = dev(c); d->CmdEndRenderPass(c); pass(d, c, false); }
W(void, CmdEndRenderPass2)(C, const VkSubpassEndInfo *e) { Dev *d = dev(c); d->CmdEndRenderPass2(c, e); pass(d, c, false); }
W(void, CmdBeginRendering)(C, const VkRenderingInfo *r) { Dev *d = dev(c); pass(d, c, true); VkRenderingInfo n; std::vector<VkRenderingAttachmentInfo> at; d->CmdBeginRendering(c, twinRendering(d, r, n, at)); }
W(void, CmdEndRendering)(C) { Dev *d = dev(c); d->CmdEndRendering(c); pass(d, c, false); }
W(void, CmdDispatch)(C, uint32_t x, uint32_t y, uint32_t z) { Dev *d = dev(c); work(d, c, true); d->CmdDispatch(c, x, y, z); }
W(void, CmdDispatchIndirect)(C, VkBuffer b, VkDeviceSize o) { Dev *d = dev(c); work(d, c, true); d->CmdDispatchIndirect(c, b, o); }
W(void, CmdDispatchBase)(C, uint32_t a, uint32_t b, uint32_t e, uint32_t x, uint32_t y, uint32_t z) { Dev *d = dev(c); work(d, c, true); d->CmdDispatchBase(c, a, b, e, x, y, z); }
W(void, CmdCopyBuffer)(C, VkBuffer s, VkBuffer t, uint32_t n, const VkBufferCopy *r) { Dev *d = dev(c); transferBuf(d, c, s, t); work(d, c, false); d->CmdCopyBuffer(c, s, t, n, r); }
W(void, CmdCopyBuffer2)(C, const VkCopyBufferInfo2 *i) { Dev *d = dev(c); transferBuf(d, c, i->srcBuffer, i->dstBuffer); work(d, c, false); d->CmdCopyBuffer2(c, i); }
W(void, CmdFillBuffer)(C, VkBuffer b, VkDeviceSize o, VkDeviceSize s, uint32_t v) { Dev *d = dev(c); transferBuf(d, c, b, VK_NULL_HANDLE); work(d, c, false); d->CmdFillBuffer(c, b, o, s, v); }
W(void, CmdUpdateBuffer)(C, VkBuffer b, VkDeviceSize o, VkDeviceSize s, const void *v) { Dev *d = dev(c); transferBuf(d, c, b, VK_NULL_HANDLE); work(d, c, false); d->CmdUpdateBuffer(c, b, o, s, v); }
W(void, CmdCopyQueryPoolResults)(C, VkQueryPool q, uint32_t f, uint32_t n, VkBuffer b, VkDeviceSize o, VkDeviceSize s, VkQueryResultFlags g) { Dev *d = dev(c); transferBuf(d, c, b, VK_NULL_HANDLE); work(d, c, false); d->CmdCopyQueryPoolResults(c, q, f, n, b, o, s, g); }
W(void, CmdCopyBufferToImage)(C, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) { Dev *d = dev(c); transferBuf(d, c, b, VK_NULL_HANDLE); work(d, c, true); d->CmdCopyBufferToImage(c, b, i, l, n, r); }
W(void, CmdCopyBufferToImage2)(C, const VkCopyBufferToImageInfo2 *i) { Dev *d = dev(c); transferBuf(d, c, i->srcBuffer, VK_NULL_HANDLE); work(d, c, true); d->CmdCopyBufferToImage2(c, i); }
W(void, CmdCopyImageToBuffer)(C, VkImage i, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *r) { Dev *d = dev(c); transferBuf(d, c, b, VK_NULL_HANDLE); work(d, c, true); d->CmdCopyImageToBuffer(c, i, l, b, n, r); }
W(void, CmdCopyImageToBuffer2)(C, const VkCopyImageToBufferInfo2 *i) { Dev *d = dev(c); transferBuf(d, c, i->dstBuffer, VK_NULL_HANDLE); work(d, c, true); d->CmdCopyImageToBuffer2(c, i); }
W(void, CmdCopyImage)(C, VkImage s, VkImageLayout sl, VkImage t, VkImageLayout tl, uint32_t n, const VkImageCopy *r) { Dev *d = dev(c); work(d, c, true); d->CmdCopyImage(c, s, sl, t, tl, n, r); }
W(void, CmdCopyImage2)(C, const VkCopyImageInfo2 *i) { Dev *d = dev(c); work(d, c, true); d->CmdCopyImage2(c, i); }
W(void, CmdBlitImage)(C, VkImage s, VkImageLayout sl, VkImage t, VkImageLayout tl, uint32_t n, const VkImageBlit *r, VkFilter f) { Dev *d = dev(c); work(d, c, true); d->CmdBlitImage(c, s, sl, t, tl, n, r, f); }
W(void, CmdBlitImage2)(C, const VkBlitImageInfo2 *i) { Dev *d = dev(c); work(d, c, true); d->CmdBlitImage2(c, i); }
W(void, CmdResolveImage)(C, VkImage s, VkImageLayout sl, VkImage t, VkImageLayout tl, uint32_t n, const VkImageResolve *r) { Dev *d = dev(c); work(d, c, true); d->CmdResolveImage(c, s, sl, t, tl, n, r); }
W(void, CmdResolveImage2)(C, const VkResolveImageInfo2 *i) { Dev *d = dev(c); work(d, c, true); d->CmdResolveImage2(c, i); }
W(void, CmdClearColorImage)(C, VkImage i, VkImageLayout l, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *r) { Dev *d = dev(c); work(d, c, true); d->CmdClearColorImage(c, i, l, v, n, r); }
W(void, CmdClearDepthStencilImage)(C, VkImage i, VkImageLayout l, const VkClearDepthStencilValue *v, uint32_t n, const VkImageSubresourceRange *r) { Dev *d = dev(c); work(d, c, true); d->CmdClearDepthStencilImage(c, i, l, v, n, r); }
W(void, CmdExecuteCommands)(C, uint32_t n, const VkCommandBuffer *b) { Dev *d = dev(c); work(d, c, true); d->CmdExecuteCommands(c, n, b); }
W(void, DestroyDevice)(VkDevice h, A) {
  if (!h) return;
  Dev *d = dev(h);
  if (optStats) fprintf(stderr, "aliasfix: risky images %ld, risky buffers %ld (peak), fills: %ld before an image, %ld before a buffer%s; second images for resolves: %ld\n", d->peakImg, d->peakBuf, d->nImg.load(), d->nBuf.load(), optNoFill ? " (disabled)" : "", d->nTwin);
  if (d->fill) { d->DestroyBuffer(h, d->fill, nullptr); d->FreeMemory(h, d->fillMem, nullptr); }
  for (auto &a : devs) if (a.load() == d) a = nullptr;
  if (d->nvmap >= 0) close(d->nvmap);
  d->DestroyDevice(h, ac); delete d; }

/* ---- dma-buf properties ---- */
struct NvmapParams { uint8_t contig; uint32_t import_id, handle, heap_number, access_flags; uint64_t heap, align, coherency, size; }; /* struct nvmap_handle_parameters */
static_assert(sizeof(NvmapParams) == 56, "must match the kernel");
#define NVMAP_PARAMETERS _IOR('N', 27, NvmapParams)
static VKAPI_ATTR VkResult VKAPI_CALL wGetMemoryFdPropertiesKHR(VkDevice h, VkExternalMemoryHandleTypeFlagBits type, int fd, VkMemoryFdPropertiesKHR *o) {
  Dev *d = dev(h); if (type != VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) return d->GetMemoryFdPropertiesKHR(h, type, fd, o);
  NvmapParams p = {}; p.handle = (uint32_t)fd; int r; o->memoryTypeBits = 0;
  do r = d->nvmap < 0 ? -1 : ioctl(d->nvmap, NVMAP_PARAMETERS, &p); while (r < 0 && d->nvmap >= 0 && errno == EINTR);
  if (r < 0) return d->nvmap >= 0 && errno == ENODEV ? VK_ERROR_INVALID_EXTERNAL_HANDLE : VK_ERROR_UNKNOWN; /* ENODEV: not an nvmap buffer, the driver cannot import it */
  bool cached = (p.coherency & 3) >= 2; /* 0 uncached, 1 write-combined, 2 inner cacheable, 3 cacheable: stays so after an import, so not coherent */
  for (uint32_t i = 0; i < d->mp.memoryTypeCount; i++) { VkMemoryPropertyFlags f = d->mp.memoryTypes[i].propertyFlags;
    if (!(f & VK_MEMORY_PROPERTY_PROTECTED_BIT) && !(cached && (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))) o->memoryTypeBits |= 1u << i; }
  return VK_SUCCESS; }

/* ---- memory imported from a host pointer ---- */
/* Write the CPU's cached copy of a range to memory and drop it. Serves both directions: user space has no "drop only" instruction. */
static void cleanCache(char *p, VkDeviceSize n) {
#ifdef __aarch64__
  uint64_t ctr; __asm__("mrs %0, ctr_el0" : "=r"(ctr)); uintptr_t line = 4u << (ctr >> 16 & 15), a = (uintptr_t)p & ~(line - 1), e = (uintptr_t)p + n;
  __asm__ volatile("dsb ish" ::: "memory"); for (; a < e; a += line) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory"); __asm__ volatile("dsb sy" ::: "memory");
#endif
}
static VKAPI_ATTR VkResult VKAPI_CALL wGetMemoryHostPointerPropertiesEXT(VkDevice h, VkExternalMemoryHandleTypeFlagBits type, const void *p, VkMemoryHostPointerPropertiesEXT *o) {
  Dev *d = dev(h); VkResult r = d->GetMemoryHostPointerPropertiesEXT(h, type, p, o); if (r) return r;
  for (uint32_t i = 0; i < d->mp.memoryTypeCount; i++) if (d->mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) o->memoryTypeBits &= ~(1u << i);
  return r; }
static VKAPI_ATTR VkResult VKAPI_CALL wAllocateMemory(VkDevice h, const VkMemoryAllocateInfo *ai, A, VkDeviceMemory *m) {
  Dev *d = dev(h); VkResult r = d->AllocateMemory(h, ai, ac, m); if (r) return r;
  for (auto *b = (const VkBaseInStructure *)ai->pNext; b; b = b->pNext) if (b->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT) { auto *i = (const VkImportMemoryHostPointerInfoEXT *)b;
    if (!i->handleType || !i->pHostPointer) continue;
    Lock l(d->mu); d->host[*m] = {(char *)i->pHostPointer, ai->allocationSize}; d->nHost = (int)d->host.size(); }
  return r; }
static void cleanRanges(Dev *d, uint32_t n, const VkMappedMemoryRange *r) { if (!d->nHost) return;
  for (uint32_t i = 0; i < n; i++) { std::pair<char *, VkDeviceSize> m; { Lock l(d->mu); auto it = d->host.find(r[i].memory); if (it == d->host.end()) continue; m = it->second; }
    if (r[i].offset < m.second) cleanCache(m.first + r[i].offset, std::min(r[i].size, m.second - r[i].offset)); } }
static VKAPI_ATTR VkResult VKAPI_CALL wFlushMappedMemoryRanges(VkDevice h, uint32_t n, const VkMappedMemoryRange *r) { Dev *d = dev(h); cleanRanges(d, n, r); return d->FlushMappedMemoryRanges(h, n, r); }
static VKAPI_ATTR VkResult VKAPI_CALL wInvalidateMappedMemoryRanges(VkDevice h, uint32_t n, const VkMappedMemoryRange *r) { Dev *d = dev(h); cleanRanges(d, n, r); return d->InvalidateMappedMemoryRanges(h, n, r); }

/* ---- loader interface ---- */
template <class T> static T *link(const void *p, VkStructureType t) { for (auto *b = (VkBaseOutStructure *)p; b; b = b->pNext) if (b->sType == t && ((T *)b)->function == VK_LAYER_LINK_INFO) return (T *)b; return nullptr; }
W(VkResult, CreateInstance)(const VkInstanceCreateInfo *ci, A, VkInstance *o) {
  auto *l = link<VkLayerInstanceCreateInfo>(ci->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO); if (!l) return VK_ERROR_INITIALIZATION_FAILED;
  PFN_vkGetInstanceProcAddr g = l->u.pLayerInfo->pfnNextGetInstanceProcAddr; l->u.pLayerInfo = l->u.pLayerInfo->pNext;
  bool set = !optWipe && !getenv(WIPE_ENV); if (set) setenv(WIPE_ENV, "0", 0); /* read by the driver while it creates the instance */
  VkResult r = ((PFN_vkCreateInstance)g(VK_NULL_HANDLE, "vkCreateInstance"))(ci, ac, o);
  if (set) unsetenv(WIPE_ENV); /* child processes may run without this layer */
  if (r == VK_SUCCESS) { Lock k(gMu); insts.push_back({keyOf(*o), *o, g}); }
  return r; }
static Inst inst(const void *h) { Lock k(gMu); for (auto &i : insts) if (i.key == keyOf(h)) return i; return {}; }
W(void, DestroyInstance)(VkInstance h, A) { if (!h) return; Inst i = inst(h); { Lock k(gMu); insts.erase(std::remove_if(insts.begin(), insts.end(), [&](Inst &x) { return x.key == i.key; }), insts.end()); } ((PFN_vkDestroyInstance)i.gipa(h, "vkDestroyInstance"))(h, ac); }
struct Pass { void *key; PFN_vkGetDeviceProcAddr gdpa; }; static std::vector<Pass> passthru; /* devices we do not touch */
W(VkResult, CreateDevice)(VkPhysicalDevice pd, const VkDeviceCreateInfo *ci, A, VkDevice *o) {
  auto *l = link<VkLayerDeviceCreateInfo>(ci->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO); if (!l) return VK_ERROR_INITIALIZATION_FAILED;
  PFN_vkGetInstanceProcAddr g = l->u.pLayerInfo->pfnNextGetInstanceProcAddr; PFN_vkGetDeviceProcAddr gd = l->u.pLayerInfo->pfnNextGetDeviceProcAddr; l->u.pLayerInfo = l->u.pLayerInfo->pNext;
  /* Loaders before 1.3.277 (Ubuntu 24.04 has 1.3.275) can hand a device group's list down with the program's own handles in it, which crashes
   * the driver. The list must contain pd, so a list of one is pd. */
  VkDeviceGroupDeviceCreateInfo grp; VkBaseOutStructure *prev = nullptr, *old = nullptr;
  for (auto *p = (VkBaseOutStructure *)ci; p->pNext; p = p->pNext) if (p->pNext->sType == VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO) {
    grp = *(VkDeviceGroupDeviceCreateInfo *)p->pNext;
    if (grp.physicalDeviceCount == 1 && grp.pPhysicalDevices && *grp.pPhysicalDevices != pd) { prev = p; old = p->pNext; grp.pPhysicalDevices = &pd; p->pNext = (VkBaseOutStructure *)&grp; }
    break; }
  VkInstance in = inst(pd).h; VkResult r = ((PFN_vkCreateDevice)g(in, "vkCreateDevice"))(pd, ci, ac, o); if (prev) prev->pNext = old; if (r != VK_SUCCESS) return r;
  VkPhysicalDeviceProperties pp; ((PFN_vkGetPhysicalDeviceProperties)g(in, "vkGetPhysicalDeviceProperties"))(pd, &pp);
  bool on = optAny || (pp.vendorID == 0x10de && pp.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
  std::atomic<Dev *> *slot = nullptr; Lock k(gMu); void *key = keyOf(*o);
  passthru.erase(std::remove_if(passthru.begin(), passthru.end(), [&](Pass &p) { return p.key == key; }), passthru.end());
  if (on) for (auto &a : devs) if (!a.load()) { slot = &a; break; }
  if (!slot) { passthru.push_back({key, gd}); return r; }
  Dev *d = new Dev(); d->key = key; d->h = *o; d->gdpa = gd;
  ((PFN_vkGetPhysicalDeviceMemoryProperties)g(in, "vkGetPhysicalDeviceMemoryProperties"))(pd, &d->mp);
#define X(n) d->n = (PFN_vk##n)gd(*o, "vk" #n);
#define K(n) X(n) if (!d->n) d->n = (PFN_vk##n)gd(*o, "vk" #n "KHR");
  FUNCS(X, K) X(GetImageMemoryRequirements) X(GetBufferMemoryRequirements) X(AllocateMemory) X(GetMemoryFdPropertiesKHR) \
  X(GetMemoryHostPointerPropertiesEXT) X(FlushMappedMemoryRanges) X(InvalidateMappedMemoryRanges)
#undef X
#undef K
  for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) if (!optAny && !strcmp(ci->ppEnabledExtensionNames[i], "VK_KHR_external_memory_fd")) { d->nvmap = open("/dev/nvmap", O_RDWR | O_CLOEXEC); break; } /* now: the program may enter a sandbox later */
  slot->store(d, std::memory_order_release); return r; }
static PFN_vkVoidFunction wrapper(const char *n) {
#define X(f) if (!strcmp(n, "vk" #f)) return (PFN_vkVoidFunction)w##f;
#define K(f) X(f) if (!strcmp(n, "vk" #f "KHR")) return (PFN_vkVoidFunction)w##f;
  FUNCS(X, K)
#undef X
#undef K
#define X(f) if (!strcmp(n, "vk" #f)) return (PFN_vkVoidFunction)w##f;
  if (!optAny) { X(GetMemoryFdPropertiesKHR) X(GetMemoryHostPointerPropertiesEXT) X(AllocateMemory) X(FlushMappedMemoryRanges) X(InvalidateMappedMemoryRanges) }
#undef X
  return nullptr; }
EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL aliasfix_GetDeviceProcAddr(VkDevice h, const char *n) {
  if (!strcmp(n, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)aliasfix_GetDeviceProcAddr;
  Dev *d = dev(h);
  if (!d) { Lock k(gMu); for (auto &p : passthru) if (p.key == keyOf(h)) return p.gdpa(h, n); return nullptr; }
  PFN_vkVoidFunction next = d->gdpa(h, n); if (!next) return nullptr;
  PFN_vkVoidFunction w = wrapper(n); return w ? w : next; }
EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL aliasfix_GetInstanceProcAddr(VkInstance h, const char *n) {
  if (!strcmp(n, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)aliasfix_GetInstanceProcAddr;
  if (!strcmp(n, "vkCreateInstance")) return (PFN_vkVoidFunction)wCreateInstance;
  if (!strcmp(n, "vkDestroyInstance")) return (PFN_vkVoidFunction)wDestroyInstance;
  if (!strcmp(n, "vkCreateDevice")) return (PFN_vkVoidFunction)wCreateDevice;
  if (!strcmp(n, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)aliasfix_GetDeviceProcAddr;
  if (!h) return nullptr;
  Inst i = inst(h); return i.gipa ? i.gipa(h, n) : nullptr; }
EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *p) {
  if (p->loaderLayerInterfaceVersion < 2) return VK_ERROR_INITIALIZATION_FAILED;
  p->loaderLayerInterfaceVersion = 2; p->pfnGetInstanceProcAddr = aliasfix_GetInstanceProcAddr; p->pfnGetDeviceProcAddr = aliasfix_GetDeviceProcAddr; p->pfnGetPhysicalDeviceProcAddr = nullptr; return VK_SUCCESS; }
