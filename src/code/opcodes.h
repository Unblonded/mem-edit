#pragma once
#include "code/docmodel.h"

#include <cstdint>
#include <string>
#include <vector>

// The x86 / x64 instruction reference behind the Opcodes window: what each instruction does, how it
// is encoded, which flags it changes, and what it is good for when patching code.
struct OpcodeRef
{
    std::string mnemonic;   // "mov", "jne", or a topic name for encoding notes and recipes
    std::string aliases;    // other spellings: "jnz" for jne
    std::string category;
    std::string encodings;  // "89 /r  8B /r  B8+r id"
    std::string summary;    // one line
    std::string details;    // the long explanation
    std::string flags;      // flags written, or "" when none
    std::string example;    // "mov eax, dword ptr [rcx+0x24]"
    std::string exampleBytes; // "8B 41 24"
    std::string tip;        // what it means for game modding / patching
    std::string pseudo;     // what it does, as C-like code ("" for topics)
    // Only in the downloaded docs:
    std::string id;                     // the page id on the x90 site
    std::string exampleLayout;          // byte roles of exampleBytes (see OpcodeForm::layout)
    std::vector<DocSection> sections;
    std::vector<DocLink> see;
    std::vector<OpcodeForm> forms;      // every encoded form
    std::string flagsRead, flagsWritten, flagsCleared, flagsSet, flagsUndefined;
    bool markdown = false;              // details / tip / sections are Markdown
};

// The downloaded docs when they are loaded, else the built-in ones (see HookDocs()).
const std::vector<OpcodeRef>& OpcodeReference();
const std::vector<std::string>& OpcodeCategories(); // in display order
extern const std::vector<OpcodeRef>* g_onlineOpcodes;
extern const std::vector<std::string>* g_onlineOpcodeCategories;

// The 16 condition codes shared by jcc / setcc / cmovcc.
struct OpcodeCond
{
    int cc;
    const char* name;    // "e", "ne", "l", ...
    const char* meaning; // "equal / zero"
    const char* test;    // "ZF = 1"
};
const std::vector<OpcodeCond>& OpcodeConditions();
bool ConditionHolds(int cc, uint64_t rflags); // does condition `cc` pass with these flags?
