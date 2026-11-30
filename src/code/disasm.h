#pragma once
// How x90 decodes and prints x86 / x64 everywhere: one decoder setup per bitness, Intel syntax.
#include <Zydis/Zydis.h>

#include <cstdint>
#include <string>

inline ZydisDecoder MakeDecoder(bool x64)
{
    ZydisDecoder dec;
    ZydisDecoderInit(&dec, x64 ? ZYDIS_MACHINE_MODE_LONG_64 : ZYDIS_MACHINE_MODE_LEGACY_32,
                     x64 ? ZYDIS_STACK_WIDTH_64 : ZYDIS_STACK_WIDTH_32);
    return dec;
}

// forceSize: always print operand sizes ("mov dword ptr [rcx], edx"), as the disassembly views do.
inline ZydisFormatter MakeFormatter(bool forceSize = true)
{
    ZydisFormatter fmt;
    ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);
    if (forceSize) ZydisFormatterSetProperty(&fmt, ZYDIS_FORMATTER_PROP_FORCE_SIZE, ZYAN_TRUE);
    return fmt;
}

// Text of a decoded instruction at `address` (relative targets printed as absolute), "" on failure.
inline std::string FormatInsn(const ZydisFormatter& fmt, const ZydisDecodedInstruction& ins,
                              const ZydisDecodedOperand* ops, uint64_t address)
{
    char text[256];
    if (!ZYAN_SUCCESS(ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible, text, sizeof(text),
                                                      address, nullptr)))
        return {};
    return text;
}
