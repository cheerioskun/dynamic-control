//===- DynamicControlPlugin.cpp - Out-of-tree LLVM pass plugin ------------===//
//
// Atomic function-entry dispatch and per-function toggleable guards as a
// standalone LLVM New Pass Manager plugin (-fpass-plugin=...).
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/SetVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Passes/PassBuilder.h"
#if __has_include("llvm/Plugins/PassPlugin.h")
#include "llvm/Plugins/PassPlugin.h"
#else
#include "llvm/Passes/PassPlugin.h"
#endif
#include "llvm/Support/CommandLine.h"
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

// Keep parameter/return contracts, but do not copy pure/nosync/willreturn/etc.
// The dispatcher reads a mutable slot; the guard calls arbitrary runtime code.
AttributeList wrapperAttributes(Function &F) {
  LLVMContext &C = F.getContext();
  SmallVector<AttributeSet> Args;
  for (Argument &A : F.args())
    Args.push_back(F.getAttributes().getParamAttrs(A.getArgNo()));
  return AttributeList::get(
      C,
      AttributeSet::get(C, {Attribute::get(C, Attribute::NoInline),
                            Attribute::get(C, Attribute::NoUnwind)}),
      F.getAttributes().getRetAttrs(), Args);
}

void emitReturn(IRBuilder<> &B, CallInst *Call) {
  if (Call->getType()->isVoidTy())
    B.CreateRetVoid();
  else
    B.CreateRet(Call);
}

Constant *prepareFunction(Function &F, Constant *Descriptor, StructType *Record,
                          FunctionCallee Enter, FunctionCallee Exit) {
  Module &M = *F.getParent();
  LLVMContext &C = M.getContext();
  Type *Ptr = PointerType::getUnqual(C);
  auto Align = M.getDataLayout().getPointerABIAlignment(0);

  ValueToValueMapTy Map;
  // Recursive references must continue to call the original dispatcher.
  Map[&F] = &F;
  Function *Body = CloneFunction(&F, Map);
  Body->setName(F.getName() + ".dc_body");
  Body->setLinkage(GlobalValue::InternalLinkage);
  Body->setVisibility(GlobalValue::DefaultVisibility);
  Body->setDLLStorageClass(GlobalValue::DefaultStorageClass);
  Body->setComdat(nullptr);
#if LLVM_VERSION_MAJOR >= 22
  // A cloned definition needs its own LTO identity after renaming.
  Body->reassignGUID();
#endif
  Body->removeFnAttr(Attribute::AlwaysInline);
  Body->addFnAttr(Attribute::NoInline);
  Body->addFnAttr("dc.prepared");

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
  F.setSubprogram(nullptr);
  F.setAttributes(WrapperAttrs);

  // Internal destinations keep the original entry's signature and ABI attrs.
  Function *Guard = Function::Create(F.getFunctionType(),
                                     GlobalValue::InternalLinkage,
                                     F.getName() + ".dc_guard", M);
  Guard->setCallingConv(F.getCallingConv());
  Guard->setAttributes(WrapperAttrs);
  Guard->addFnAttr("dc.prepared");

  auto *TargetSlot = new GlobalVariable(M, Body->getType(), false,
                                        GlobalValue::InternalLinkage, Body,
                                        F.getName() + ".dc_target");
  TargetSlot->setAlignment(Align);

  auto *HooksSlot = new GlobalVariable(
      M, Ptr, false, GlobalValue::InternalLinkage,
      ConstantPointerNull::get(cast<PointerType>(Ptr)),
      F.getName() + ".dc_hooks");
  HooksSlot->setAlignment(Align);

  // Guard: snapshot hooks once on entry, run body, pass same snapshot to exit.
  IRBuilder<> B(BasicBlock::Create(C, "entry", Guard));
  auto *Hooks = B.CreateCall(Enter, {Descriptor}, "hooks");
  SmallVector<Value *> Args;
  for (Argument &A : Guard->args())
    Args.push_back(&A);
  auto *BodyCall = B.CreateCall(Body, Args);
  BodyCall->setCallingConv(Body->getCallingConv());
  BodyCall->setAttributes(Body->getAttributes());
  B.CreateCall(Exit, {Hooks});
  emitReturn(B, BodyCall);

  // Dispatcher: atomic acquire-load target slot and musttail-call destination.
  B.SetInsertPoint(BasicBlock::Create(C, "entry", &F));
  auto *Destination = B.CreateLoad(Body->getType(), TargetSlot, "destination");
  Destination->setAtomic(AtomicOrdering::Acquire);
  Destination->setAlignment(TargetSlot->getAlign().value());
  Args.clear();
  for (Argument &A : F.args())
    Args.push_back(&A);
  auto *Dispatch = B.CreateCall(F.getFunctionType(), Destination, Args);
  Dispatch->setCallingConv(F.getCallingConv());
  Dispatch->setAttributes(WrapperAttrs);
  Dispatch->setTailCallKind(CallInst::TCK_MustTail);
  emitReturn(B, Dispatch);

  Constant *Name = B.CreateGlobalString(F.getName(), "__dc_name");
  return ConstantStruct::get(Record,
                             {Name, &F, Body, Guard, TargetSlot, HooksSlot});
}

