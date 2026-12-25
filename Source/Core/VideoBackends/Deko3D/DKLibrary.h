/* SPDX-License-Identifier: GPL-2.0-or-later */
/* deko3d as the backend calls it: the frontend's copy, whose connection to
 * the GPU is in the library. Every function of it that is called is listed
 * and weak, so that the core links into a frontend without deko3d, which
 * gets another renderer (deko_have_library). */

#ifndef VIDEOBACKENDS_DEKO3D_DKLIBRARY_H
#define VIDEOBACKENDS_DEKO3D_DKLIBRARY_H

#include <libretro_deko3d.h>

#define DEKO_LIBRARY(F) \
   F(dkCmdBufAddMemory) F(dkCmdBufBarrier) F(dkCmdBufBindBlendStates) \
   F(dkCmdBufBindColorState) F(dkCmdBufBindColorWriteState) \
   F(dkCmdBufBindDepthStencilState) F(dkCmdBufBindIdxBuffer) \
   F(dkCmdBufBindImageDescriptorSet) F(dkCmdBufBindMultisampleState) \
   F(dkCmdBufBindRasterizerState) F(dkCmdBufBindRenderTargets) \
   F(dkCmdBufBindSamplerDescriptorSet) F(dkCmdBufBindShaders) \
   F(dkCmdBufBindStorageBuffers) F(dkCmdBufBindTextures) F(dkCmdBufBindUniformBuffers) \
   F(dkCmdBufBindVtxAttribState) F(dkCmdBufBindVtxBufferState) F(dkCmdBufBindVtxBuffers) \
   F(dkCmdBufClear) F(dkCmdBufClearColor) F(dkCmdBufClearDepthStencil) \
   F(dkCmdBufCopyBufferToImage) F(dkCmdBufCopyImage) F(dkCmdBufCopyImageToBuffer) \
   F(dkCmdBufCreate) F(dkCmdBufDestroy) F(dkCmdBufDraw) F(dkCmdBufDrawIndexed) \
   F(dkCmdBufFinishList) F(dkCmdBufPushData) F(dkCmdBufReplayCmds) \
   F(dkCmdBufReportCounter) F(dkCmdBufSetPrimitiveRestart) F(dkCmdBufSetScissors) \
   F(dkCmdBufSetViewportSwizzles) F(dkCmdBufSetViewports) F(dkFenceWait) \
   F(dkImageDescriptorInitialize) F(dkImageInitialize) F(dkImageLayoutGetAlignment) \
   F(dkImageLayoutGetSize) F(dkImageLayoutInitialize) F(dkMemBlockCreate) \
   F(dkMemBlockDestroy) F(dkMemBlockFlushCpuCache) F(dkMemBlockGetCpuAddr) \
   F(dkMemBlockGetGpuAddr) F(dkQueueCreate) F(dkQueueDestroy) F(dkQueueFlush) \
   F(dkQueueIsInErrorState) F(dkQueueSignalFence) F(dkQueueSubmitCommands) \
   F(dkQueueWaitIdle) F(dkSamplerDescriptorInitialize) F(dkShaderInitialize)

#pragma weak dkCmdBufAddMemory
#pragma weak dkCmdBufBarrier
#pragma weak dkCmdBufBindBlendStates
#pragma weak dkCmdBufBindColorState
#pragma weak dkCmdBufBindColorWriteState
#pragma weak dkCmdBufBindDepthStencilState
#pragma weak dkCmdBufBindIdxBuffer
#pragma weak dkCmdBufBindImageDescriptorSet
#pragma weak dkCmdBufBindMultisampleState
#pragma weak dkCmdBufBindRasterizerState
#pragma weak dkCmdBufBindRenderTargets
#pragma weak dkCmdBufBindSamplerDescriptorSet
#pragma weak dkCmdBufBindShaders
#pragma weak dkCmdBufBindStorageBuffers
#pragma weak dkCmdBufBindTextures
#pragma weak dkCmdBufBindUniformBuffers
#pragma weak dkCmdBufBindVtxAttribState
#pragma weak dkCmdBufBindVtxBufferState
#pragma weak dkCmdBufBindVtxBuffers
#pragma weak dkCmdBufClear
#pragma weak dkCmdBufClearColor
#pragma weak dkCmdBufClearDepthStencil
#pragma weak dkCmdBufCopyBufferToImage
#pragma weak dkCmdBufCopyImage
#pragma weak dkCmdBufCopyImageToBuffer
#pragma weak dkCmdBufCreate
#pragma weak dkCmdBufDestroy
#pragma weak dkCmdBufDraw
#pragma weak dkCmdBufDrawIndexed
#pragma weak dkCmdBufFinishList
#pragma weak dkCmdBufPushData
#pragma weak dkCmdBufReplayCmds
#pragma weak dkCmdBufReportCounter
#pragma weak dkCmdBufSetPrimitiveRestart
#pragma weak dkCmdBufSetScissors
#pragma weak dkCmdBufSetViewportSwizzles
#pragma weak dkCmdBufSetViewports
#pragma weak dkFenceWait
#pragma weak dkImageDescriptorInitialize
#pragma weak dkImageInitialize
#pragma weak dkImageLayoutGetAlignment
#pragma weak dkImageLayoutGetSize
#pragma weak dkImageLayoutInitialize
#pragma weak dkMemBlockCreate
#pragma weak dkMemBlockDestroy
#pragma weak dkMemBlockFlushCpuCache
#pragma weak dkMemBlockGetCpuAddr
#pragma weak dkMemBlockGetGpuAddr
#pragma weak dkQueueCreate
#pragma weak dkQueueDestroy
#pragma weak dkQueueFlush
#pragma weak dkQueueIsInErrorState
#pragma weak dkQueueSignalFence
#pragma weak dkQueueSubmitCommands
#pragma weak dkQueueWaitIdle
#pragma weak dkSamplerDescriptorInitialize
#pragma weak dkShaderInitialize

#endif
