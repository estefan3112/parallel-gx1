// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Common/CodePtrMap.h"
#include "Common/CommonTypes.h"
#include "Common/MemoryUtil.h"
#include "Common/SmallRangeSet.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/PPCAnalyst.h"

class JitBase;
struct JitBlock;

// Where the blocks' exits are kept: chunks of LINK_ARENA_CHUNK bytes, handed out in turn, kept
// when the cache is cleared and handed out again from the first. The first LINK_ARENA_START are
// one allocation made with the cache.
enum
{
  LINK_ARENA_CHUNK = 256 * 1024,
  LINK_ARENA_START = 32
};
struct LinkDataArena
{
  u8** chunks = nullptr;
  size_t num_chunks = 0;
  size_t chunks_cap = 0;
  size_t current = 0;  // the chunk handed out from
  size_t used = 0;     // bytes of it handed out
  u8* start = nullptr;  // the first LINK_ARENA_START chunks
};

// Code space destroyed blocks took, given back when the JIT next compiles; room for
// CODE_RANGES_START from the start
enum
{
  CODE_RANGES_START = 4096
};
struct CodeRange
{
  u8* from;
  u8* to;
};
struct CodeRangeList
{
  CodeRange* data = nullptr;
  size_t count = 0;
  size_t cap = 0;

  const CodeRange* begin() const { return data; }
  const CodeRange* end() const { return data + count; }
};
void code_range_list_init(CodeRangeList* list);
void code_range_list_push(CodeRangeList* list, u8* from, u8* to);
void code_range_list_push_joined(CodeRangeList* list, u8* from, u8* to);
void code_range_list_free(CodeRangeList* list);

// A block's place in one macro block's list of the blocks it holds (JitBaseBlockCache's
// block_range_map), and the next of the block's own.
struct JitRangeNode
{
  JitBlock* block;
  JitRangeNode* next_in_range;
  JitRangeNode* prev_in_range;
  JitRangeNode* next_of_block;
  u32 macro_block;
};

// offsetof is only conditionally supported for non-standard layout types,
// so this struct needs to have a standard layout.
struct JitBlockData
{
  // Memory range this code block takes up in near and far code caches.
  u8* near_begin;
  u8* near_end;
  u8* far_begin;
  u8* far_end;

  // The normal entry point for the block, returned by Dispatch().
  u8* normalEntry;

  // The features that this block was compiled with support for.
  u32 feature_flags;
  // The effective address (PC) for the beginning of the block.
  u32 effectiveAddress;
  // The physical address of the code represented by this block.
  // Various maps in the cache are indexed by this (block_map
  // and valid_block in particular). This is useful because of
  // of the way the instruction cache works on PowerPC.
  u32 physicalAddress;
  // The number of PPC instructions represented by this block. Mostly
  // useful for logging.
  u32 originalSize;
  // This tracks the position of this block within the fast block cache.
  // We only allow each block to have one map entry.
  size_t fast_block_map_index;
};
static_assert(std::is_standard_layout_v<JitBlockData>, "JitBlockData must have a standard layout");

// A JitBlock is a block of compiled code which corresponds to the PowerPC
// code at a given address.
//
// The notion of the address of a block is a bit complicated because of the
// way address translation works, but basically it's the combination of an
// effective address, the address translation bits in MSR, and the physical
// address.
struct JitBlock : public JitBlockData
{
  bool OverlapsPhysicalRange(u32 address, u32 length) const;

  // Information about exits to a known address from this block.
  // This is used to implement block linking.
  struct LinkData
  {
    u8* exitPtrs;  // to be able to rewrite the exit jump
#ifdef _M_ARM_64
    const u8* exitFarcode;
#endif
    u32 exitAddress;
    bool linkStatus;  // is it already linked?
    bool call;

    // While the block is in the cache, the other exits to exitAddress, in a list the cache finds
    // by that address: owner is the block, null when this exit is in no list.
    JitBlock* owner = nullptr;
    LinkData* next_to = nullptr;
    LinkData* prev_to = nullptr;
  };

  // The block's exits, in the cache's arena: the list being compiled is the arena's last, and grows
  // in place; a block made in a destroyed one's place keeps its room.
  struct LinkDataList
  {
    LinkData* data = nullptr;
    u32 count = 0;
    u32 cap = 0;
    LinkDataArena* arena = nullptr;

    LinkData* begin() { return data; }
    LinkData* end() { return data + count; }
    const LinkData* begin() const { return data; }
    const LinkData* end() const { return data + count; }
    void clear() { count = 0; }
    void push_back(const LinkData& exit);
  };
  LinkDataList linkData;

  // This set stores all physical addresses of all occupied instructions.
  SmallRangeSet physical_addresses;

