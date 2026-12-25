#pragma once

#include <memory>

#include <retro_atomic.h>

#include "DolphinLibretro/Video.h"
#include "VideoCommon/FrameOutput.h"

namespace Libretro
{
namespace Video
{
/* The output in use, told when the frontend is about to read the last
 * picture handed on, and asked to hand over what another thread
 * published. */
void OutputKeepReadable();
void OutputHandOver();

/* A threaded output's pictures between the GPU thread, which publishes
 * them, and the frontend's, which hands them over: the newest published
 * (pending), the one being handed over (taking) and the one shown
 * (handed), each one of the output's images (TARGET, its index) or a
 * texture handed on in place (DIRECT, the index of its description).
 * The frontend may read any of the three. */
enum
{
  PUB_NONE,
  PUB_TARGET,
  PUB_DIRECT
};

enum
{
  /* images of the output's own: the one drawn into, and the two the
   * frontend may read, as one published and not being handed over is
   * drawn into again in place */
  QUEUE_IMAGES = 3,
  /* descriptions of textures handed on in place: at most three read */
  QUEUE_DIRECT = 4
};

struct Published
{
  int kind;
  u32 index;
  /* the queue's slot it was published in (0-3) */
  u32 slot;
  const void* texture;
  u32 width;
  u32 height;
  u64 fence_value;
};

/* A published picture's description, written by the GPU thread and read
 * by the frontend's; relaxed fields, ordered by the generation that
 * names the slot. */
struct PublishedSlot
{
  /* kind << 8 | index */
  retro_atomic_int_t kind_index;
  /* width << 16 | height */
  retro_atomic_int_t size;
  retro_atomic_ptr_t texture;
  retro_atomic_64_t fence_value;
};

/* Lock-free: one producer (the GPU thread) and one consumer (the
 * frontend's thread).
 *   pending  generation published last, slot generation & 3, with
 *            QUEUE_TAKEN set once the consumer took it; 0 when none.
 *            The consumer claims it, and the producer reclaims an
 *            untaken one, each with a CAS: exactly one of them wins.
 *   taking   the picture the consumer is handing over, handed the one
 *            handed last, each (kind << 8 | index) + 1 or 0; written
 *            only by the consumer, taking before its claim.
 * The rest is the producer's own. */
struct OutputQueue
{
  PublishedSlot slots[4];
  retro_atomic_int_t pending;
  retro_atomic_int_t taking;
  retro_atomic_int_t handed;
  int generation;
  const void* direct_textures[QUEUE_DIRECT];
};

void QueueInit(OutputQueue* queue);
/* GPU thread: the image to draw the next picture into */
u32 QueueAcquireTarget(OutputQueue* queue);
/* GPU thread: a description's slot the frontend is not using */
u32 QueueFreeDirect(OutputQueue* queue);
void QueuePublish(OutputQueue* queue, int kind, u32 index, const void* texture, u32 width,
                  u32 height, u64 fence_value);
/* frontend's thread: the picture to hand over, if a new one */
bool QueueTake(OutputQueue* queue, Published* out);
/* frontend's thread: handed over, and the frontend's frame reading it
 * submitted */
void QueueHanded(OutputQueue* queue);
bool QueueHolds(OutputQueue* queue, const void* texture);
/* the textures handed on in place that the frontend may read, at most
 * three */
u32 QueueHeldDirect(OutputQueue* queue, const void** textures);

/* What each sync index of the frontend can name: the frontend reads the
 * picture where it is drawn, so there is one target per index the
 * frontend can be reading from while the next picture is drawn. */
enum
{
  OUTPUT_MAX_SLOTS = 32
};

#ifdef _WIN32
/* Direct3D 11: with version 2 of the interface one target per sync
 * index, named with set_texture and read where it is; with version 1
 * one target, which the frontend reads from pixel shader slot 0 while
 * video_refresh runs. */
class DX11Output final : public FrameOutput
{
public:
  DX11Output(retro_hw_render_interface_d3d11* v2, u32 width, u32 height);
  ~DX11Output();
  bool Create();

