// vise::core::locate_code on synthetic images: scans, refs, rel32 and offset
// steps, every way a step can fail, PE section parsing, and the built-in game
// patterns laid out in a fake image (with a decoy) and found again.

#include <vise/code_locator.hpp>
#include <vise/hud_hint.hpp>
#include <vise/interaction_text.hpp>
#include <vise/objective_text.hpp>
#include <vise/pattern_scanner.hpp>
#include <vise/profile.hpp>
#include <vise/text_labels.hpp>
#include <vise/text_messages.hpp>
#include <vise/outfit_collections.hpp>
#include <vise/model_outfits.hpp>
#include <vise/outfit_items.hpp>
#include <vise/timecycle_vars.hpp>
#include <vise/vehicle_create.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "profile_fixture_config.hpp"

namespace {

using namespace vise::core;

#define CHECK(...)                                                                \
    do {                                                                          \
        if (!(__VA_ARGS__)) {                                                     \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                         \
        }                                                                         \
    } while (false)

// A fake image: `size` bytes, code at [code_rva, code_rva + code_size).
struct Image {
    std::vector<std::byte> bytes;
    std::vector<CodeRange> code;

    Image(uint32_t size, uint32_t code_rva, uint32_t code_size)
        : bytes(size, std::byte{0}), code{{code_rva, code_size}}
    {
    }

    LocatorImage view() const { return LocatorImage{bytes, code}; }

    // Writes a pattern's bytes, 00 for ??.
    void put(uint32_t rva, std::string_view pattern)
    {
        const auto parsed = parse_pattern(pattern);
        for (std::size_t i = 0; i < parsed.pattern.length; ++i)
            bytes[rva + i] = std::byte{parsed.pattern.bytes[i].value};
    }

