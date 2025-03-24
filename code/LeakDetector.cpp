#include <llvm/Passes/PassPlugin.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/PassManager.h>
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Function.h>
#include <llvm/Analysis/CFG.h>
#include <set>

using namespace llvm;

DenseSet<StringRef> alloc_funcs {"malloc", "calloc", "realloc"};
DenseSet<StringRef> free_funcs {"free", "realloc"};

DenseMap<Function*, DenseSet<BasicBlock*>> free_blocks;
DenseMap<Function*, DenseSet<BasicBlock*>> access_loss_blocks;
DenseMap<Function*, DenseSet<Instruction*>> free_insts;
DenseMap<Function*, DenseSet<Instruction*>> access_loss_insts;
DenseMap<BasicBlock*, BasicBlock*> null_checks;
DenseSet<BasicBlock*> alloc_block;
DenseSet<Instruction*> alloc_inst;
DenseMap<Function*, DenseSet<CallInst*>> calls;
DenseSet<Value*> visited_uses;
SmallVector<unsigned> traced_children;
std::set<std::string> errors;

enum FuncStatus {
    NO_LEAK = 0, // Guaranteed free
    LEAK = 1, // Has path avoiding frees
    ACCESS_LOST = 2 // Access can be lost in this func
};

enum BlockStatus {
    NORMAL, // No changes of memory state
    AVOID, // Memory can be freed in this block
    FREE, // Guaranteed free in this block
    LOSS // Access loss in this block
};

void instDebugPrint(Instruction& I, const char* error) {
    if (DILocation *loc = I.getDebugLoc()) {
        DIFile *file = nullptr;
        DIScope *scope = loc->getScope();

        while (scope && !(file = dyn_cast<DIFile>(scope))) {
            scope = scope->getScope();
        }

        if (file) {
            unsigned line = loc->getLine();
            unsigned col = loc->getColumn();

            // errs() << error << " - file: " << file->getFilename() << ", function: " << I.getFunction()->getName() << ", line: " << line << ", column: " << col << "\n";
        }
    }
}

void saveError(Instruction& allocation, Instruction& access_loss) { // Access lost error
    std::string result;
    DILocation *loss_loc = access_loss.getDebugLoc();
    DILocation *alloc_loc = allocation.getDebugLoc();
    if (!alloc_loc || !loss_loc) {
        errors.insert("Unable to get debug info\n");
        return;
    }
    DIFile *loss_file = nullptr;
    DIFile *alloc_file = nullptr;
    DIScope *loss_scope = loss_loc->getScope();
    DIScope *alloc_scope = alloc_loc->getScope();

    while (loss_scope && !(loss_file = dyn_cast<DIFile>(loss_scope))) {
        loss_scope = loss_scope->getScope();
    }
    while (alloc_scope && !(alloc_file = dyn_cast<DIFile>(alloc_scope))) {
        alloc_scope = alloc_scope->getScope();
    }

    if (loss_file) {
        StringRef path = loss_file->getFilename();
        StringRef dir = loss_file->getDirectory();
        unsigned loss_line = loss_loc->getLine();
        unsigned loss_col = loss_loc->getColumn();
        unsigned alloc_line = alloc_loc->getLine();
        unsigned alloc_col = alloc_loc->getColumn();
        result = "file: ";
        result.append(alloc_file->getFilename());
        result.append(", function ");
        result.append(allocation.getFunction()->getName());
        result.append(", line ");
        result.append(std::to_string(alloc_line));
        result.append(", column ");
        result.append(std::to_string(alloc_col));
        result.append(" - access lost at file: ");
        result.append(loss_file->getFilename());
        result.append(", function: ");
        result.append(access_loss.getFunction()->getName());
        result.append(", line: ");
        result.append(std::to_string(loss_line));
        result.append(", column: ");
        result.append(std::to_string(loss_col));
        result.append(".\n");
        errors.insert(result);
    } 
}

