/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Crypto/IosCrypto.h"

#include <stdlib.h>
#include <string.h>

#include <crypto/crypto.h>
#include <lrc_hash.h>

/* The commands, all IOCtlVs */
enum
{
   AES_COPY    = 0x00,
   AES_ENCRYPT = 0x02,
   AES_DECRYPT = 0x03,

   SHA_INIT       = 0x00,
   SHA_CONTRIBUTE = 0x01,
   SHA_FINALIZE   = 0x02
};

#define SHA_DIGEST_SIZE 20

typedef struct aes_device
{
   ios_device_t base;
   /* For input that the output goes over, grown by doubling and kept */
   uint8_t *buffer;
   size_t capacity;
} aes_device_t;

static void aes_device_destroy(ios_device_t *device)
{
   aes_device_t *const aes = (aes_device_t*)device;
   free(aes->buffer);
   free(aes);
}

static uint8_t *aes_device_buffer(aes_device_t *aes, size_t size)
{
   if (size > aes->capacity)
   {
      size_t capacity = aes->capacity ? aes->capacity : 64;
      uint8_t *grown;
      while (capacity < size)
         capacity *= 2;
      grown = (uint8_t*)realloc(aes->buffer, capacity);
      if (!grown)
         return NULL;
      aes->buffer   = grown;
      aes->capacity = capacity;
   }
   return aes->buffer;
}

static int32_t aes_copy(const memory_manager_t *memory, const ios_ioctlv_request_t *request)
{
   const mem_buffer_t *const in  = &request->in_vectors[0];
   const mem_buffer_t *const out = &request->io_vectors[0];
   const uint8_t *input;
   uint8_t *output;

   if (!ios_ioctlv_has(request, 1, 1))
      return IPC_EINVAL;
   if (!in->size)
      return IPC_SUCCESS;
   input  = mem_get_pointer_for_range(memory, in->address, in->size);
   output = mem_get_pointer_for_range(memory, out->address, in->size);
   if (!input || !output)
      return IPC_EINVAL;
   memmove(output, input, in->size);
   return IPC_SUCCESS;
}

static bool is_block(const mem_buffer_t *vector)
{
   return vector->size == AES_BLOCK_SIZE && !(vector->address & 3);
}

static int32_t aes_crypt(aes_device_t *aes, const ios_ioctlv_request_t *request)
{
   const memory_manager_t *const memory = aes->base.kernel->memory;
   const mem_buffer_t *const in  = &request->in_vectors[0];
   const mem_buffer_t *const out = &request->io_vectors[0];
   const uint8_t *input;
   const uint8_t *key;
   uint8_t *output;
   uint8_t *iv_memory;
   uint8_t iv[AES_BLOCK_SIZE];
   struct aes_ctx context;
   size_t size;

   if (!ios_ioctlv_has(request, 2, 2) || !is_block(&request->in_vectors[1])
         || !is_block(&request->io_vectors[1]))
      return IPC_EINVAL;
   input     = mem_get_pointer_for_range(memory, in->address, in->size);
   key       = mem_get_pointer_for_range(memory, request->in_vectors[1].address, AES_BLOCK_SIZE);
   output    = mem_get_pointer_for_range(memory, out->address, out->size);
   iv_memory = mem_get_pointer_for_range(memory, request->io_vectors[1].address, AES_BLOCK_SIZE);
   if ((!input && in->size) || (!output && out->size) || !key || !iv_memory)
      return IPC_EINVAL;

   size = out->size < in->size ? out->size : in->size;
   /* Whole blocks only: with any other size there is no output and the IV stays */
   if (size % AES_BLOCK_SIZE)
      size = 0;
   memcpy(iv, iv_memory, sizeof(iv));
   aes_init(&context, key, AES_BLOCK_SIZE);
   if (size)
   {
      /* From memory to memory; the input is copied first when the output would go over it */
      if (input < output + size && output < input + size)
      {
         uint8_t *const copy = aes_device_buffer(aes, size);
         if (!copy)
            return IPC_EINVAL;
         memcpy(copy, input, size);
         input = copy;
      }
      if (request->request == AES_ENCRYPT)
         aes_cbc_encrypt(&context, iv, input, output, size);
      else
         aes_cbc_decrypt(&context, iv, input, output, size);
   }
   if (out->size > size)
      memset(output + size, 0, out->size - size);
   memcpy(iv_memory, iv, sizeof(iv));
   return IPC_SUCCESS;
}

