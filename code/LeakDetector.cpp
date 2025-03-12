#include "llvm/Passes/PassPlugin.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/IR/Instruction.h"
#include <llvm/IR/BasicBlock.h>
#include <set>

using namespace llvm;

std::set<StringRef> alloc_funcs {"malloc", "calloc", "realloc", "_Znwm", "_Znam"};
std::set<StringRef> free_funcs {"free", "_ZdlPv", "_ZdaPv"};
std::set<CallInst*> free_calls;

namespace {
    struct LeakDetector : public PassInfoMixin<LeakDetector> {

        bool isAllocFunc(Function* F) const {
            StringRef name = F->getName();
            if (alloc_funcs.count(name) == 1) {
                return true;
            }
            else if (F->getReturnType()->isPointerTy()) {
                for (BasicBlock& BB : *F) {
                    for (Instruction& I : BB) {
                        if (auto* CI = dyn_cast<CallInst>(&I)) {
                            if (isAllocFunc(CI->getCalledFunction()) && allocatedPtrReturned(CI)) {
                                errs() << "---------------------------------------------------------------------------------\n";
                                errs() << F->getName() << " is a custom allocation function\n";
                                alloc_funcs.insert(CI->getFunction()->getName());
                                return true;
                            }
                        }
                    }
                }
            }
            return false;
        }

        bool isFreeFunction(const Function* func) const {
            if (!func) return false;
            StringRef name = func->getName();
            return free_funcs.count(name) == 1;
        }

        bool allocatedPtrReturned(Value* val) const {
            for (User* user : val->users()) {
                if (auto* RI = dyn_cast<ReturnInst>(user)) {
                    return true;
                }
                else if (auto* LI = dyn_cast<LoadInst>(user)) {
                    if (LI->getPointerOperand() == val) {
                        return allocatedPtrReturned(user);
                    }
                }
                else if (auto* SI = dyn_cast<StoreInst>(user)) {
                    if (SI->getValueOperand() == val) {
                        return allocatedPtrReturned(SI->getPointerOperand());
                    }
                }
            }
            return false;
        }

        void findAllFree(Value* val, DenseSet<Value*>& visited) const {
            errs() << "Tracing ";
            val->print(errs());
            errs() << "\n";
            if (!val || visited.count(val)) {
                return;
            }
            visited.insert(val);

            for (User* user : val->users()) {
                if (auto* CI = dyn_cast<CallInst>(user)) {
                    if (Function* callee = CI->getCalledFunction()) {
                        if (isFreeFunction(callee)) {
                            if (CI->getArgOperand(0) == val) {
                                errs() << "Found free: ";
                                CI->print(errs());
                                errs() << " in " << CI->getFunction()->getName() << "\n";
                                free_calls.insert(CI);
                                // return;
                            }
                        }
                        else if (!callee->isDeclaration()) {
                            for (auto& arg : CI->args()) {
                                if (arg->getType()->isPointerTy() && arg == val) {
                                    unsigned idx = arg.getOperandNo();
                                    findAllFree(callee->getArg(idx), visited);
                                    // if (foundFree) return;
                                }
                            }
                        }
                    }
                }
                else if (isa<BitCastInst>(user) || 
                        isa<GetElementPtrInst>(user) ||
                        isa<PHINode>(user) ||
                        isa<SelectInst>(user)) {
                    findAllFree(cast<Value>(user), visited);
                    // if (foundFree) return;
                }
                else if (auto* LI = dyn_cast<LoadInst>(user)) {
                    if (LI->getPointerOperand() == val) {
                        findAllFree(user, visited);
                        // if (foundFree) return;
                    }
                }
                else if (auto* SI = dyn_cast<StoreInst>(user)) {
                    if (SI->getValueOperand() == val) {
                        findAllFree(SI->getPointerOperand(), visited);
                        // if (foundFree) return;
                    }
                }
            }
        }

        PreservedAnalyses run(Module& M, ModuleAnalysisManager& AM) {
            for (Function& F : M) {
                for (BasicBlock& BB : F) {
                    for (Instruction& I : BB) {
                        if (auto* CI = dyn_cast<CallInst>(&I)) {
                            if (isAllocFunc(CI->getCalledFunction())) {
                                errs() << "---------------------------------------------------------------------------------\n";
                                errs() << "Function: " << F.getName() << "\nFound allocation: " << I << "\n";

                                DenseSet<Value*> visited;
                                
                                free_calls.clear();
                                findAllFree(CI, visited);

                                if (free_calls.empty() && !allocatedPtrReturned(CI)) {
                                    errs() << "Potential leak: " << I << "\n";
                                }
                            }
                        }
                    }
                }
            }
            return PreservedAnalyses::all();
        }
    };
}

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return {
        LLVM_PLUGIN_API_VERSION,
        "LeakDetector",
        "v2.2",
        [](PassBuilder& PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, ModulePassManager& MPM, auto...) {
                    if (Name == "leak-detect") {
                        MPM.addPass(LeakDetector());
                        return true;
                    }
                    return false;
                });
        }};
}