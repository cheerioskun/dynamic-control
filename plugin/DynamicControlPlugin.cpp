//===- DynamicControlPlugin.cpp - Out-of-tree LLVM pass plugin ------------===//
//
// Atomic function-entry dispatch and per-function toggleable guards as a
// standalone LLVM New Pass Manager plugin (-fpass-plugin=...).
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/SetVector.h"
#include "llvm/IR/Constants.h"
#if __has_include("llvm/IR/EHPersonalities.h")
#include "llvm/IR/EHPersonalities.h"
#else
#include "llvm/Analysis/EHPersonalities.h"
#endif
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Passes/PassBuilder.h"
#if __has_include("llvm/Plugins/PassPlugin.h")
#include "llvm/Plugins/PassPlugin.h"
#else
#include "llvm/Passes/PassPlugin.h"
#endif
#include "llvm/Support/CommandLine.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"

#include <cstdlib>

using namespace llvm;

namespace {

static cl::opt<unsigned> DcMinInsts(
    "dc-min-insts", cl::init(10),
    cl::desc("Minimum IR instruction count for dynamic-control preparation")
  );

unsigned getMinInsts() {
  if (DcMinInsts.getNumOccurrences() > 0)
    return DcMinInsts;
  if (const char *env = std::getenv("DC_MIN_INSTS"))
    return static_cast<unsigned>(std::strtoul(env, nullptr, 10));
  return DcMinInsts;
}

// Keep parameter/return contracts and safe codegen/unwinding attributes,
// but do not copy pure/nosync/willreturn/etc. The dispatcher reads a mutable
// flag; the guard calls arbitrary runtime code.
AttributeList wrapperAttributes(Function &F) {
  LLVMContext &C = F.getContext();
  SmallVector<AttributeSet> Args;
  for (Argument &A : F.args())
    Args.push_back(F.getAttributes().getParamAttrs(A.getArgNo()));
  AttrBuilder FnAttrs(C);
  FnAttrs.addAttribute(Attribute::NoInline);
  if (F.doesNotThrow())
    FnAttrs.addAttribute(Attribute::NoUnwind);
  for (Attribute::AttrKind AK :
       {Attribute::UWTable, Attribute::NoRedZone, Attribute::StackProtect,
        Attribute::StackProtectStrong, Attribute::StackProtectReq}) {
    if (F.hasFnAttribute(AK))
      FnAttrs.addAttribute(F.getFnAttribute(AK));
  }
  for (StringRef Key :
       {"frame-pointer", "target-cpu", "target-features", "tune-cpu",
        "sign-return-address", "sign-return-address-key",
        "branch-target-enforcement"}) {
    if (F.hasFnAttribute(Key))
      FnAttrs.addAttribute(F.getFnAttribute(Key));
  }
  return AttributeList::get(C, AttributeSet::get(C, FnAttrs),
                            F.getAttributes().getRetAttrs(), Args);
}

void emitReturn(IRBuilder<> &B, CallBase *Call) {
  if (Call->getType()->isVoidTy())
    B.CreateRetVoid();
  else
    B.CreateRet(Call);
}

bool supportsLandingPadEH(const Module &M) {
  Triple T(M.getTargetTriple());
  return !T.isWindowsMSVCEnvironment() && !T.isWasm();
}

Constant *findModulePersonality(Module &M) {
  for (const Function &F : M) {
    if (!F.hasPersonalityFn())
      continue;
    Constant *Pers = F.getPersonalityFn();
    if (!isScopedEHPersonality(classifyEHPersonality(Pers)))
      return Pers;
  }
  return nullptr;
}

Constant *resolvePersonality(Function &F, Constant *ModulePers) {
  if (F.hasPersonalityFn()) {
    Constant *Pers = F.getPersonalityFn();
    if (isScopedEHPersonality(classifyEHPersonality(Pers)))
      return nullptr;
    return Pers;
  }
  if (ModulePers)
    return ModulePers;
  Module &M = *F.getParent();
  if (!supportsLandingPadEH(M))
    return nullptr;
  auto *PersTy = FunctionType::get(Type::getInt32Ty(M.getContext()), true);
  return cast<Constant>(
      M.getOrInsertFunction("__gxx_personality_v0", PersTy).getCallee());
}

// For weak/COMDAT functions (e.g. linkonce_odr C++ templates), give generated
// helpers linkonce_odr + hidden linkage (and matching ELF COMDATs) so the
// linker deduplicates body, guard, enabled flag, and hooks slot alongside F.
void applyHelperLinkage(GlobalObject &GO, Module &M, bool IsWeak, bool IsELF) {
  if (IsWeak) {
    GO.setLinkage(GlobalValue::LinkOnceODRLinkage);
    GO.setVisibility(GlobalValue::HiddenVisibility);
    if (IsELF)
      GO.setComdat(M.getOrInsertComdat(GO.getName()));
    else
      GO.setComdat(nullptr);
  } else {
    GO.setLinkage(GlobalValue::InternalLinkage);
    GO.setVisibility(GlobalValue::DefaultVisibility);
    GO.setComdat(nullptr);
  }
  GO.setDLLStorageClass(GlobalValue::DefaultStorageClass);
}

Constant *prepareFunction(Function &F, StructType *Record,
                          FunctionCallee Enter, FunctionCallee Exit,
                          Constant *GuardPersonality) {
  Module &M = *F.getParent();
  LLVMContext &C = M.getContext();
  Type *Ptr = PointerType::getUnqual(C);
  Type *I8 = Type::getInt8Ty(C);
  Type *I64 = Type::getInt64Ty(C);
  auto PtrAlign = M.getDataLayout().getPointerABIAlignment(0);
  const bool IsWeak = F.isWeakForLinker();
  const bool IsELF = Triple(M.getTargetTriple()).isOSBinFormatELF();
  const bool CanThrow = !F.doesNotThrow();

  ValueToValueMapTy Map;
  // Recursive references must continue to call the original dispatcher.
  Map[&F] = &F;
  Function *Body = CloneFunction(&F, Map);
  Body->setName(F.getName() + ".dc_body");
  applyHelperLinkage(*Body, M, IsWeak, IsELF);
#if LLVM_VERSION_MAJOR >= 22
  // A cloned definition needs its own LTO identity after renaming.
  Body->reassignGUID();
#endif
  Body->removeFnAttr(Attribute::AlwaysInline);
  Body->addFnAttr(Attribute::NoInline);
  Body->addFnAttr("dc.prepared");

  // Keep Body adjacent to F in hot .text so disabled calls stay in one L1i line.
  Body->removeFromParent();
  M.getFunctionList().insertAfter(F.getIterator(), Body);

  auto Linkage = F.getLinkage();
  AttributeList WrapperAttrs = wrapperAttributes(F);
#if LLVM_VERSION_MAJOR >= 22
  MDNode *GUID = F.getMetadata(LLVMContext::MD_unique_id);
#endif
  F.deleteBody();
#if LLVM_VERSION_MAJOR >= 22
  F.setMetadata(LLVMContext::MD_unique_id, GUID);
#endif
  F.setLinkage(Linkage);
  F.setPersonalityFn(nullptr);
  F.setSubprogram(nullptr);
  F.setAttributes(WrapperAttrs);

  // Guard stays at the tail of the module (and in .text.unlikely on ELF) so
  // cold wrapper code never interleaves with hot [F, F.dc_body] pairs.
  Function *Guard = Function::Create(F.getFunctionType(),
                                     GlobalValue::InternalLinkage,
                                     F.getName() + ".dc_guard", M);
  applyHelperLinkage(*Guard, M, IsWeak, IsELF);
  if (IsELF)
    Guard->setSection(".text.unlikely");
  Guard->setCallingConv(F.getCallingConv());
  Guard->setAttributes(WrapperAttrs);
  if (CanThrow)
    Guard->setPersonalityFn(GuardPersonality);
  Guard->addFnAttr("dc.prepared");

  // 1-byte zero-initialized enable flag packed in .bss.dc_enabled on ELF
  // (zero PIE relocations, 64 flags per 64B cache line instead of 4).
  auto *EnabledSlot = new GlobalVariable(M, I8, false,
                                         GlobalValue::InternalLinkage,
                                         ConstantInt::get(I8, 0),
                                         F.getName() + ".dc_enabled");
  applyHelperLinkage(*EnabledSlot, M, IsWeak, IsELF);
  if (IsELF)
    EnabledSlot->setSection(".bss.dc_enabled");
  EnabledSlot->setAlignment(Align(1));

  auto *HooksSlot = new GlobalVariable(
      M, Ptr, false, GlobalValue::InternalLinkage,
      ConstantPointerNull::get(cast<PointerType>(Ptr)),
      F.getName() + ".dc_hooks");
  applyHelperLinkage(*HooksSlot, M, IsWeak, IsELF);
  HooksSlot->setAlignment(PtrAlign);

  // Guard: snapshot hooks directly from HooksSlot on entry (avoiding cold
  // DcFunction descriptor loads) along with the per-invocation token in a
  // stack slot, run body, and pass both to exit. Loading the token right
  // before each __dc_exit keeps it off the invoke unwind live-in set (avoiding
  // an ARM64 -O0 GlobalISel bug that dropped x1 reloads in cleanup lpads).
  // For throwing functions, invoke body with a cleanup landingpad so __dc_exit
  // still runs if body unwinds, while an exception from __dc_enter unwinds
  // directly without invoking body or __dc_exit.
  IRBuilder<> B(BasicBlock::Create(C, "entry", Guard));
  auto *TokenSlot = B.CreateAlloca(I64, nullptr, "token_slot");
  TokenSlot->setAlignment(PtrAlign);
  auto *Hooks = B.CreateCall(Enter, {HooksSlot, TokenSlot}, "hooks");
  SmallVector<Value *> Args;
  for (Argument &A : Guard->args())
    Args.push_back(&A);
  if (CanThrow) {
    BasicBlock *NormalBB = BasicBlock::Create(C, "normal", Guard);
    BasicBlock *LpadBB = BasicBlock::Create(C, "lpad", Guard);
    auto *BodyInvoke = B.CreateInvoke(Body, NormalBB, LpadBB, Args);
    BodyInvoke->setCallingConv(Body->getCallingConv());
    BodyInvoke->setAttributes(Body->getAttributes());

    B.SetInsertPoint(NormalBB);
    auto *Token = B.CreateLoad(I64, TokenSlot, "token");
    Token->setAlignment(PtrAlign);
    auto *ExitCall = B.CreateCall(Exit, {Hooks, Token});
    if (BodyInvoke->getType()->isVoidTy())
      ExitCall->setTailCall();
    emitReturn(B, BodyInvoke);

    B.SetInsertPoint(LpadBB);
    auto *LPadTy = StructType::get(C, {Ptr, Type::getInt32Ty(C)});
    auto *LPad = B.CreateLandingPad(LPadTy, 0, "lpad");
    LPad->setCleanup(true);
    auto *LpadToken = B.CreateLoad(I64, TokenSlot, "token");
    LpadToken->setAlignment(PtrAlign);
    B.CreateCall(Exit, {Hooks, LpadToken});
    B.CreateResume(LPad);
  } else {
    auto *BodyCall = B.CreateCall(Body, Args);
    BodyCall->setCallingConv(Body->getCallingConv());
    BodyCall->setAttributes(Body->getAttributes());
    auto *Token = B.CreateLoad(I64, TokenSlot, "token");
    Token->setAlignment(PtrAlign);
    auto *ExitCall = B.CreateCall(Exit, {Hooks, Token});
    if (BodyCall->getType()->isVoidTy())
      ExitCall->setTailCall();
    emitReturn(B, BodyCall);
  }

  // Dispatcher: relaxed 1-byte load so the disabled fast path pays no acquire
  // barrier (and fuses adrp+ldrb on ARM64); __dc_enter issues fence(acquire)
  // before loading hooks on the guarded path.
  BasicBlock *EntryBB = BasicBlock::Create(C, "entry", &F);
  BasicBlock *FastBB = BasicBlock::Create(C, "fast", &F);
  BasicBlock *GuardBB = BasicBlock::Create(C, "guarded", &F);

  B.SetInsertPoint(EntryBB);
  auto *Enabled = B.CreateLoad(I8, EnabledSlot, "enabled");
  Enabled->setAtomic(AtomicOrdering::Monotonic);
  Enabled->setAlignment(Align(1));
  auto *IsEnabled = B.CreateICmpNE(Enabled, ConstantInt::get(I8, 0), "is_enabled");
  MDBuilder MDB(C);
  B.CreateCondBr(IsEnabled, GuardBB, FastBB,
                 MDB.createBranchWeights(1, 1000000));

  Args.clear();
  for (Argument &A : F.args())
    Args.push_back(&A);

  B.SetInsertPoint(FastBB);
  auto *FastDispatch = B.CreateCall(F.getFunctionType(), Body, Args);
  FastDispatch->setCallingConv(Body->getCallingConv());
  FastDispatch->setAttributes(WrapperAttrs);
  FastDispatch->setTailCallKind(CallInst::TCK_MustTail);
  emitReturn(B, FastDispatch);

  B.SetInsertPoint(GuardBB);
  auto *GuardDispatch = B.CreateCall(F.getFunctionType(), Guard, Args);
  GuardDispatch->setCallingConv(Guard->getCallingConv());
  GuardDispatch->setAttributes(WrapperAttrs);
  GuardDispatch->setTailCallKind(CallInst::TCK_MustTail);
  emitReturn(B, GuardDispatch);

  Constant *Name = B.CreateGlobalString(F.getName(), "__dc_name");
  Constant *Flags =
      ConstantInt::get(Type::getInt64Ty(C), CanThrow ? 1ULL : 0ULL);
  return ConstantStruct::get(
      Record, {Name, &F, Body, Guard, EnabledSlot, HooksSlot, Flags});
}

bool hasUnsupportedParamAttr(const Function &F) {
  for (const Argument &A : F.args())
    if (A.hasByValAttr() || A.hasInAllocaAttr() || A.hasPreallocatedAttr())
      return true;
  return false;
}

bool hasBlockAddressUser(const Function &F) {
  for (const BasicBlock &BB : F)
    if (BB.hasAddressTaken())
      return true;
  return false;
}

bool isRuntimeSymbol(StringRef Name) {
  return Name.starts_with("__dc_") || Name == "dc_find" ||
         Name == "dc_find_by_addr" || Name == "dc_for_each" ||
         Name == "dc_enable" || Name == "dc_disable";
}

class DynamicControlPass : public PassInfoMixin<DynamicControlPass> {
public:
  static bool isRequired() { return true; }

