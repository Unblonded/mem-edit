// TestTarget - a small "game" to practice with x90.
// Every value here is something the browser can find, edit, freeze or follow.
#include <windows.h>
#include <conio.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

// Static values: live in the exe image, so they show up green as TestTarget.exe+offset.
static volatile int32_t g_health = 100;
static volatile int32_t g_gold = 250;
static volatile uint8_t g_level = 1;
static volatile int64_t g_score = 0;

// Heap object reached through a static pointer: practice pointer chains.
struct Player
{
    char name[32];       // +0x00  ASCII string
    float speed;         // +0x20  Float
    int32_t ammo;        // +0x24  Int32
    double posX;         // +0x28  Double, changes every tick
    double posY;         // +0x30
    wchar_t title[24];   // +0x38  UTF-16 string
    uint8_t secret[8];   // +0x68  byte pattern marker
};
static_assert(offsetof(Player, speed) == 0x20 && offsetof(Player, ammo) == 0x24 && offsetof(Player, posX) == 0x28 &&
              offsetof(Player, title) == 0x38 && offsetof(Player, secret) == 0x68, "offsets shown in the comments");
static Player* volatile g_player = nullptr;

// A deep pointer chain for practising the pointer scanner. Only g_world is static (green); every
// object below it lives on the heap, so the only stable way to reach a value is the offset chain:
//   hero HP   : [[TestTarget.exe+g_world]+8]+18
//   hero gold : [[[TestTarget.exe+g_world]+8]+20]+0
//   weapon ammo (depth 4): [[[[TestTarget.exe+g_world]+8]+20]+8]+0
struct Weapon
{
    int32_t ammo;        // +0x00
    int32_t damage;      // +0x04
    float   reload;      // +0x08
    uint8_t tag[4];      // +0x0C  marker DE C0 AD 0B
};
struct Inventory
{
    int32_t gold;        // +0x00
    int32_t potions;     // +0x04
    Weapon* weapon;      // +0x08  -> Weapon
};
struct Actor
{
    char       name[24]; // +0x00
    int32_t    hp;       // +0x18
    int32_t    maxHp;    // +0x1C
    Inventory* inv;      // +0x20  -> Inventory
};
struct World
{
    uint32_t tick;       // +0x00
    uint32_t pad;        // +0x04
    Actor*   hero;       // +0x08  -> Actor
    Actor*   enemy;      // +0x10  -> Actor
};
static_assert(offsetof(Inventory, weapon) == 0x08 && offsetof(Actor, hp) == 0x18 &&
              offsetof(Actor, inv) == 0x20 && offsetof(World, hero) == 0x08,
              "pointer-chain offsets shown in the comments");
static World* volatile g_world = nullptr;
static int g_rebuilds = 0;

// Harder pointer-scanner practice (and what tests/pointerscan_test.cpp checks):
//   deep value (depth 6, a pointer into the middle of an object, so it needs negative offsets):
//       [[[[[[TestTarget.exe+g_deep]+10]+18]+8]-20]+0]+2C
//   big value (an offset larger than the default max offset 1000):
//       [[TestTarget.exe+g_big]+1A40]+4
//   stack hero (main()'s local, a thread-stack base):  [THREADSTACK0-xxx]+18 = hero HP
// Both values are 0x5EED0000 + (pid & FFFF), different every run, for "rescan by value".
struct Deep6 { char pad[0x2C]; int32_t value; };             // value at +0x2C
struct Deep5 { Deep6* leaf; };                                // +0x00 -> Deep6
struct Deep4 { char pad[0x10]; Deep5* next; char pad2[0x28]; };// +0x10 -> Deep5; Deep3 points at +0x30 of this
struct Deep3 { char pad[0x08]; char* inner; };               // +0x08 -> Deep4 + 0x30 (interior pointer)
struct Deep2 { char pad[0x18]; Deep3* next; };               // +0x18 -> Deep3
struct Deep1 { char pad[0x10]; Deep2* next; };               // +0x10 -> Deep2
struct BigObject { char pad[0x1A40]; struct BigLeaf* leaf; };// +0x1A40 -> leaf
struct BigLeaf { int32_t tag; int32_t value; };              // value at +0x4
static_assert(offsetof(Deep6, value) == 0x2C && offsetof(Deep5, leaf) == 0 && offsetof(Deep4, next) == 0x10 && offsetof(Deep3, inner) == 0x08 &&
              offsetof(Deep2, next) == 0x18 && offsetof(Deep1, next) == 0x10 && offsetof(BigObject, leaf) == 0x1A40 &&
              offsetof(BigLeaf, value) == 0x4, "pointer-scanner chain offsets shown above");