void saveError(Instruction& allocation) {
    std::string result;
    DILocation *alloc_loc = allocation.getDebugLoc();
    DIFile *file = nullptr;
    DIScope *scope = alloc_loc->getScope();

    while (scope && !(file = dyn_cast<DIFile>(scope))) {
        scope = scope->getScope();
    }

    if (file) {
        StringRef path = file->getFilename();
        StringRef dir = file->getDirectory();
        unsigned alloc_line = alloc_loc->getLine();
        unsigned alloc_col = alloc_loc->getColumn();
        
        result = "file: ";
        result.append(file->getFilename());
        result.append(", function: ");
        result.append(allocation.getFunction()->getName());
        result.append(", line: ");
        result.append(std::to_string(alloc_line));
        result.append(", column: ");
        result.append(std::to_string(alloc_col));
        result.append(" - Memory free not guaranteed.\n");
        errors.insert(result);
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
                    if (CI->getCalledFunction() && CI->getCalledFunction()->getName() == name) { // Recursion found
                        return false;
                    }
                    if (CI->getCalledFunction() && isAllocFunc(CI->getCalledFunction()) && allocatedPtrReturned(CI)) {
                        errs() << "\n---------------------------------------------------------------------------------\n";
                        errs() << name << " is a custom allocation function\n";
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

void traceBool(Value* val, CmpInst::Predicate pred) { // Detect null checks
    for (User* user: val->users()) {
        if (auto* BRI = dyn_cast<BranchInst>(user)) {
            if (BRI->getCondition() == val) {
                BasicBlock* BB;
                Function* F = BRI->getFunction();
                if (pred == CmpInst::Predicate::ICMP_EQ) { // if (ptr == null) {error;}
                    BB = BRI->getSuccessor(0);
                    null_checks[BRI->getParent()] = BB;
                    // instDebugPrint(*BRI, "Null check");
                }
                else if (pred == CmpInst::Predicate::ICMP_NE) { // if (ptr != null) {no error;} else {error}
                    BB = BRI->getSuccessor(1);
                    null_checks[BRI->getParent()] = BB;
                    // instDebugPrint(*BRI, "Null check");
                }
                return;
            }
        }
    }
}

bool tracePtr(Value* val, unsigned vec_ind) {
    if (!val || visited_uses.count(val)) {
        return false;
    }
    visited_uses.insert(val);
    // errs() << "Tracing " << *val << "\n";

    if (auto* LI = dyn_cast<LoadInst>(val)) {
        if (tracePtr(LI->getPointerOperand(), vec_ind)) {
            return true;
        }
    }

    if (auto *GI = dyn_cast<GetElementPtrInst>(val)) { // Traced value is a struct's field
        unsigned op_ind = GI->getSourceElementType()->isPointerTy() ? 1 : 2;
        if (GI->getNumOperands() > op_ind) {
            if (ConstantInt *first_index = dyn_cast<ConstantInt>(GI->getOperand(op_ind))) {
                if (auto *LI = dyn_cast<LoadInst>(GI->getPointerOperand())) {
                    if (visited_uses.count(LI->getPointerOperand()) == 0) {
                        traced_children.push_back(first_index->getZExtValue());
                        if (tracePtr(LI->getPointerOperand(), 1)) {
                            return true;
                        } // Trace parent structure
                    }
                }
                else {
                    if (visited_uses.count(GI->getPointerOperand()) == 0) {
                        traced_children.push_back(first_index->getZExtValue());
                        if (tracePtr(GI->getPointerOperand(), 1)) {
                            return true;
                        } // Trace parent structure
                    }
                }
            }
        }
    }

    for (User* user : val->users()) {
        /* user->print(errs());
        errs() << "\n"; */
        if (auto* CI = dyn_cast<CallInst>(user)) {
            if(Function* called_func = CI->getCalledFunction()) {
                if (isFreeFunс(called_func) && !alloc_inst.count(CI)) { // CI != traced_alloc : check that free isn't the same realloc as allocation
                    if (CI->getArgOperand(0) == val) {
                        BasicBlock* BB = CI->getParent();
                        Function* F = CI->getFunction();
                        
                        if (vec_ind == 0 || vec_ind > traced_children.size()) { // Tracing val, not it's child
                            instDebugPrint(*CI, "Free");
                            free_blocks[F].insert(BB);
                            free_insts[F].insert(CI);
                        }
                        else {
                            access_loss_blocks[F].insert(BB);
                            access_loss_insts[F].insert(CI);
                            instDebugPrint(*CI, "Potential access loss (parent free)");
                        }
                    }
                }
                else if (!called_func->isDeclaration()) { // Pointer passed as an argument to another function
                    for (auto& arg : CI->args()) {
                        if (arg->getType()->isPointerTy() && arg == val) {
                            calls[CI->getFunction()].insert(CI);
                            unsigned index = arg.getOperandNo();
                            if (tracePtr(called_func->getArg(index), vec_ind)) {
                                return true;
                            }
                        }
                    }
                }
            }
        }
        else if (auto* GI = dyn_cast<GetElementPtrInst>(user)) { // Access to some child
            if (GI->getPointerOperand() == val && vec_ind != 0 && vec_ind <= traced_children.size()) { // Tracing val's child
                unsigned op_ind = GI->getSourceElementType()->isPointerTy() ? 1 : 2;
                if (GI->getNumOperands() > op_ind) {
                    if (ConstantInt *first_index = cast<ConstantInt>(GI->getOperand(op_ind))) {
                        unsigned child_ind = traced_children[traced_children.size() - vec_ind];
                        if (first_index->getZExtValue() == child_ind) { // Got pointer to traced child
                            if (tracePtr(GI, vec_ind + 1)) {
                                return true;
                            }
                        }
                    }
                }
            }

        }
        else if (auto* LI = dyn_cast<LoadInst>(user)) { // Traced value loaded into user
            if (LI->getPointerOperand() == val) {
                if (tracePtr(user, vec_ind)) {
                    return true;
                }
            }
            // tracePtr(LI->getPointerOperand(), vec_ind);
        }
        else if (auto* SI = dyn_cast<StoreInst>(user)) { // Traced value stored into SI->getPointerOperand()
            if (SI->getValueOperand() == val) {
                if(tracePtr(SI->getPointerOperand(), vec_ind)) {
                    return true;
                }
            }
            else if (SI->getPointerOperand() == val && !visited_uses.count(SI->getValueOperand())) {
                access_loss_blocks[SI->getFunction()].insert(SI->getParent());
                access_loss_insts[SI->getFunction()].insert(SI);
                instDebugPrint(*SI, "Potential access loss (override)");
            }
        }
        else if (auto* ICI = dyn_cast<ICmpInst>(user)) { // Comparision with null
            if (ICI->getOperand(0) == val && isa<ConstantPointerNull>(ICI->getOperand(1)) || 
            ICI->getOperand(1) == val && isa<ConstantPointerNull>(ICI->getOperand(0))) {
                traceBool(dyn_cast<Value>(ICI), ICI->getSignedPredicate());
            }
        }
        else if (auto* RI = dyn_cast<ReturnInst>(user)) {
            if (RI->getFunction()->getName() == (*(alloc_inst.begin()))->getFunction()->getName()) { // Pointer returned from the function where it was allocated
                return true;
            }
        }
    }
    return false;
}

BlockStatus analyzeBlock(BasicBlock* BB) { // Analyze block containing many poiner manipulations
    Function* F = BB->getParent();
    bool alloc_found = false;
    bool free_found = false;
    bool loss_found = false;
    bool has_alloc = alloc_block.count(BB);

    for (Instruction& I : *BB) {
        if (access_loss_insts[F].count(&I)) {
            loss_found = true;
            if (alloc_found) {
                saveError(**(alloc_inst.begin()), I);
                return LOSS;
            }
            if (free_found && !has_alloc) { // Access lost after free and alloc
                return AVOID;
            }
        }
        if (free_insts[F].count(&I)) {
            free_found = true;
            if (alloc_found) { // Free after alloc
                return FREE;
            }
            if (loss_found && !has_alloc) {
                saveError(**(alloc_inst.begin()), I);
                return LOSS;
            }
        }
        if (alloc_inst.count(&I)) {
            alloc_found = true;
        }
    }
    if (!alloc_found && free_found && loss_found) { // Access loss after free
        return AVOID;
    }
    return NORMAL;
}

FuncStatus analyzeFunction(Function* F, BasicBlock* start) {
    // errs() << "Analyzing " << F->getName() << " control flow graph...\n";
    DenseSet<BasicBlock*> visited_blocks;
    SmallVector<BasicBlock*> worklist;
    DenseSet<BasicBlock*> exit_blocks;

    for (BasicBlock &BB : *F) {
        if (isa<ReturnInst>(BB.getTerminator()) || BB.getTerminator()->getNumSuccessors() == 0) {
            exit_blocks.insert(&BB);
        }
    }
    
    worklist.push_back(start);
    
    while (!worklist.empty()) { // BFS avioding free_blocks
        BasicBlock *BB = worklist.pop_back_val();

        if (!visited_blocks.insert(BB).second) {
            continue;
        }

        unsigned has_free = free_blocks[F].count(BB);
        unsigned has_loss = access_loss_blocks[F].count(BB);
        unsigned block_type = alloc_block.count(BB) + has_free + has_loss;
        if (block_type > 1) {
            switch (analyzeBlock(BB)) {
                case AVOID:
                    continue;
                case FREE:
                    return NO_LEAK;
                case LOSS:
                    return ACCESS_LOST;
                default:
                ;
            }
        }
        else if (block_type == 1) { // Simple block
            if (has_free) {
                continue;
            }
            if (has_loss) {
                saveError(**(alloc_inst.begin()), **(access_loss_insts[F].begin()));
                return ACCESS_LOST;
            }
        }
        // errs() << BB->getName() << "\n";
        if (exit_blocks.count(BB)) { // Found avoiding path
            return LEAK;
        }
        
        for (BasicBlock *succ : successors(BB)) {
            if (!null_checks[BB] || null_checks[BB]->getName() != succ->getName()) {
                worklist.push_back(succ);
            }
        }
    }
    return NO_LEAK;
}

FuncStatus guaranteesFree(Function& F, BasicBlock* start) {
    // errs() << "Checking if " << F.getName() << " guarantees free...\n";
    for (auto call = calls[&F].begin(); call != calls[&F].end(); ++call) {
        Function* called_func = (*call)->getCalledFunction();
        if (called_func->getName() == F.getName()) { // Recursion found
            return LEAK;
        }
        FuncStatus result = guaranteesFree(*(called_func), &called_func->front());
        if (result == NO_LEAK) {
            free_blocks[&F].insert((*call)->getParent());
            free_insts[&F].insert(*call);
        }
        else if (result == ACCESS_LOST) {
            return ACCESS_LOST;
        }
    }

    return analyzeFunction(&F, start);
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
                            if (CI->getCalledFunction() && isAllocFunc(CI->getCalledFunction())) {
                                // errs() << "\n---------------------------------------------------------------------------------\n";
                                // instDebugPrint(I, "Allocation");

                                free_blocks.clear();
                                free_insts.clear();
                                access_loss_blocks.clear();
                                access_loss_insts.clear();
                                alloc_block.clear();
                                alloc_block.insert(&BB);
                                alloc_inst.clear();
                                alloc_inst.insert(CI);
                                null_checks.clear();
                                calls.clear();
                                visited_uses.clear();
                                traced_children.clear();
                                if(tracePtr(CI, 0)) {
                                    errs() << "\n---------------------------------------------------------------------------------\n";
                                    errs() << F.getName() << " is a custom allocation function\n";
                                    continue;
                                }

                                if (free_blocks.empty() && !allocatedPtrReturned(CI)) {
                                    ++leak_count;
                                    instDebugPrint(I, "Memory leak!");
                                    saveError(I);
                                    continue;
                                }

                                for (auto func = free_blocks.begin(); func != free_blocks.end(); ++func) {
                                    for (auto* user : func->getFirst()->users()) {
                                        if (auto* CI = dyn_cast<CallInst>(user)) {
                                            if (CI->getFunction() == &F) {
                                                calls[&F].insert(CI);
                                            }
                                        }
                                    }
                                }
                                
                                FuncStatus result = guaranteesFree(F, CI->getParent());
                                if (result == NO_LEAK) {
                                    errs() << "No leaks found\n";
                                }
                                else if (result == LEAK) {
                                    ++leak_count;
                                    instDebugPrint(I, "Memory leak!");
                                    if (errors.size() < leak_count) {
                                        saveError(I);
                                    }
                                }
                                else {
                                    ++leak_count;
                                    instDebugPrint(I, "Memory leak!");
                                }
                            }
                        }
                    }
                }
            }
            errs() << "\n***********************************\nTotal leaks - ";
            if (leak_count) {
                errs() << leak_count << ":\n";
                for (auto err : errors) {
                    errs() << err;
                }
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
        "v3.0",
        [](PassBuilder& PB) { // Running with opt
            PB.registerPipelineParsingCallback(
                [](StringRef Name, ModulePassManager& MPM, auto...) {
                    if (Name == "leak-detect") {
                        MPM.addPass(LeakDetector());
                        return true;
                    }
                    return false;
                }
            );
        }
        /* [](PassBuilder& PB) { // Link Time
            PB.registerFullLinkTimeOptimizationLastEPCallback(
                [](ModulePassManager& MPM, auto...) {
                    MPM.addPass(LeakDetector());
                }
            );
        } */
    };
}