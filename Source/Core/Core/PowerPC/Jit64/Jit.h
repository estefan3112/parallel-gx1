// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// ========================
// See comments in Jit.cpp.
// ========================

// Mystery: Capcom vs SNK 800aa278

// CR flags approach:
//   * Store that "N+Z flag contains CR0" or "S+Z flag contains CR3".
//   * All flag altering instructions flush this
//   * A flush simply does a conditional write to the appropriate CRx.
//   * If flag available, branch code can become absolutely trivial.

// Settings
// ----------
#pragma once

#include "Common/CommonTypes.h"
#include "Common/FreeRangeSet.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/Jit64/JitAsm.h"
#include "Core/PowerPC/Jit64/RegCache/FPURegCache.h"
#include "Core/PowerPC/Jit64/RegCache/GPRRegCache.h"
#include "Core/PowerPC/Jit64/RegCache/JitRegCache.h"
#include "Core/PowerPC/Jit64Common/BlockCache.h"
#include "Core/PowerPC/Jit64Common/Jit64AsmCommon.h"
#include "Core/PowerPC/Jit64Common/TrampolineCache.h"
#include "Core/PowerPC/JitCommon/ConstantPropagation.h"
#include "Core/PowerPC/JitCommon/JitBase.h"
#include "Core/PowerPC/JitCommon/JitCache.h"

namespace PPCAnalyst
{
struct CodeBlock;
struct CodeOp;
}  // namespace PPCAnalyst

class Jit64 final : public JitBase, public QuantizedMemoryRoutines
{
public:
  explicit Jit64(Core::System& system);
  Jit64(const Jit64&) = delete;
  Jit64(Jit64&&) = delete;
  Jit64& operator=(const Jit64&) = delete;
  Jit64& operator=(Jit64&&) = delete;
  ~Jit64();

  void Init();
  void Shutdown();

  bool HandleFault(uintptr_t access_address, SContext* ctx);
  bool BackPatch(SContext* ctx, bool restorable);
  // The game mapped pages: the accesses sent to their slow path by a page it had yet to map are
  // fast again (one that faults again goes back to the slow path)
  void RestoreFastmemAccesses();

  void EnableOptimization();
  void EnableBlockLink();

  // Jit!

  void Jit(u32 em_address);
  void Jit(u32 em_address, bool clear_cache_and_retry_on_failure);
  bool DoJit(u32 em_address, JitBlock* b, u32 nextPC);

  // Finds a free memory region and sets the near and far code emitters to point at that region.
  // Returns false if no free memory region can be found for either of the two.
  bool SetEmitterStateToFreeCodeRegion();

  u32 CallerSavedRegistersInUse(u32 additional_registers = 0) const;
  u8 ComputeStaticGQRs(const PPCAnalyst::CodeBlock&) const;

  void IntializeSpeculativeConstants();


  JitCommon::ConstantPropagation& GetConstantPropagation() { return m_constant_propagation; }

  JitBlockCache* GetBlockCache() { return &blocks; }

  void ClearCache();

  const CommonAsmRoutines* GetAsmRoutines() { return &asm_routines; }
  const char* GetName() const { return "JIT64"; }
  // Run!
  void Run();
  void SingleStep();

  // Utilities for use by opcodes

  void EmitUpdateMembase();
  void MSRUpdated(const x64_oparg_t& msr, X64Reg scratch_reg);
  void FakeBLCall(u32 after);
  x64_fixup_branch_t CheckBLRStack();
  void WriteDeepCallExit(const u32* destination);
  void WriteExit(u32 destination, bool bl = false, u32 after = 0);
  void JustWriteExit(u32 destination, bool bl, u32 after);
  void WriteExitDestInRSCRATCH(bool bl = false, u32 after = 0);
  void WriteBLRExit();
  void WriteExceptionExit();
  void WriteExternalExceptionExit();
  void WriteRfiExitDestInRSCRATCH();
  void WriteIdleExit(u32 destination);

  bool Cleanup();

