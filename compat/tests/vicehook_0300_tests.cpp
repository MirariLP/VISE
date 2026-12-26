#include <vise/compat/vicehook_v030.h>
#include <vise/compat/vicehook_host.hpp>
#include <vise_natives.hpp>

#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <limits>

namespace {

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #expr); return 1; } } while (false)

using vise::core::NativeCallContext;

uintptr_t address(const void* p) { return reinterpret_cast<uintptr_t>(p); }

struct Call {
    uint64_t* args;
    uint64_t* result;
};

uint64_t program[80]{}, root[80]{}, range[3]{}, iface[17]{}, type[17]{};
uint64_t declarations[16][4]{}, builtins[16][6]{}, table[16]{}, vtable[21]{};
uint64_t objects[2]{}, map_entry{}, variable{};
unsigned current{}, pins{}, releases{}, creates{};
bool placed{}, bound{}, entered{}, fault{}, playing{};
int first_id{}, second_id{}, script_result = -1;

void start(Call*)
{
    if (fault)
        RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
    playing = true;
}
void place(Call* c)
{
    const float expected[]{1, 2, 3, 0, 0, 0, 90, 0};
    placed = !std::memcmp(c->args + 1, expected, sizeof(expected)) && c->args[5] == 2;
}
void bind_entity(Call* c)
{
    bound = c->args[1] == 22 && c->args[2] == 44 && c->args[3] == 55 && !c->args[4];
    c->result[0] = bound ? 0 : 1;
}
void set(Call* c) { variable = c->args[2]; }
void get(Call* c) { c->result[0] = variable; }
void handle(Call* c) { c->result[0] = 7; c->result[1] = 8; }

void setup_vm()
{
    // Nonzero interface base and a shuffled set of names exercise both
    // the program range lookup and the VM's builtin indirection.
    const struct { uint32_t hash; void (*fn)(Call*); } methods[]{
        {0x8CECD385, handle}, {0x5EC0ED81, place}, {0xD54B0BF6, bind_entity},
        {0x903552FE, start}, {0x152D01D0, [](Call* c) { c->result[0] = 0; }},
        {0xC5177966, [](Call* c) { c->result[0] = playing; }},
        {0xD1C980A8, [](Call* c) { c->result[0] = 1; }},
        {0x10A7CDD7, [](Call* c) { c->result[0] = c->args[0] == address(&objects[1]) ? 22 : 11; }},
        {0x21CAE173, set}, {0xB1F0B127, get}, {0x2678B63B, set}, {0x44293574, get},
        {0x2DED4D7A, set}, {0x990AC877, get}, {0x9F72484A, set}, {0x0267B6DB, get}
    };
    program[0x270 / 8] = address(root);
    root[0x140 / 8] = 1ull << 32;
    root[0x148 / 8] = address(range);
    range[0] = address(root);
    range[2] = (43ull << 32) | 42;
    root[6] = address(iface);
    iface[2] = 0xC4C00828E4029999ull;
    iface[5] = address(declarations);
    iface[6] = 16;
    map_entry = (5ull << 32) | 42;
    type[11] = address(vtable);
    type[12] = address(&map_entry);
    type[15] = 21ull << 48;
    type[16] = 1;
    objects[0] = objects[1] = address(type);
    for (size_t i = 0; i < std::size(methods); ++i) {
        declarations[i][0] = methods[i].hash;
        declarations[i][2] = 0x410u | (i << 16);
        vtable[5 + i] = (0xFFull << 32) | (15 - i);
        table[15 - i] = address(builtins[i]);
        builtins[i][4] = reinterpret_cast<uintptr_t>(methods[i].fn);
    }
}

int exercise_scene()
{
    uint32_t state = 33;
    CHECK(animSceneState(0, &state) == -1 && !state);
    CHECK(!animSceneRelease(0) && !animSceneStart(-1) && !animSceneEnter(-1, {}, 0));
    CHECK(!animSceneBind(0, 2, {}) && animSceneList(nullptr, 1) == -1 && animSceneList(nullptr, -1) == -1);
    CHECK(!animSceneMake(0, nullptr) && !pins);
    const auto original = vtable[5];
    vtable[5] = 0;
    CHECK(!animSceneMake(123, nullptr) && pins == 1 && releases == 1);
    vtable[5] = original;
    const float origin[]{1, 2, 3, 90};
    first_id = animSceneMake(123, origin);
    CHECK(first_id && placed);
    CHECK(animSceneState(first_id, &state) == 1 && state == 11);
    CHECK(animSceneBind(first_id, 22, {44, 55}) && bound);
    CHECK(!animSceneBind(first_id, 23, {44, 55}));
    fault = true;
    CHECK(!animSceneStart(first_id));
    fault = false;
    CHECK(animSceneStart(first_id));
    current = 1;
    CHECK(animSceneState(first_id, &state) == 7 && state == 22);
    CHECK(animSceneState(first_id, nullptr) == 7);
    CHECK(animSceneEnter(first_id, {55, 66}, 77) && entered);
    const double values[]{1, -2147483648., 1.25, 4294967295.};
    double value = 0;
    for (int i = 0; i < 4; ++i) {
        CHECK(animSceneSet(first_id, 123, i + 1, values[i]));
        CHECK(animSceneGet(first_id, 123, i + 1, &value) && value == values[i]);
    }
    CHECK(!animSceneGet(first_id, 0, 0, &value) && value == 0);
    CHECK(!animSceneGet(first_id, 0, VH_SCENE_INT, nullptr));
    CHECK(!animSceneSet(first_id, 0, 5, 1) && !animSceneSet(first_id, 0, VH_SCENE_INT, 1e40));
    CHECK(!animSceneSet(first_id, 0, VH_SCENE_FLOAT, std::numeric_limits<double>::infinity()));
    objects[1] = 0;
    CHECK(animSceneState(first_id, &state) == -1 && !state && !animSceneStart(first_id));
    current = 0;
    const int temp = animSceneMake(123, nullptr);
    CHECK(temp && animSceneRelease(temp) && !animSceneRelease(temp));
    CHECK(animSceneState(temp, nullptr) == -1);
    return 0;
}

void first_script() { script_result = exercise_scene(); }
void second_script()
{
    for (int i = 0; i < 15; ++i)
        second_id = animSceneMake(123, nullptr);
    const auto before = creates;
    if (!second_id || animSceneMake(123, nullptr) || creates != before)
        script_result = 1;
}

} // namespace

