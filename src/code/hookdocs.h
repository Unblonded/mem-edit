#pragma once
#include <string>
#include <vector>

// The guide behind the C++ Hooks window's Guide (F1): every HOOK / ctx / memory / output call in
// memhook.h, how builds and hot-swapping behave, recipes, and what each error means.
struct HookDoc
{
    std::string title;     // "ctx.Skip()", or a topic name
    std::string category;
    std::string keywords;  // extra search words
    std::string syntax;    // C++ declarations, one per line ("" for topics)
    std::string summary;   // one line
    std::string details;   // paragraphs separated by blank lines; lines starting with two spaces keep their layout
    std::string example;   // C++ that compiles as-is inside the editor (Insert puts it there)
    std::string notes;     // pitfalls
};

const std::vector<HookDoc>& HookDocs();
const std::vector<std::string>& HookDocCategories(); // in display order
