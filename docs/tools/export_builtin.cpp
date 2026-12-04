// One-off: writes the C++ tables of hookdocs.cpp / opcodes.cpp as the Markdown sources under docs/src.
// Kept for reference; docs/src is the source of truth now.
#include "code/hookdocs.h"
#include "code/opcodes.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

static std::string Slug(const std::string& s)
{
    std::string o;
    for (char c : s)
    {
        if (isalnum((unsigned char)c)) o += (char)tolower((unsigned char)c);
        else if (!o.empty() && o.back() != '-') o += '-';
    }
    while (!o.empty() && o.back() == '-') o.pop_back();
    return o;
}

// Paragraph text from the in-app format: lines starting with two spaces keep their layout -> fenced text.
static std::string ToMarkdown(const std::string& s)
{
    std::istringstream in(s);
    std::string line, out;
    bool fence = false;
    while (std::getline(in, line))
    {
        const bool pre = line.size() >= 2 && line[0] == ' ' && line[1] == ' ';
        if (pre && !fence) { out += "```text\n"; fence = true; }
        if (!pre && fence) { out += "```\n"; fence = false; }
        out += pre ? line.substr(2) : line;
        out += "\n";
    }
    if (fence) out += "```\n";
    return out;
}

static std::string Trim(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}

int main(int argc, char** argv)
{
    const std::filesystem::path root = argc > 1 ? argv[1] : "docs/src";
    std::filesystem::create_directories(root / "hooks");
    std::filesystem::create_directories(root / "opcodes");

    {
        std::map<std::string, std::string> files;
        const auto& cats = HookDocCategories();
        for (const HookDoc& d : HookDocs())
        {
            std::string& f = files[d.category];
            f += "## " + d.title + "\n";
            if (!d.keywords.empty()) f += "keywords: " + d.keywords + "\n";
            f += "summary: " + d.summary + "\n\n";
            if (!d.syntax.empty()) f += "### Syntax\n```cpp\n" + Trim(d.syntax) + "\n```\n\n";
            if (!d.details.empty()) f += "### Details\n" + Trim(ToMarkdown(d.details)) + "\n\n";
            if (!d.example.empty()) f += "### Example\n```cpp\n" + Trim(d.example) + "\n```\n\n";
            if (!d.notes.empty()) f += "### Notes\n" + Trim(ToMarkdown(d.notes)) + "\n\n";
        }
        for (size_t i = 0; i < cats.size(); i++)
        {
            char name[256];
            snprintf(name, sizeof(name), "%02zu-%s.md", i + 1, Slug(cats[i]).c_str());
            std::ofstream o(root / "hooks" / name, std::ios::binary);
            o << "---\ncategory: " << cats[i] << "\n---\n\n" << files[cats[i]];
        }
    }
    {
        std::map<std::string, std::string> files;
        const auto& cats = OpcodeCategories();
        for (const OpcodeRef& e : OpcodeReference())
        {
            std::string& f = files[e.category];
            f += "## " + e.mnemonic + "\n";
            if (!e.aliases.empty()) f += "aliases: " + e.aliases + "\n";
            if (!e.encodings.empty()) f += "encodings: " + e.encodings + "\n";
            if (!e.flags.empty()) f += "flags: " + e.flags + "\n";
            f += "summary: " + e.summary + "\n";
            if (!e.example.empty()) f += "example: " + e.example + "\n";
            if (!e.exampleBytes.empty()) f += "bytes: " + e.exampleBytes + "\n";
            f += "\n";
            if (!e.details.empty()) f += "### Details\n" + Trim(ToMarkdown(e.details)) + "\n\n";
            if (!e.pseudo.empty()) f += "### Pseudocode\n```c\n" + Trim(e.pseudo) + "\n```\n\n";
            if (!e.tip.empty()) f += "### Tip\n" + Trim(ToMarkdown(e.tip)) + "\n\n";
        }
        for (size_t i = 0; i < cats.size(); i++)
        {
            char name[256];
            snprintf(name, sizeof(name), "%02zu-%s.md", i + 1, Slug(cats[i]).c_str());
            std::ofstream o(root / "opcodes" / name, std::ios::binary);
            o << "---\ncategory: " << cats[i] << "\n---\n\n" << files[cats[i]];
        }
    }
    printf("hooks %zu, opcodes %zu\n", HookDocs().size(), OpcodeReference().size());
}