static ios_reply_t aes_device_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   switch (request->request)
   {
      case AES_COPY:
         return ios_reply(aes_copy(device->kernel->memory, request));
      case AES_ENCRYPT:
      case AES_DECRYPT:
         return ios_reply(aes_crypt((aes_device_t*)device, request));
   }
   return ios_reply(IPC_EINVAL);
}

ios_device_t *ios_aes_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      aes_device_destroy, NULL, NULL, NULL, NULL, NULL, NULL, NULL, aes_device_ioctlv, NULL, false
   };
   aes_device_t *const aes = (aes_device_t*)calloc(1, sizeof(*aes));
   if (!aes)
      return NULL;
   ios_device_init(&aes->base, &ops, kernel, "/dev/aes", IOS_DEVICE_STATIC);
   return &aes->base;
}

/* The engine's context: the state and how many bytes there were, low word first. It is in host
 * byte order in memory. */
typedef struct sha_context
{
   uint32_t states[5];
   uint32_t length[2];
} sha_context_t;

/* The stream counts bits. Only whole blocks pass between commands. */
static void sha_context_to_stream(const sha_context_t *context, struct sha1_state *stream)
{
   const uint64_t bytes = ((uint64_t)context->length[1] << 32) | context->length[0];
   int i;
   for (i = 0; i < 5; i++)
      stream->digest[i] = context->states[i];
   stream->length_low  = (uint32_t)(bytes << 3);
   stream->length_high = (uint32_t)(bytes >> 29);
   memset(stream->block, 0, sizeof(stream->block));
   stream->block_index = (int)(bytes & 63);
   stream->computed    = 0;
   stream->corrupted   = 0;
}

static void sha_context_from_stream(sha_context_t *context, const struct sha1_state *stream)
{
   const uint64_t bytes = (((uint64_t)stream->length_high << 32) | stream->length_low) >> 3;
   int i;
   for (i = 0; i < 5; i++)
      context->states[i] = stream->digest[i];
   context->length[0] = (uint32_t)bytes;
   context->length[1] = (uint32_t)(bytes >> 32);
}

static ios_reply_t sha_device_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   memory_manager_t *const memory = device->kernel->memory;
   uint8_t digest[SHA_DIGEST_SIZE];
   struct sha1_state stream;
   sha_context_t context = {{0}, {0}};
   bool ok               = true;

   if (request->request > SHA_FINALIZE || !ios_ioctlv_has(request, 1, 2))
      return ios_reply(IPC_EINVAL);

   if (request->request == SHA_INIT)
      sha1_stream_init(&stream);
   else
   {
      const uint32_t size = request->in_vectors[0].size;
      const uint8_t *const input =
            mem_get_pointer_for_range(memory, request->in_vectors[0].address, size);

      mem_copy_from_emu(memory, &context, request->io_vectors[0].address, sizeof(context));
      sha_context_to_stream(&context, &stream);
      if (!input && size)
         ok = false;
      else
         sha1_stream_update(&stream, input, size);
      if (ok && request->request == SHA_FINALIZE)
         ok = sha1_stream_final(&stream, digest);
   }

   sha_context_from_stream(&context, &stream);
   mem_copy_to_emu(memory, request->io_vectors[0].address, &context, sizeof(context));
   if (ok && request->request == SHA_FINALIZE)
      mem_copy_to_emu(memory, request->io_vectors[1].address, digest, sizeof(digest));
   return ios_reply(ok ? IPC_SUCCESS : IPC_EACCES);
}

ios_device_t *ios_sha_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, sha_device_ioctlv, NULL, false
   };
   ios_device_t *const device = (ios_device_t*)malloc(sizeof(*device));
   if (device)
      ios_device_init(device, &ops, kernel, "/dev/sha", IOS_DEVICE_STATIC);
   return device;
}