static Deep1* volatile g_deep = nullptr;
static BigObject* volatile g_big = nullptr;
static Actor* volatile* g_stackHero = nullptr; // where main()'s local lives (for the answers file)

// Allocate the whole World -> Actor -> Inventory -> Weapon graph fresh on the heap, scattering a
// padding block between each so the objects land at new, unrelated addresses every time.
static Actor* NewActor(const char* name, int32_t hp, int32_t gold, int32_t ammo)
{
    static void* pad[128];
    static int pi = 0;
    auto scatter = [&]() { pad[pi++ % 128] = malloc(2048 + (pi * 613) % 6000); };

    scatter();
    Weapon* w = (Weapon*)calloc(1, sizeof(Weapon));
    w->ammo = ammo; w->damage = 12; w->reload = 1.25f;
    const uint8_t tag[4] = { 0xDE, 0xC0, 0xAD, 0x0B };
    memcpy(w->tag, tag, 4);

    scatter();
    Inventory* inv = (Inventory*)calloc(1, sizeof(Inventory));
    inv->gold = gold; inv->potions = 3; inv->weapon = w;

    scatter();
    Actor* a = (Actor*)calloc(1, sizeof(Actor));
    strcpy_s(a->name, name);
    a->hp = hp; a->maxHp = hp; a->inv = inv;
    return a;
}

static void FreeActor(Actor* a)
{
    if (!a) return;
    if (a->inv) { free(a->inv->weapon); free(a->inv); }
    free(a);
}

static World* BuildWorld()
{
    static void* pad[64];
    static int pi = 0;
    pad[pi++ % 64] = malloc(4096);
    World* w = (World*)calloc(1, sizeof(World));
    w->hero = NewActor("Hero", 100, 250, 30);
    w->enemy = NewActor("Goblin", 40, 15, 6);
    return w;
}

template <class T> static T* NewScattered()
{
    static void* pad[256];
    static int pi = 0;
    pad[pi++ % 256] = malloc(1024 + (pi * 389) % 5000);
    return (T*)calloc(1, sizeof(T));
}

static void BuildDeep()
{
    const int32_t v = (int32_t)(0x5EED0000u | (GetCurrentProcessId() & 0xFFFF));
    Deep6* d6 = NewScattered<Deep6>();
    d6->value = v;
    Deep5* d5 = NewScattered<Deep5>();
    d5->leaf = d6;
    Deep4* d4 = NewScattered<Deep4>();
    d4->next = d5;
    Deep3* d3 = NewScattered<Deep3>();
    d3->inner = (char*)d4 + 0x30;
    Deep2* d2 = NewScattered<Deep2>();
    d2->next = d3;
    Deep1* d1 = NewScattered<Deep1>();
    d1->next = d2;
    g_deep = d1;
    BigLeaf* leaf = NewScattered<BigLeaf>();
    leaf->tag = 0x0B16;
    leaf->value = v;
    BigObject* big = NewScattered<BigObject>();
    big->leaf = leaf;
    g_big = big;
}