    // Writes the rel32 at `at` so that it points at `target`.
    void rel32(uint32_t at, uint32_t target)
    {
        const auto disp = static_cast<uint32_t>(static_cast<int64_t>(target) -
                                                (static_cast<int64_t>(at) + 4));
        for (std::size_t i = 0; i < 4u; ++i)
            bytes[at + i] = std::byte{static_cast<uint8_t>(disp >> (8u * i))};
    }
};

bool contains(const std::string& text, std::string_view part)
{
    return text.find(part) != std::string::npos;
}

bool test_scan_refs_rel32_offset()
{
    Image image(0x3000u, 0x1000u, 0x1000u);
    image.put(0x1800u, "AA BB CC DD 11 22");        // the callee
    image.put(0x1100u, "55 E8 ?? ?? ?? ?? C3");     // calls the callee
    image.rel32(0x1102u, 0x1800u);
    image.put(0x1200u, "55 E8 ?? ?? ?? ?? C3");     // same code, calls elsewhere
    image.rel32(0x1202u, 0x1900u);
    image.put(0x1300u, "48 8D 05 ?? ?? ?? ?? 90 90 90"); // lea rax, [data]
    image.rel32(0x1303u, 0x2800u);
    image.put(0x1400u, "48 8D 05 ?? ?? ?? ?? 90 90 90 C3"); // lea rax, [earlier code]
    image.rel32(0x1403u, 0x1100u);

    const LocatorStep steps[] = {
        {.name = "callee", .scan = "AA BB CC DD 11 22"},
        {.name = "caller", .scan = "55 E8 ?? ?? ?? ?? C3", .refs = {{{0x02u, "callee"}}}},
        {.name = "again", .from = "caller", .rel32 = 0x02u, .expect = "AA BB ?? DD"},
        {.name = "ret", .from = "caller", .offset = 0x06u, .expect = "C3"},
        {.name = "lea", .scan = "48 8D 05 ?? ?? ?? ?? 90 90 90 00"},
        {.name = "data", .from = "lea", .rel32 = 0x03u},
        {.name = "back", .scan = "48 8D 05 ?? ?? ?? ?? 90 90 90 C3"},
        {.name = "back_target", .from = "back", .rel32 = 0x03u, .expect = "55 E8"},
    };
    const auto result = locate_code(steps, image.view());
    CHECK(result.ok);
    CHECK(result.error.empty());
    CHECK(result.found.size() == 8u);
    CHECK(result.rva("callee") == 0x1800u);
    CHECK(result.rva("caller") == 0x1100u);
    CHECK(result.rva("again") == 0x1800u);
    CHECK(result.rva("ret") == 0x1106u);
    CHECK(result.rva("lea") == 0x1300u);
    CHECK(result.rva("data") == 0x2800u); // data outside the code: computed, never read
    CHECK(result.rva("back_target") == 0x1100u); // a negative displacement
    CHECK(!result.rva("missing").has_value());
    CHECK(result.found[0].name == "callee");
    return true;
}

bool test_scan_failures()
{
    Image image(0x3000u, 0x1000u, 0x1000u);
    image.put(0x1100u, "11 22 33 44");
    image.put(0x1200u, "11 22 33 44");
    image.put(0x2100u, "55 66 77 88"); // outside the code
    for (uint32_t i = 0; i < 65u; ++i)
        image.put(0x1400u + i * 4u, "C0 FF EE 00");

    const auto run = [&](const LocatorStep& step) {
        return locate_code(std::span<const LocatorStep>(&step, 1u), image.view());
    };

    const auto none = run({.name = "x", .scan = "99 98 97"});
    CHECK(!none.ok);
    CHECK(contains(none.error, "'x' is not in the code"));

    const auto data_only = run({.name = "x", .scan = "55 66 77 88"});
    CHECK(!data_only.ok);
    CHECK(contains(data_only.error, "not in the code"));

    const auto twice = run({.name = "x", .scan = "11 22 33 44"});
    CHECK(!twice.ok);
    CHECK(contains(twice.error, "matches 2 places (needs exactly 1)"));
    CHECK(twice.found.empty());

    const auto many = run({.name = "x", .scan = "C0 FF EE 00"});
    CHECK(!many.ok);
    CHECK(contains(many.error, "more than 64 places"));

    // refs that leave nothing
    image.put(0x1800u, "AB CD");
    const LocatorStep refs_none[] = {
        {.name = "t", .scan = "AB CD"},
        {.name = "x", .scan = "11 22 33 44", .refs = {{{0x00u, "t"}}}},
    };
    const auto left_none = locate_code(refs_none, image.view());
    CHECK(!left_none.ok);
    CHECK(contains(left_none.error, "'x' matches 2 places, 0 with the expected references"));
    CHECK(left_none.found.size() == 1u); // the steps before the failure

    // no code at all, or a code range outside the image
    Image no_code(0x1000u, 0u, 0u);
    no_code.code.clear();
    const LocatorStep one[] = {{.name = "x", .scan = "11"}};
    CHECK(contains(locate_code(one, no_code.view()).error, "no code"));
    Image bad_range(0x1000u, 0x800u, 0x1000u);
    CHECK(contains(locate_code(one, bad_range.view()).error, "outside the image"));
    return true;
}

bool test_from_failures()
{
    Image image(0x3000u, 0x1000u, 0x1000u);
    image.put(0x1100u, "E8 ?? ?? ?? ?? C3");
    image.rel32(0x1101u, 0x0FFFFFF0u); // far outside the image
    image.put(0x1200u, "E8 ?? ?? ?? ?? C3 90");
    image.rel32(0x1201u, 0x1300u);
    image.put(0x1300u, "12 34 56");
    image.put(0x1FFCu, "AA BB CC DD"); // the last bytes of the code

    const auto run = [&](std::initializer_list<LocatorStep> steps) {
        const std::vector<LocatorStep> list(steps);
        return locate_code(list, image.view());
    };

    const auto outside =
        run({{.name = "a", .scan = "E8 ?? ?? ?? ?? C3 00"}, {.name = "b", .from = "a", .rel32 = 1u}});
    CHECK(!outside.ok);
    CHECK(contains(outside.error, "'b': the displacement at 0x00001101"));

    const auto wrong_code = run({{.name = "a", .scan = "E8 ?? ?? ?? ?? C3 90"},
                                 {.name = "b", .from = "a", .rel32 = 1u, .expect = "12 34 57"}});
    CHECK(!wrong_code.ok);
    CHECK(contains(wrong_code.error, "'b': the code at 0x00001300 is not what it should be"));

    const auto right_code = run({{.name = "a", .scan = "E8 ?? ?? ?? ?? C3 90"},
                                 {.name = "b", .from = "a", .rel32 = 1u, .expect = "12 ?? 56"}});
    CHECK(right_code.ok);

    // the displacement itself must be in the code
    const auto past_end = run({{.name = "a", .scan = "AA BB CC DD"},
                               {.name = "b", .from = "a", .rel32 = 2u}});
    CHECK(!past_end.ok);
    CHECK(contains(past_end.error, "is not in the code"));

    // expect is only checked against code
    const auto data_expect = run({{.name = "a", .scan = "AA BB CC DD"},
                                  {.name = "b", .from = "a", .offset = 0x100u, .expect = "00"}});
    CHECK(!data_expect.ok);
    CHECK(contains(data_expect.error, "not what it should be"));

    const auto off_image = run({{.name = "a", .scan = "AA BB CC DD"},
                                {.name = "b", .from = "a", .offset = 0x2000u}});
    CHECK(!off_image.ok);
    CHECK(contains(off_image.error, "'b' lies outside the image"));
    return true;
}

bool test_check_locator()
{
    const auto check = [](std::initializer_list<LocatorStep> steps) {
        const std::vector<LocatorStep> list(steps);
        return check_locator(list);
    };
    CHECK(check_locator({}) == "the locator has no steps");
    CHECK(check({{.name = "a", .scan = "11"}}).empty());
    CHECK(contains(check({{.scan = "11"}}), "step 1 has no name"));
    CHECK(contains(check({{.name = "a", .scan = "11"}, {.name = "a", .scan = "22"}}),
                   "uses a name an earlier step has"));
    CHECK(contains(check({{.name = "a"}}), "needs either scan or from"));
    CHECK(contains(check({{.name = "a", .scan = "11"}, {.name = "b", .scan = "22", .from = "a"}}),
                   "needs either scan or from"));
    CHECK(contains(check({{.name = "a", .scan = "11", .rel32 = 1u}}),
                   "rel32 and offset go with from"));
    CHECK(contains(check({{.name = "a", .scan = "1"}}), "the scan pattern is not hex bytes"));
    CHECK(contains(check({{.name = "a", .scan = "?? ??"}}), "is all ??"));
    CHECK(contains(check({{.name = "a", .scan = "11", .refs = {{{1u, "b"}}}},
                          {.name = "b", .scan = "22"}}),
                   "refers to 'b', which is not an earlier step"));
    CHECK(contains(check({{.name = "a", .from = "b", .rel32 = 1u}}),
                   "starts from 'b', which is not an earlier step"));
    CHECK(contains(check({{.name = "a", .scan = "11"}, {.name = "b", .from = "a"}}),
                   "needs either rel32 or offset"));
    CHECK(contains(check({{.name = "a", .scan = "11"},
                          {.name = "b", .from = "a", .rel32 = 1u, .offset = 2u}}),
                   "needs either rel32 or offset"));
    CHECK(contains(check({{.name = "a", .scan = "11"},
                          {.name = "b", .refs = {{{1u, "a"}}}, .from = "a", .rel32 = 1u}}),
                   "refs go with scan"));
    CHECK(contains(check({{.name = "a", .scan = "11"},
                          {.name = "b", .from = "a", .offset = 1u, .expect = "XY"}}),
                   "the expect pattern is not hex bytes"));
    std::vector<LocatorStep> too_many(locator_max_steps + 1u, LocatorStep{.name = "a", .scan = "11"});
    CHECK(contains(check_locator(too_many), "more than 32 steps"));

    // and locate_code refuses a malformed locator before reading anything
    Image image(0x2000u, 0x1000u, 0x1000u);
    const LocatorStep bad[] = {{.name = "a"}};
    const auto result = locate_code(bad, image.view());
    CHECK(!result.ok);
    CHECK(contains(result.error, "needs either scan or from"));
    return true;
}

void put16(std::vector<std::byte>& b, std::size_t at, uint16_t v)
{
    b[at] = std::byte{static_cast<uint8_t>(v)};
    b[at + 1u] = std::byte{static_cast<uint8_t>(v >> 8u)};
}

void put32(std::vector<std::byte>& b, std::size_t at, uint32_t v)
{
    put16(b, at, static_cast<uint16_t>(v));
    put16(b, at + 2u, static_cast<uint16_t>(v >> 16u));
}

bool test_executable_code_ranges()
{
    std::vector<std::byte> headers(0x400u, std::byte{0});
    headers[0] = std::byte{'M'};
    headers[1] = std::byte{'Z'};
    put32(headers, 0x3Cu, 0x80u);
    put32(headers, 0x80u, 0x00004550u); // "PE\0\0"
    put16(headers, 0x86u, 5u);          // sections
    put16(headers, 0x94u, 0xF0u);       // optional header size
    const std::size_t table = 0x80u + 24u + 0xF0u;
    const auto section = [&](std::size_t i, uint32_t vsize, uint32_t rva, uint32_t raw,
                             uint32_t flags) {
        const std::size_t at = table + i * 40u;
        put32(headers, at + 8u, vsize);
        put32(headers, at + 12u, rva);
        put32(headers, at + 16u, raw);
        put32(headers, at + 36u, flags);
    };
    section(0, 0x500u, 0x1000u, 0x600u, 0x60000020u);   // .text: code, execute, read
    section(1, 0x300u, 0x2000u, 0x400u, 0x40000040u);   // .rdata: no execute
    section(2, 0u, 0x3000u, 0x200u, 0x60000020u);       // no VirtualSize: raw size
    section(3, 0x2000u, 0x7000u, 0x2000u, 0x20000000u); // runs past the image: clipped
    section(4, 0x100u, 0x9000u, 0x100u, 0x20000000u);   // starts past the image

    const auto ranges = executable_code_ranges(headers, 0x8000u);
    CHECK(ranges.size() == 3u);
    CHECK(ranges[0].rva == 0x1000u && ranges[0].size == 0x500u);
    CHECK(ranges[1].rva == 0x3000u && ranges[1].size == 0x200u);
    CHECK(ranges[2].rva == 0x7000u && ranges[2].size == 0x1000u);

    auto no_mz = headers;
    no_mz[0] = std::byte{'X'};
    CHECK(executable_code_ranges(no_mz, 0x8000u).empty());
    auto no_pe = headers;
    put32(no_pe, 0x80u, 0u);
    CHECK(executable_code_ranges(no_pe, 0x8000u).empty());
    auto too_many = headers;
    put16(too_many, 0x86u, 40u); // the table would run past the headers
    CHECK(executable_code_ranges(too_many, 0x8000u).empty());
    CHECK(executable_code_ranges(std::span<const std::byte>(headers.data(), 0x20u), 0x8000u)
              .empty());
    return true;
}

// Lays a locator out in a fake image: each step at an address of its own,
// with its pattern's bytes and every displacement it relies on, plus a decoy
// copy of each scan with refs (same bytes, refs pointing elsewhere). Returns
// the address given to each step.
std::map<std::string, uint32_t, std::less<>> lay_out(std::span<const LocatorStep> steps, Image& image,
                                                     uint32_t code_start, uint32_t data_start)
{
    std::map<std::string, uint32_t, std::less<>> at;
    uint32_t next_code = code_start;
    uint32_t next_data = data_start;
    for (const auto& step : steps) {
        uint32_t address = 0u;
        if (!step.from.empty() && step.offset != 0u) {
            address = at.find(step.from)->second + step.offset;
        } else if (step.scan.empty() && step.expect.empty()) {
            address = next_data;
            next_data += 0x100u;
        } else {
            address = next_code;
            next_code += 0x400u;
        }
        at.emplace(std::string(step.name), address);
    }
    // Pattern bytes first, then the displacements (which sit on their ??).
    std::vector<std::pair<uint32_t, uint32_t>> decoys; // address, step index
    for (std::size_t i = 0; i < steps.size(); ++i) {
        const auto& step = steps[i];
        const uint32_t address = at.find(step.name)->second;
        if (!step.scan.empty())
            image.put(address, step.scan);
        if (!step.expect.empty())
            image.put(address, step.expect);
        if (!step.scan.empty() && !step.refs[0].to.empty()) {
            decoys.emplace_back(next_code, static_cast<uint32_t>(i));
            image.put(next_code, step.scan);
            next_code += 0x400u;
        }
    }
    for (const auto& step : steps) {
        const uint32_t address = at.find(step.name)->second;
        for (const auto& ref : step.refs) {
            if (!ref.to.empty())
                image.rel32(address + ref.rel32, at.find(ref.to)->second);
        }
        if (!step.from.empty() && step.rel32 != 0u)
            image.rel32(at.find(step.from)->second + step.rel32, address);
    }
    for (const auto& [decoy, index] : decoys) {
        for (const auto& ref : steps[index].refs) {
            if (!ref.to.empty())
                image.rel32(decoy + ref.rel32, decoy); // points at itself, not at ref.to
        }
    }
    return at;
}

// The code patterns profiles/1.0.2.1.json ships, laid out in a fake image.
bool test_profile_locators_find_their_layout()
{
    const auto loaded = load_profile_file(std::filesystem::path(sample_profile_path));
    CHECK(loaded.error == ProfileError::none);
    CHECK(loaded.profile.script_context.has_value());
    CHECK(loaded.profile.hud_hint.has_value());
    CHECK(loaded.profile.interaction_text.has_value());
    CHECK(loaded.profile.text_labels.has_value());
    CHECK(loaded.profile.text_messages.has_value());
    CHECK(loaded.profile.outfit_collections.has_value());
    CHECK(loaded.profile.model_outfits.has_value());
    CHECK(loaded.profile.outfit_items.has_value());
    CHECK(loaded.profile.vehicle_create.has_value());
    CHECK(loaded.profile.timecycle_vars.has_value());
    CHECK(loaded.profile.objective_text.has_value());
    const std::span<const LocatorStep> context_locator = loaded.profile.script_context->locate;
    const std::span<const LocatorStep> hint_locator = loaded.profile.hud_hint->locate;
    const std::span<const LocatorStep> text_locator = loaded.profile.interaction_text->locate;
    const std::span<const LocatorStep> labels_locator = loaded.profile.text_labels->locate;
    const std::span<const LocatorStep> messages_locator = loaded.profile.text_messages->locate;
    const std::span<const LocatorStep> outfits_locator = loaded.profile.outfit_collections->locate;
    const std::span<const LocatorStep> model_outfits_locator = loaded.profile.model_outfits->locate;
    const std::span<const LocatorStep> outfit_items_locator = loaded.profile.outfit_items->locate;
    const std::span<const LocatorStep> vehicles_locator = loaded.profile.vehicle_create->locate;
    const std::span<const LocatorStep> timecycle_locator = loaded.profile.timecycle_vars->locate;
    const std::span<const LocatorStep> objective_locator = loaded.profile.objective_text->locate;
    CHECK(check_locator(context_locator).empty());
    CHECK(check_locator(hint_locator).empty());
    CHECK(check_locator(text_locator).empty());
    CHECK(check_locator(labels_locator).empty());
    CHECK(check_locator(messages_locator).empty());
    CHECK(check_locator(outfits_locator).empty());
    CHECK(check_locator(model_outfits_locator).empty());
    CHECK(check_locator(outfit_items_locator).empty());
    CHECK(check_locator(vehicles_locator).empty());
    CHECK(check_locator(timecycle_locator).empty());
    CHECK(check_locator(objective_locator).empty());

    for (const auto locator : {context_locator, hint_locator, text_locator, labels_locator,
                               messages_locator, outfits_locator, model_outfits_locator,
                               outfit_items_locator, vehicles_locator, timecycle_locator,
                               objective_locator}) {
        Image image(0x80000u, 0x1000u, 0x60000u);
        const auto placed = lay_out(locator, image, 0x2000u, 0x70000u);
        const auto result = locate_code(locator, image.view());
        if (!result.ok)
            std::fprintf(stderr, "locate_code: %s\n", result.error.c_str());
        CHECK(result.ok);
        CHECK(result.found.size() == locator.size());
        for (const auto& [name, address] : placed)
            CHECK(result.rva(name) == address);
    }

    // One changed byte in the code the pattern describes: the step fails, by name.
    Image context_image(0x80000u, 0x1000u, 0x60000u);
    const auto context_placed = lay_out(context_locator, context_image, 0x2000u, 0x70000u);
    const uint32_t function = context_placed.find(script_context_locate_step)->second;
    context_image.bytes[function + 1u] = std::byte{0x00};
    const auto context_broken = locate_code(context_locator, context_image.view());
    CHECK(!context_broken.ok);
    CHECK(contains(context_broken.error, "'function' is not in the code"));

    // The hint box's results fill every HudHintHook field.
    Image image(0x80000u, 0x1000u, 0x60000u);
    const auto placed = lay_out(hint_locator, image, 0x2000u, 0x70000u);
    const auto located = locate_code(hint_locator, image.view());
    HudHintHook hook{};
    CHECK(hud_hint_from_located(located, hook));
    CHECK(hook.native_lock == placed.find("native_lock")->second);
    CHECK(hook.lock == placed.find("lock")->second);
    CHECK(hook.unlock == placed.find("unlock")->second);
    CHECK(hook.message_manager == placed.find("message_manager")->second);
    CHECK(hook.allocate == placed.find("allocate")->second);
    CHECK(hook.base_init == placed.find("base_init")->second);
    CHECK(hook.part_init == placed.find("part_init")->second);
    CHECK(hook.set_string == placed.find("set_string")->second);
    CHECK(hook.post == placed.find("post")->second);
    CHECK(hook.vtable == placed.find("vtable")->second);
    CHECK(hook.vtable2 == placed.find("vtable2")->second);
    CHECK(hook.code_checks.empty());
    CHECK(hook.native_lock >= 0x70000u && hook.vtable >= 0x70000u); // data, outside the code

    // One changed byte in code a step relies on: that step fails, by name.
    const uint32_t post = placed.find("post")->second;
    image.bytes[post + 1u] = std::byte{0x00};
    const auto broken = locate_code(hint_locator, image.view());
    CHECK(!broken.ok);
    CHECK(contains(broken.error, "'post': the code at"));
    CHECK(!hud_hint_from_located(broken, hook));

    // A result without every field is refused.
    LocatorResult partial{};
    partial.ok = true;
    partial.found.push_back({"native_lock", 0x10u});
    CHECK(!hud_hint_from_located(partial, hook));

    // The interaction text's results fill every InteractionTextHook field.
    Image text_image(0x80000u, 0x1000u, 0x60000u);
    const auto text_placed = lay_out(text_locator, text_image, 0x2000u, 0x70000u);
    const auto text_located = locate_code(text_locator, text_image.view());
    InteractionTextHook text_hook{};
    CHECK(interaction_text_from_located(text_located, text_hook));
    CHECK(text_hook.native_lock == text_placed.find("native_lock")->second);
    CHECK(text_hook.lock == text_placed.find("lock")->second);
    CHECK(text_hook.unlock == text_placed.find("unlock")->second);
    CHECK(text_hook.set_text == text_placed.find("set_text")->second);
    CHECK(text_hook.native_lock >= 0x70000u); // data, outside the code
    CHECK(!interaction_text_from_located(partial, text_hook));
    LocatorResult failed{};
    CHECK(!interaction_text_from_located(failed, text_hook));

    // The text labels' results fill every TextLabelsHook field.
    Image labels_image(0x80000u, 0x1000u, 0x60000u);
    const auto labels_placed = lay_out(labels_locator, labels_image, 0x2000u, 0x70000u);
    const auto labels_located = locate_code(labels_locator, labels_image.view());
    TextLabelsHook labels_hook{};
    CHECK(text_labels_from_located(labels_located, labels_hook));
    CHECK(labels_hook.text_lock == labels_placed.find("text_lock")->second);
    CHECK(labels_hook.lock == labels_placed.find("lock")->second);
    CHECK(labels_hook.unlock == labels_placed.find("unlock")->second);
    CHECK(labels_hook.find_entry == labels_placed.find("find_entry")->second);
    CHECK(labels_hook.get_words == labels_placed.find("get_words")->second);
    CHECK(labels_hook.text_lock >= 0x70000u); // data, outside the code
    CHECK(!text_labels_from_located(partial, labels_hook));
    CHECK(!text_labels_from_located(failed, labels_hook));

    // A 5-byte/7-byte hook patched on words_of's prologue must not prevent
    // text_labels from locating find_entry.
    const uint32_t words_of = labels_placed.find("words_of")->second;
    const uint8_t jmp5_patch[7] = {0xE9u, 0x11u, 0x22u, 0x33u, 0x44u, 0x90u, 0x90u};
    for (std::size_t i = 0u; i < sizeof(jmp5_patch); ++i)
        labels_image.bytes[words_of + i] = std::byte{jmp5_patch[i]};
    const auto hooked5_located = locate_code(labels_locator, labels_image.view());
    CHECK(hooked5_located.ok);
    TextLabelsHook hooked5_hook{};
    CHECK(text_labels_from_located(hooked5_located, hooked5_hook));
    CHECK(hooked5_hook.find_entry == labels_placed.find("find_entry")->second);

    // Even if a wider 14-byte detour overwrites words_of past +0x0C, the
    // earlier steps (text_lock, lock, unlock, get_words) are already located so
    // the build fallback can still supply a verified find_entry RVA.
    for (std::size_t i = 0u; i < 14u; ++i)
        labels_image.bytes[words_of + i] = std::byte{0xCCu};
    const auto hooked14_located = locate_code(labels_locator, labels_image.view());
    CHECK(!hooked14_located.ok);
    TextLabelsHook hooked14_hook{};
    CHECK(text_labels_from_partial_located(
        hooked14_located, labels_placed.find("find_entry")->second, hooked14_hook));
    CHECK(hooked14_hook.text_lock == labels_placed.find("text_lock")->second);
    CHECK(hooked14_hook.lock == labels_placed.find("lock")->second);
    CHECK(hooked14_hook.unlock == labels_placed.find("unlock")->second);
    CHECK(hooked14_hook.get_words == labels_placed.find("get_words")->second);
    CHECK(hooked14_hook.find_entry == labels_placed.find("find_entry")->second);

    // The text messages' results fill every TextMessagesHook field.
    Image messages_image(0x80000u, 0x1000u, 0x60000u);
    const auto messages_placed = lay_out(messages_locator, messages_image, 0x2000u, 0x70000u);
    const auto messages_located = locate_code(messages_locator, messages_image.view());
    TextMessagesHook messages_hook{};
    CHECK(text_messages_from_located(messages_located, messages_hook));
    CHECK(messages_hook.tables == messages_placed.find("tables")->second);
    CHECK(messages_hook.array_type == messages_placed.find("array_type")->second);
    CHECK(messages_hook.heap_base == messages_placed.find("heap_base")->second);
    CHECK(messages_hook.young_base == messages_placed.find("young_base")->second);
    CHECK(messages_hook.card_table == messages_placed.find("card_table")->second);
    CHECK(messages_hook.heaps == messages_placed.find("heaps")->second);
    CHECK(messages_hook.enter_heap == messages_placed.find("enter_heap")->second);
    CHECK(messages_hook.leave_heap == messages_placed.find("leave_heap")->second);
    CHECK(messages_hook.new_array == messages_placed.find("new_array")->second);
    CHECK(messages_hook.lock_heap == messages_placed.find("lock_heap")->second);
    CHECK(messages_hook.unlock_heap == messages_placed.find("unlock_heap")->second);
    CHECK(messages_hook.new_object == messages_placed.find("new_object")->second);
    // The heap objects sit 0xA0 past the table the code names; data, outside the code.
    CHECK(messages_hook.heaps == messages_placed.find("heap_table")->second + 0xA0u);
    CHECK(messages_hook.tables >= 0x70000u && messages_hook.heaps >= 0x70000u);
    CHECK(!text_messages_from_located(partial, messages_hook));
    CHECK(!text_messages_from_located(failed, messages_hook));

    // The outfit collections' result fills OutfitCollectionsHook.
    Image outfits_image(0x80000u, 0x1000u, 0x60000u);
    const auto outfits_placed = lay_out(outfits_locator, outfits_image, 0x2000u, 0x70000u);
    const auto outfits_located = locate_code(outfits_locator, outfits_image.view());
    OutfitCollectionsHook outfits_hook{};
    CHECK(outfit_collections_from_located(outfits_located, outfits_hook));
    CHECK(outfits_hook.request == outfits_placed.find("request")->second);
    CHECK(!outfit_collections_from_located(partial, outfits_hook));
    CHECK(!outfit_collections_from_located(failed, outfits_hook));

    // The model outfits' result fills ModelOutfitsHook.
    Image model_outfits_image(0x80000u, 0x1000u, 0x60000u);
    const auto model_outfits_placed =
        lay_out(model_outfits_locator, model_outfits_image, 0x2000u, 0x70000u);
    const auto model_outfits_located =
        locate_code(model_outfits_locator, model_outfits_image.view());
    ModelOutfitsHook model_outfits_hook{};
    CHECK(model_outfits_from_located(model_outfits_located, model_outfits_hook));
    CHECK(model_outfits_hook.outfits == model_outfits_placed.find("outfits")->second);
    CHECK(model_outfits_hook.outfit_id == model_outfits_placed.find("outfit_id")->second);
    CHECK(model_outfits_hook.request == model_outfits_placed.find("request")->second);
    CHECK(!model_outfits_from_located(partial, model_outfits_hook));
    CHECK(!model_outfits_from_located(failed, model_outfits_hook));

    // The outfit items' result fills OutfitItemsHook.
    Image outfit_items_image(0x80000u, 0x1000u, 0x60000u);
    const auto outfit_items_placed =
        lay_out(outfit_items_locator, outfit_items_image, 0x2000u, 0x70000u);
    const auto outfit_items_located = locate_code(outfit_items_locator, outfit_items_image.view());
    OutfitItemsHook outfit_items_hook{};
    CHECK(outfit_items_from_located(outfit_items_located, outfit_items_hook));
    CHECK(outfit_items_hook.lock == outfit_items_placed.find("lock")->second);
    CHECK(outfit_items_hook.enter == outfit_items_placed.find("enter")->second);
    CHECK(outfit_items_hook.leave == outfit_items_placed.find("leave")->second);
    CHECK(outfit_items_hook.record == outfit_items_placed.find("record")->second);
    CHECK(!outfit_items_from_located(partial, outfit_items_hook));
    CHECK(!outfit_items_from_located(failed, outfit_items_hook));

    // The vehicle create result fills VehicleCreateHook.
    Image vehicles_image(0x80000u, 0x1000u, 0x60000u);
    const auto vehicles_placed = lay_out(vehicles_locator, vehicles_image, 0x2000u, 0x70000u);
    const auto vehicles_located = locate_code(vehicles_locator, vehicles_image.view());
    VehicleCreateHook vehicles_hook{};
    CHECK(vehicle_create_from_located(vehicles_located, vehicles_hook));
    CHECK(vehicles_hook.submit == vehicles_placed.find("submit")->second);
    CHECK(!vehicle_create_from_located(partial, vehicles_hook));
    CHECK(!vehicle_create_from_located(failed, vehicles_hook));

    // The timecycle result fills TimecycleVarsHook, the moved bytes from the
    // update pattern.
    Image timecycle_image(0x80000u, 0x1000u, 0x60000u);
    const auto timecycle_placed = lay_out(timecycle_locator, timecycle_image, 0x2000u, 0x70000u);
    const auto timecycle_located = locate_code(timecycle_locator, timecycle_image.view());
    TimecycleVarsHook timecycle_hook{};
    CHECK(timecycle_vars_from_located(timecycle_located, *loaded.profile.timecycle_vars,
                                      timecycle_hook));
    CHECK(timecycle_hook.update == timecycle_placed.find("update")->second);
    CHECK(timecycle_hook.frame == timecycle_placed.find("frame_owner")->second + 0x2480u);
    CHECK(timecycle_hook.frame == timecycle_placed.find("frame")->second);
    CHECK(timecycle_hook.names == timecycle_placed.find("names")->second);
    CHECK(timecycle_hook.name_count == timecycle_placed.find("name_count")->second);
    CHECK(timecycle_hook.update_move_len == 6u);
    CHECK((timecycle_hook.update_prologue ==
           std::vector<uint8_t>{0x41, 0x57, 0x41, 0x56, 0x41, 0x54}));
    CHECK(!timecycle_vars_from_located(partial, *loaded.profile.timecycle_vars, timecycle_hook));
    CHECK(!timecycle_vars_from_located(failed, *loaded.profile.timecycle_vars, timecycle_hook));

    Image ped_image(0x80000u, 0x1000u, 0x60000u);
    const auto& ped = loaded.profile.ped_spawn;
    CHECK(ped.size() == 4u);
    const auto positions = lay_out(ped, ped_image, 0x2000u, 0x70000u);
    const auto tasks = locate_code(ped, ped_image.view());
    CHECK(tasks.ok);
    CHECK(tasks.rva("release_handle") == positions.at("release_handle"));

    Image objective_image(0x80000u, 0x1000u, 0x60000u);
    const auto objective_placed = lay_out(objective_locator, objective_image, 0x2000u, 0x70000u);
    const auto objective_located = locate_code(objective_locator, objective_image.view());
    ObjectiveTextHook objective_hook{};
    CHECK(objective_text_from_located(objective_located, objective_hook));
    CHECK(objective_hook.native_lock == objective_placed.find("native_lock")->second);
    CHECK(objective_hook.lock == objective_placed.find("lock")->second);
    CHECK(objective_hook.unlock == objective_placed.find("unlock")->second);
    CHECK(objective_hook.manager == objective_placed.find("manager")->second);
    CHECK(objective_hook.set_text == objective_placed.find("set_text")->second);
    CHECK(objective_hook.print == objective_placed.find("print")->second);
    CHECK(objective_hook.clear == objective_placed.find("clear")->second);
    CHECK(objective_hook.native_lock >= 0x70000u);
    CHECK(!objective_text_from_located(partial, objective_hook));
    CHECK(!objective_text_from_located(failed, objective_hook));

    CHECK(context_locator.size() == 1u);
    CHECK(context_locator[0].name == script_context_locate_step);
    return true;
}

bool test_overlapping_code_ranges_deduplicated()
{
    Image image(0x4000u, 0x1000u, 0x1000u);
    // Add overlapping, duplicate, and empty code ranges.
    image.code.push_back(CodeRange{0x1400u, 0x1000u}); // overlaps [0x1000, 0x2000)
    image.code.push_back(CodeRange{0x1000u, 0x1000u}); // exact duplicate
    image.code.push_back(CodeRange{0x1500u, 0u});      // empty range

    image.put(0x1600u, "AA BB CC DD 77 88");
    image.put(0x1700u, "55 E8 ?? ?? ?? ?? C3");
    image.rel32(0x1702u, 0x1600u);

    const LocatorStep steps[] = {
        {.name = "target", .scan = "AA BB CC DD 77 88"},
        {.name = "caller", .scan = "55 E8 ?? ?? ?? ?? C3", .refs = {{{0x02u, "target"}}}},
        {.name = "resolved", .from = "caller", .rel32 = 0x02u, .expect = "AA BB ?? DD"},
    };
    const auto result = locate_code(steps, image.view());
    CHECK(result.ok);
    CHECK(result.rva("target") == 0x1600u);
    CHECK(result.rva("caller") == 0x1700u);
    CHECK(result.rva("resolved") == 0x1600u);
    return true;
}

bool test_rva_bounds_and_overflow_guards()
{
    Image image(0x3000u, 0x1000u, 0x1000u);
    image.put(0x1100u, "DE AD BE EF");

    // Offset that would wrap uint32_t if truncated without 64-bit bounds check.
    const LocatorStep wrap_offset[] = {
        {.name = "a", .scan = "DE AD BE EF"},
        {.name = "b", .from = "a", .offset = 0xFFFFF000u},
    };
    const auto wrapped = locate_code(wrap_offset, image.view());
    CHECK(!wrapped.ok);
    CHECK(contains(wrapped.error, "lies outside the image"));

    // CodeRange whose rva + size would wrap uint32_t.
    Image overflow_range(0x2000u, 0xFFFFF800u, 0x1000u);
    const LocatorStep one[] = {{.name = "a", .scan = "DE AD"}};
    const auto bad = locate_code(one, overflow_range.view());
    CHECK(!bad.ok);
    CHECK(contains(bad.error, "outside the image"));
    return true;
}

} // namespace

int main()
{
    struct Test {
        const char* name;
        bool (*fn)();
    };
    const Test tests[] = {
        {"scan_refs_rel32_offset", test_scan_refs_rel32_offset},
        {"scan_failures", test_scan_failures},
        {"from_failures", test_from_failures},
        {"check_locator", test_check_locator},
        {"executable_code_ranges", test_executable_code_ranges},
        {"profile_locators_find_their_layout", test_profile_locators_find_their_layout},
        {"overlapping_code_ranges_deduplicated", test_overlapping_code_ranges_deduplicated},
        {"rva_bounds_and_overflow_guards", test_rva_bounds_and_overflow_guards},
    };
    int failed = 0;
    for (const auto& test : tests) {
        const bool ok = test.fn();
        std::printf("%s: %s\n", test.name, ok ? "ok" : "FAILED");
        if (!ok)
            ++failed;
    }
    return failed == 0 ? 0 : 1;
}
