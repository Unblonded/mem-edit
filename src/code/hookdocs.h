#pragma once
#include "code/docmodel.h"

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
    // Only in the downloaded docs:
    std::string id;                    // the page id on the x90 site
    std::vector<DocSection> sections;
    std::vector<DocLink> see;
    bool markdown = false;             // details / notes / sections are Markdown
};

// The downloaded docs when they are loaded, else the built-in ones. Only changes between frames
// (OnlineDocs::Poll), so a reference is good for the rest of the frame.
const std::vector<HookDoc>& HookDocs();
const std::vector<std::string>& HookDocCategories(); // in display order

// Set by OnlineDocs::Poll on the UI thread; null while the built-in docs are in use.
extern const std::vector<HookDoc>* g_onlineHookDocs;
extern const std::vector<std::string>* g_onlineHookCategories;