// --answers <file>: write where everything is (for tests), and poll <file>.cmd for key presses.
static const char* g_answersPath = nullptr;
static void WriteAnswers()
{
    if (!g_answersPath) return;
    char tmp[MAX_PATH + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_answersPath);
    FILE* f = fopen(tmp, "w");
    if (!f) return;
    wchar_t modPath[MAX_PATH];
    GetModuleFileNameW(nullptr, modPath, MAX_PATH);
    const wchar_t* slash = wcsrchr(modPath, L'\\');
    char mod[MAX_PATH];
    WideCharToMultiByte(CP_UTF8, 0, slash ? slash + 1 : modPath, -1, mod, sizeof(mod), nullptr, nullptr);
    const uint64_t base = (uint64_t)GetModuleHandleW(nullptr);
    Actor* hero = g_world->hero;
    Deep6* d5 = ((Deep4*)(g_deep->next->next->inner - 0x30))->next->leaf;
    fprintf(f, "pid=%lu\nptrsize=%d\nmodule=%s\nbase=%llX\n", GetCurrentProcessId(), (int)sizeof(void*), mod,
            (unsigned long long)base);
    fprintf(f, "world_rva=%llX\ndeep_rva=%llX\nbig_rva=%llX\n", (unsigned long long)((uint64_t)&g_world - base),
            (unsigned long long)((uint64_t)&g_deep - base), (unsigned long long)((uint64_t)&g_big - base));
    fprintf(f, "hero_hp=%llX\nweapon_ammo=%llX\nhero_hp_value=%d\n", (unsigned long long)(uint64_t)&hero->hp,
            (unsigned long long)(uint64_t)&hero->inv->weapon->ammo, hero->hp);
    fprintf(f, "deep_value_addr=%llX\nbig_value_addr=%llX\nunique_value=%d\n", (unsigned long long)(uint64_t)&d5->value,
            (unsigned long long)(uint64_t)&g_big->leaf->value, d5->value);
    fprintf(f, "stack_slot=%llX\nrebuilds=%d\nend=1\n", (unsigned long long)(uint64_t)g_stackHero, g_rebuilds);
    fclose(f);
    DWORD lastErr = 0;
    for (int i = 0; i < 500; i++) // a reader (or a virus scanner) may hold the file for a moment
    {
        if (MoveFileExA(tmp, g_answersPath, MOVEFILE_REPLACE_EXISTING)) return;
        lastErr = GetLastError();
        Sleep(10);
    }
    char errPath[MAX_PATH + 8];
    snprintf(errPath, sizeof(errPath), "%s.err", g_answersPath);
    if (FILE* e = fopen(errPath, "w")) { fprintf(e, "MoveFileEx failed: %lu\n", lastErr); fclose(e); }
}

static int PollCommandFile()
{
    if (!g_answersPath) return 0;
    char cmd[MAX_PATH + 8];
    snprintf(cmd, sizeof(cmd), "%s.cmd", g_answersPath);
    FILE* f = fopen(cmd, "r");
    if (!f) return 0;
    const int c = fgetc(f);
    fclose(f);
    DeleteFileA(cmd);
    return c == EOF ? 0 : c;
}

static void FreeWorld(World* w)
{
    if (!w) return;
    FreeActor(w->hero);
    FreeActor(w->enemy);
    free(w);
}

// A counter bumped every tick through a pointer, by a real (not inlined) function: practice for
// C++ hooks. HOOK the add with Mem<int>(ctx.<reg>) -= 20, or HOOK the function's first instruction.
struct Counter
{
    int32_t value;       // +0x00  += 25 every tick
    int32_t calls;       // +0x04
    uint32_t lastTick;   // +0x08
};
static Counter* volatile g_counter = nullptr;
static int32_t g_counterRet = 0; // what AddCounter last returned

static __declspec(noinline) int32_t AddCounter(Counter* c)
{
    c->calls++;
    c->value += 25;
    c->lastTick = GetTickCount();
    return c->value;
}

static bool g_poison = false;
static bool g_showAddresses = false;
static int g_moves = 0;