  PreservedAnalyses run(Module &M, ModuleAnalysisManager &) {
    if (M.getDataLayout().getPointerSizeInBits(0) != 64)
      return PreservedAnalyses::all();

    const unsigned MinInsts = getMinInsts();
    Constant *ModulePers = findModulePersonality(M);
    SetVector<std::pair<Function *, Constant *>> Selected;
    for (Function &F : M) {
      if (F.isDeclarationForLinker() || F.isIntrinsic() || F.isVarArg() ||
          F.hasFnAttribute("dc.prepared") ||
          F.hasFnAttribute(Attribute::Naked) || hasUnsupportedParamAttr(F) ||
          hasBlockAddressUser(F) || isRuntimeSymbol(F.getName()))
        continue;
      if (F.getInstructionCount() < MinInsts)
        continue;
      Constant *GuardPers = nullptr;
      if (!F.doesNotThrow()) {
        GuardPers = resolvePersonality(F, ModulePers);
        if (!GuardPers)
          continue;
      }
      Selected.insert({&F, GuardPers});
    }
    if (Selected.empty())
      return PreservedAnalyses::all();

    LLVMContext &C = M.getContext();
    Type *Ptr = PointerType::getUnqual(C);
    Type *Size = M.getDataLayout().getIntPtrType(C);
    Type *I64 = Type::getInt64Ty(C);
    // runtime/dynamic_control.h: {name, entry, body, guard, enabled, hooks, flags}.
    auto *Record = StructType::get(C, {Ptr, Ptr, Ptr, Ptr, Ptr, Ptr, I64});
    auto *TableTy = ArrayType::get(Record, Selected.size());
    auto *Table = new GlobalVariable(M, TableTy, true,
                                     GlobalValue::InternalLinkage,
                                     PoisonValue::get(TableTy), "__dc_functions");
    auto *EnterTy = FunctionType::get(Ptr, {Ptr, Ptr}, false);
    auto *ExitTy = FunctionType::get(Type::getVoidTy(C), {Ptr, I64}, false);
    auto *VoidPtrTy = FunctionType::get(Type::getVoidTy(C), {Ptr}, false);
    FunctionCallee Enter = M.getOrInsertFunction("__dc_enter", EnterTy);
    FunctionCallee Exit = M.getOrInsertFunction("__dc_exit", ExitTy);
    if (auto *ExitFn = dyn_cast<Function>(Exit.getCallee()))
      ExitFn->addFnAttr(Attribute::NoUnwind);

    SmallVector<Constant *> Records;
    for (auto [F, GuardPers] : Selected) {
      Records.push_back(prepareFunction(*F, Record, Enter, Exit, GuardPers));
      F->addFnAttr("dc.prepared");
    }
    Table->setInitializer(ConstantArray::get(TableTy, Records));

    // runtime/dynamic_control.h: {const DcFunction*, size_t, DcModule*}.
    auto *ModuleTy = StructType::get(C, {Ptr, Size, Ptr});
    auto *Node = new GlobalVariable(
        M, ModuleTy, false, GlobalValue::InternalLinkage,
        ConstantStruct::get(
            ModuleTy, {Table, ConstantInt::get(Size, Records.size()),
                       ConstantPointerNull::get(cast<PointerType>(Ptr))}),
        "__dc_module");
    auto Register = M.getOrInsertFunction("__dc_register_module", VoidPtrTy);
    auto *Init = Function::Create(FunctionType::get(Type::getVoidTy(C), false),
                                  GlobalValue::InternalLinkage, "__dc_init", M);
    Init->addFnAttr(Attribute::NoUnwind);
    Init->addFnAttr("dc.prepared");
    IRBuilder<> B(BasicBlock::Create(C, "entry", Init));
    B.CreateCall(Register, {Node});
    B.CreateRetVoid();
    appendToGlobalCtors(M, Init, 65535);
    return PreservedAnalyses::none();
  }
};

} // namespace

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
  return {LLVM_PLUGIN_API_VERSION, "DynamicControl", "0.2",
          [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, ModulePassManager &MPM,
                   ArrayRef<PassBuilder::PipelineElement>) {
                  if (Name == "dynamic-control" ||
                      Name == "dynamic-control-plugin") {
                    MPM.addPass(DynamicControlPass());
                    return true;
                  }
                  return false;
                });
            PB.registerOptimizerLastEPCallback(
#if LLVM_VERSION_MAJOR >= 20
                [](ModulePassManager &MPM, OptimizationLevel,
                   ThinOrFullLTOPhase) {
                  MPM.addPass(DynamicControlPass());
                }
#else
                [](ModulePassManager &MPM, OptimizationLevel) {
                  MPM.addPass(DynamicControlPass());
                }
#endif
            );
            PB.registerFullLinkTimeOptimizationLastEPCallback(
                [](ModulePassManager &MPM, OptimizationLevel) {
                  MPM.addPass(DynamicControlPass());
                });
          }};
}
