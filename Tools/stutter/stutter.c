/* stutter: the stutter harness. A headless libretro frontend that runs
 * the core on content (the gxgen corpus) and reports what shader and
 * pipeline work happened, where, and what retro_run cost.
 *
 *    stutter <core> <content> [options]
 *
 *    --backend vulkan|software|deko3d|gl|d3d11|d3d12  renderer (vulkan)
 *    --frames N                  retro_run calls at most (300)
 *    --new N                     stop once N new pictures were presented
 *    --boot N                    the first N runs are boot, reported apart (1)
 *    --budget MS                 a run over this is over budget (16.667)
 *    --system DIR, --save DIR    the frontend's directories (.)
 *    --opt key=value             a core option, any number of them
 *    --turn key=value            its value in every other 5 runs instead of
 *                                the --opt before it, any number of them
 *    --check                     hash each new picture (no timing then)
 *    --probe                     with --check: also give each new picture's
 *                                colour at the middle of its top and bottom
 *                                halves (a quarter and three quarters down)
 *    --pictures DIR              with --check: also write each new picture to
 *                                DIR, by corpus frame, as it is in memory
 *                                (4 bytes a pixel, no header)
 *    --allocs                    count the core's heap allocations after boot
 *                                (allocs.c), and report where they were made
 *    --state-out FILE            save a state after run --state-frame
 *    --state-in FILE             load this state after run --state-frame
 *    --state-frame N             where (the last boot run)
 *    --state-new N               or where the N-th new picture came
 *    --ram FILE                  write main RAM to FILE at the end
 *    --upscaler WxH              stand in for a temporal upscaler asking for
 *                                pictures of WxH (output twice that): with
 *                                --check, each picture's inputs are checked
 *                                and summed up ("upscaler ..." lines)
 *
 * With the stats core (make STATS=1), the counters
 * (Source/Core/VideoCommon/StutterStats.h) are read after boot and at the
 * end: "draw_*" kinds after boot are compiles and waits on the draw path.
 * Timing runs read nothing back from the GPU. One line per result, key and
 * value, for run.sh.
 *
 * C89. Linux: cc -O2 -I<core>/Externals/libretro-common/include
 *   -I<core>/Externals/Vulkan-Headers/include stutter.c allocs.c -ldl -lpthread
 * Windows (MSYS2 MINGW64): the same, without -ldl -lpthread. The Vulkan
 * loader is opened at run time. The deko3d renderer runs without its console
 * on a stand-in for the library (Tools/deko3d/mock.h), built in with
 * -DHAVE_DEKO3D (Tools/deko3d/pictures.sh). The OpenGL renderer draws into a
 * context of EGL's with no window, built in with -DHAVE_EGL and linked with
 * -lEGL, at the highest version the driver has, at the one STUTTER_GL_VERSION
 * names (3.3) or on OpenGL ES (es); with --check, the errors GL keeps of the
 * core's calls are counted and fail the run. The Direct3D 11 renderer draws
 * with a device made here, built in on Windows with -DHAVE_D3D11 and linked
 * with -ld3d11: on version 2 of the interface, or version 1 where
 * STUTTER_D3D11 is v1; where it is clear, the context is cleared after each
 * picture as a frontend that drew with it leaves it. The Direct3D 12 renderer
 * draws with a device and a queue made here, built in on Windows with
 * -DHAVE_D3D12 and linked with -ld3d12: on version 2 of the interface, the
 * picture read once its fence is reached, or on version 1 where STUTTER_D3D12
 * is v1. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200112L
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>
#endif

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <libretro.h>
#include <libretro_vulkan.h>

#include "allocs.h"

#ifdef HAVE_DEKO3D
#include <libretro_deko3d.h>
#include "mock.h"
#endif

#ifdef HAVE_EGL
#include <EGL/egl.h>
#endif

#ifdef HAVE_D3D11
#include <libretro_d3d11.h>
#endif

#ifdef HAVE_D3D12
#include <libretro_d3d12.h>
#endif

#define SYNC_COUNT 3
#define MAX_OPTS 64
#define MAX_STATS 64

/* Platform */

/* what a library's symbols are fetched as, then cast to their own type */
typedef void (*func_t)(void);

#ifdef _WIN32
static void *lib_open(const char *path) { return (void *)LoadLibraryA(path); }
static func_t lib_sym(void *lib, const char *name)
{
   return (func_t)GetProcAddress((HMODULE)lib, name);
}
static double now_ms(void)
{
   static LARGE_INTEGER freq;
   LARGE_INTEGER t;
   if (!freq.QuadPart)
      QueryPerformanceFrequency(&freq);
   QueryPerformanceCounter(&t);
   return (double)t.QuadPart * 1000.0 / (double)freq.QuadPart;
}
static CRITICAL_SECTION queue_lock;
static void lock_init(void) { InitializeCriticalSection(&queue_lock); }
static void lock_take(void) { EnterCriticalSection(&queue_lock); }
static void lock_give(void) { LeaveCriticalSection(&queue_lock); }
#define VULKAN_LIB "vulkan-1.dll"
#else
static void *lib_open(const char *path) { return dlopen(path, RTLD_NOW); }
static func_t lib_sym(void *lib, const char *name)
{
   /* dlsym's object pointer, as the function pointer it is */
   void *p = dlsym(lib, name);
   func_t f;
   memcpy(&f, &p, sizeof(f));
   return f;
}
static double now_ms(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock_init(void) {}
static void lock_take(void) { pthread_mutex_lock(&queue_lock); }
static void lock_give(void) { pthread_mutex_unlock(&queue_lock); }
#define VULKAN_LIB "libvulkan.so.1"
#endif

/* Settings */

static const char *backend = "vulkan";
static const char *sysdir = ".", *savedir = ".";
static const char *opt_key[MAX_OPTS], *opt_val[MAX_OPTS];
static const char *turn_val[MAX_OPTS]; /* --turn, or NULL */
static unsigned n_opts;
#define TURN_RUNS 5
static int is_turned;
static int check, probe;
static const char *picture_dir;

/* The frontend's state */

static struct retro_hw_render_callback hw;
static const struct retro_hw_render_context_negotiation_interface_vulkan *neg;
static struct retro_hw_render_interface_vulkan iface;
static const struct retro_vulkan_image *last_image;
static unsigned sync_index, frame_no, frames_new, frames_repeat, refresh_calls, bad_runs;
static int failed;

static PFN_vkGetInstanceProcAddr gipa;
static VkInstance inst;
static VkPhysicalDevice gpu;
static VkDevice dev;
static VkQueue queue;
static unsigned qfam;

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
   va_list ap;
   if (level < RETRO_LOG_ERROR)
      return;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

static void set_image(void *h, const struct retro_vulkan_image *image, uint32_t n,
      const VkSemaphore *sem, uint32_t src_queue_family)
{
   (void)h; (void)n; (void)sem; (void)src_queue_family;
   last_image = image;
}
static uint32_t get_sync_index(void *h) { (void)h; return sync_index; }
static uint32_t get_sync_index_mask(void *h) { (void)h; return (1u << SYNC_COUNT) - 1; }
static void set_command_buffers(void *h, uint32_t n, const VkCommandBuffer *c)
{
   (void)h; (void)n; (void)c;
}
static void wait_sync_index(void *h) { (void)h; }
/* one queue, taken in turns with the core, which submits from its GPU thread */
static void lock_queue(void *h) { (void)h; lock_take(); }
static void unlock_queue(void *h) { (void)h; lock_give(); }
static void set_signal_semaphore(void *h, VkSemaphore s) { (void)h; (void)s; }

/* Picture checks: the image copied out and hashed (FNV-1a, 64 bits). */

static unsigned long long hash_bytes(const unsigned char *p, size_t n)
{
   unsigned long long h = 14695981039346656037ULL;
   size_t i;
   for (i = 0; i < n; i++)
   {
      h ^= p[i];
      h *= 1099511628211ULL;
   }
   return h;
}

/* The corpus frame a picture is: the number gxgen draws over its top left
 * corner, 12 squares of 16x16 EFB pixels, white for a one, bit 0 first. */
static unsigned picture_corpus_frame(const unsigned char *px, unsigned w, unsigned h,
      size_t pitch)
{
   unsigned i, k = 0;
   for (i = 0; i < 12; i++)
   {
      const size_t x = ((size_t)i * 16 + 8) * w / 640, y = (size_t)8 * h / 528;
      const unsigned char *p = px + y * pitch + x * 4;
      if (p[0] + p[1] + p[2] > 3 * 128)
         k |= 1u << i;
   }
   return k;
}

#define VKFN(name) PFN_##name p_##name = (PFN_##name)vgdpa(dev, #name)

/* the picture's colour a quarter and three quarters of the way down, in
 * the middle: bgr when its bytes are blue, green, red, else red first */
static void print_probe(const unsigned char *px, unsigned w, unsigned h, size_t pitch, int bgr)
{
   const unsigned char *top = px + (size_t)(h / 4) * pitch + (size_t)(w / 2) * 4;
   const unsigned char *bottom = px + (size_t)(h * 3 / 4) * pitch + (size_t)(w / 2) * 4;
   const int r = bgr ? 2 : 0, b = bgr ? 0 : 2;

   printf("probe frame=%u top=%02x%02x%02x bottom=%02x%02x%02x\n", frame_no, top[r], top[1],
         top[b], bottom[r], bottom[1], bottom[b]);
}

/* w x h of an image (4 bytes a texel) in layout, read back: free() it */
static unsigned char *read_image(VkImage image, VkImageLayout layout, VkImageAspectFlags aspect,
      unsigned w, unsigned h)
{
   PFN_vkGetDeviceProcAddr vgdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
   PFN_vkGetPhysicalDeviceMemoryProperties p_props =
      (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
   VKFN(vkCreateBuffer); VKFN(vkGetBufferMemoryRequirements); VKFN(vkAllocateMemory);
   VKFN(vkBindBufferMemory); VKFN(vkCreateCommandPool); VKFN(vkAllocateCommandBuffers);
   VKFN(vkBeginCommandBuffer); VKFN(vkCmdPipelineBarrier); VKFN(vkCmdCopyImageToBuffer);
   VKFN(vkEndCommandBuffer); VKFN(vkQueueSubmit); VKFN(vkQueueWaitIdle); VKFN(vkMapMemory);
   VKFN(vkUnmapMemory); VKFN(vkDestroyCommandPool); VKFN(vkDestroyBuffer); VKFN(vkFreeMemory);
   VkPhysicalDeviceMemoryProperties props;
   VkBufferCreateInfo bi;
   VkMemoryRequirements mr;
   VkMemoryAllocateInfo ai;
   VkCommandPoolCreateInfo pi;
   VkCommandBufferAllocateInfo cbi;
   VkCommandBufferBeginInfo begin;
   VkImageMemoryBarrier b;
   VkBufferImageCopy copy;
   VkSubmitInfo si;
   VkBuffer buf;
   VkDeviceMemory mem;
   VkCommandPool pool;
   VkCommandBuffer cb;
   void *px;
   unsigned char *out;
   uint32_t i;
   const VkMemoryPropertyFlags want =
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

   memset(&bi, 0, sizeof(bi));
   bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   bi.size = (VkDeviceSize)w * h * 4;
   bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   p_vkCreateBuffer(dev, &bi, NULL, &buf);
   p_vkGetBufferMemoryRequirements(dev, buf, &mr);
   p_props(gpu, &props);
   memset(&ai, 0, sizeof(ai));
   ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   ai.allocationSize = mr.size;
   for (i = 0; i < props.memoryTypeCount; i++)
      if ((mr.memoryTypeBits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want)
         break;
   ai.memoryTypeIndex = i;
   p_vkAllocateMemory(dev, &ai, NULL, &mem);
   p_vkBindBufferMemory(dev, buf, mem, 0);

   memset(&pi, 0, sizeof(pi));
   pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pi.queueFamilyIndex = qfam;
   p_vkCreateCommandPool(dev, &pi, NULL, &pool);
   memset(&cbi, 0, sizeof(cbi));
   cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cbi.commandPool = pool;
   cbi.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cbi.commandBufferCount = 1;
   p_vkAllocateCommandBuffers(dev, &cbi, &cb);
   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   p_vkBeginCommandBuffer(cb, &begin);

   memset(&b, 0, sizeof(b));
   b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
   b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   b.oldLayout = layout;
   b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   b.image = image;
   b.subresourceRange.aspectMask = aspect;
   b.subresourceRange.levelCount = 1;
   b.subresourceRange.layerCount = 1;
   p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
         0, 0, NULL, 0, NULL, 1, &b);
   memset(&copy, 0, sizeof(copy));
   copy.imageSubresource.aspectMask = aspect;
   copy.imageSubresource.layerCount = 1;
   copy.imageExtent.width = w;
   copy.imageExtent.height = h;
   copy.imageExtent.depth = 1;
   p_vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         buf, 1, &copy);
   b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
   b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   b.newLayout = layout;
   p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
         0, 0, NULL, 0, NULL, 1, &b);
   p_vkEndCommandBuffer(cb);
   memset(&si, 0, sizeof(si));
   si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   si.commandBufferCount = 1;
   si.pCommandBuffers = &cb;
   lock_take();
   p_vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
   p_vkQueueWaitIdle(queue);
   lock_give();

   out = (unsigned char *)malloc((size_t)bi.size);
   p_vkMapMemory(dev, mem, 0, bi.size, 0, &px);
   if (out)
      memcpy(out, px, (size_t)bi.size);
   p_vkUnmapMemory(dev, mem);
   p_vkDestroyCommandPool(dev, pool, NULL);
   p_vkDestroyBuffer(dev, buf, NULL);
   p_vkFreeMemory(dev, mem, NULL);
   return out;
}