class DynamicControlPass : public PassInfoMixin<DynamicControlPass> {
public:
  static bool isRequired() { return true; }

  PreservedAnalyses run(Module &M, ModuleAnalysisManager &) {
    if (M.getDataLayout().getPointerSizeInBits(0) != 64)
      return PreservedAnalyses::all();

    const unsigned MinInsts = getMinInsts();
    SetVector<Function *> Selected;
    for (Function &F : M) {
      if (F.isDeclarationForLinker() || F.isIntrinsic() || F.isVarArg() ||
          !F.doesNotThrow() || F.hasFnAttribute("dc.prepared"))
        continue;
      if (F.getInstructionCount() < MinInsts)
        continue;
      Selected.insert(&F);
    }
    if (Selected.empty())
      return PreservedAnalyses::all();

    LLVMContext &C = M.getContext();
    Type *Ptr = PointerType::getUnqual(C);
    Type *Size = M.getDataLayout().getIntPtrType(C);
    // runtime/dynamic_control.h: {name, entry, body, guard, target, hooks}.
    auto *Record = StructType::get(C, {Ptr, Ptr, Ptr, Ptr, Ptr, Ptr});
    auto *TableTy = ArrayType::get(Record, Selected.size());
    auto *Table = new GlobalVariable(M, TableTy, true,
                                     GlobalValue::InternalLinkage,
                                     PoisonValue::get(TableTy), "__dc_functions");
    auto *EnterTy = FunctionType::get(Ptr, {Ptr}, false);
    auto *VoidPtrTy = FunctionType::get(Type::getVoidTy(C), {Ptr}, false);
    FunctionCallee Enter = M.getOrInsertFunction("__dc_enter", EnterTy);
    FunctionCallee Exit = M.getOrInsertFunction("__dc_exit", VoidPtrTy);
    for (FunctionCallee Helper : {Enter, Exit})
      if (auto *F = dyn_cast<Function>(Helper.getCallee()))
        F->addFnAttr(Attribute::NoUnwind);

    SmallVector<Constant *> Records;
    for (Function *F : Selected) {
      Constant *Index[] = {ConstantInt::get(Size, 0),
                           ConstantInt::get(Size, Records.size())};
      Constant *Descriptor =
          ConstantExpr::getInBoundsGetElementPtr(TableTy, Table, Index);
      Records.push_back(prepareFunction(*F, Descriptor, Record, Enter, Exit));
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
                   ThinOrFullLTOPhase Phase) {
                  if (Phase == ThinOrFullLTOPhase::FullLTOPostLink ||
                      Phase == ThinOrFullLTOPhase::ThinLTOPostLink)
                    return;
                  MPM.addPass(DynamicControlPass());
                }
#else
                [](ModulePassManager &MPM, OptimizationLevel) {
                  MPM.addPass(DynamicControlPass());
                }
#endif
            );
          }};
}
