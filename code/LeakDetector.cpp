#include <llvm/Passes/PassPlugin.h>
#include <llvm/Passes/PassBuilder.h>

using namespace llvm;

DenseSet<StringRef> alloc_funcs {"malloc", "calloc", "realloc", "_Znwm", "_Znam"};
DenseSet<StringRef> free_funcs {"free", "_ZdlPv", "_ZdaPv"};
DenseSet<CallInst*> free_calls;
DenseSet<CallInst*> parent_frees;
DenseSet<Value*> visited;
SmallVector<unsigned> traced_children;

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

        void findAllFrees(Value* val, unsigned vec_ind) const {
            if (!val || visited.count(val)) {
                return;
            }
            visited.insert(val);

            /* errs() << "Tracing ";
            val->print(errs());
            if (Instruction *inst = dyn_cast<Instruction>(val)) {
                errs() << " in " << inst->getParent()->getParent()->getName();
            }
            errs() << "\n"; */

            if (auto *GI = dyn_cast<GetElementPtrInst>(val)) { // Traced value is a struct's field
                unsigned op_ind = GI->getSourceElementType()->isPointerTy() ? 1 : 2;
                if (ConstantInt *first_index = dyn_cast<ConstantInt>(GI->getOperand(op_ind))) {
                    if (auto *LI = dyn_cast<LoadInst>(GI->getPointerOperand())) {
                        if (visited.count(LI->getPointerOperand()) == 0) {
                            /* errs() << "Traced value is a struct's field. Tracing parent: ";
                            LI->print(errs());
                            errs() << " ; index: " << first_index->getZExtValue() << "\n"; */
                            traced_children.push_back(first_index->getZExtValue());
                            findAllFrees(LI->getPointerOperand(), 1); // Trace parent structure
                        }
                    }
                    else {
                        if (visited.count(GI->getPointerOperand()) == 0) {
                            /* errs() << "Traced value is a struct's field. Tracing parent: ";
                            GI->print(errs());
                            errs() << "\n"; */
                            traced_children.push_back(first_index->getZExtValue());
                            findAllFrees(GI->getPointerOperand(), 1); // Trace parent structure
                        }
                    }
                }
            }

            for (User* user : val->users()) {
                if (auto* CI = dyn_cast<CallInst>(user)) {
                    if (Function* called_func = CI->getCalledFunction()) {
                        if (isFreeFunction(called_func)) {
                            if (CI->getArgOperand(0) == val) {
                                errs() << "Found free: ";
                                CI->print(errs());
                                errs() << " in " << CI->getFunction()->getName() << "\n";
                                if (vec_ind == 0 || vec_ind > traced_children.size()) {
                                    free_calls.insert(CI);
                                }
                                else {
                                    parent_frees.insert(CI);
                                    errs() << "  (Lost access to child!)\n";
                                }
                            }
                        }
                        else if (!called_func->isDeclaration()) {
                            for (auto& arg : CI->args()) {
                                if (arg->getType()->isPointerTy() && arg == val) {
                                    unsigned index = arg.getOperandNo();
                                    findAllFrees(called_func->getArg(index), vec_ind);
                                }
                            }
                        }
                    }
                }
                else if (auto* GI = dyn_cast<GetElementPtrInst>(user)) {
                    if (GI->getPointerOperand() == val && vec_ind != 0 && vec_ind <= traced_children.size()) {
                        unsigned op_ind = GI->getSourceElementType()->isPointerTy() ? 1 : 2;
                        if (ConstantInt *first_index = dyn_cast<ConstantInt>(GI->getOperand(op_ind))) {
                            unsigned child_ind = traced_children[traced_children.size() - vec_ind];
                            if (first_index->getZExtValue() == child_ind) {
                                // errs() << "Tracing child again\n";
                                findAllFrees(GI, vec_ind + 1);
                            }
                        }
                    }

                }
                else if (auto* LI = dyn_cast<LoadInst>(user)) { // Traced value loaded into user
                    if (LI->getPointerOperand() == val) {
                        findAllFrees(user, vec_ind);
                    }
                }
                else if (auto* SI = dyn_cast<StoreInst>(user)) { // Traced value stored into SI->getPointerOperand()
                    if (SI->getValueOperand() == val) {
                        findAllFrees(SI->getPointerOperand(), vec_ind);
                    }
                }
                /* else if (isa<BitCastInst>(user) || 
                        isa<PHINode>(user) ||
                        isa<SelectInst>(user)) {
                    findAllFree(cast<Value>(user), visited);
                } */
            }
        }

        PreservedAnalyses run(Module& M, ModuleAnalysisManager& AM) {
            for (Function& F : M) {
                for (BasicBlock& BB : F) {
                    for (Instruction& I : BB) {
                        if (auto* CI = dyn_cast<CallInst>(&I)) {
                            if (isAllocFunc(CI->getCalledFunction())) {
                                errs() << "---------------------------------------------------------------------------------\n";
                                errs() << "Found allocation: " << I;
                                errs() << " in " << CI->getFunction()->getName() << "\n";

                                visited.clear();
                                free_calls.clear();
                                parent_frees.clear();
                                traced_children.clear();
                                findAllFrees(CI, 0);

                                if (free_calls.empty() && !allocatedPtrReturned(CI)) {
                                    errs() << "Potential leak!: " << I << "\n";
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
        "v2.3",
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