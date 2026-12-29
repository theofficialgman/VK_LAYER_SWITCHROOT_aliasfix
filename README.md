# VK_LAYER_SWITCHROOT_aliasfix

A Vulkan layer that works around rendering and memory bugs of NVIDIA's L4T drivers on the Nintendo Switch (Tegra X1), and one bug of the Vulkan
loader.

It is made for L4T 36.5.2 (driver 540.5.0) and also tested with 35.7. It doesn't change the driver's files or its code in memory: it works between
the program and the driver, with ordinary Vulkan calls, one driver option in the environment, and `/dev/nvmap` for questions about dma-bufs. So it
needs no patched driver.

It also adds [`VK_EXT_map_memory_placed`](#vk_ext_map_memory_placed), which Wine needs for 32-bit programs.

## What it corrects

| Bug | Effect without the layer | What the layer does |
|---|---|---|
| Stale data when images of different formats, or an image and a buffer, share memory | Wrong pixels | Fills 256 KiB of unrelated memory before such memory is reused, about 25 us |
| Multisample resolves at the end of a render pass or dynamic rendering use the images' formats, not the views' | Wrong colours, for example edges that are too dark with an sRGB view of a UNORM image, or red and blue swapped | Gives the driver a view of a second image that has the view's format and shares the memory |
| `VK_EXT_external_memory_host` offers coherent memory, which this GPU can't provide for a program's own memory; flushing and invalidating it do nothing | Old data | Offers only the type that is not coherent, and cleans the CPU's cache in `vkFlushMappedMemoryRanges` and `vkInvalidateMappedMemoryRanges` |
| `vkGetMemoryFdPropertiesKHR` for dma-bufs: 36.5.2 takes the file descriptor's number for one of its own handles, 35.7 sets a memory type that doesn't exist | The query fails or describes another object | Asks nvmap how the buffer is cached, and answers itself |
| Vulkan loaders before 1.3.277 (Ubuntu 24.04 has 1.3.275) can pass on wrong handles in `VkDeviceGroupDeviceCreateInfo` when a layer is active | Crash in `vkCreateDevice` | Puts the right handle back |

It also **switches off the driver's image wipe**. Since L4T 32.4.2 the driver clears an image to zero every time a program discards its old contents,
which Vulkan doesn't ask for. That took 23 us for a 1080p image on 35.7, and 2.3 us without. The layer sets the driver option `__GL_0xbc1a2e=0` while
the driver starts. The wipe hides part of the stale data problem above, so don't switch it off without the layer.

The layer costs nothing measurable in programs that need none of this.

## VK_EXT_map_memory_placed

With this extension a program chooses the address where memory is mapped. Wine uses it for 32-bit Windows programs on a 64-bit system, whose memory
must be mapped below 4 GB. Without it Wine imports the program's own memory with `VK_EXT_external_memory_host`, but this GPU has no coherent memory of
that kind. DXVK asks for coherent memory, so Wine prints "Not found compatible memory type" and the program stops with a failed `vkMapMemory`.

- The layer offers the extension if the driver has `VK_KHR_map_memory2` and `VK_KHR_external_memory_fd`, as 36.5.2 has, and not the extension itself.
- It has the features `memoryMapPlaced` and `memoryUnmapReserve`, not `memoryMapRangePlaced`: a placed map covers the whole allocation. Addresses
  must be multiples of 4096.
- On devices that enable the extension the layer maps all memory itself, except a program's own memory: it gets the allocation's dma-buf from the
  driver and maps that. The memory is the same, as fast as through the driver's mapping, and coherent if its type is. Other devices are not affected.

## Install

Switchroot's L4T 36.5.2 packages include the layer, in `switch-r36-fixes`; `switch-flatpak-36-5` makes it available to Flatpak programs. It is an
implicit layer: programs load it by themselves.

To build it, install `g++` and `libvulkan-dev`, then:

    make
    sudo make install

Add `CROSS_COMPILE=aarch64-linux-gnu-` to build on another computer (`g++-aarch64-linux-gnu`; point `VULKAN_HEADERS=` to the Vulkan headers), and
`DESTDIR=` to install into a folder. The library goes to `/usr/lib/aarch64-linux-gnu`, the manifest to `/etc/vulkan/implicit_layer.d`. These are the
files of the `switch-r36-fixes` package, which `make install` overwrites.

## Options

| Variable | Effect |
|---|---|
| `DISABLE_ALIASFIX=1` | Switches the layer off for a program. The driver's wipe is then on again |
| `ALIASFIX_WIPE=1` | Leaves the driver's wipe on. A `__GL_0xbc1a2e` that is already set is respected too |
| `ALIASFIX_BUFFERS=0` | Ignores memory shared between images and buffers |
| `ALIASFIX_RESOLVE=0` | Leaves multisample resolves alone |
| `ALIASFIX_PLACED=0` | Doesn't offer `VK_EXT_map_memory_placed` |
| `ALIASFIX_KB=n` | Size of the fill, 256 by default |
| `ALIASFIX_STATS=1` | Prints what the layer did when the program closes its device |
| `ALIASFIX_DISABLE_FILL=1` | Finds shared memory, but doesn't fill. For testing |
| `ALIASFIX_ANY=1` | Also runs on other GPUs. For testing |

## Limits

- The fills don't cover sparse memory; one allocation imported twice; a buffer that is reused after only a render pass dependency and then used by a
  shader; objects that start to overlap after the command buffer was recorded.
- The resolve fix doesn't cover swapchain images, images with external memory or a DRM modifier, and sparse images. It was tested on 36.5.2 only.
- Programs without `DISPLAY` set still get the wipe, because the driver reads its options before the layer can change them. The results are correct,
  but discarding images is slow. Set `__GL_0xbc1a2e=0` for those programs, only with the layer on.
- Programs that insist on coherent memory for `VK_EXT_external_memory_host` have to copy instead. FFmpeg before 9.1 treats this memory as coherent
  whatever the driver says, so it gets wrong pixels when it copies pictures between the CPU and the GPU through Vulkan.
- `VK_EXT_map_memory_placed` was tested with `tests/placed`, and with small 32-bit Vulkan and Direct3D 11 programs (DXVK 2.6.2) in Proton 11.0-3 for
  arm64 with FEX, and in Wine 11.23 with Box64. Box64 keeps mappings below 4 GB itself, unless `BOX64_MMAP32=0`. It has not been tested with a game yet.
- No real program that shares memory between images has been run with the layer yet. One that puts a buffer over a whole image heap could get many
  fills.

## The stale data

`tests/alias4.c`, 132 pairs of formats, driver's wipe off:

| Wrong pixels | 32.3.1 | 35.7 |
|---|---|---|
| Without a fix | 67,877 | 66,514 |
| After filling 192 KiB of unrelated memory | 8,872 | 9,243 |
| After filling 256 KiB | 0 | 0 |

- Pairs of images that fail always have a fixed-point depth format (D16, D24 or D32S8) on at least one side. Images and buffers that share memory
  fail with colour formats too. Two images of the same format never failed.
- The likely cause is stale data in the GPU's 256 KiB L2 cache, judging by the size of the fill that cures it. Barriers don't clean it. It is not known
  whether the hardware or the driver is at fault.
- The layer keeps track of which images and buffers overlap, and only adds a fill where such memory is reused.

## Tests

On the Switch: `make && make tests && tests/test.sh`. This needs `gcc` and `glslang-tools` too. Every row except "control" must show 0 wrong.
It tests the build in this folder, not the installed one.

| Program in `tests/` | Checks |
|---|---|
| `alias4` | Memory shared between images, and between images and buffers |
| `fdprops` | `vkGetMemoryFdPropertiesKHR` for dma-bufs |
| `hostmem` | `VK_EXT_external_memory_host` |
| `placed` | `VK_EXT_map_memory_placed`: addresses, GPU copies both ways, reserved ranges, neighbouring pages, threads, leaks |
| `resolve` | Multisample resolves through views of another format |

[tests/results](tests/results) has results for 32.3.1, 35.7 and 36.5.2, made with an earlier version of `test.sh` at a fixed GPU clock of 768 MHz.
On 36.5.2 the layer also fixes these tests of the Vulkan conformance suite: 12 with device groups, 4 with dma-buf memory types, and 635 with resolves
(`image.mutable`).

## License

GNU General Public License, version 2 or (at your option) any later version, see [LICENSE](LICENSE).