int main()
{
    setup_vm();
    const auto dll = GetModuleHandleW(L"ViceHook.dll");
    wchar_t path[32768]{};
    CHECK(dll && GetModuleFileNameW(dll, path, static_cast<DWORD>(std::size(path))));
    CHECK(getHookVersion() == 0x002200u);
    const char* exports[]{"animSceneMake", "animSceneRelease", "animSceneBind", "animSceneStart",
                          "animSceneEnter", "animSceneState", "animSceneSet", "animSceneGet",
                          "animSceneList", "phoneReminders"};
    for (size_t i = 0; i < std::size(exports); ++i) {
        const auto fn = GetProcAddress(dll, exports[i]);
        CHECK(fn && fn == GetProcAddress(dll, MAKEINTRESOURCEA(203 + i)));
        CHECK(getHookFeature(exports[i]) == 0);
    }
    CHECK(getHookFeature("animSceneUnknown") == -1);
    CHECK(phoneReminders(nullptr, 0) == -1 && !animSceneMake(123, nullptr));

    vise::core::NativeRegistry natives;
    CHECK(natives.register_native(vise::natives::ANIMSCENE::CREATE_ANIM_SCENE,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            ++creates;
            c.set_return_u64(c.arg_count == 5 && c.args[0] == 123 && !c.args[1] && !c.args[2] &&
                             !c.args[3] && c.args[4] == 1 ? address(objects) : 0);
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::TASK::TASK_ENTER_ANIM_SCENE,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            const auto* q = reinterpret_cast<const uint64_t*>(c.args[2]);
            entered = c.arg_count == 3 && c.args[0] == 55 && c.args[1] == 66 && q &&
                      q[1] == 7 && q[2] == 8 && static_cast<uint32_t>(q[3]) == 77 && q[4] == 9 &&
                      static_cast<uint32_t>(q[5]) == 20000 && q[6] == 0xBF800000BF800000ull;
            c.set_return_u64(entered);
            return VISE_OK;
        }, nullptr) == VISE_OK);
    vise::offline::Core core(nullptr, nullptr, true);
    core.set_native_registry(&natives);
    vise_vh_compat_services_v1 services{};
    services.scene_pin = [](void*, uintptr_t, vise_vh_scene_v1* out) {
        *out = {++pins, address(program), address(table), 16};
        return 1;
    };
    services.scene_target = [](void*, uintptr_t) { return address(&objects[current]); };
    services.scene_release = [](void*, uintptr_t) { ++releases; };
    services.phone_reminders = [](void*, VhPhoneReminder* out, int cap) {
        if (cap > 0)
            out[0] = {3, 4, 5, VH_REMINDER_SOCIAL};
        if (cap > 1)
            out[1] = {6, 7, 8, VH_REMINDER_NEWS};
        return 2;
    };
    vise::compat::ViceHookHostAttachment attachment(core);
    services.size = offsetof(vise_vh_compat_services_v1, phone_reminders) + 1;
    CHECK(attachment.attach_from_path(path, &services));
    CHECK(getHookFeature("phoneReminders") == 0 && phoneReminders(nullptr, 0) == -1);
    CHECK(getHookFeature("animSceneMake") == 0);
    attachment.detach();
    services.size = sizeof(services);
    CHECK(attachment.attach_from_path(path, &services));
    for (const auto* name : exports)
        CHECK(getHookFeature(name) == 1);

    VhPhoneReminder rows[2]{};
    CHECK(phoneReminders(rows, -1) == -1 && phoneReminders(nullptr, 1) == -1);
    CHECK(phoneReminders(nullptr, 0) == 2 && phoneReminders(rows, 1) == 2);
    CHECK(rows[0].source == 3 && rows[0].title == 4 && rows[0].action == 5 &&
          rows[0].kind == VH_REMINDER_SOCIAL && !rows[1].kind);
    CHECK(phoneReminders(rows, 2) == 2 && rows[1].kind == VH_REMINDER_NEWS);

    const auto a = reinterpret_cast<HMODULE>(uintptr_t{0x1001});
    const auto b = reinterpret_cast<HMODULE>(uintptr_t{0x1002});
    scriptRegister(a, first_script);
    CHECK(core.dispatch(0.016) == VISE_OK && !script_result);
    scriptRegister(b, second_script);
    CHECK(core.dispatch(0.016) == VISE_OK && !script_result);
    int ids[2]{0, -1};
    CHECK(animSceneList(nullptr, 0) == 16 && animSceneList(ids, 1) == 16);
    CHECK(ids[0] == first_id && ids[1] == -1);
    attachment.control().before_unload(a);
    CHECK(animSceneList(nullptr, 0) == 15 && !animSceneRelease(first_id));
    CHECK(animSceneRelease(second_id) && animSceneList(nullptr, 0) == 14);
    attachment.detach();
    CHECK(animSceneList(nullptr, 0) == 0 && pins == releases);
    return 0;
}