static void write_picture(const unsigned char *px, unsigned w, unsigned h, size_t pitch)
{
   char path[1024];
   unsigned y;
   FILE *f;
   if (!picture_dir)
      return;
   sprintf(path, "%.900s/%05u-%ux%u.rgba", picture_dir,
         picture_corpus_frame(px, w, h, pitch), w, h);
   f = fopen(path, "wb");
   if (!f)
      return;
   for (y = 0; y < h; y++)
      fwrite(px + y * pitch, 4, w, f);
   fclose(f);
}

#ifdef HAVE_DEKO3D
/* The frontend's side of deko3d: what it is handed is read as late as it may
 * be, when the sync index it came under is waited for again */

static struct retro_hw_render_interface_deko3d dk_iface;

static struct
{
   DkImage  image;
   DkFence  fence;
   int      set, shown, fenced;
   unsigned frame, w, h;
} dk_images[SYNC_COUNT];

static void dk_debug(void *ud, const char *context, DkResult result, const char *message)
{
   (void)ud;
   fprintf(stderr, "deko3d: %s: %d %s\n", context, (int)result, message);
   failed = 1;
}

static void dk_read(unsigned index)
{
   const unsigned w = dk_images[index].w, h = dk_images[index].h;
   unsigned char *px;
   if (!dk_images[index].shown)
      return;
   dk_images[index].shown = 0;
   px = (unsigned char *)malloc((size_t)w * h * 4);
   if (!px)
      return;
   if (mock_read_image(&dk_images[index].image,
            dk_images[index].fenced ? &dk_images[index].fence : NULL, w, h, px))
   {
      fprintf(stderr, "frame %u: the picture is no image\n", dk_images[index].frame);
      failed = 1;
   }
   else if (check)
   {
      printf("picture frame=%u corpus=%u size=%ux%u hash=%016llx\n", dk_images[index].frame,
            picture_corpus_frame(px, w, h, (size_t)w * 4), w, h,
            hash_bytes(px, (size_t)w * h * 4));
      if (probe)
         print_probe(px, w, h, (size_t)w * 4, 0);
      write_picture(px, w, h, (size_t)w * 4);
   }
   free(px);
}

static void dk_set_image(void *h, const struct retro_deko3d_image *image, const DkFence *fence)
{
   (void)h;
   dk_images[sync_index].set = image != NULL;
   if (!image)
      return;
   dk_images[sync_index].image  = *image->image;
   dk_images[sync_index].fenced = fence != NULL;
   if (fence)
      dk_images[sync_index].fence = *fence;
}

static void dk_wait_sync_index(void *h)
{
   (void)h;
   dk_read(sync_index);
}

static int dk_bring_up(void)
{
   DkDeviceMaker maker;
   dkDeviceMakerDefaults(&maker);
   maker.cbDebug              = dk_debug;
   maker.flags                = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginLowerLeft;
   dk_iface.interface_type    = RETRO_HW_RENDER_INTERFACE_DEKO3D;
   dk_iface.interface_version = RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION;
   dk_iface.device            = dkDeviceCreate(&maker);
   dk_iface.set_image           = dk_set_image;
   dk_iface.get_sync_index      = get_sync_index;
   dk_iface.get_sync_index_mask = get_sync_index_mask;
   dk_iface.wait_sync_index     = dk_wait_sync_index;
   return dk_iface.device && hw.context_type == RETRO_HW_CONTEXT_DEKO3D &&
         !hw.bottom_left_origin;
}

/* What is still to be read, then the device */
static void dk_finish(void)
{
   unsigned i;
   for (i = 0; i < SYNC_COUNT; i++)
      dk_read((sync_index + i) % SYNC_COUNT);
}
#endif

#ifdef HAVE_D3D11
/* Direct3D 11: a device with no window, and the picture read where the core leaves it */

static struct retro_hw_render_interface_d3d11 d3d11_iface;
static ID3D11Texture2D *d3d11_frame;
static unsigned d3d11_max_version = RETRO_HW_RENDER_INTERFACE_D3D11_VERSION;
static int d3d11_used;

static int d3d11_mode(const char *mode)
{
   const char *value = getenv("STUTTER_D3D11");
   return value && !strcmp(value, mode);
}

/* The context is the core's whenever it asks: true once after the frontend used it */
static bool d3d11_lock_context(void *h)
{
   const int used = d3d11_used;
   (void)h;
   d3d11_used = 0;
   return used != 0;
}
static void d3d11_unlock_context(void *h) { (void)h; }
static void d3d11_set_texture(void *h, ID3D11Texture2D *texture)
{
   (void)h;
   d3d11_frame = texture;
}
static unsigned d3d11_get_sync_index(void *h) { (void)h; return 0; }
static unsigned d3d11_get_sync_index_mask(void *h) { (void)h; return 1; }
static void d3d11_wait_sync_index(void *h) { (void)h; }