static Player* NewPlayer(const Player* old)
{
    // Allocate a padding block first so the new object lands somewhere else.
    static void* padding[64];
    static int padIndex = 0;
    padding[padIndex++ % 64] = malloc(4096 + (padIndex * 977) % 8192);

    Player* p = (Player*)calloc(1, sizeof(Player));
    if (old) *p = *old;
    else
    {
        strcpy_s(p->name, "Hero");
        p->speed = 1.5f;
        p->ammo = 30;
        wcscpy_s(p->title, L"Knight of Memory");
        const uint8_t marker[8] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x13, 0x37, 0xC0, 0xDE };
        memcpy(p->secret, marker, 8);
    }
    return p;
}

static void Draw(double t)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    COORD home = { 0, 0 };
    SetConsoleCursorPosition(out, home);

    Player* p = g_player;
    char title[64];
    WideCharToMultiByte(CP_UTF8, 0, p->title, -1, title, sizeof(title), nullptr, nullptr);

    printf("=== TestTarget  (PID %lu) ==========================================\n", GetCurrentProcessId());
    printf("                                                                     \n");
    printf("  Health  : %-6d %s                                   \n", g_health, g_poison ? "(POISONED: -1/sec)" : "                  ");
    printf("  Gold    : %-10d                                                \n", g_gold);
    printf("  Level   : %-4u   (Byte)                                        \n", (unsigned)g_level);
    printf("  Score   : %-14lld (Int64)                                     \n", (long long)g_score);
    printf("                                                                     \n");
    printf("  Player  : %-20s (heap object, moved %d times)       \n", p->name, g_moves);
    printf("  Title   : %-24s (UTF-16)                     \n", title);
    printf("  Speed   : %-10.3f (Float)                                     \n", p->speed);
    printf("  Ammo    : %-6d                                                 \n", p->ammo);
    printf("  Pos     : %10.4f, %10.4f (Double, always moving)            \n", p->posX, p->posY);
    printf("                                                                     \n");
    World* w = g_world;
    Actor* hero = w->hero;
    Weapon* wep = hero->inv->weapon;
    printf("  --- Pointer-chain practice (only g_world is static) ----------------\n");
    printf("  Hero HP : %-6d  gold %-8d  weapon ammo %-6d (rebuilt %d times)   \n",
           hero->hp, hero->inv->gold, wep->ammo, g_rebuilds);
    printf("                                                                     \n");
    printf("  Keys:  [D] take 7 damage   [H] heal 10     [G] +25 gold   [S] spend 40 gold\n");
    printf("         [L] level up        [F] fire ammo   [R] reload     [+/-] speed\n");
    printf("         [P] toggle poison   [M] move player object in memory\n");
    printf("         [N] rebuild world (moves the whole pointer chain)\n");
    printf("         [A] show/hide addresses (answers)   [Q] quit\n");
    printf("                                                                     \n");

    if (g_showAddresses)
    {
        uint64_t base = (uint64_t)GetModuleHandleW(nullptr);
        uint64_t ptrOff = (uint64_t)&g_player - base;
        printf("  Answers:                                                              \n");
        printf("    Health   TestTarget.exe+%llX   (%p)          \n", (unsigned long long)((uint64_t)&g_health - base), (void*)&g_health);
        printf("    Gold     TestTarget.exe+%llX   (%p)          \n", (unsigned long long)((uint64_t)&g_gold - base), (void*)&g_gold);
        printf("    Player   [TestTarget.exe+%llX]  -> %p              \n", (unsigned long long)ptrOff, (void*)p);
        printf("    Ammo     [TestTarget.exe+%llX]+24  (pointer chain)          \n", (unsigned long long)ptrOff);
        printf("    Speed    [TestTarget.exe+%llX]+20                           \n", (unsigned long long)ptrOff);
        printf("    Secret   AOB  DE AD BE EF ?? 37 C0 DE                       \n");
        uint64_t wOff = (uint64_t)&g_world - base;
        printf("    Hero HP  [[TestTarget.exe+%llX]+8]+18   (%p)       \n", (unsigned long long)wOff, (void*)&hero->hp);
        printf("    Gold     [[[TestTarget.exe+%llX]+8]+20]+0          \n", (unsigned long long)wOff);
        printf("    W.ammo   [[[[TestTarget.exe+%llX]+8]+20]+8]+0  (%p)\n", (unsigned long long)wOff, (void*)&wep->ammo);
    }
    else
    {
        for (int i = 0; i < 7; i++)
            printf("                                                                              \n");
    }
    (void)t;
}