  struct gfx_framebuffer* Acquire();
  void Present();
  bool PresentTexture(const struct gfx_texture* texture, u32 width, u32 height);
  u32 GetWidth() const { return m_width; }
  u32 GetHeight() const { return m_height; }

private:
  struct gfx_texture* m_textures[OUTPUT_MAX_SLOTS] = {};
  struct gfx_framebuffer* m_framebuffers[OUTPUT_MAX_SLOTS] = {};
  retro_hw_render_interface_d3d11* m_v2;   /* NULL on version 1 */
  u32 m_width;
  u32 m_height;
  u32 m_current;
};

/* Direct3D 12: with version 2 of the interface one target per sync
 * index, handed over with the fence its picture completes on and read
 * where it is; with version 1 one target, which the frontend copies.
 * Threaded, the GPU thread draws and publishes and the frontend's thread
 * hands over (OutputQueue), and a texture handed on in place is kept in
 * the state the frontend reads it in at every execution while the
 * frontend may read it. */
class DX12Output final : public FrameOutput
{
public:
  DX12Output(retro_hw_render_interface_d3d12* iface, u32 width, u32 height, bool threaded);
  ~DX12Output();
  bool Create();

  struct gfx_framebuffer* Acquire();
  void Present();
  bool PresentTexture(const struct gfx_texture* texture, u32 width, u32 height);
  void KeepReadable();
  bool IsTextureHeld(const struct gfx_texture* texture);
  bool HandOver();
  u32 GetWidth() const { return m_width; }
  u32 GetHeight() const { return m_height; }

private:
  void Hand(dx12_texture* texture, u32 width, u32 height);
  void Publish(int kind, u32 index, dx12_texture* texture, u32 width, u32 height);
  static void BeforeExecute(void* opaque);

  bool m_threaded;
  OutputQueue m_queue;

  dx12_texture* m_textures[OUTPUT_MAX_SLOTS] = {};
  dx12_framebuffer* m_framebuffers[OUTPUT_MAX_SLOTS] = {};
  /* A texture handed on where it is: version 2 reads it until another
   * picture is handed on, so it is kept in the state the frontend reads
   * it in meanwhile. */
  dx12_texture* m_direct;
  retro_hw_render_interface_d3d12* m_iface;
  u32 m_width;
  u32 m_height;
  u32 m_current;
  bool m_v2;
};
#endif

#ifdef HAS_VULKAN
/* Vulkan: one image per sync index, read by the frontend where it is,
 * in shader-read layout, on the queue both submit to.
 *
 * Threaded, the GPU thread draws and publishes and the frontend's thread
 * hands over (OutputQueue), and a texture handed on in place is kept in
 * shader-read layout at every submission while the frontend may read
 * it. */
class VKOutput final : public FrameOutput
{
public:
  VKOutput(retro_hw_render_interface_vulkan* iface, u32 width, u32 height, bool threaded);
  ~VKOutput();
  bool Create();

  struct gfx_framebuffer* Acquire();
  void Present();
  bool PresentTexture(const struct gfx_texture* texture, u32 width, u32 height);
  void KeepReadable();
  bool IsTextureHeld(const struct gfx_texture* texture);
  bool HandOver();
  u32 GetWidth() const { return m_width; }
  u32 GetHeight() const { return m_height; }

private:
  void DropDirect();
  static void BeforeSubmit(void* opaque, VkCommandBuffer command_buffer);

  bool m_threaded;
  OutputQueue m_queue;
  retro_vulkan_image m_direct_images[QUEUE_DIRECT];

  retro_vulkan_image m_images[OUTPUT_MAX_SLOTS];
  vulkan_texture_t* m_textures[OUTPUT_MAX_SLOTS] = {};
  vulkan_framebuffer_t* m_framebuffers[OUTPUT_MAX_SLOTS] = {};
  /* A texture handed on where it is, through its 2D view: the frontend
   * reads it until another picture is handed on, so it is kept in
   * shader-read layout meanwhile. */
  retro_vulkan_image m_direct_image;
  vulkan_texture_t* m_direct;
  retro_hw_render_interface_vulkan* m_iface;
  u32 m_width;
  u32 m_height;
  u32 m_current;
};
#endif
}  // namespace Video
}  // namespace Libretro
