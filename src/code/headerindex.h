#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Completion words from the headers a C++ hook #includes: your own headers, %APPDATA%\x90\include,
// the folders in Settings > C++ Hooks, and the Visual C++ / Windows SDK headers (<windows.h>, <vector> ...).
// The headers are read with a light declaration scanner (no preprocessor: both sides of an #if count),
// on a background thread, and kept per file until the file changes.
namespace HeaderIndex
{
enum class Kind : char { Function, Macro, Type, Constant, Variable, Field, Method };

struct Symbol
{
    std::string name;
    std::string detail;   // "HWND CreateWindowExW(DWORD dwExStyle, ...)", "#define MAX_PATH 260"
    std::string type;     // fields / variables: the declared type's name ("POINT"); methods: the return type's
    std::string file;     // header it came from ("winuser.h"); "" for the code being edited
    Kind kind = Kind::Function;
};

using MemberMap = std::unordered_map<std::string, std::vector<Symbol>>; // struct / class / enum -> members
using AliasMap = std::unordered_map<std::string, std::string>;          // typedef / using name -> what it names

// What one source text declares (its #includes are listed, not followed).
struct FileResult
{
    std::vector<Symbol> symbols;
    MemberMap members;
    AliasMap aliases;
    std::vector<std::pair<std::string, bool>> includes; // name, written with quotes ("x.h" vs <x.h>)
};
void ParseSource(const std::string& text, FileResult& out, bool system, const std::string& fileName = "");

// Everything the editor's #includes pull in, merged.
struct Data
{
    std::vector<Symbol> symbols;       // one per name, sorted case-insensitively (see PrefixRange)
    std::vector<std::string> keys;     // lower-case names, parallel to symbols
    MemberMap members;
    AliasMap aliases;
    int files = 0;
    size_t bytes = 0;
    std::vector<std::string> missing;  // #includes in the code that weren't found
    bool truncated = false;            // stopped at the file / size limit

    std::pair<size_t, size_t> PrefixRange(const std::string& prefix) const; // [first, last) of names starting with it
};

// The members of `type` (a struct, class or enum name, typedef or pointer typedef), from the headers and
// the code being edited. Null when unknown.
const std::vector<Symbol>* MembersOf(const std::string& type, const Data* headers, const FileResult* code);

// The type of the expression before a `.` / `->` / `::` that ends at `end` in `text` ("p", "a.b", "obj->pos"),
// worked out from declarations in the code ("POINT p;", "auto* e = (Entity*)base;", "Entity* e = ...")
// and the fields' types. "" when it can't be told.
std::string ExpressionType(const std::string& text, int end, const Data* headers, const FileResult* code);

// Call while a C++ box is drawn (UI thread, cheap): notes its #includes and starts re-indexing in the
// background when they, the folders, or a header on disk change. `userDirs` and `systemDirs` are
// ';'-separated, searched in that order.
void Watch(const std::string& editorId, const std::string& source, const std::string& userDirs, const std::string& systemDirs);
std::shared_ptr<const Data> Current();   // the latest finished index (null before the first)
std::string Status();                    // "312 headers, 41,028 names" / "Reading headers..."
}