int main(int argc, char** argv)
{
    for (int i = 1; i + 1 < argc; i++)
        if (strcmp(argv[i], "--answers") == 0) g_answersPath = argv[i + 1];
    SetConsoleTitleW(L"TestTarget - practice target for x90");
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_CURSOR_INFO ci = { 1, FALSE };
    SetConsoleCursorInfo(out, &ci);
    system("cls");

    g_player = NewPlayer(nullptr);
    g_world = BuildWorld();
    BuildDeep();
    // A pointer kept in main()'s own frame: found as [THREADSTACK0-xxx]+18 with thread stacks on.
    Actor* volatile stackHero = g_world->hero;
    g_stackHero = &stackHero;
    g_counter = (Counter*)calloc(1, sizeof(Counter));
    WriteAnswers();
    ULONGLONG start = GetTickCount64(), lastPoison = start;

    for (;;)
    {
        ULONGLONG now = GetTickCount64();
        double t = (now - start) / 1000.0;
        Player* p = g_player;
        p->posX = std::cos(t * 0.7) * 100.0 * p->speed;
        p->posY = std::sin(t * 0.7) * 100.0 * p->speed;
        g_score = g_score + 1;
        g_world->tick++;
        g_counterRet = AddCounter(g_counter);

        if (g_poison && now - lastPoison >= 1000)
        {
            g_health = g_health - 1;
            g_world->hero->hp = g_world->hero->hp - 1;
            lastPoison = now;
        }
        if (!g_poison) lastPoison = now;

        int fileKey = PollCommandFile();
        while (fileKey || _kbhit())
        {
            int c = fileKey ? fileKey : _getch();
            fileKey = 0;
            if (c == 0 || c == 0xE0) { _getch(); continue; }
            switch (toupper(c))
            {
            case 'D': g_health = g_health - 7; g_world->hero->hp -= 7; break;
            case 'H': g_health = g_health + 10; g_world->hero->hp += 10; break;
            case 'G': g_gold = g_gold + 25; g_world->hero->inv->gold += 25; break;
            case 'S': g_gold = g_gold - 40; g_world->hero->inv->gold -= 40; break;
            case 'L': g_level = (uint8_t)(g_level + 1); break;
            case 'F': if (p->ammo > 0) p->ammo--; if (g_world->hero->inv->weapon->ammo > 0) g_world->hero->inv->weapon->ammo--; break;
            case 'R': p->ammo = 30; g_world->hero->inv->weapon->ammo = 30; break;
            case '+': case '=': p->speed += 0.25f; break;
            case '-': case '_': p->speed -= 0.25f; break;
            case 'P': g_poison = !g_poison; break;
            case 'A': g_showAddresses = !g_showAddresses; break;
            case 'M':
            {
                Player* old = g_player;
                Player* moved = NewPlayer(old);
                g_player = moved;
                memset(old, 0, sizeof(Player)); // the old copy goes stale, like a real game
                free(old);
                g_moves++;
                break;
            }
            case 'N':
            {
                // Rebuild the whole chain elsewhere, preserving the values. Static paths through
                // g_world keep working; any raw heap addresses you saved now point at freed memory.
                World* old = g_world;
                World* fresh = BuildWorld();
                fresh->hero->hp = old->hero->hp;
                fresh->hero->inv->gold = old->hero->inv->gold;
                fresh->hero->inv->weapon->ammo = old->hero->inv->weapon->ammo;
                g_world = fresh;
                stackHero = fresh->hero;
                FreeWorld(old);
                g_rebuilds++;
                WriteAnswers();
                break;
            }
            case 'Q':
                FreeWorld(g_world);
                return 0;
            }
        }
        Draw(t);
        Sleep(50);
    }
}