  void GenerateConstantOverflow(bool overflow);
  void GenerateConstantOverflow(s64 val);
  void GenerateOverflow(CCFlags cond = CCFlags::CC_NO);
  void FinalizeCarryOverflow(bool oe, bool inv = false);
  void FinalizeCarry(CCFlags cond);
  void FinalizeCarry(bool ca);
  void FlushCarry();
  void ComputeRC(preg_t preg, bool needs_test = true, bool needs_sext = true);
  void FinalizeImmediateRC(s32 value);

  void AndWithMask(X64Reg reg, u32 mask);
  void RotateLeft(int bits, X64Reg regOp, const x64_oparg_t& arg, u8 rotate);

  bool CheckMergedBranch(u32 crf) const;
  void DoMergedBranch();
  void DoMergedBranchCondition();
  void DoMergedBranchImmediate(s64 val);

  // Reads a given bit of a given CR register part.
  void GetCRFieldBit(int field, int bit, X64Reg out, bool negate = false);
  // Clobbers RDX.
  void SetCRFieldBit(int field, int bit, X64Reg in);
  void ClearCRFieldBit(int field, int bit);
  void SetCRFieldBit(int field, int bit);
  void FixGTBeforeSettingCRFieldBit(X64Reg reg);
  // Generates a branch that will check if a given bit of a CR register part
  // is set or not.
  x64_fixup_branch_t JumpIfCRFieldBit(int field, int bit, bool jump_if_set = true);

  void UpdateFPExceptionSummary(X64Reg fpscr, X64Reg tmp1, X64Reg tmp2);

  void SetFPRFIfNeeded(const x64_oparg_t& xmm, bool single);
  void FinalizeSingleResult(X64Reg output, const x64_oparg_t& input, bool packed = true,
                            bool duplicate = false);
  void FinalizeDoubleResult(X64Reg output, const x64_oparg_t& input);
  // Ra, Rb and Rc may each be null for an input the instruction does not have
  [[nodiscard]] x64_fixup_branch_t HandleNaNs(UGeckoInstruction inst, X64Reg xmm, X64Reg clobber,
                                              const x64_oparg_t* Ra, const x64_oparg_t* Rb,
                                              const x64_oparg_t* Rc);

  void MultiplyImmediate(u32 imm, int a, int d, bool overflow);

  typedef u32 (*Operation)(u32 a, u32 b);
  void regimmop(int d, int a, bool binary, u32 value, Operation doop, enum x64_normal_op op,
                bool Rc = false, bool carry = false);
  void FloatCompare(UGeckoInstruction inst, bool upper = false);
  void UpdateMXCSR();

  // OPCODES
  using Instruction = void (Jit64::*)(UGeckoInstruction instCode);
  void FallBackToInterpreter(UGeckoInstruction _inst);
  void DoNothing(UGeckoInstruction _inst);
  void HLEFunction(u32 hook_index);

  void DynaRunTable4(UGeckoInstruction inst);
  void DynaRunTable19(UGeckoInstruction inst);
  void DynaRunTable31(UGeckoInstruction inst);
  void DynaRunTable59(UGeckoInstruction inst);
  void DynaRunTable63(UGeckoInstruction inst);

  void addx(UGeckoInstruction inst);
  void mulli(UGeckoInstruction inst);
  void mulhwXx(UGeckoInstruction inst);
  void mullwx(UGeckoInstruction inst);
  void divwux(UGeckoInstruction inst);
  void divwx(UGeckoInstruction inst);
  void srawix(UGeckoInstruction inst);
  void srawx(UGeckoInstruction inst);
  void arithXex(UGeckoInstruction inst);

  void extsXx(UGeckoInstruction inst);

  void sc(UGeckoInstruction _inst);
  void rfi(UGeckoInstruction _inst);

  void bx(UGeckoInstruction inst);
  void bclrx(UGeckoInstruction _inst);
  void bcctrx(UGeckoInstruction _inst);
  void bcx(UGeckoInstruction inst);