  // A hash of the code it was made from, at physical_addresses taken from physicalAddress; 0 when
  // that code was not in RAM. A guest invalidation only suspends a block with one: out of the
  // lookups and the lists by physical address, in the cache's list of those at its effective
  // address, physical_addresses where it was. Jit takes it
  // back before it compiles that address, wherever its page is in RAM now, if the code there is
  // the same.
  u64 code_hash = 0;
  // The instructions it was made from as they were fetched, which is through the emulated
  // instruction cache: where from, as runs of effective addresses, and a hash of the words. A
  // block is taken back only where a fetch would give those words now, and the fetches are
  // then made, so that the instruction cache is left as a compile would leave it. With two
  // lines of the code in one of the cache's sets the order of the fetches counts: the runs are
  // then every fetch in order, fetch_ordered. No runs: more of them than fit, and such a block
  // is not suspended.
  static constexpr u32 FETCH_RUNS = PPCAnalyst::CodeBlock::FETCH_RUNS;
  u32 fetch_from[FETCH_RUNS];
  u32 fetch_count[FETCH_RUNS];
  u32 num_fetch_runs = 0;
  u64 fetch_hash = 0;
  bool fetch_ordered = false;
  // Compiled with what profiling found of the gather pipe writes in it: an exception check
  // after them that a compile without it would not have made
  bool learned_fifo = false;
  JitBlock* next_suspended = nullptr;
  JitBlock* prev_suspended = nullptr;
  // In the cache's list of all suspended blocks, oldest first
  JitBlock* newer_suspended = nullptr;
  JitBlock* older_suspended = nullptr;

  // The next block at the same physical address, in the cache's list of them; the next free one
  // while this one is free. A block goes back to the cache's pool when it is destroyed, keeping
  // linkData's and physical_addresses' storage for the next block made in its place.
  JitBlock* next_at_address = nullptr;
  // The macro blocks it is in, one node each
  JitRangeNode* range_nodes = nullptr;
  // Code that runs on into the next page, in one page each side: that page's effective address
  // and the physical page it is at, which can be anywhere in RAM apart from the first
  u32 second_page_ea = 0;
  u32 second_page_pa = 0;
  bool two_pages = false;
  bool suspended = false;
  bool in_use = false;
  // Suspended with its entry sending whatever comes in to the dispatcher, links kept: the first
  // bytes of its code, kept here, are put back when it is taken back
  bool entry_closed = false;
  // An exit to it may have been left unlinked since it last linked those coming in
  bool incoming_unlinked = false;
  u8 entry_code[8];
};

CODE_PTR_MAP_DEFINE(jit_link_lists, JitBlock::LinkData*);
CODE_PTR_MAP_DEFINE(jit_block_lists, JitBlock*);
CODE_PTR_MAP_DEFINE(jit_range_lists, JitRangeNode*);

typedef void (*CompiledCode)();

// This is essentially just an std::bitset, but Visual Studia 2013's
// implementation of std::bitset is slow.
class ValidBlockBitSet final
{
public:
  enum
  {
    // ValidBlockBitSet covers the whole 32-bit address-space in 32-byte
    // chunks.
    // FIXME: Maybe we can get away with less? There isn't any actual
    // RAM in most of this space.
    VALID_BLOCK_MASK_SIZE = (1ULL << 32) / 32,
    // The number of elements in the allocated array. Each u32 contains 32 bits.
    VALID_BLOCK_ALLOC_ELEMENTS = VALID_BLOCK_MASK_SIZE / 32
  };
  // Directly accessed by Jit64. 16 MiB of pages the system hands over zeroed and untouched
  // (calloc zeroes them itself where its heap has room): only the pages a block sets are written.
  u32* m_valid_block;
  // the words Set has written since the last ClearAll: [m_lo, m_hi)
  u32 m_lo;
  u32 m_hi;

  ValidBlockBitSet()
      : m_valid_block(static_cast<u32*>(
            common_allocate_memory_pages(VALID_BLOCK_ALLOC_ELEMENTS * sizeof(u32)))),
        m_lo(VALID_BLOCK_ALLOC_ELEMENTS), m_hi(0)
  {
  }
  ~ValidBlockBitSet()
  {
    if (m_valid_block)
      common_free_memory_pages(m_valid_block, VALID_BLOCK_ALLOC_ELEMENTS * sizeof(u32));
  }
  ValidBlockBitSet(const ValidBlockBitSet&) = delete;
  ValidBlockBitSet& operator=(const ValidBlockBitSet&) = delete;