static int d3d11_bring_up(void)
{
   static const D3D_FEATURE_LEVEL levels[3] = {
      D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
   };
   const int v2 = d3d11_max_version >= RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2
         && !d3d11_mode("v1");
   memset(&d3d11_iface, 0, sizeof(d3d11_iface));
   if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, levels, 3,
               D3D11_SDK_VERSION, &d3d11_iface.device, &d3d11_iface.featureLevel,
               &d3d11_iface.context)))
      return 0;
   d3d11_iface.interface_type    = RETRO_HW_RENDER_INTERFACE_D3D11;
   d3d11_iface.interface_version = v2 ? RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2 :
         RETRO_HW_RENDER_INTERFACE_D3D11_VERSION;
   d3d11_iface.handle            = &d3d11_iface;
   if (v2)
   {
      d3d11_iface.lock_context        = d3d11_lock_context;
      d3d11_iface.unlock_context      = d3d11_unlock_context;
      d3d11_iface.set_texture         = d3d11_set_texture;
      d3d11_iface.get_sync_index      = d3d11_get_sync_index;
      d3d11_iface.get_sync_index_mask = d3d11_get_sync_index_mask;
      d3d11_iface.wait_sync_index     = d3d11_wait_sync_index;
   }
   return 1;
}

/* The picture: the texture handed over, or on version 1 the one whose view is bound at pixel
 * shader slot 0 */
static void d3d11_check_image(unsigned w, unsigned h)
{
   ID3D11Device *device         = d3d11_iface.device;
   ID3D11DeviceContext *context = d3d11_iface.context;
   ID3D11Texture2D *texture     = d3d11_frame;
   ID3D11Texture2D *staging     = NULL;
   ID3D11ShaderResourceView *view = NULL;
   ID3D11Resource *resource     = NULL;
   D3D11_TEXTURE2D_DESC desc;
   D3D11_MAPPED_SUBRESOURCE map;
   unsigned char *px;
   unsigned y;

   if (d3d11_iface.interface_version < RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2)
   {
      context->lpVtbl->PSGetShaderResources(context, 0, 1, &view);
      if (view)
      {
         view->lpVtbl->GetResource(view, &resource);
         view->lpVtbl->Release(view);
      }
      texture = (ID3D11Texture2D *)resource;
   }
   if (!texture)
   {
      fprintf(stderr, "frame %u: a new picture with no texture\n", frame_no);
      failed = 1;
      return;
   }
   texture->lpVtbl->GetDesc(texture, &desc);
   px = (unsigned char *)malloc((size_t)w * h * 4);
   if (w > desc.Width || h > desc.Height || !px)
   {
      fprintf(stderr, "frame %u: a picture of %ux%u in a texture of %ux%u\n", frame_no, w, h,
            desc.Width, desc.Height);
      failed = 1;
   }
   else
   {
      desc.Usage          = D3D11_USAGE_STAGING;
      desc.BindFlags      = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      desc.MiscFlags      = 0;
      if (SUCCEEDED(device->lpVtbl->CreateTexture2D(device, &desc, NULL, &staging)))
      {
         context->lpVtbl->CopyResource(context, (ID3D11Resource *)staging,
               (ID3D11Resource *)texture);
         if (SUCCEEDED(context->lpVtbl->Map(context, (ID3D11Resource *)staging, 0,
                     D3D11_MAP_READ, 0, &map)))
         {
            for (y = 0; y < h; y++)
               memcpy(px + (size_t)y * w * 4, (const unsigned char *)map.pData + y * map.RowPitch,
                     (size_t)w * 4);
            context->lpVtbl->Unmap(context, (ID3D11Resource *)staging, 0);
            printf("picture frame=%u corpus=%u size=%ux%u hash=%016llx\n", frame_no,
                  picture_corpus_frame(px, w, h, (size_t)w * 4), w, h,
                  hash_bytes(px, (size_t)w * h * 4));
            if (probe)
               print_probe(px, w, h, (size_t)w * 4, 0);
            write_picture(px, w, h, (size_t)w * 4);
         }
         staging->lpVtbl->Release(staging);
      }
   }
   free(px);
   if (resource)
      resource->lpVtbl->Release(resource);
   if (d3d11_mode("clear") || d3d11_mode("v1"))
   {
      /* as a frontend that drew with the context leaves it */
      context->lpVtbl->ClearState(context);
      d3d11_used = 1;
   }
}
#endif

#ifdef HAVE_D3D12
/* Direct3D 12: a device and a queue with no window, and the picture copied out of the texture
 * the core hands over, once the fence it came with is reached */

/* IIDs, without dxguid */
static const GUID d3d12_iid_device =
   {0x189819f1, 0x1db6, 0x4b57, {0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7}};
static const GUID d3d12_iid_queue =
   {0x0ec870a6, 0x5d7e, 0x4c22, {0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed}};
static const GUID d3d12_iid_allocator =
   {0x6102dee4, 0xaf59, 0x4b09, {0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24}};
static const GUID d3d12_iid_list =
   {0x5b160d0f, 0xac1b, 0x4185, {0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55}};
static const GUID d3d12_iid_fence =
   {0x0a753dcf, 0xc4d8, 0x4b91, {0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76}};
static const GUID d3d12_iid_resource =
   {0x696442be, 0xa72e, 0x4059, {0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad}};

typedef void (*d3d12_any_fn)(void);
typedef D3D12_RESOURCE_DESC *(STDMETHODCALLTYPE *d3d12_get_desc_fn)(ID3D12Resource *,
      D3D12_RESOURCE_DESC *);

static struct retro_hw_render_interface_d3d12 d3d12_iface;
static unsigned d3d12_max_version = RETRO_HW_RENDER_INTERFACE_D3D12_VERSION;
static ID3D12CommandAllocator *d3d12_allocator;
static ID3D12GraphicsCommandList *d3d12_list;
static ID3D12Fence *d3d12_fence;
static UINT64 d3d12_fence_value;
static HANDLE d3d12_event;
/* the frame handed over, and what it is complete at */
static ID3D12Resource *d3d12_frame;
static ID3D12Fence *d3d12_frame_fence;
static UINT64 d3d12_frame_value;
static unsigned d3d12_sync;

static void d3d12_wait(ID3D12Fence *fence, UINT64 value)
{
   if (!fence || fence->lpVtbl->GetCompletedValue(fence) >= value)
      return;
   fence->lpVtbl->SetEventOnCompletion(fence, value, d3d12_event);
   WaitForSingleObject(d3d12_event, INFINITE);
}

static void d3d12_set_texture(void *h, ID3D12Resource *texture, DXGI_FORMAT format)
{
   (void)h;
   (void)format;
   d3d12_frame       = texture;
   d3d12_frame_fence = NULL;
   d3d12_frame_value = 0;
}

static void d3d12_set_texture_fenced(void *h, ID3D12Resource *texture, DXGI_FORMAT format,
      ID3D12Fence *fence, UINT64 value)
{
   (void)h;
   (void)format;
   d3d12_frame       = texture;
   d3d12_frame_fence = fence;
   d3d12_frame_value = value;
}

static unsigned d3d12_get_sync_index(void *h) { (void)h; return d3d12_sync; }
static unsigned d3d12_get_sync_index_mask(void *h) { (void)h; return (1u << SYNC_COUNT) - 1; }
/* every picture is read before video_refresh returns */
static void d3d12_wait_sync_index(void *h) { (void)h; }

static int d3d12_bring_up(void)
{
   const char *mode = getenv("STUTTER_D3D12");
   const int v2 = d3d12_max_version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2
         && !(mode && !strcmp(mode, "v1"));
   D3D12_COMMAND_QUEUE_DESC queue_desc;
   void *out = NULL;
   memset(&d3d12_iface, 0, sizeof(d3d12_iface));
   if (FAILED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &d3d12_iid_device, &out)))
      return 0;
   d3d12_iface.device = (ID3D12Device *)out;

   memset(&queue_desc, 0, sizeof(queue_desc));
   queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
   if (FAILED(d3d12_iface.device->lpVtbl->CreateCommandQueue(d3d12_iface.device, &queue_desc,
               &d3d12_iid_queue, &out)))
      return 0;
   d3d12_iface.queue = (ID3D12CommandQueue *)out;
   if (FAILED(d3d12_iface.device->lpVtbl->CreateCommandAllocator(d3d12_iface.device,
               D3D12_COMMAND_LIST_TYPE_DIRECT, &d3d12_iid_allocator, &out)))
      return 0;
   d3d12_allocator = (ID3D12CommandAllocator *)out;
   if (FAILED(d3d12_iface.device->lpVtbl->CreateCommandList(d3d12_iface.device, 0,
               D3D12_COMMAND_LIST_TYPE_DIRECT, d3d12_allocator, NULL, &d3d12_iid_list, &out)))
      return 0;
   d3d12_list = (ID3D12GraphicsCommandList *)out;
   d3d12_list->lpVtbl->Close(d3d12_list);
   if (FAILED(d3d12_iface.device->lpVtbl->CreateFence(d3d12_iface.device, 0,
               D3D12_FENCE_FLAG_NONE, &d3d12_iid_fence, &out)))
      return 0;
   d3d12_fence = (ID3D12Fence *)out;
   d3d12_event = CreateEventA(NULL, FALSE, FALSE, NULL);

   d3d12_iface.interface_type    = RETRO_HW_RENDER_INTERFACE_D3D12;
   d3d12_iface.interface_version = v2 ? RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2 :
         RETRO_HW_RENDER_INTERFACE_D3D12_VERSION;
   d3d12_iface.handle            = &d3d12_iface;
   d3d12_iface.required_state    = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
   d3d12_iface.set_texture       = d3d12_set_texture;
   if (v2)
   {
      d3d12_iface.get_sync_index      = d3d12_get_sync_index;
      d3d12_iface.get_sync_index_mask = d3d12_get_sync_index_mask;
      d3d12_iface.wait_sync_index     = d3d12_wait_sync_index;
      d3d12_iface.set_texture_fenced  = d3d12_set_texture_fenced;
   }
   return 1;
}

