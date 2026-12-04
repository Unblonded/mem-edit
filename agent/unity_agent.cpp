// unity_agent.dll - injected into a Unity game by x90's "Unity Classes" window. It walks every class
// through the game's own runtime API (IL2CPP: GameAssembly.dll, Mono: mono*.dll) and writes them to
// the file the host asked for (format in src/code/unity_ipc.h). All runtime calls run on our own
// thread, attached to the runtime, and each class is read under an exception guard so a bad entry
// is reported instead of taking the game down.
#include "code/unity_ipc.h"

#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace unityipc;

namespace
{
Block* g_blk = nullptr;
FILE* g_out = nullptr;

// Writes s with the record separators made safe.
void Put(const char* s)
{
    if (!s) return;
    for (; *s; s++)
    {
        char c = *s;
        fputc(c == '|' || c == '\n' || c == '\r' ? '_' : c, g_out);
    }
}

template <class T> T Fn(HMODULE m, const char* name) { return (T)GetProcAddress(m, name); }

// ---------------- IL2CPP ----------------
struct Il2
{
    void* (*domain_get)();
    void* (*thread_attach)(void*);
    void (*thread_detach)(void*);
    void** (*domain_get_assemblies)(void*, size_t*);
    void* (*assembly_get_image)(void*);
    const char* (*image_get_name)(void*);
    size_t (*image_get_class_count)(void*);
    void* (*image_get_class)(void*, size_t);
    const char* (*class_get_name)(void*);
    const char* (*class_get_namespace)(void*);
    void* (*class_get_parent)(void*);
    bool (*class_is_valuetype)(void*);
    bool (*class_is_enum)(void*);
    bool (*class_is_interface)(void*);
    bool (*class_is_abstract)(void*);
    int32_t (*class_instance_size)(void*);
    void* (*class_get_fields)(void*, void**);
    const char* (*field_get_name)(void*);
    size_t (*field_get_offset)(void*);
    void* (*field_get_type)(void*);
    int (*field_get_flags)(void*);
    char* (*type_get_name)(void*);
    void (*free_)(void*);
    void* (*class_from_type)(void*);
    void* (*class_enum_basetype)(void*);
    int32_t (*class_value_size)(void*, uint32_t*);
    void* (*class_get_methods)(void*, void**);
    const char* (*method_get_name)(void*);
    void* (*method_get_return_type)(void*);
    uint32_t (*method_get_param_count)(void*);
    uint32_t (*method_get_flags)(void*, uint32_t*);
} il;

bool LoadIl2(HMODULE m)
{
#define L(f) il.f = Fn<decltype(il.f)>(m, "il2cpp_" #f)
    L(domain_get); L(thread_attach); L(thread_detach); L(domain_get_assemblies); L(assembly_get_image);
    L(image_get_name); L(image_get_class_count); L(image_get_class); L(class_get_name); L(class_get_namespace);
    L(class_get_parent); L(class_is_valuetype); L(class_is_enum); L(class_is_interface); L(class_is_abstract);
    L(class_instance_size); L(class_get_fields); L(field_get_name); L(field_get_offset); L(field_get_type);
    L(field_get_flags); L(type_get_name); L(class_from_type); L(class_enum_basetype); L(class_value_size);
    L(class_get_methods); L(method_get_name); L(method_get_return_type); L(method_get_param_count); L(method_get_flags);
#undef L
    il.free_ = Fn<decltype(il.free_)>(m, "il2cpp_free");
    return il.domain_get && il.thread_attach && il.domain_get_assemblies && il.assembly_get_image && il.image_get_name &&
           il.image_get_class_count && il.image_get_class && il.class_get_name && il.class_get_namespace &&
           il.class_get_fields && il.field_get_name && il.field_get_offset && il.field_get_type && il.type_get_name;
}

void Il2TypeName(void* type)
{
    char* n = type ? il.type_get_name(type) : nullptr;
    Put(n ? n : "?");
    if (n && il.free_) il.free_(n);
}

void Il2FullName(void* k)
{
    if (!k) return;
    const char* ns = il.class_get_namespace(k);
    if (ns && *ns) { Put(ns); fputc('.', g_out); }
    Put(il.class_get_name(k));
}

bool Il2Class(void* k)
{
    __try
    {
        uint32_t flags = 0;
        if (il.class_is_valuetype && il.class_is_valuetype(k)) flags |= 1;
        if (il.class_is_enum && il.class_is_enum(k)) flags |= 2;
        if (il.class_is_interface && il.class_is_interface(k)) flags |= 4;
        if (il.class_is_abstract && il.class_is_abstract(k)) flags |= 8;
        fputs("C|", g_out);
        Put(il.class_get_namespace(k));
        fputc('|', g_out);
        Put(il.class_get_name(k));
        fputc('|', g_out);
        Il2FullName(il.class_get_parent ? il.class_get_parent(k) : nullptr);
        fprintf(g_out, "|%u|%llx|%d\n", flags, (unsigned long long)(uintptr_t)k,
                il.class_instance_size ? il.class_instance_size(k) : 0);

        void* it = nullptr;
        while (void* f = il.class_get_fields(k, &it))
        {
            void* t = il.field_get_type(f);
            void* tk = il.class_from_type && t ? il.class_from_type(t) : nullptr;
            char kind = 'r';
            int32_t vsize = 0;
            void* shownType = t;
            if (tk && il.class_is_enum && il.class_is_enum(tk) && il.class_enum_basetype)
            {
                kind = 'e';
                shownType = il.class_enum_basetype(tk);
                void* bk = shownType && il.class_from_type ? il.class_from_type(shownType) : nullptr;
                if (bk && il.class_value_size) vsize = il.class_value_size(bk, nullptr);
            }
            else if (tk && il.class_is_valuetype && il.class_is_valuetype(tk))
            {
                kind = 'v';
                if (il.class_value_size) vsize = il.class_value_size(tk, nullptr);
            }
            fputs("F|", g_out);
            Put(il.field_get_name(f));
            fputc('|', g_out);
            Il2TypeName(shownType);
            fprintf(g_out, "|%llu|%d|%c|%d\n", (unsigned long long)il.field_get_offset(f),
                    il.field_get_flags ? il.field_get_flags(f) : 0, kind, vsize);
        }
        if (il.class_get_methods && il.method_get_name)
        {
            it = nullptr;
            while (void* m = il.class_get_methods(k, &it))
            {
                uint32_t iflags = 0;
                uint32_t mflags = il.method_get_flags ? il.method_get_flags(m, &iflags) : 0;
                void* code = *(void**)m; // MethodInfo starts with methodPointer in every IL2CPP version
                fputs("M|", g_out);
                Put(il.method_get_name(m));
                fputc('|', g_out);
                Il2TypeName(il.method_get_return_type ? il.method_get_return_type(m) : nullptr);
                fprintf(g_out, "|%u|%llx|%u\n", il.method_get_param_count ? il.method_get_param_count(m) : 0,
                        (unsigned long long)(uintptr_t)code, mflags);
            }
        }
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        fprintf(g_out, "\nE|exception 0x%08lX reading class %llx\n", GetExceptionCode(), (unsigned long long)(uintptr_t)k);
        return false;
    }
}

bool DumpIl2(char* err, size_t errLen)
{
    void* domain = il.domain_get();
    if (!domain) { strcpy_s(err, errLen, "il2cpp_domain_get returned null (the game has not started its runtime yet?)"); return false; }
    void* thread = il.thread_attach(domain);
    size_t count = 0;
    void** asms = il.domain_get_assemblies(domain, &count);
    uint32_t total = 0;
    for (size_t a = 0; a < count; a++) total += (uint32_t)il.image_get_class_count(il.assembly_get_image(asms[a]));
    g_blk->total = total;
    fputs("R|il2cpp\n", g_out);
    for (size_t a = 0; a < count && !g_blk->cancel; a++)
    {
        void* img = il.assembly_get_image(asms[a]);
        fputs("A|", g_out);
        Put(il.image_get_name(img));
        fputc('\n', g_out);
        size_t n = il.image_get_class_count(img);
        for (size_t c = 0; c < n && !g_blk->cancel; c++)
        {
            if (void* k = il.image_get_class(img, c)) Il2Class(k);
            g_blk->progress = g_blk->progress + 1;
        }
    }
    if (thread && il.thread_detach) il.thread_detach(thread);
    if (g_blk->cancel) strcpy_s(err, errLen, "Cancelled.");
    return !g_blk->cancel;
}

// ---------------- Mono ----------------
struct Mono
{
    void* (*get_root_domain)();
    void* (*thread_attach)(void*);
    void (*thread_detach)(void*);
    void (*assembly_foreach)(void (*)(void*, void*), void*);
    void* (*assembly_get_image)(void*);
    const char* (*image_get_name)(void*);
    int (*image_get_table_rows)(void*, int);
    void* (*class_get)(void*, uint32_t);
    const char* (*class_get_name)(void*);
    const char* (*class_get_namespace)(void*);
    void* (*class_get_parent)(void*);
    bool (*class_is_valuetype)(void*);
    bool (*class_is_enum)(void*);
    uint32_t (*class_get_flags)(void*);
    int32_t (*class_instance_size)(void*);
    void* (*class_get_fields)(void*, void**);
    const char* (*field_get_name)(void*);
    uint32_t (*field_get_offset)(void*);
    void* (*field_get_type)(void*);
    uint32_t (*field_get_flags)(void*);
    char* (*type_get_name)(void*);
    void (*free_)(void*);
    void* (*class_from_mono_type)(void*);
    void* (*class_enum_basetype)(void*);
    int32_t (*class_value_size)(void*, uint32_t*);
    void* (*class_get_methods)(void*, void**);
    const char* (*method_get_name)(void*);
    void* (*method_signature)(void*);
    uint32_t (*signature_get_param_count)(void*);
    void* (*signature_get_return_type)(void*);
    uint32_t (*method_get_flags)(void*, uint32_t*);
} mo;

bool LoadMono(HMODULE m)
{
#define L(f) mo.f = Fn<decltype(mo.f)>(m, "mono_" #f)
    L(get_root_domain); L(thread_attach); L(thread_detach); L(assembly_foreach); L(assembly_get_image);
    L(image_get_name); L(image_get_table_rows); L(class_get); L(class_get_name); L(class_get_namespace);
    L(class_get_parent); L(class_is_valuetype); L(class_is_enum); L(class_get_flags); L(class_instance_size);
    L(class_get_fields); L(field_get_name); L(field_get_offset); L(field_get_type); L(field_get_flags);
    L(type_get_name); L(class_from_mono_type); L(class_enum_basetype); L(class_value_size); L(class_get_methods);
    L(method_get_name); L(method_signature); L(signature_get_param_count); L(signature_get_return_type);
    L(method_get_flags);
#undef L
    mo.free_ = Fn<decltype(mo.free_)>(m, "mono_free");
    return mo.get_root_domain && mo.thread_attach && mo.assembly_foreach && mo.assembly_get_image && mo.image_get_name &&
           mo.image_get_table_rows && mo.class_get && mo.class_get_name && mo.class_get_namespace && mo.class_get_fields &&
           mo.field_get_name && mo.field_get_offset && mo.field_get_type && mo.type_get_name;
}

void* g_monoAsm[8192];
int g_monoAsmCount = 0;
void CollectAsm(void* a, void*) { if (g_monoAsmCount < 8192) g_monoAsm[g_monoAsmCount++] = a; }

void MonoTypeName(void* type)
{
    char* n = type ? mo.type_get_name(type) : nullptr;
    Put(n ? n : "?");
    if (n && mo.free_) mo.free_(n);
}

bool MonoClass(void* k)
{
    __try
    {
        uint32_t tflags = mo.class_get_flags ? mo.class_get_flags(k) : 0;
        uint32_t flags = 0;
        if (mo.class_is_valuetype && mo.class_is_valuetype(k)) flags |= 1;
        if (mo.class_is_enum && mo.class_is_enum(k)) flags |= 2;
        if (tflags & 0x20) flags |= 4; // TYPE_ATTRIBUTE_INTERFACE
        if (tflags & 0x80) flags |= 8; // TYPE_ATTRIBUTE_ABSTRACT
        fputs("C|", g_out);
        Put(mo.class_get_namespace(k));
        fputc('|', g_out);
        Put(mo.class_get_name(k));
        fputc('|', g_out);
        if (void* p = mo.class_get_parent ? mo.class_get_parent(k) : nullptr)
        {
            const char* ns = mo.class_get_namespace(p);
            if (ns && *ns) { Put(ns); fputc('.', g_out); }
            Put(mo.class_get_name(p));
        }
        fprintf(g_out, "|%u|%llx|%d\n", flags, (unsigned long long)(uintptr_t)k,
                mo.class_instance_size ? mo.class_instance_size(k) : 0);

        void* it = nullptr;
        while (void* f = mo.class_get_fields(k, &it))
        {
            void* t = mo.field_get_type(f);
            void* tk = mo.class_from_mono_type && t ? mo.class_from_mono_type(t) : nullptr;
            char kind = 'r';
            int32_t vsize = 0;
            void* shownType = t;
            if (tk && mo.class_is_enum && mo.class_is_enum(tk) && mo.class_enum_basetype)
            {
                kind = 'e';
                shownType = mo.class_enum_basetype(tk);
                void* bk = shownType && mo.class_from_mono_type ? mo.class_from_mono_type(shownType) : nullptr;
                if (bk && mo.class_value_size) vsize = mo.class_value_size(bk, nullptr);
            }
            else if (tk && mo.class_is_valuetype && mo.class_is_valuetype(tk))
            {
                kind = 'v';
                if (mo.class_value_size) vsize = mo.class_value_size(tk, nullptr);
            }
            fputs("F|", g_out);
            Put(mo.field_get_name(f));
            fputc('|', g_out);
            MonoTypeName(shownType);
            fprintf(g_out, "|%u|%u|%c|%d\n", mo.field_get_offset(f), mo.field_get_flags ? mo.field_get_flags(f) : 0, kind, vsize);
        }
        if (mo.class_get_methods && mo.method_get_name)
        {
            it = nullptr;
            while (void* m = mo.class_get_methods(k, &it))
            {
                uint32_t iflags = 0;
                uint32_t mflags = mo.method_get_flags ? mo.method_get_flags(m, &iflags) : 0;
                void* sig = mo.method_signature ? mo.method_signature(m) : nullptr;
                fputs("M|", g_out);
                Put(mo.method_get_name(m));
                fputc('|', g_out);
                MonoTypeName(sig && mo.signature_get_return_type ? mo.signature_get_return_type(sig) : nullptr);
                // Mono methods have no native code until the JIT compiles them, so no address.
                fprintf(g_out, "|%u|0|%u\n", sig && mo.signature_get_param_count ? mo.signature_get_param_count(sig) : 0, mflags);
            }
        }
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        fprintf(g_out, "\nE|exception 0x%08lX reading class %llx\n", GetExceptionCode(), (unsigned long long)(uintptr_t)k);
        return false;
    }
}

bool DumpMono(char* err, size_t errLen)
{
    void* domain = mo.get_root_domain();
    if (!domain) { strcpy_s(err, errLen, "mono_get_root_domain returned null"); return false; }
    void* thread = mo.thread_attach(domain);
    g_monoAsmCount = 0;
    mo.assembly_foreach(CollectAsm, nullptr);
    const int kTypeDef = 2; // MONO_TABLE_TYPEDEF
    uint32_t total = 0;
    for (int a = 0; a < g_monoAsmCount; a++) total += (uint32_t)mo.image_get_table_rows(mo.assembly_get_image(g_monoAsm[a]), kTypeDef);
    g_blk->total = total;
    fputs("R|mono\n", g_out);
    for (int a = 0; a < g_monoAsmCount && !g_blk->cancel; a++)
    {
        void* img = mo.assembly_get_image(g_monoAsm[a]);
        fputs("A|", g_out);
        Put(mo.image_get_name(img));
        fputc('\n', g_out);
        int rows = mo.image_get_table_rows(img, kTypeDef);
        for (int r = 1; r <= rows && !g_blk->cancel; r++)
        {
            if (void* k = mo.class_get(img, 0x02000000u | (uint32_t)r)) MonoClass(k);
            g_blk->progress = g_blk->progress + 1;
        }
    }
    if (thread && mo.thread_detach) mo.thread_detach(thread);
    if (g_blk->cancel) strcpy_s(err, errLen, "Cancelled.");
    return !g_blk->cancel;
}

HMODULE FindMono()
{
    const wchar_t* names[] = { L"mono-2.0-bdwgc.dll", L"mono-2.0-sgen.dll", L"mono-2.0.dll", L"mono.dll" };
    for (auto n : names)
        if (HMODULE m = GetModuleHandleW(n)) return m;
    return nullptr;
}

void RunDump()
{
    char err[512] = "";
    g_blk->progress = 0;
    g_blk->total = 0;
    g_blk->message[0] = 0;
    g_blk->status = kRunning;

    HMODULE ga = GetModuleHandleW(L"GameAssembly.dll");
    HMODULE mono = ga ? nullptr : FindMono();
    bool ok = false;
    if (ga && LoadIl2(ga)) g_blk->runtime = kIl2cpp;
    else if (mono && LoadMono(mono)) g_blk->runtime = kMono;
    else
    {
        g_blk->runtime = kNone;
        strcpy_s(err, ga || mono ? "The Unity runtime is missing functions this dumper needs (very old Unity?)."
                                 : "No Unity runtime (GameAssembly.dll or mono) is loaded in this process.");
    }
    if (g_blk->runtime != kNone)
    {
        if (_wfopen_s(&g_out, g_blk->outPath, L"wb") != 0 || !g_out) strcpy_s(err, "Could not create the dump file.");
        else
        {
            setvbuf(g_out, nullptr, _IOFBF, 1 << 20);
            ok = g_blk->runtime == kIl2cpp ? DumpIl2(err, sizeof(err)) : DumpMono(err, sizeof(err));
            fclose(g_out);
            g_out = nullptr;
        }
    }
    strcpy_s(g_blk->message, err);
    g_blk->status = ok ? kDone : kError;
}

DWORD WINAPI Worker(LPVOID)
{
    wchar_t name[64];
    MappingName(GetCurrentProcessId(), name, 64);
    HANDLE map = nullptr;
    for (int i = 0; i < 200 && !map; i++) { map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name); if (!map) Sleep(10); }
    if (!map) return 0;
    g_blk = (Block*)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Block));
    if (!g_blk || g_blk->magic != kMagic) return 0;
    while (!g_blk->stop)
    {
        if (g_blk->request != g_blk->handled)
        {
            g_blk->status = kRunning; // before handled, so the host never sees the last dump's kDone
            MemoryBarrier();
            g_blk->handled = g_blk->request;
            RunDump();
        }
        Sleep(50);
    }
    return 0;
}
} // namespace

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(h);
        CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    }
    return TRUE;
}