  void Set(u32 bit)
  {
    const u32 word = bit / 32;
    m_valid_block[word] |= 1u << (bit % 32);
    if (word < m_lo)
      m_lo = word;
    if (word >= m_hi)
      m_hi = word + 1;
  }
  void Clear(u32 bit) { m_valid_block[bit / 32] &= ~(1u << (bit % 32)); }
  /* only the words set since the last: the rest are zero already */
  void ClearAll()
  {
    if (m_lo < m_hi)
      memset(m_valid_block + m_lo, 0, sizeof(u32) * (m_hi - m_lo));
    m_lo = VALID_BLOCK_ALLOC_ELEMENTS;
    m_hi = 0;
  }
  bool Test(u32 bit) const { return (m_valid_block[bit / 32] & (1u << (bit % 32))) != 0; }
};

class JitBaseBlockCache
{
public:
  // The size of the fast map is determined like this:
  // ((4 GiB guest memory space) / (4-byte alignment) * sizeof(JitBlock*)) << (3 feature flag bits)
  static constexpr u64 FAST_BLOCK_MAP_SIZE = 0x10'0000'0000;
  static constexpr u32 FAST_BLOCK_MAP_FALLBACK_ELEMENTS = 0x10000;
  static constexpr u32 FAST_BLOCK_MAP_FALLBACK_MASK = FAST_BLOCK_MAP_FALLBACK_ELEMENTS - 1;

  explicit JitBaseBlockCache(JitBase& jit);
  ~JitBaseBlockCache();

  void Init();
  void Shutdown();
  void Clear();
  // Every block suspended, its code kept: each is taken back where its code is in RAM again
  // at its address, as one the game invalidated is. For when all of RAM may have changed.
  // With what profiling found of the code forgotten, the blocks made with it go: a loaded state
  // runs as it does from a cleared cache. Kept, a compile makes what it made before.
  void SuspendAll(bool forget_learned);

  // Code Cache
  u8** GetEntryPoints();
  JitBlock** GetFastBlockMapFallback();

  JitBlock* AllocateBlock(u32 em_address);
  void FinalizeBlock(JitBlock& block, bool block_link, const PPCAnalyst::CodeBlock& code_block,
                     const PPCAnalyst::CodeOp* code_buffer);

  // Look for the block in the slow but accurate way.
  // This function shall be used if FastLookupIndexForAddress() failed.
  // This might return nullptr if there is no such block.
  JitBlock* GetBlockFromStartAddress(u32 em_address, u32 feature_flags);

  // Get the normal entry for the block associated with the current program
  // counter. This will JIT code if necessary. (This is the reference
  // implementation; high-performance JITs will want to use a custom
  // assembly version.)
  const u8* Dispatch();

  // The block suspended at the address whose code is there again, back in the lookups and
  // linked: what Jit tries before it compiles
  bool ResumeBlock(u32 em_address, u32 feature_flags);

  void InvalidateICache(u32 address, u32 length, bool forced);
  void InvalidateICacheLine(u32 address);
  void ErasePhysicalRange(u32 address, u32 length, bool suspend = false);

  u32* GetBlockBitSet() const;

protected:
  // These branch to the JIT's block cache, which does its part of each
  void DestroyBlock(JitBlock& block);
  void WriteLinkBlock(const JitBlock::LinkData& source, const JitBlock* dest);
  void WriteDestroyBlock(const JitBlock& block);
  bool WriteCloseEntry(JitBlock& block);
  void WriteOpenEntry(JitBlock& block);
  // What every block cache does when it destroys a block
  void DestroyBlockCommon(JitBlock& block);

  JitBase& m_jit;

private:
  void LinkBlockExits(JitBlock& block);
  void LinkIncoming(JitBlock& block);
  void LinkBlock(JitBlock& block);
  void NoteUnlinkedExits(u32 address, u32 feature_flags);
  bool UnlinkBlock(const JitBlock& block);
  void InvalidateICacheInternal(u32 physical_address, u32 address, u32 length, bool forced);

  JitBlock* MoveBlockIntoFastCache(u32 em_address, u32 feature_flags);
  bool TranslateCodeAddress(u32 em_address, u32 feature_flags, u32* physical_address);
  JitBlock* FindBlock(u32 em_address, u32 physical_address, u32 feature_flags);
  void NoteFetches(JitBlock& block, const PPCAnalyst::CodeBlock& code_block,
                   const PPCAnalyst::CodeOp* code_buffer);
  void NoteFetchesInOrder(JitBlock& block, const PPCAnalyst::CodeBlock& code_block,
                          const PPCAnalyst::CodeOp* code_buffer);
  bool FetchesMatch(const JitBlock& block);
  void FetchAgain(const JitBlock& block);

  // Fast but risky block lookup based on fast_block_map.
  size_t FastLookupIndexForAddress(u32 address, u32 msr);

  JitBlock* TakeBlock();
  void ReleaseBlock(JitBlock* block);

  // links_to hold all exit points of all valid blocks in a reverse way.
  // It is used to query all blocks which links to an address: by the destination PC, the list of
  // exits to it (LinkData::next_to).
  jit_link_lists_t links_to;