static void d3d12_transition(ID3D12Resource *resource, D3D12_RESOURCE_STATES before,
      D3D12_RESOURCE_STATES after)
{
   D3D12_RESOURCE_BARRIER barrier;
   memset(&barrier, 0, sizeof(barrier));
   barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   barrier.Transition.pResource   = resource;
   barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   barrier.Transition.StateBefore = before;
   barrier.Transition.StateAfter  = after;
   d3d12_list->lpVtbl->ResourceBarrier(d3d12_list, 1, &barrier);
}

/* The picture, copied on the core's queue into a buffer read here */
static void d3d12_check_image(unsigned w, unsigned h)
{
   ID3D12Device *device     = d3d12_iface.device;
   ID3D12Resource *texture  = d3d12_frame;
   ID3D12Resource *readback = NULL;
   ID3D12CommandList *lists[1];
   D3D12_RESOURCE_DESC desc;
   D3D12_RESOURCE_DESC buffer_desc;
   D3D12_HEAP_PROPERTIES heap;
   D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
   D3D12_TEXTURE_COPY_LOCATION src, dst;
   UINT64 total = 0;
   void *out    = NULL;
   void *mapped = NULL;
   unsigned char *px;
   unsigned y;

   d3d12_sync = (d3d12_sync + 1) % SYNC_COUNT;
   if (!texture)
   {
      fprintf(stderr, "frame %u: a new picture with no texture\n", frame_no);
      failed = 1;
      return;
   }
   d3d12_wait(d3d12_frame_fence, d3d12_frame_value);

   /* by what the method is, whichever of its two forms the header declares in C */
   ((d3d12_get_desc_fn)(d3d12_any_fn)texture->lpVtbl->GetDesc)(texture, &desc);
   if (w > desc.Width || h > desc.Height)
   {
      fprintf(stderr, "frame %u: a picture of %ux%u in a texture of %ux%u\n", frame_no, w, h,
            (unsigned)desc.Width, (unsigned)desc.Height);
      failed = 1;
      return;
   }
   device->lpVtbl->GetCopyableFootprints(device, &desc, 0, 1, 0, &footprint, NULL, NULL,
         &total);

   memset(&heap, 0, sizeof(heap));
   heap.Type = D3D12_HEAP_TYPE_READBACK;
   memset(&buffer_desc, 0, sizeof(buffer_desc));
   buffer_desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
   buffer_desc.Width            = total;
   buffer_desc.Height           = 1;
   buffer_desc.DepthOrArraySize = 1;
   buffer_desc.MipLevels        = 1;
   buffer_desc.SampleDesc.Count = 1;
   buffer_desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   if (FAILED(device->lpVtbl->CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE,
               &buffer_desc, D3D12_RESOURCE_STATE_COPY_DEST, NULL, &d3d12_iid_resource, &out)))
   {
      fprintf(stderr, "frame %u: no buffer to read the picture into\n", frame_no);
      failed = 1;
      return;
   }
   readback = (ID3D12Resource *)out;

   memset(&src, 0, sizeof(src));
   src.pResource        = texture;
   src.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   src.SubresourceIndex = 0;
   memset(&dst, 0, sizeof(dst));
   dst.pResource       = readback;
   dst.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   dst.PlacedFootprint = footprint;

   d3d12_allocator->lpVtbl->Reset(d3d12_allocator);
   d3d12_list->lpVtbl->Reset(d3d12_list, d3d12_allocator, NULL);
   d3d12_transition(texture, d3d12_iface.required_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
   d3d12_list->lpVtbl->CopyTextureRegion(d3d12_list, &dst, 0, 0, 0, &src, NULL);
   d3d12_transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE, d3d12_iface.required_state);
   d3d12_list->lpVtbl->Close(d3d12_list);
   lists[0] = (ID3D12CommandList *)d3d12_list;
   d3d12_iface.queue->lpVtbl->ExecuteCommandLists(d3d12_iface.queue, 1, lists);
   d3d12_iface.queue->lpVtbl->Signal(d3d12_iface.queue, d3d12_fence, ++d3d12_fence_value);
   d3d12_wait(d3d12_fence, d3d12_fence_value);

   px = (unsigned char *)malloc((size_t)w * h * 4);
   if (px && SUCCEEDED(readback->lpVtbl->Map(readback, 0, NULL, &mapped)))
   {
      for (y = 0; y < h; y++)
         memcpy(px + (size_t)y * w * 4, (const unsigned char *)mapped + footprint.Offset
               + (size_t)y * footprint.Footprint.RowPitch, (size_t)w * 4);
      readback->lpVtbl->Unmap(readback, 0, NULL);
      printf("picture frame=%u corpus=%u size=%ux%u hash=%016llx\n", frame_no,
            picture_corpus_frame(px, w, h, (size_t)w * 4), w, h,
            hash_bytes(px, (size_t)w * h * 4));
      if (probe)
         print_probe(px, w, h, (size_t)w * 4, 0);
      write_picture(px, w, h, (size_t)w * 4);
   }
   free(px);
   readback->lpVtbl->Release(readback);
}
#endif

#ifdef HAVE_EGL
/* OpenGL: a context with no window, and the framebuffer the core is told is the frontend's */

#define GLV_FRAMEBUFFER 0x8D40
#define GLV_READ_FRAMEBUFFER 0x8CA8
#define GLV_COLOR_ATTACHMENT0 0x8CE0
#define GLV_TEXTURE_2D 0x0DE1
#define GLV_RGBA 0x1908
#define GLV_RGBA8 0x8058
#define GLV_UNSIGNED_BYTE 0x1401
#define GLV_PACK_ALIGNMENT 0x0D05
#define GLV_PACK_ROW_LENGTH 0x0D02
#define GLV_PIXEL_PACK_BUFFER 0x88EB
#define GLV_MAX_SIDE 4096
#define GLV_EGL_OPENGL_ES3_BIT 0x0040
#ifndef EGL_PLATFORM_SURFACELESS_MESA
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#endif
#ifndef EGL_CONTEXT_MAJOR_VERSION
#define EGL_CONTEXT_MAJOR_VERSION 0x3098
#define EGL_CONTEXT_MINOR_VERSION 0x30FB
#define EGL_CONTEXT_OPENGL_PROFILE_MASK 0x30FD
#define EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT 0x00000001
#endif

