#include <cstdlib>
#include <llvm-18/llvm/ADT/SmallVector.h>
#include <llvm-18/llvm/IR/Instruction.h>
#include <llvm-18/llvm/Support/Casting.h>
#include <llvm/Passes/PassPlugin.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/IR/PassManager.h>
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Function.h>
#include <llvm/Analysis/CFG.h>

using namespace llvm;

DenseSet<StringRef> alloc_funcs {"malloc", "calloc", "realloc"};
DenseSet<StringRef> free_funcs {"free", "realloc"};

DenseMap<Function*, DenseSet<BasicBlock*>> free_blocks;
DenseMap<Function*, DenseSet<BasicBlock*>> access_loss_blocks;
DenseMap<Function*, DenseSet<Instruction*>> free_insts;
DenseMap<Function*, DenseSet<Instruction*>> access_loss_insts;
DenseSet<BasicBlock*> alloc_block;
DenseSet<Instruction*> alloc_inst;
DenseMap<Function*, DenseSet<CallInst*>> calls;
DenseSet<Value*> visited_uses;
SmallVector<unsigned> traced_children;

void instDebugPrint(Instruction& I, const char* error) {
    if (DILocation *Loc = I.getDebugLoc()) {
        DIFile *File = nullptr;
        DIScope *Scope = Loc->getScope();

        while (Scope && !(File = dyn_cast<DIFile>(Scope))) {
            Scope = Scope->getScope();
        }

        if (File) {
            StringRef path = File->getFilename();
            StringRef dir = File->getDirectory();
            unsigned line = Loc->getLine();
            unsigned col = Loc->getColumn();

            std::string full_path;
            if (!dir.empty()) {
                full_path = (dir + "/" + path).str();
            } else {
                full_path = path.str();
            }

            errs() << error << ": (function: " << I.getFunction()->getName() << ", line: " << line << ", column: " << col << ")\n";
        } 
        else {
            errs() << "Error opening file\n";
        }
    } 
    else {
        errs() << "Unable to get debug info\n";
    }
}

