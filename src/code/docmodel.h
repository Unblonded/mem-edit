#pragma once
#include <string>
#include <vector>

// Pieces shared by the C++ Hooks guide and the Opcodes reference. The built-in docs leave these empty;
// the full docs (downloaded from the x90 site by onlinedocs.cpp) fill them in.
struct DocSection
{
    std::string title;
    std::string body;   // Markdown
};

struct DocLink
{
    std::string kind;   // "hooks", "opcodes" or "pages"
    std::string id;
    std::string title;
};

// One encoded form of an instruction, decoded with Zydis when the docs were built.
struct OpcodeForm
{
    std::string operands;   // "r64, m64"
    std::string text;       // "mov rax, qword ptr [rcx]"
    std::string bytes;      // "48 8B 01"
    std::string layout;     // one letter per byte: p prefix, r REX, v VEX, o opcode, m ModRM, s SIB, d disp, i imm
    std::string ext;        // "BASE", "SSE2", ...
    std::string flags;      // "reads CF; writes ZF SF" when it differs from the entry's
    int length = 0;
};