static EGLDisplay gl_display;
static EGLContext gl_context;
static unsigned gl_fbo, gl_texture;
static void (*gl_GenFramebuffers)(int, unsigned *);
static void (*gl_BindFramebuffer)(unsigned, unsigned);
static void (*gl_FramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
static void (*gl_GenTextures)(int, unsigned *);
static void (*gl_BindTexture)(unsigned, unsigned);
static void (*gl_TexImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned,
      const void *);
static void (*gl_ReadPixels)(int, int, int, int, unsigned, unsigned, void *);
static void (*gl_PixelStorei)(unsigned, int);
static void (*gl_BindBuffer)(unsigned, unsigned);
static void (*gl_Finish)(void);
static unsigned (*gl_GetError)(void);
static unsigned gl_errors;

/* OpenGL ES, at the version the core asks for, where STUTTER_GL_VERSION is es */
static int gl_wants_es(void)
{
   const char *version = getenv("STUTTER_GL_VERSION");
   return version && !strcmp(version, "es");
}

static uintptr_t gl_current_framebuffer(void) { return gl_fbo; }
static retro_proc_address_t gl_proc_address(const char *sym)
{
   return (retro_proc_address_t)eglGetProcAddress(sym);
}

#define GLFN(name) memcpy(&gl_##name, &fn, sizeof(fn) * ((fn = eglGetProcAddress("gl" #name)) != 0))

static int gl_bring_up(void)
{
   EGLint config_attribs[5];
   const int es = gl_wants_es();
   EGLint context_attribs[7];
   EGLConfig config;
   EGLint count = 0, n = 0;
   __eglMustCastToProperFunctionPointerType fn;
   const char *version = getenv("STUTTER_GL_VERSION");
   unsigned major = hw.version_major, minor = hw.version_minor;
   EGLDisplay (*get_platform_display)(EGLenum, void *, const EGLint *);

   fn = eglGetProcAddress("eglGetPlatformDisplayEXT");
   memcpy(&get_platform_display, &fn, sizeof(fn));
   config_attribs[0] = EGL_SURFACE_TYPE;
   config_attribs[1] = EGL_PBUFFER_BIT;
   config_attribs[2] = EGL_RENDERABLE_TYPE;
   config_attribs[3] = es ? GLV_EGL_OPENGL_ES3_BIT : EGL_OPENGL_BIT;
   config_attribs[4] = EGL_NONE;
   gl_display = get_platform_display
         ? get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL)
         : eglGetDisplay(EGL_DEFAULT_DISPLAY);
   if (gl_display == EGL_NO_DISPLAY || !eglInitialize(gl_display, NULL, NULL)
         || !eglBindAPI(es ? EGL_OPENGL_ES_API : EGL_OPENGL_API)
         || !eglChooseConfig(gl_display, config_attribs, &config, 1, &count) || count < 1)
      return 0;
   /* the highest version there is, as a frontend asks for, or the one named */
   if (version && (!*version || es))
      version = NULL;
   if (version)
      sscanf(version, "%u.%u", &major, &minor);
   else if (hw.context_type == RETRO_HW_CONTEXT_OPENGL_CORE)
   {
      major = 4;
      minor = 6;
   }
   for (;;)
   {
      n = 0;
      context_attribs[n++] = EGL_CONTEXT_MAJOR_VERSION;
      context_attribs[n++] = (EGLint)major;
      context_attribs[n++] = EGL_CONTEXT_MINOR_VERSION;
      context_attribs[n++] = (EGLint)minor;
      if (hw.context_type == RETRO_HW_CONTEXT_OPENGL_CORE)
      {
         context_attribs[n++] = EGL_CONTEXT_OPENGL_PROFILE_MASK;
         context_attribs[n++] = EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT;
      }
      context_attribs[n] = EGL_NONE;
      gl_context = eglCreateContext(gl_display, config, EGL_NO_CONTEXT, context_attribs);
      if (gl_context != EGL_NO_CONTEXT || version || es || major < 4 || minor == 0)
         break;
      minor--;
   }
   if (gl_context == EGL_NO_CONTEXT
         || !eglMakeCurrent(gl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, gl_context))
      return 0;
   GLFN(GenFramebuffers);
   GLFN(BindFramebuffer);
   GLFN(FramebufferTexture2D);
   GLFN(GenTextures);
   GLFN(BindTexture);
   GLFN(TexImage2D);
   GLFN(ReadPixels);
   GLFN(PixelStorei);
   GLFN(BindBuffer);
   GLFN(Finish);
   GLFN(GetError);
   if (!gl_GenFramebuffers || !gl_BindFramebuffer || !gl_FramebufferTexture2D || !gl_GenTextures
         || !gl_BindTexture || !gl_TexImage2D || !gl_ReadPixels || !gl_PixelStorei
         || !gl_BindBuffer || !gl_Finish || !gl_GetError)
      return 0;
   gl_GenTextures(1, &gl_texture);
   gl_BindTexture(GLV_TEXTURE_2D, gl_texture);
   gl_TexImage2D(GLV_TEXTURE_2D, 0, GLV_RGBA8, GLV_MAX_SIDE, GLV_MAX_SIDE, 0, GLV_RGBA,
         GLV_UNSIGNED_BYTE, NULL);
   gl_BindTexture(GLV_TEXTURE_2D, 0);
   gl_GenFramebuffers(1, &gl_fbo);
   gl_BindFramebuffer(GLV_FRAMEBUFFER, gl_fbo);
   gl_FramebufferTexture2D(GLV_FRAMEBUFFER, GLV_COLOR_ATTACHMENT0, GLV_TEXTURE_2D, gl_texture,
         0);
   gl_BindFramebuffer(GLV_FRAMEBUFFER, 0);
   return 1;
}

/* The errors GL has kept of what the core called since they were last taken */
static void gl_take_errors(void)
{
   unsigned n;
   for (n = 0; n < 64 && gl_GetError() != 0; n++)
      gl_errors++;
}

/* The picture in the frontend's framebuffer, its top row first */
static void gl_check_image(unsigned w, unsigned h)
{
   unsigned char *px, *row;
   unsigned y;
   if (w > GLV_MAX_SIDE || h > GLV_MAX_SIDE || !(px = (unsigned char *)malloc((size_t)w * h * 4))
         || !(row = (unsigned char *)malloc((size_t)w * 4)))
   {
      fprintf(stderr, "frame %u: a picture of %ux%u\n", frame_no, w, h);
      failed = 1;
      return;
   }
   gl_Finish();
   gl_BindFramebuffer(GLV_READ_FRAMEBUFFER, gl_fbo);
   gl_BindBuffer(GLV_PIXEL_PACK_BUFFER, 0);
   gl_PixelStorei(GLV_PACK_ALIGNMENT, 4);
   gl_PixelStorei(GLV_PACK_ROW_LENGTH, 0);
   gl_ReadPixels(0, 0, (int)w, (int)h, GLV_RGBA, GLV_UNSIGNED_BYTE, px);
   if (hw.bottom_left_origin)
      for (y = 0; y < h / 2; y++)
      {
         unsigned char *a = px + (size_t)y * w * 4, *b = px + (size_t)(h - 1 - y) * w * 4;
         memcpy(row, a, (size_t)w * 4);
         memcpy(a, b, (size_t)w * 4);
         memcpy(b, row, (size_t)w * 4);
      }
   printf("picture frame=%u corpus=%u size=%ux%u hash=%016llx\n", frame_no,
         picture_corpus_frame(px, w, h, (size_t)w * 4), w, h, hash_bytes(px, (size_t)w * h * 4));
   if (probe)
      print_probe(px, w, h, (size_t)w * 4, 0);
   write_picture(px, w, h, (size_t)w * 4);
   free(row);
   free(px);
}
#endif

static void check_image(const struct retro_vulkan_image *img, unsigned w, unsigned h)
{
   unsigned char *px = read_image(img->create_info.image, img->image_layout,
         VK_IMAGE_ASPECT_COLOR_BIT, w, h);
   if (!px)
      return;
   printf("picture frame=%u corpus=%u size=%ux%u hash=%016llx\n", frame_no,
         picture_corpus_frame(px, w, h, (size_t)w * 4), w, h, hash_bytes(px, (size_t)w * h * 4));
   if (probe)
      print_probe(px, w, h, (size_t)w * 4,
            img->create_info.format == VK_FORMAT_B8G8R8A8_UNORM ||
                  img->create_info.format == VK_FORMAT_B8G8R8A8_SRGB);
   write_picture(px, w, h, (size_t)w * 4);
   free(px);
}

/* The stand-in temporal upscaler (--upscaler) */

static unsigned up_width, up_height;
static struct retro_hw_upscaler_inputs up_inputs;
static int up_has, up_calls;
static unsigned up_pictures, up_with_inputs, up_resets;

static bool up_get_request(void *h, struct retro_hw_upscaler_request *request)
{
   (void)h;
   if (!up_width)
      return false;
   memset(request, 0, sizeof(*request));
   request->output_width = up_width * 2;
   request->output_height = up_height * 2;
   request->render_width = up_width;
   request->render_height = up_height;
   request->min_render_width = up_width / 2;
   request->min_render_height = up_height / 2;
   request->max_render_width = up_width * 2;
   request->max_render_height = up_height * 2;
   request->mip_bias = -1.0f;
   return true;
}

static void up_set_inputs(void *h, const struct retro_hw_upscaler_inputs *inputs)
{
   (void)h;
   up_calls++;
   up_has = inputs != NULL;
   if (inputs)
      up_inputs = *inputs;
}

static struct retro_hw_render_upscaler_interface up_iface = {
   RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION, NULL, up_get_request, up_set_inputs
};

static float half_to_float(unsigned short h)
{
   const unsigned e = (h >> 10) & 31, m = h & 1023;
   float f = e == 0 ? (float)m / 1024.0f / 16384.0f :
         (1.0f + (float)m / 1024.0f) * (float)(1u << e) / 32768.0f;
   if (e == 31)
      f = 65504.0f;
   return (h & 0x8000) ? -f : f;
}

/* The inputs handed over with a picture of w x h: the images' shapes, then
 * the motion vectors' and depth's contents summed up */