bool allocatedPtrReturned(Value* val) {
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

bool isAllocFunc(Function* F) {
    StringRef name = F->getName();
    if (alloc_funcs.count(name) == 1) {
        return true;
    }
    else if (F->getReturnType()->isPointerTy()) { // Function allocates memory and returns pointer to it
        for (BasicBlock& BB : *F) {
            for (Instruction& I : BB) {
                if (auto* CI = dyn_cast<CallInst>(&I)) {
                    if (isAllocFunc(CI->getCalledFunction()) && allocatedPtrReturned(CI)) {
                        errs() << "\n---------------------------------------------------------------------------------\n";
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

bool isFreeFunс(const Function* func) {
    if (!func) return false;
    StringRef name = func->getName();
    return free_funcs.count(name) == 1;
}

bool allocBeforeFree(BasicBlock* BB) {
    Function* F = BB->getParent();
    for (Instruction& I : *BB) {
        if (alloc_inst.count(&I)) {
            return true;
        }
        if (free_insts[F].count(&I)) {
            return false;
        }
    }
    return false;
}

bool allocBeforeLoss(BasicBlock* BB) {
    Function* F = BB->getParent();
    for (Instruction& I : *BB) {
        if (alloc_inst.count(&I)) {
            return true;
        }
        if (access_loss_insts[F].count(&I)) {
            return false;
        }
    }
    return false;
}

bool freeBeforeLoss(BasicBlock* BB) {
    Function* F = BB->getParent();
    for (Instruction& I : *BB) {
        if (free_insts[F].count(&I)) {
            return true;
        }
        if (access_loss_insts[F].count(&I)) {
            return false;
        }
    }
    return false;
}

void tracePtr(Value* val, unsigned vec_ind) {
    if (!val || visited_uses.count(val)) {
        return;
    }
    visited_uses.insert(val);

    if (auto *GI = dyn_cast<GetElementPtrInst>(val)) { // Traced value is a struct's field
        unsigned op_ind = GI->getSourceElementType()->isPointerTy() ? 1 : 2;
        if (ConstantInt *first_index = dyn_cast<ConstantInt>(GI->getOperand(op_ind))) {
            if (auto *LI = dyn_cast<LoadInst>(GI->getPointerOperand())) {
                if (visited_uses.count(LI->getPointerOperand()) == 0) {
                    traced_children.push_back(first_index->getZExtValue());
                    tracePtr(LI->getPointerOperand(), 1); // Trace parent structure
                }
            }
            else {
                if (visited_uses.count(GI->getPointerOperand()) == 0) {
                    traced_children.push_back(first_index->getZExtValue());
                    tracePtr(GI->getPointerOperand(), 1); // Trace parent structure
                }
            }
        }
    }

    for (User* user : val->users()) {
        /* user->print(errs());
        errs() << "\n"; */
        if (auto* CI = dyn_cast<CallInst>(user)) {
            Function* called_func = CI->getCalledFunction();
            if (isFreeFunс(called_func) && !alloc_inst.count(CI)) { // CI != traced_alloc : check that free isn't the same realloc as allocation
                if (CI->getArgOperand(0) == val) {
                    BasicBlock* BB = CI->getParent();
                    Function* F = CI->getFunction();
                    // errs() << "Free: ";
                    // CI->print(errs());
                    instDebugPrint(*CI, "Free");
                    // errs() << " in " << F->getName() << "\n";

                    if (vec_ind == 0 || vec_ind > traced_children.size()) { // Tracing val, not it's child
                        free_blocks[F].insert(BB);
                        free_insts[F].insert(CI);
                    }
                    else {
                        access_loss_blocks[F].insert(BB);
                        access_loss_insts[F].insert(CI);
                        // errs() << "Potential access loss (parent free): ";
                        // CI->print(errs());
                        instDebugPrint(*CI, "Potential access loss (parent free)");
                        // errs() << "\n";
                    }
                }
            }
            else if (!called_func->isDeclaration()) { // Pointer passed as an argument to another function
                for (auto& arg : CI->args()) {
                    if (arg->getType()->isPointerTy() && arg == val) {
                        calls[CI->getFunction()].insert(CI);
                        unsigned index = arg.getOperandNo();
                        tracePtr(called_func->getArg(index), vec_ind);
                    }
                }
            }
        }
        else if (auto* GI = dyn_cast<GetElementPtrInst>(user)) { // Access to some child
            if (GI->getPointerOperand() == val && vec_ind != 0 && vec_ind <= traced_children.size()) { // Tracing val's child
                unsigned op_ind = GI->getSourceElementType()->isPointerTy() ? 1 : 2;
                if (ConstantInt *first_index = cast<ConstantInt>(GI->getOperand(op_ind))) {
                    unsigned child_ind = traced_children[traced_children.size() - vec_ind];
                    if (first_index->getZExtValue() == child_ind) { // Got pointer to traced child
                        tracePtr(GI, vec_ind + 1);
                    }
                }
            }

        }
        else if (auto* LI = dyn_cast<LoadInst>(user)) { // Traced value loaded into user
            if (LI->getPointerOperand() == val) {
                tracePtr(user, vec_ind);
            }
        }
        else if (auto* SI = dyn_cast<StoreInst>(user)) { // Traced value stored into SI->getPointerOperand()
            if (SI->getValueOperand() == val) {
                tracePtr(SI->getPointerOperand(), vec_ind);
            }
            else if (SI->getPointerOperand() == val && !visited_uses.count(SI->getValueOperand())) {
                if (isa<AllocaInst>(val)) {
                    access_loss_blocks[SI->getFunction()].insert(SI->getParent());
                    access_loss_insts[SI->getFunction()].insert(SI);
                    // errs() << "Potential access loss (override): "; // TODO: Handle lost access
                    // SI->print(errs());
                    instDebugPrint(*SI, "Potential access loss (override)");
                    // errs() << "\n";
                }
            }
        }
    }
}

bool hasAvoidingPath(Function* F, BasicBlock* start) {
    errs() << "Analyzing " << F->getName() << " call graph...\n";
    DenseSet<BasicBlock*> visited_blocks;
    SmallVector<BasicBlock*> worklist;
    DenseSet<BasicBlock*> exit_blocks;

    for (BasicBlock &BB : *F) {
        if (isa<ReturnInst>(BB.getTerminator()) || BB.getTerminator()->getNumSuccessors() == 0) {
            exit_blocks.insert(&BB);
        }
    }
    
    worklist.push_back(start);
    
    while (!worklist.empty()) {
        BasicBlock *BB = worklist.pop_back_val();

        if (!visited_blocks.insert(BB).second) {
            continue;
        }
        if (access_loss_blocks[F].count(BB)) {
            if (alloc_block.count(BB) && !allocBeforeLoss(BB)) {
                // errs() << "Loss before alloc\n";
                continue;
            }
            if (free_blocks[F].count(BB) && freeBeforeLoss(BB)) {
                if (alloc_block.count(BB) && !allocBeforeFree(BB)) {
                    // errs() << "Access lost!\n";
                    instDebugPrint(**(access_loss_insts[F].begin()), "Access lost!");
                    return false;
                }
                // errs() << "Free before loss\n";
                continue;
            }
            // errs() << "Access lost!\n";
            instDebugPrint(**(access_loss_insts[F].begin()), "Access lost!");
            return false;
        }
        if (free_blocks[F].count(BB)) {
            if (alloc_block.count(BB) && !allocBeforeFree(BB)) {
                // errs() << "Free before alloc\n";
            }
            else {
                continue;
            }
        }
        // errs() << "  " << F->getName() << ": " << BB->getName() << "\n";
        if (exit_blocks.count(BB)) {
            // errs() << "(exit)" << "\n";
            return false;
        }
            
        for (BasicBlock *Succ : successors(BB)) {
            worklist.push_back(Succ);
        }
    }
    return true;
}

bool guaranteesFree(Function& F, BasicBlock* start) {
    errs() << "Checking if " << F.getName() << " guarantees free...\n";
    for (auto call = calls[&F].begin(); call != calls[&F].end(); ++call) {
        Function* called_func = (*call)->getCalledFunction();
        if (guaranteesFree(*(called_func), &called_func->front())) {
            free_blocks[&F].insert((*call)->getParent());
            free_insts[&F].insert(*call);
        }
    }

    if (hasAvoidingPath(&F, start)) {
        return true;
    }
    return false;
}

namespace {
    struct LeakDetector : public PassInfoMixin<LeakDetector> {
        PreservedAnalyses run(Module& M, ModuleAnalysisManager& AM) {
            unsigned leak_count = 0;
            for (Function& F : M) {
                if (isAllocFunc(&F)) {
                    continue;
                }
                for (BasicBlock& BB : F) {
                    for (Instruction& I : BB) {
                        if (auto* CI = dyn_cast<CallInst>(&I)) {
                            if (isAllocFunc(CI->getCalledFunction())) {
                                errs() << "\n---------------------------------------------------------------------------------\n";
                                // errs() << "Allocation: " << I;
                                instDebugPrint(I, "Allocation");
                                // errs() << " in " << CI->getFunction()->getName() << "\n";

                                free_blocks.clear();
                                access_loss_blocks.clear();
                                free_insts.clear();
                                access_loss_insts.clear();
                                alloc_block.clear();
                                alloc_block.insert(&BB);
                                alloc_inst.clear();
                                alloc_inst.insert(CI);
                                calls.clear();
                                visited_uses.clear();
                                traced_children.clear();
                                tracePtr(CI, 0);

                                if (free_blocks.empty() && !allocatedPtrReturned(CI)) {
                                    ++leak_count;
                                    // errs() << "Memory leak!: " << I << "\n";
                                    instDebugPrint(I, "Memory leak!");
                                    continue;
                                }
                                
                                if (guaranteesFree(F, CI->getParent())) {
                                    errs() << "No leaks found\n";
                                }
                                else {
                                    ++leak_count;
                                    // errs() << "Memory leak!: " << I << "\n";
                                    instDebugPrint(I, "Memory leak!");
                                }
                            }
                        }
                    }
                }
            }
            errs() << "\n***********************************\nTotal leaks: ";
            if (leak_count) {
                errs() << leak_count << "\n";
            }
            else {
                errs() << "None\n";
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