  void mtspr(UGeckoInstruction inst);
  void mfspr(UGeckoInstruction inst);
  void mtmsr(UGeckoInstruction inst);
  void mfmsr(UGeckoInstruction inst);
  void mftb(UGeckoInstruction inst);
  void mtcrf(UGeckoInstruction inst);
  void mfcr(UGeckoInstruction inst);
  void mcrf(UGeckoInstruction inst);
  void mcrxr(UGeckoInstruction inst);
  void mcrfs(UGeckoInstruction inst);
  void mffsx(UGeckoInstruction inst);
  void mtfsb0x(UGeckoInstruction inst);
  void mtfsb1x(UGeckoInstruction inst);
  void mtfsfix(UGeckoInstruction inst);
  void mtfsfx(UGeckoInstruction inst);

  void boolX(UGeckoInstruction inst);
  void crXXX(UGeckoInstruction inst);

  void reg_imm(UGeckoInstruction inst);

  void ps_mr(UGeckoInstruction inst);
  void ps_mergeXX(UGeckoInstruction inst);
  void ps_res(UGeckoInstruction inst);
  void ps_rsqrte(UGeckoInstruction inst);
  void ps_sum(UGeckoInstruction inst);
  void ps_muls(UGeckoInstruction inst);
  void ps_cmpXX(UGeckoInstruction inst);

  void fp_arith(UGeckoInstruction inst);

  void fcmpX(UGeckoInstruction inst);
  void fctiwx(UGeckoInstruction inst);
  void fmrx(UGeckoInstruction inst);
  void frspx(UGeckoInstruction inst);
  void frsqrtex(UGeckoInstruction inst);
  void fresx(UGeckoInstruction inst);

  void cmpXX(UGeckoInstruction inst);

  void cntlzwx(UGeckoInstruction inst);

  void lfXXX(UGeckoInstruction inst);
  void stfXXX(UGeckoInstruction inst);
  void stfiwx(UGeckoInstruction inst);
  void psq_lXX(UGeckoInstruction inst);
  void psq_stXX(UGeckoInstruction inst);

  void fmaddXX(UGeckoInstruction inst);
  void fsign(UGeckoInstruction inst);
  void fselx(UGeckoInstruction inst);
  void stX(UGeckoInstruction inst);  // stw sth stb
  void rlwinmx(UGeckoInstruction inst);
  void rlwimix(UGeckoInstruction inst);
  void rlwnmx(UGeckoInstruction inst);
  void negx(UGeckoInstruction inst);
  void slwx(UGeckoInstruction inst);
  void srwx(UGeckoInstruction inst);
  void dcbt(UGeckoInstruction inst);
  void dcbz(UGeckoInstruction inst);

  void subfic(UGeckoInstruction inst);
  void subfx(UGeckoInstruction inst);

  void twX(UGeckoInstruction inst);

  void lXXx(UGeckoInstruction inst);

  void stXx(UGeckoInstruction inst);

  void lmw(UGeckoInstruction inst);
  void stmw(UGeckoInstruction inst);

  void dcbx(UGeckoInstruction inst);

  void eieio(UGeckoInstruction inst);

private:
  void CompileInstruction(PPCAnalyst::CodeOp& op);

  bool HandleFunctionHooking(u32 address);

  void FreeRanges();
  void ResetFreeMemoryRanges();

  JitBlockCache blocks{*this};
  TrampolineCache trampolines{*this};

  GPRRegCache gpr{*this};
  FPURegCache fpr{*this};

  JitCommon::ConstantPropagation m_constant_propagation;

  Jit64AsmRoutineManager asm_routines{*this};

  static constexpr size_t FREE_RANGES_RESERVED = 4096;
  free_range_set_t m_free_ranges_near = {};
  free_range_set_t m_free_ranges_far = {};

  // Fastmem accesses backpatched for a page the game had yet to map, with the code they had: a
  // game that swaps its pages in and out faults once on each, and would run the rest of its
  // accesses there through the slow path. Dropped with the code they are in.
  struct FastmemSite
  {
    u8* start;
    u8 len;
    u8 code[31];
  };
  static constexpr u32 MAX_FASTMEM_SITES = 256;
  FastmemSite m_fastmem_sites[MAX_FASTMEM_SITES];
  u32 m_num_fastmem_sites = 0;
};