static void check_upscaler(unsigned w, unsigned h)
{
   const struct retro_hw_upscaler_image *mv = &up_inputs.motion_vectors;
   const struct retro_hw_upscaler_image *d = &up_inputs.depth;
   unsigned char *mpx, *dpx;
   unsigned i, moving = 0;
   float max_mv = 0.0f, dmin = 1e9f, dmax = -1e9f;
   double sum_x = 0.0, sum_y = 0.0;
   unsigned long long mh, dh;
   VkImage image;

   up_pictures++;
   if (!up_calls)
   {
      printf("upscaler frame=%u FAIL no set_inputs before the picture\n", frame_no);
      failed = 1;
      return;
   }
   up_calls = 0;
   if (!up_has)
   {
      printf("upscaler frame=%u none\n", frame_no);
      return;
   }
   up_with_inputs++;
   if (up_inputs.flags & RETRO_HW_UPSCALER_RESET)
      up_resets++;
   if (!mv->image || !d->image || !mv->view || !d->view || mv->width < w || mv->height < h ||
         d->width < w || d->height < h || mv->format != VK_FORMAT_R16G16_SFLOAT ||
         mv->state != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
         d->state != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
         up_inputs.jitter_x < -0.5f || up_inputs.jitter_x > 0.5f ||
         up_inputs.jitter_y < -0.5f || up_inputs.jitter_y > 0.5f ||
         up_inputs.mv_scale_x < 1.0f || up_inputs.mv_scale_x > 4.0f ||
         up_inputs.mv_scale_y != up_inputs.mv_scale_x)
   {
      printf("upscaler frame=%u FAIL mv %ux%u fmt %u state %u depth %ux%u fmt %u state %u "
            "jitter %f,%f\n", frame_no, mv->width, mv->height, mv->format, mv->state,
            d->width, d->height, d->format, d->state, up_inputs.jitter_x, up_inputs.jitter_y);
      failed = 1;
      return;
   }

   memcpy(&image, &mv->image, sizeof(image));
   mpx = read_image(image, (VkImageLayout)mv->state, VK_IMAGE_ASPECT_COLOR_BIT, w, h);
   memcpy(&image, &d->image, sizeof(image));
   dpx = read_image(image, (VkImageLayout)d->state, VK_IMAGE_ASPECT_DEPTH_BIT, w, h);
   if (!mpx || !dpx)
   {
      free(mpx);
      free(dpx);
      return;
   }
   for (i = 0; i < w * h; i++)
   {
      unsigned short hx, hy;
      float x, y, dv;
      memcpy(&hx, mpx + i * 4, 2);
      memcpy(&hy, mpx + i * 4 + 2, 2);
      x = half_to_float(hx);
      y = half_to_float(hy);
      if (x != 0.0f || y != 0.0f)
      {
         moving++;
         sum_x += x;
         sum_y += y;
      }
      if (x < 0.0f)
         x = -x;
      if (y < 0.0f)
         y = -y;
      if (x > max_mv)
         max_mv = x;
      if (y > max_mv)
         max_mv = y;
      memcpy(&dv, dpx + i * 4, 4);
      if (dv < dmin)
         dmin = dv;
      if (dv > dmax)
         dmax = dv;
   }
   mh = hash_bytes(mpx, (size_t)w * h * 4);
   dh = hash_bytes(dpx, (size_t)w * h * 4);
   printf("upscaler frame=%u mv=%ux%u depth=%ux%u fmt=%u flags=%x jitter=%.4f,%.4f "
         "moving=%u mean=%.3f,%.3f max=%.3f depth=%.4f..%.4f mvhash=%016llx dhash=%016llx\n",
         frame_no, mv->width, mv->height, d->width, d->height, d->format, up_inputs.flags,
         up_inputs.jitter_x, up_inputs.jitter_y, moving, moving ? sum_x / moving : 0.0,
         moving ? sum_y / moving : 0.0, max_mv, dmin, dmax, mh, dh);
   free(mpx);
   free(dpx);
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   refresh_calls++;
   if (!strcmp(backend, "software"))
   {
      /* a new picture is a new pointer or new contents; repeats come as NULL */
      if (!data)
      {
         frames_repeat++;
         return;
      }
      frames_new++;
      if (check)
      {
         unsigned long long hsh = 14695981039346656037ULL;
         unsigned y;
         for (y = 0; y < h; y++)
         {
            const unsigned char *row = (const unsigned char *)data + (size_t)y * pitch;
            unsigned x;
            for (x = 0; x < w * 4; x++)
            {
               hsh ^= row[x];
               hsh *= 1099511628211ULL;
            }
         }
         printf("picture frame=%u corpus=%u size=%ux%u hash=%016llx\n", frame_no,
               picture_corpus_frame((const unsigned char *)data, w, h, pitch), w, h, hsh);
         if (probe)
            print_probe((const unsigned char *)data, w, h, pitch, 1); /* XRGB8888 */
         write_picture((const unsigned char *)data, w, h, pitch);
      }
      return;
   }
   if (data != RETRO_HW_FRAME_BUFFER_VALID)
   {
      frames_repeat++;
      if (!strcmp(backend, "vulkan"))
         sync_index = (sync_index + 1) % SYNC_COUNT;
      return;
   }
   frames_new++;
#ifdef HAVE_D3D11
   if (!strcmp(backend, "d3d11"))
   {
      if (check)
         d3d11_check_image(w, h);
      return;
   }
#endif
#ifdef HAVE_D3D12
   if (!strcmp(backend, "d3d12"))
   {
      /* read either way: the next sync index is this picture's */
      d3d12_check_image(w, h);
      return;
   }
#endif
#ifdef HAVE_EGL
   if (!strcmp(backend, "gl"))
   {
      if (check)
         gl_check_image(w, h);
      return;
   }
#endif
#ifdef HAVE_DEKO3D
   if (!strcmp(backend, "deko3d"))
   {
      if (!dk_images[sync_index].set)
      {
         fprintf(stderr, "frame %u: a new picture with no image\n", frame_no);
         failed = 1;
         return;
      }
      dk_images[sync_index].shown = 1;
      dk_images[sync_index].frame = frame_no;
      dk_images[sync_index].w     = w;
      dk_images[sync_index].h     = h;
      sync_index                  = (sync_index + 1) % SYNC_COUNT;
      /* waited for ahead of the next run */
      dk_read(sync_index);
      return;
   }
#endif
   if (!last_image)
   {
      fprintf(stderr, "frame %u: a new picture with no image\n", frame_no);
      failed = 1;
      return;
   }
   if (check)
      check_image(last_image, w, h);
   if (check && up_width)
      check_upscaler(w, h);
   sync_index = (sync_index + 1) % SYNC_COUNT;
}

static bool env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
         *(const char **)data = sysdir;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = savedir;
         return true;
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         *(unsigned *)data = strcmp(backend, "deko3d") ? RETRO_HW_CONTEXT_VULKAN :
               RETRO_HW_CONTEXT_DEKO3D;
         if (!strcmp(backend, "gl"))
            *(unsigned *)data = RETRO_HW_CONTEXT_OPENGL_CORE;
#ifdef HAVE_EGL
         if (!strcmp(backend, "gl") && gl_wants_es())
            *(unsigned *)data = RETRO_HW_CONTEXT_OPENGLES_VERSION;
#endif
#ifdef HAVE_D3D11
         if (!strcmp(backend, "d3d11"))
            *(unsigned *)data = RETRO_HW_CONTEXT_D3D11;
#endif
#ifdef HAVE_D3D12
         if (!strcmp(backend, "d3d12"))
            *(unsigned *)data = RETRO_HW_CONTEXT_D3D12;
#endif
         return strcmp(backend, "software") != 0;
#if defined(HAVE_D3D11) || defined(HAVE_D3D12)
      case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
      {
         struct retro_hw_render_context_negotiation_interface *probed =
               (struct retro_hw_render_context_negotiation_interface *)data;
#ifdef HAVE_D3D11
         if (!strcmp(backend, "d3d11")
               && probed->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11)
         {
            probed->interface_version =
                  RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11_VERSION;
            return true;
         }
#endif
#ifdef HAVE_D3D12
         if (!strcmp(backend, "d3d12")
               && probed->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12)
         {
            probed->interface_version =
                  RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12_VERSION;
            return true;
         }
#endif
         return false;
      }
#endif
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
#ifdef HAVE_D3D11
         if (!strcmp(backend, "d3d11"))
         {
            hw = *(struct retro_hw_render_callback *)data;
            return hw.context_type == RETRO_HW_CONTEXT_D3D11;
         }
#endif
#ifdef HAVE_D3D12
         if (!strcmp(backend, "d3d12"))
         {
            hw = *(struct retro_hw_render_callback *)data;
            return hw.context_type == RETRO_HW_CONTEXT_D3D12;
         }
#endif
#ifdef HAVE_EGL
         if (!strcmp(backend, "gl"))
         {
            struct retro_hw_render_callback *cb = (struct retro_hw_render_callback *)data;
            if (cb->context_type != (gl_wants_es() ? RETRO_HW_CONTEXT_OPENGLES_VERSION :
                     RETRO_HW_CONTEXT_OPENGL_CORE))
               return false;
            cb->get_current_framebuffer = gl_current_framebuffer;
            cb->get_proc_address        = gl_proc_address;
            hw                          = *cb;
            return true;
         }
#endif
         if (!strcmp(backend, "deko3d"))
         {
            hw = *(struct retro_hw_render_callback *)data;
            return hw.context_type == RETRO_HW_CONTEXT_DEKO3D;
         }
         if (strcmp(backend, "vulkan"))
            return false;
         hw = *(struct retro_hw_render_callback *)data;
         return hw.context_type == RETRO_HW_CONTEXT_VULKAN;
      case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
#ifdef HAVE_D3D11
         if (!strcmp(backend, "d3d11"))
         {
            const struct retro_hw_render_context_negotiation_interface_d3d11 *wanted =
                  (const struct retro_hw_render_context_negotiation_interface_d3d11 *)data;
            d3d11_max_version = wanted->max_render_interface_version;
            return true;
         }
#endif
#ifdef HAVE_D3D12
         if (!strcmp(backend, "d3d12"))
         {
            const struct retro_hw_render_context_negotiation_interface_d3d12 *wanted =
                  (const struct retro_hw_render_context_negotiation_interface_d3d12 *)data;
            d3d12_max_version = wanted->max_render_interface_version;
            return true;
         }
#endif
         neg = (const struct retro_hw_render_context_negotiation_interface_vulkan *)data;
         return true;
      case RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE:
         if (!up_width)
            return false;
         *(const struct retro_hw_render_upscaler_interface **)data = &up_iface;
         return true;
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         *(const struct retro_hw_render_interface **)data =
               (const struct retro_hw_render_interface *)&iface;
