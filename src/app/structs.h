#pragma once
// Structure dissector: lay a block of target memory out as typed fields, guess the types, follow
// pointers, compare instances, and export the result as a C struct.
#include "core/target.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

enum class FieldKind : uint8_t
{
    Hex8, Hex16, Hex32, Hex64,
    Int8, Int16, Int32, Int64,
    UInt8, UInt16, UInt32, UInt64,
    Float, Double, Pointer, Ascii, Utf16,
    Count
};

const char* FieldKindName(FieldKind k);
const char* FieldKindCType(FieldKind k); // C type for export ("int32_t", "float", ...)
// Size of a field: fixed types, or `len` for strings; pointers depend on the target's bitness.
uint32_t FieldSize(FieldKind k, uint32_t len, bool is64);

struct StructField
{
    uint32_t offset = 0;
    FieldKind kind = FieldKind::Hex8;
    uint32_t len = 0;    // characters for Ascii / Utf16
    std::string name;    // empty = unnamed (shown and exported as field_<offset>)
    bool user = false;   // type set by hand; re-guessing keeps it
};

struct StructDef
{
    int id = 0;
    std::string name = "Struct";
    uint32_t size = 0x100;
    std::vector<std::string> instances{ "" };  // address expressions, one column each (max 4)
    std::vector<StructField> fields;           // sorted by offset, non-overlapping, cover [0, size)
    // Pointer fields expanded in the view, keyed by path ("10" or "10/28" for nested), each with the
    // layout guessed for its target when it was opened.
    std::map<std::string, std::vector<StructField>> expanded;
    // Live state, not saved.
    std::vector<std::vector<uint8_t>> last;   // previous bytes per instance
    std::vector<std::vector<float>> changedAt; // per instance, per byte: time it last changed
    bool guessed = false;                      // fields guessed for the current address yet
    std::string guessedFor;                    // instance 0 expression the guess was made from
};

// Guesses a layout for `size` bytes at `mem` (read from `base`), keeping the `keep` fields the user
// typed by hand. Pointers are checked against the target's committed, readable memory.
std::vector<StructField> GuessLayout(const Process& proc, uint64_t base, const uint8_t* mem, uint32_t size,
                                     const std::vector<StructField>& keep);

// MSVC RTTI class name of the object at `obj` ("Player", "game::Weapon"), or "" if it has none.
std::string RttiClassName(const Process& proc, uint64_t obj);

// Value of a field as text. `mem` points at the field's bytes (FieldSize of them).
std::string FormatField(const Process& proc, const StructField& f, const uint8_t* mem, bool is64);

// Packed C struct for the layout, offsets in comments.
std::string ExportStruct(const StructDef& s, bool is64);

// x90_structs.txt
void SaveStructs(const std::vector<StructDef>& defs, const char* path);
std::vector<StructDef> LoadStructs(const char* path);
