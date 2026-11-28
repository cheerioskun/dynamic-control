//===- DynamicControlPlugin.cpp - Out-of-tree LLVM pass plugin ------------===//
//
// Atomic function-entry dispatch and toggleable permit guards as a standalone
// LLVM New Pass Manager plugin (-fpass-plugin=...).
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/SetVector.h"
#include "llvm/Analysis/ValueTracking.h"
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
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"

using namespace llvm;

namespace {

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
                          FunctionCallee Acquire, FunctionCallee Release) {
  Module &M = *F.getParent();
  LLVMContext &C = M.getContext();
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
  auto *Slot = new GlobalVariable(M, Body->getType(), false,
                                  GlobalValue::InternalLinkage, Body,
                                  F.getName() + ".dc_target");
  Slot->setAlignment(M.getDataLayout().getPointerABIAlignment(0));

  IRBuilder<> B(BasicBlock::Create(C, "entry", Guard));
  B.CreateCall(Acquire, {Descriptor});
  SmallVector<Value *> Args;
  for (Argument &A : Guard->args())
    Args.push_back(&A);
  auto *BodyCall = B.CreateCall(Body, Args);
  BodyCall->setCallingConv(Body->getCallingConv());
  BodyCall->setAttributes(Body->getAttributes());
  B.CreateCall(Release, {Descriptor});
  emitReturn(B, BodyCall);

  B.SetInsertPoint(BasicBlock::Create(C, "entry", &F));
  auto *Destination = B.CreateLoad(Body->getType(), Slot, "destination");
  Destination->setAtomic(AtomicOrdering::Acquire);
  Destination->setAlignment(Slot->getAlign().value());
  Args.clear();
  for (Argument &A : F.args())
    Args.push_back(&A);
  auto *Dispatch = B.CreateCall(F.getFunctionType(), Destination, Args);
  Dispatch->setCallingConv(F.getCallingConv());
  Dispatch->setAttributes(WrapperAttrs);
  Dispatch->setTailCallKind(CallInst::TCK_MustTail);
  emitReturn(B, Dispatch);

  Constant *Name = B.CreateGlobalString(F.getName(), "__dc_name");
  return ConstantStruct::get(Record, {Name, Body, Guard, Slot});
}

class DynamicControlPass : public PassInfoMixin<DynamicControlPass> {
public:
  static bool isRequired() { return true; }

  PreservedAnalyses run(Module &M, ModuleAnalysisManager &) {
    auto *Annotations = M.getNamedGlobal("llvm.global.annotations");
    if (!Annotations || !Annotations->hasInitializer())
      return PreservedAnalyses::all();
    auto *Array = dyn_cast<ConstantArray>(Annotations->getInitializer());
    if (!Array)
      return PreservedAnalyses::all();

    SetVector<Function *> Selected;
    for (const Use &U : Array->operands()) {
      auto *Annotation = dyn_cast<ConstantStruct>(U.get());
      StringRef Text;
      if (!Annotation || Annotation->getNumOperands() < 2 ||
          !getConstantStringInfo(Annotation->getOperand(1), Text) || Text != "dc")
        continue;
      auto *F =
          dyn_cast<Function>(Annotation->getOperand(0)->stripPointerCasts());
      if (F && !F->isDeclarationForLinker() && !F->isVarArg() &&
          F->doesNotThrow() && !F->hasFnAttribute("dc.prepared"))
        Selected.insert(F);
    }
    if (Selected.empty())
      return PreservedAnalyses::all();
    if (M.getDataLayout().getPointerSizeInBits(0) != 64)
      return PreservedAnalyses::all();

    LLVMContext &C = M.getContext();
    Type *Ptr = PointerType::getUnqual(C);
    Type *Size = M.getDataLayout().getIntPtrType(C);
    auto *Record = StructType::get(C, {Ptr, Ptr, Ptr, Ptr});
    auto *TableTy = ArrayType::get(Record, Selected.size());
    auto *Table = new GlobalVariable(M, TableTy, true,
                                     GlobalValue::InternalLinkage,
                                     PoisonValue::get(TableTy), "__dc_functions");
    auto *HookTy = FunctionType::get(Type::getVoidTy(C), {Ptr}, false);
    FunctionCallee Acquire = M.getOrInsertFunction("dc_acquire", HookTy);
    FunctionCallee Release = M.getOrInsertFunction("dc_release", HookTy);
    for (FunctionCallee Hook : {Acquire, Release})
      if (auto *F = dyn_cast<Function>(Hook.getCallee()))
        F->addFnAttr(Attribute::NoUnwind);

    SmallVector<Constant *> Records;
    for (Function *F : Selected) {
      Constant *Index[] = {ConstantInt::get(Size, 0),
                           ConstantInt::get(Size, Records.size())};
      Constant *Descriptor =
          ConstantExpr::getInBoundsGetElementPtr(TableTy, Table, Index);
      Records.push_back(prepareFunction(*F, Descriptor, Record, Acquire, Release));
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
    auto Register = M.getOrInsertFunction("__dc_register_module", HookTy);
    auto *Init = Function::Create(FunctionType::get(Type::getVoidTy(C), false),
                                  GlobalValue::InternalLinkage, "__dc_init", M);
    Init->addFnAttr(Attribute::NoUnwind);
    IRBuilder<> B(BasicBlock::Create(C, "entry", Init));
    B.CreateCall(Register, {Node});
    B.CreateRetVoid();
    appendToGlobalCtors(M, Init, 65535);
    return PreservedAnalyses::none();
  }
};

} // namespace

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
  return {LLVM_PLUGIN_API_VERSION, "DynamicControl", "0.1",
          [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, ModulePassManager &MPM,
                   ArrayRef<PassBuilder::PipelineElement>) {
                  if (Name == "dynamic-control") {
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