#ifdef HAVE_DEKO3D
         if (!strcmp(backend, "deko3d"))
            *(const struct retro_hw_render_interface **)data =
                  (const struct retro_hw_render_interface *)&dk_iface;
#endif
#ifdef HAVE_D3D11
         if (!strcmp(backend, "d3d11"))
            *(const struct retro_hw_render_interface **)data =
                  (const struct retro_hw_render_interface *)&d3d11_iface;
#endif
#ifdef HAVE_D3D12
         if (!strcmp(backend, "d3d12"))
            *(const struct retro_hw_render_interface **)data =
                  (const struct retro_hw_render_interface *)&d3d12_iface;
#endif
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
      {
         const int turn = frame_no / TURN_RUNS % 2;
         *(bool *)data  = turn != is_turned;
         is_turned      = turn;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         unsigned i;
         if (!strcmp(v->key, "dolphin_renderer"))
         {
            v->value = strcmp(backend, "software") ? "Hardware" : "Software";
            return true;
         }
         for (i = 0; i < n_opts; i++)
            if (!strcmp(v->key, opt_key[i]))
            {
               v->value = is_turned && turn_val[i] ? turn_val[i] : opt_val[i];
               return true;
            }
         return false;
      }
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
         return true;
      default:
         return false;
   }
}

static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t n) { (void)d; return n; }
static void input_poll_cb(void) {}
static int16_t input_state_cb(unsigned p, unsigned d, unsigned i, unsigned id)
{
   (void)p; (void)d; (void)i; (void)id;
   return 0;
}

static int vulkan_bring_up(void)
{
   void *loader = lib_open(VULKAN_LIB);
   PFN_vkCreateInstance p_create_instance;
   PFN_vkEnumeratePhysicalDevices p_enum;
   VkApplicationInfo app;
   VkInstanceCreateInfo ici;
   struct retro_vulkan_context ctx;
   uint32_t n = 1;

   if (!loader)
   {
      fprintf(stderr, "no Vulkan loader (%s)\n", VULKAN_LIB);
      return 0;
   }
   gipa = (PFN_vkGetInstanceProcAddr)lib_sym(loader, "vkGetInstanceProcAddr");
   p_create_instance = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
   memset(&app, 0, sizeof(app));
   app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
   app.apiVersion = VK_API_VERSION_1_1;
   memset(&ici, 0, sizeof(ici));
   ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
   ici.pApplicationInfo = neg->get_application_info ? neg->get_application_info() : &app;
   if (p_create_instance(&ici, NULL, &inst) != VK_SUCCESS)
      return 0;
   p_enum = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
   p_enum(inst, &n, &gpu);

   memset(&ctx, 0, sizeof(ctx));
   if (!neg->create_device(&ctx, inst, gpu, VK_NULL_HANDLE, gipa, NULL, 0, NULL, 0, NULL))
      return 0;
   dev = ctx.device;
   queue = ctx.queue;
   qfam = ctx.queue_family_index;

   iface.interface_type = RETRO_HW_RENDER_INTERFACE_VULKAN;
   iface.interface_version = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION;
   iface.handle = &iface;
   iface.instance = inst;
   iface.gpu = ctx.gpu;
   iface.device = dev;
   iface.get_device_proc_addr = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
   iface.get_instance_proc_addr = gipa;
   iface.queue = queue;
   iface.queue_index = qfam;
   iface.set_image = set_image;
   iface.get_sync_index = get_sync_index;
   iface.get_sync_index_mask = get_sync_index_mask;
   iface.set_command_buffers = set_command_buffers;
   iface.wait_sync_index = wait_sync_index;
   iface.lock_queue = lock_queue;
   iface.unlock_queue = unlock_queue;
   iface.set_signal_semaphore = set_signal_semaphore;
   return 1;
}

/* The counters, by their names in enum stutter_stat's order. */
static const char *const stat_names[] = {
   "draw_gx_pipeline", "draw_uber_pipeline", "draw_efb_copy_to_vram", "draw_efb_copy_to_ram",
   "draw_reinterpret", "draw_decode", "draw_queued_compile", "draw_wait", "draw_disk_write",
   "worker_compile", "shader_create", "pipeline_create", "driver_pipeline",
   "draw_driver_pipeline", "shader_generate", "shader_emit", "shader_words"
};
#define NUM_STAT_NAMES (sizeof(stat_names) / sizeof(stat_names[0]))

typedef unsigned (*stats_fn)(unsigned long long *, unsigned long long *, unsigned);

static int cmp_double(const void *a, const void *b)
{
   const double x = *(const double *)a, y = *(const double *)b;
   return x < y ? -1 : x > y;
}

static void *read_file(const char *path, size_t *size)
{
   FILE *f = fopen(path, "rb");
   void *p;
   long n;
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   n = ftell(f);
   fseek(f, 0, SEEK_SET);
   p = malloc(n > 0 ? (size_t)n : 1);
   if (p && fread(p, 1, (size_t)n, f) != (size_t)n)
   {
      free(p);
      p = NULL;
   }
   fclose(f);
   *size = (size_t)n;
   return p;
}

#define SYM(var, type, name) do { var = (type)lib_sym(core, name); \
   if (!var) { fprintf(stderr, "the core has no %s\n", name); return 2; } } while (0)

