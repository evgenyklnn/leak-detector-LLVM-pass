#include "llvm/Passes/PassPlugin.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/IR/Value.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include <map>
#include <set>
#include <queue>

using namespace llvm;

struct LeakDetectorPass : PassInfoMixin<LeakDetectorPass> {
    std::map<Value*, Value*> alloc_map;  // Track original allocations
    std::map<BasicBlock*, std::set<Value*>> allocs;
    std::map<BasicBlock*, std::set<Value*>> frees;

    void trackMemoryOperations(Function &F, AAResults &alias_analysis) {
        errs() << "\n==== Analyzing Function: " << F.getName() << " ====\n";

        for (auto &basic_block : F) {
            for (auto &instr : basic_block) {
                if (auto *call = dyn_cast<CallBase>(&instr)) {
                    Function *called_func = call->getCalledFunction();
                    if (!called_func) continue;

                    // Track malloc-like allocations
                    if (called_func->getName().contains("malloc")) {
                        errs() << "[ALLOC] " << *call << "\n";
                        alloc_map[call] = call;
                        allocs[&basic_block].insert(call);
                    }

                    // Process free operations
                    if (called_func->getName().contains("free")) {
                        Value *freed_ptr = call->getArgOperand(0);
                        for (auto &[allocated_ptr, orig_alloc] : alloc_map) {
                            if (alias_analysis.alias(allocated_ptr, freed_ptr) != llvm::AliasResult::NoAlias) {
                                errs() << "[FREE] " << *call << "\n";
                                frees[&basic_block].insert(orig_alloc);
                            }
                        }
                    }
                }
            }
        }
    }

    PreservedAnalyses run(Function &func, FunctionAnalysisManager &FAM) {
        AAResults &alias_analysis = FAM.getResult<AAManager>(func);
        alloc_map.clear();
        allocs.clear();
        frees.clear();

        trackMemoryOperations(func, alias_analysis);
        
        // Dataflow analysis with SSA awareness
        std::queue<BasicBlock*> worklist;
        std::map<BasicBlock*, std::set<Value*>> bb_out;

        for (auto &basic_block : func) {
            worklist.push(&basic_block);
            bb_out[&basic_block] = {};
        }

        bool changed;
        do {
            changed = false;
            for (auto &basic_block : func) {
                std::set<Value*> in_set;
                for (auto *pred : predecessors(&basic_block)) {
                    in_set.insert(bb_out[pred].begin(), bb_out[pred].end());
                }

                std::set<Value*> out_set = in_set;
                out_set.insert(allocs[&basic_block].begin(), allocs[&basic_block].end());
                for (auto *freed : frees[&basic_block]) {
                    out_set.erase(freed);
                }

                if (bb_out[&basic_block] != out_set) {
                    bb_out[&basic_block] = out_set;
                    changed = true;
                }
            }
        } while (changed);

        // Check exit blocks
        bool found_leaks = false;
        for (auto &basic_block : func) {
            if (isa<ReturnInst>(basic_block.getTerminator())) {
                for (auto *ptr : bb_out[&basic_block]) {
                    if (alloc_map.count(ptr)) {
                        errs() << "Potential leak: " << *ptr << "\n";
                        found_leaks = true;
                    }
                }
            }
        }

        if (!found_leaks) {
            errs() << "No leaks found in " << func.getName() << "\n";
        }

        return PreservedAnalyses::all();
    }
};

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return {
        LLVM_PLUGIN_API_VERSION,
        "LeakDetector",
        "v0.3",
        [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, FunctionPassManager &FPM, auto...) {
                    if (Name == "leak-detect") {
                        FPM.addPass(LeakDetectorPass());
                        return true;
                    }
                    return false;
                });
        }};
}