  // The blocks by the physical address of the entry point, each a list in the order they were made
  // (JitBlock::next_at_address). This is used to query the block based on the current PC in a
  // slow way.
  jit_block_lists_t block_map;

  // Effective address -> the suspended blocks there, newest first (JitBlock::next_suspended)
  jit_block_lists_t suspended_map;
  JitBlock* m_oldest_suspended = nullptr;
  JitBlock* m_newest_suspended = nullptr;
  u32 m_num_suspended = 0;
  bool m_clearing = false;
  // PlaceBlock's: where the block being placed has its code now
  SmallRangeSet m_placed_ranges;

  // Where the blocks live: chunks of BLOCK_CHUNK, never given back while the cache is, and the
  // free ones in a list. A block made where one was destroyed allocates nothing. The first
  // BLOCK_CHUNKS_START chunks are one allocation made with the cache, its blocks handed out in
  // turn: m_blocks_made of all the chunks' have been.
  static constexpr size_t BLOCK_CHUNK = 1024;
  static constexpr size_t BLOCK_CHUNKS_START = 32;
  JitBlock** m_block_chunks = nullptr;
  size_t m_num_block_chunks = 0;
  size_t m_block_chunks_cap = 0;
  size_t m_blocks_made = 0;
  JitBlock* m_block_start = nullptr;
  JitBlock* m_free_blocks = nullptr;
  JitBlock* BlockAt(size_t index) const
  {
    return &m_block_chunks[index / BLOCK_CHUNK][index % BLOCK_CHUNK];
  }

  // Where the blocks' exits are
  LinkDataArena m_link_arena;

  // Range of overlapping code indexed by a masked physical address.
  // This is used for invalidation of memory regions. The range is grouped
  // in macro blocks of each 0x100 bytes.
  static constexpr u32 BLOCK_RANGE_SIZE = 0x100;
  static constexpr u32 BLOCK_RANGE_MAP_MASK = ~(BLOCK_RANGE_SIZE - 1);
  // By macro block, the list of the blocks in it.
  jit_range_lists_t block_range_map;

  void AddToMacroBlock(JitBlock* block, u32 macro_block);
  void LeaveMacroBlocks(JitBlock* block);
  void EraseInMacroBlock(u32 macro_block, u32 address, u32 length, bool suspend);
  // The versions of the code at one effective address kept suspended, and the blocks suspended
  // in all: past that the oldest are destroyed, so their code space is used again
  static constexpr u32 SUSPENDED_VERSIONS = 3;
  static constexpr u32 SUSPENDED_BLOCKS = 16384;
  void FindSecondPage(JitBlock& block, const PPCAnalyst::CodeBlock& code_block,
                      const PPCAnalyst::CodeOp* code_buffer);
  bool MapCodeAddress(const JitBlock& block, u32 address, u32 first_page, u32 second_page,
                      u32* mapped, u32* key) const;
  bool HashCode(const JitBlock& block, u32 first_page, u32 second_page, u64* hash) const;
  bool SuspendBlock(JitBlock& block);
  void RelistSuspended();
  void LeaveSuspended(JitBlock& block);
  void EraseBlock(JitBlock* block);
  void LeavePhysicalLists(JitBlock* block);
  void PlaceBlock(JitBlock* block, u32 first_page, u32 second_page);
  JitBlock* ResumeSuspendedBlock(u32 em_address, u32 physical_address, u32 feature_flags);

  // The nodes, in chunks of RANGE_NODE_CHUNK the cache keeps, the free ones in a list; the first
  // RANGE_NODE_CHUNKS_START are one allocation made with the cache, its nodes handed out in
  // turn: m_range_nodes_made of all the chunks' have been
  static constexpr size_t RANGE_NODE_CHUNK = 4096;
  static constexpr size_t RANGE_NODE_CHUNKS_START = 16;
  JitRangeNode** m_range_node_chunks = nullptr;
  size_t m_num_range_node_chunks = 0;
  size_t m_range_node_chunks_cap = 0;
  size_t m_range_nodes_made = 0;
  JitRangeNode* m_range_node_start = nullptr;
  JitRangeNode* m_free_range_nodes = nullptr;

  // This bitsets shows which cachelines overlap with any blocks.
  // It is used to provide a fast way to query if no icache invalidation is needed.
  ValidBlockBitSet valid_block;

  // This contains the entry points for each block.
  // It is used by the assembly dispatcher to quickly
  // know where to jump based on pc and msr bits.
  lazy_region_t m_entry_points_arena;
  u8** m_entry_points_ptr = nullptr;

  // An alternative for the above but without a shm segment
  // in case the shm memory region couldn't be allocated.
  JitBlock* m_fast_block_map_fallback[FAST_BLOCK_MAP_FALLBACK_ELEMENTS] =
      {};  // start_addr & mask -> number
};
