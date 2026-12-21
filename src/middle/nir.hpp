#pragma once

#include "frontend/ast.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace nesove {

enum class NirOp {
    ConstInt,
    ConstFloat,
    ConstBool,
    ConstStr,
    Alloca,
    Load,
    Store,
    Add, Sub, Mul, Div, Mod,
    Neg, Not,
    CmpEq, CmpNe, CmpLt, CmpGt, CmpLe, CmpGe,
    And, Or,
    Call,
    Print,
    RecordInit,
    FieldGet,
    Ref,
    MemWrite,
    MemRead,
    Br,
    CondBr,
    Ret,
};

struct NirInst {
    NirOp op;
    int dst = -1;                  // virtual register %dst (-1 if none)
    Type type;                     // result type
    std::vector<int> args;         // operand virtual registers
    int64_t imm_int = 0;
    double imm_float = 0.0;
    bool imm_bool = false;
    std::string str_val;           // callee, var name, field name, string literal, or target label
    std::string else_label;        // for CondBr
};

struct NirBlock {
    std::string label;
    std::vector<NirInst> insts;
};

struct NirFunction {
    std::string name;
    bool is_portable = false;
    std::vector<ParamDecl> params;
    Type return_type;
    std::vector<NirBlock> blocks;
};

struct NirModule {
    std::vector<DataDecl> records;
    std::vector<NirFunction> functions;
};

NirModule lower_to_nir(const Program& program);
void optimize_nir(NirModule& module);
std::string dump_nir(const NirModule& module);

} // namespace nesove