int main(int argc, char **argv)
{
   void *core;
   void (*p_set_environment)(retro_environment_t);
   void (*p_set_video_refresh)(retro_video_refresh_t);
   void (*p_set_audio_sample)(retro_audio_sample_t);
   void (*p_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*p_set_input_poll)(retro_input_poll_t);
   void (*p_set_input_state)(retro_input_state_t);
   void (*p_init)(void);
   bool (*p_load_game)(const struct retro_game_info *);
   void (*p_run)(void);
   size_t (*p_serialize_size)(void);
   bool (*p_serialize)(void *, size_t);
   bool (*p_unserialize)(const void *, size_t);
   void (*p_unload_game)(void);
   void (*p_deinit)(void);
   stats_fn p_stats;
   struct retro_game_info game;
   unsigned frames = 300, boot = 1, i, n_stats = 0, over = 0, max_frame = 0;
   double budget = 1000.0 / 60.0, t_load, t_boot = 0.0, t0, *run_ms;
   unsigned long long c_boot[MAX_STATS], y_boot[MAX_STATS], c_end[MAX_STATS], y_end[MAX_STATS];
   const char *state_in = NULL, *state_out = NULL, *ram_out = NULL;
   unsigned state_frame = 0, state_new = 0, until_new = 0;
   int state_done = 0, allocs = 0;

   if (argc < 3)
   {
      fprintf(stderr, "usage: stutter <core> <content> [options]\n");
      return 2;
   }
   for (i = 3; i < (unsigned)argc; i++)
   {
      const char *a = argv[i];
      const char *v = i + 1 < (unsigned)argc ? argv[i + 1] : NULL;
      if (!strcmp(a, "--check"))
      {
         check = 1;
         continue;
      }
      if (!strcmp(a, "--probe"))
      {
         probe = 1;
         continue;
      }
      if (!strcmp(a, "--allocs"))
      {
         allocs = 1;
         continue;
      }
      if (!v)
      {
         fprintf(stderr, "%s needs a value\n", a);
         return 2;
      }
      i++;
      if (!strcmp(a, "--backend"))
         backend = v;
      else if (!strcmp(a, "--frames"))
         frames = (unsigned)atoi(v);
      else if (!strcmp(a, "--new"))
         until_new = (unsigned)atoi(v);
      else if (!strcmp(a, "--boot"))
         boot = (unsigned)atoi(v);
      else if (!strcmp(a, "--budget"))
         budget = atof(v);
      else if (!strcmp(a, "--system"))
         sysdir = v;
      else if (!strcmp(a, "--save"))
         savedir = v;
      else if (!strcmp(a, "--state-in"))
         state_in = v;
      else if (!strcmp(a, "--state-out"))
         state_out = v;
      else if (!strcmp(a, "--state-frame"))
         state_frame = (unsigned)atoi(v);
      else if (!strcmp(a, "--state-new"))
         state_new = (unsigned)atoi(v);
      else if (!strcmp(a, "--ram"))
         ram_out = v;
      else if (!strcmp(a, "--pictures"))
         picture_dir = v;
      else if (!strcmp(a, "--upscaler"))
      {
         if (sscanf(v, "%ux%u", &up_width, &up_height) != 2)
            up_width = up_height = 0;
      }
      else if (!strcmp(a, "--opt") && n_opts < MAX_OPTS && strchr(v, '='))
      {
         /* key=value, split in place */
         char *eq = strchr(argv[i], '=');
         *eq = 0;
         opt_key[n_opts] = argv[i];
         opt_val[n_opts] = eq + 1;
         n_opts++;
      }
      else if (!strcmp(a, "--turn") && strchr(v, '='))
      {
         const size_t key = (size_t)(strchr(v, '=') - v);
         unsigned at      = n_opts;
         while (at && (strlen(opt_key[at - 1]) != key || strncmp(opt_key[at - 1], v, key)))
            at--;
         if (!at)
         {
            fprintf(stderr, "--turn %s without its --opt\n", v);
            return 2;
         }
         turn_val[at - 1] = v + key + 1;
      }
      else
      {
         fprintf(stderr, "unknown option %s\n", a);
         return 2;
      }
   }
   if (strcmp(backend, "vulkan") && strcmp(backend, "software")
#ifdef HAVE_DEKO3D
         && strcmp(backend, "deko3d")
#endif
#ifdef HAVE_EGL
         && strcmp(backend, "gl")
#endif
#ifdef HAVE_D3D11
         && strcmp(backend, "d3d11")
#endif
#ifdef HAVE_D3D12
         && strcmp(backend, "d3d12")
#endif
      )
   {
      fprintf(stderr, "backend %s: vulkan or software\n", backend);
      return 2;
   }
   if (!boot)
      boot = 1;
   if (frames <= boot)
      frames = boot + 1;
   if (!state_frame)
      state_frame = boot;
   lock_init();

   core = lib_open(argv[1]);
   if (!core)
   {
      fprintf(stderr, "cannot open %s\n", argv[1]);
      return 2;
   }
   SYM(p_set_environment, void (*)(retro_environment_t), "retro_set_environment");
   SYM(p_set_video_refresh, void (*)(retro_video_refresh_t), "retro_set_video_refresh");
   SYM(p_set_audio_sample, void (*)(retro_audio_sample_t), "retro_set_audio_sample");
   SYM(p_set_audio_sample_batch, void (*)(retro_audio_sample_batch_t),
         "retro_set_audio_sample_batch");
   SYM(p_set_input_poll, void (*)(retro_input_poll_t), "retro_set_input_poll");
   SYM(p_set_input_state, void (*)(retro_input_state_t), "retro_set_input_state");
   SYM(p_init, void (*)(void), "retro_init");
   SYM(p_load_game, bool (*)(const struct retro_game_info *), "retro_load_game");
   SYM(p_run, void (*)(void), "retro_run");
   SYM(p_serialize_size, size_t (*)(void), "retro_serialize_size");
   SYM(p_serialize, bool (*)(void *, size_t), "retro_serialize");
   SYM(p_unserialize, bool (*)(const void *, size_t), "retro_unserialize");
   SYM(p_unload_game, void (*)(void), "retro_unload_game");
   SYM(p_deinit, void (*)(void), "retro_deinit");
   p_stats = (stats_fn)lib_sym(core, "parallel_gx1_stutter_stats");
   if (allocs && !allocs_init(p_run))
   {
      fprintf(stderr, "--allocs: cannot count the core's allocations here\n");
      allocs = 0;
   }
   if (!p_stats)
      fprintf(stderr, "no counters: not the stats core (make STATS=1)\n");

   run_ms = (double *)calloc(frames, sizeof(*run_ms));
   if (!run_ms)
      return 1;

   p_set_environment(env_cb);
   p_set_video_refresh(video_cb);
   p_set_audio_sample(audio_cb);
   p_set_audio_sample_batch(audio_batch_cb);
   p_set_input_poll(input_poll_cb);
   p_set_input_state(input_state_cb);
   p_init();

   memset(&game, 0, sizeof(game));
   game.path = argv[2];
   t0 = now_ms();
   if (!p_load_game(&game))
   {
      fprintf(stderr, "the core did not load %s\n", argv[2]);
      return 1;
   }
   if (!strcmp(backend, "vulkan"))
   {
      if (hw.context_type != RETRO_HW_CONTEXT_VULKAN || !neg || !vulkan_bring_up())
      {
         fprintf(stderr, "no Vulkan device\n");
         return 1;
      }
      hw.context_reset();
   }
#ifdef HAVE_D3D11
   if (!strcmp(backend, "d3d11"))
   {
      if (hw.context_type != RETRO_HW_CONTEXT_D3D11 || !d3d11_bring_up())
      {
         fprintf(stderr, "no Direct3D 11 device\n");
         return 1;
      }
      hw.context_reset();
   }
#endif
#ifdef HAVE_D3D12
   if (!strcmp(backend, "d3d12"))
   {
      if (hw.context_type != RETRO_HW_CONTEXT_D3D12 || !d3d12_bring_up())
      {
         fprintf(stderr, "no Direct3D 12 device\n");
         return 1;
      }
      hw.context_reset();
   }
#endif
#ifdef HAVE_EGL
   if (!strcmp(backend, "gl"))
   {
      if (!gl_bring_up())
      {
         fprintf(stderr, "no OpenGL context\n");
         return 1;
      }
      hw.context_reset();
   }
#endif
#ifdef HAVE_DEKO3D
   if (!strcmp(backend, "deko3d"))
   {
      if (!dk_bring_up())
      {
         fprintf(stderr, "no deko3d context\n");
         return 1;
      }
      hw.context_reset();
   }
#endif
   t_load = now_ms() - t0;

   for (frame_no = 0; frame_no < frames; frame_no++)
   {
      double t;
      if (until_new && frames_new >= until_new && frame_no > boot)
         break;
      refresh_calls = 0;
      t = now_ms();
      p_run();
      run_ms[frame_no] = now_ms() - t;
#ifdef HAVE_EGL
      if (check && !strcmp(backend, "gl"))
         gl_take_errors();
#endif
      if (refresh_calls != 1)
         bad_runs++;
      if (frame_no < boot)
         t_boot += run_ms[frame_no];
      if (frame_no + 1 == boot && p_stats)
         n_stats = p_stats(c_boot, y_boot, MAX_STATS);
      if (frame_no + 1 == boot && allocs)
         allocs_count(1);
      if (!state_done && (state_new ? frames_new >= state_new : frame_no + 1 == state_frame))
      {
         state_done = 1;
         if (state_out || state_in)
         {
            size_t size = p_serialize_size();
            void *state = NULL;
            if (state_in)
               state = read_file(state_in, &size);
            else if ((state = malloc(size)) && p_serialize(state, size))
            {
               FILE *f = fopen(state_out, "wb");
               if (f)
               {
                  fwrite(state, 1, size, f);
                  fclose(f);
               }
            }
            if (state_in && (!state || !p_unserialize(state, size)))
            {
               fprintf(stderr, "the core did not load the state %s\n", state_in);
               failed = 1;
            }
            free(state);
         }
      }
   }
   if (allocs)
      allocs_count(0);
   if (p_stats)
      p_stats(c_end, y_end, MAX_STATS);
   frames = frame_no;

   /* retro_run after boot: median, p99, max, over budget */
   for (i = boot; i < frames; i++)
      if (run_ms[i] > budget)
         over++;
   for (i = boot; i < frames; i++)
      if (run_ms[i] >= run_ms[max_frame] || max_frame < boot)
         max_frame = i;
   {
      const unsigned n = frames - boot;
      double *sorted = (double *)malloc(n * sizeof(*sorted));
      if (!sorted)
         return 1;
      memcpy(sorted, run_ms + boot, n * sizeof(*sorted));
      qsort(sorted, n, sizeof(*sorted), cmp_double);
      if (!check)
         printf("timing backend=%s load_ms=%.2f boot_ms=%.2f runs=%u run_p50_ms=%.3f "
               "run_p99_ms=%.3f run_max_ms=%.3f run_max_frame=%u over_budget=%u\n",
               backend, t_load, t_boot, n, sorted[n / 2], sorted[(n * 99) / 100],
               sorted[n - 1], max_frame, over);
      free(sorted);
   }
   printf("frames backend=%s new=%u repeat=%u bad_runs=%u\n", backend, frames_new,
         frames_repeat, bad_runs);
   if (up_width && check)
      printf("upscaler pictures=%u with_inputs=%u resets=%u\n", up_pictures, up_with_inputs,
            up_resets);
   for (i = 0; i < n_stats && i < NUM_STAT_NAMES; i++)
      printf("stat %s boot=%llu boot_mcyc=%.3f play=%llu play_mcyc=%.3f\n", stat_names[i],
            c_boot[i], (double)y_boot[i] / 1e6, c_end[i] - c_boot[i],
            (double)(y_end[i] - y_boot[i]) / 1e6);
   if (allocs)
      allocs_report(16);

   if (ram_out)
   {
      void *(*p_memory_data)(unsigned) =
            (void *(*)(unsigned))lib_sym(core, "retro_get_memory_data");
      size_t (*p_memory_size)(unsigned) =
            (size_t (*)(unsigned))lib_sym(core, "retro_get_memory_size");
      void *ram = p_memory_data ? p_memory_data(RETRO_MEMORY_SYSTEM_RAM) : NULL;
      size_t ram_size = p_memory_size ? p_memory_size(RETRO_MEMORY_SYSTEM_RAM) : 0;
      FILE *f = fopen(ram_out, "wb");
      if (!f || !ram || fwrite(ram, 1, ram_size, f) != ram_size)
      {
         fprintf(stderr, "could not write main RAM to %s\n", ram_out);
         failed = 1;
      }
      if (f)
         fclose(f);
   }

#ifdef HAVE_DEKO3D
   if (!strcmp(backend, "deko3d"))
      dk_finish();
#endif
   if (hw.context_destroy)
      hw.context_destroy();
#ifdef HAVE_EGL
   /* with what it called to take the renderer down */
   if (check && !strcmp(backend, "gl"))
   {
      gl_take_errors();
      printf("gl errors=%u\n", gl_errors);
      failed |= gl_errors != 0;
   }
#endif
#ifdef HAVE_DEKO3D
   if (!strcmp(backend, "deko3d"))
   {
      dkDeviceDestroy(dk_iface.device);
      mock_print_counts();
      failed |= mock_errors() != 0;
   }
#endif
   p_unload_game();
   p_deinit();
   free(run_ms);
   return failed || bad_runs;
}
