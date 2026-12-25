// Optional platform surfaces refuse calls when the host has no verified backend.
namespace {
uint64_t named_native(const char* name)
{
    const auto* host = game_host(); uint64_t hash = 0;
    if (!host || !host->resolve_native_name || host->resolve_native_name(host->ctx, {name, std::strlen(name)}, &hash) != VISE_OK) return 0;
    return hash;
}
int64_t native_integer(const char* name, std::initializer_list<uint64_t> args, int64_t fallback)
{
    if (!script_context()) return fallback;
    const uint64_t hash = named_native(name); vise_native_ctx_v1 call{};
    if (!hash || !invoke_game_ctx(hash, args, call) || call.return_count == 0) return fallback;
    return static_cast<int64_t>(call.returns[0]);
}
std::string g_objective_text;
uint32_t g_objective_id = 0;
}
VH_API BOOL giveItem(Ped ped, uint32_t key, int count)
{
    if (!native_on_script_fiber() || !ped.valid() || key == 0 || count < 1 || count > 65535) return FALSE;
    return invoke_bool(0x5649534547495631ull, {ped.a, ped.b, key, static_cast<uint32_t>(count)});
}
VH_API BOOL hudObjective(const char* text, int ms)
{
    if (!script_context() || !valid_text(text, 255) || ms < 0 || ms > 60000) return FALSE;
    vise_native_ctx_v1 call{};
    if (!invoke_game_ctx(0x564953454F424A31ull, {reinterpret_cast<uint64_t>(text), static_cast<uint32_t>(ms)}, call) ||
        !call.return_count || !call.returns[0]) return FALSE;
    g_objective_id = static_cast<uint32_t>(call.returns[0]); g_objective_text = text; return TRUE;
}
VH_API BOOL hudObjectiveClear(void)
{
    if (!script_context() || !g_objective_id || !invoke_bool(0x564953454F424A30ull, {g_objective_id})) return FALSE;
    g_objective_id = 0; g_objective_text.clear(); return TRUE;
}
VH_API int hudObjectiveGet(char* out, int cap)
{
    if (!script_context()) { copy_text({}, out, cap); return -1; }
    return copy_text(g_objective_text, out, cap);
}
VH_API int hudHint(const char* title, const char* body, float seconds)
{
    if (!script_context() || !valid_text(title ? title : "", 255, true) || !valid_text(body, 255) ||
        !std::isfinite(seconds) || seconds <= 0 || seconds > 60) return 0;
    vise_native_ctx_v1 call{};
    return invoke_game_ctx(0x56495345484E5431ull, {reinterpret_cast<uint64_t>(title ? title : ""),
        reinterpret_cast<uint64_t>(body), f32_to_bits(seconds), 0, 0, 0, 0}, call) && call.return_count
        ? static_cast<int>(call.returns[0]) : 0;
}
VH_API void hudHintClear(int id)
{
    if (script_context() && id) (void)invoke_bool(vise::natives::HUD::_CLEAR_MESSAGE_REQUEST, {7, static_cast<uint32_t>(id)});
}
VH_API int hudMessageStatus(int id)
{
    return static_cast<int>(native_integer("HUD::_GET_MESSAGE_REQUEST_STATUS", {7, static_cast<uint32_t>(id)}, -1));
}
VH_API uint32_t hudSubtitle(const char* text, int ms)
{
    if (!script_context() || !valid_text(text, 511) || ms < 1 || ms > 30000) return 0;
    vise_native_ctx_v1 call{};
    return invoke_game_ctx(0x5649534553554231ull, {reinterpret_cast<uint64_t>(text), static_cast<uint32_t>(ms)}, call) && call.return_count
        ? static_cast<uint32_t>(call.returns[0]) : 0;
}
VH_API BOOL hudSubtitleClear(uint32_t id)
{
    return script_context() && id && invoke_bool(0x5649534553554230ull, {id});
}
VH_API int hudSubtitleCount(void) { return static_cast<int>(native_integer("VISE::_GET_SUBTITLE_COUNT", {}, -1)); }
VH_API int hudNotice(int kind, const char* text, float seconds)
{
    if (!script_context() || (kind != VH_NOTICE_TIP && kind != VH_NOTICE_TOAST) || !valid_text(text, 255) ||
        !std::isfinite(seconds) || seconds <= 0 || seconds > 60) return 0;
    vise_gameui_api_v1 api{}; uint32_t id = 0;
    return ui_api(api) && VH_UI_HAS(api, hud_show) && api.hud_show(api.ctx, kind, "", text, 0, seconds, nullptr, 0, &id) == VISE_OK
        ? static_cast<int>(id) : 0;
}
VH_API void hudNoticeClear(int kind, int id)
{
    if (!script_context() || (kind != VH_NOTICE_TIP && kind != VH_NOTICE_TOAST) || !id) return;
    (void)invoke_bool(vise::natives::HUD::_CLEAR_MESSAGE_REQUEST, {static_cast<uint32_t>(kind), static_cast<uint32_t>(id)});
}
VH_API BOOL timecycleSet(uint32_t modifier, float strength)
{
    if (!script_context() || !modifier || !std::isfinite(strength)) return FALSE;
    return invoke_bool(vise::natives::GRAPHICS::_SET_TIMECYCLE_MODIFIER_BY_HASH, {modifier}) &&
           invoke_bool(vise::natives::GRAPHICS::SET_TIMECYCLE_MODIFIER_STRENGTH, {f32_to_bits(strength)});
}
VH_API void timecycleClear(void)
{
    if (script_context()) (void)invoke_bool(vise::natives::GRAPHICS::CLEAR_TIMECYCLE_MODIFIER, {});
}
VH_API int64_t moneyGet(int which)
{
    if (!script_context()) return -1;
    vise_native_ctx_v1 call{};
    if (which == VH_MONEY_WALLET || which == VH_MONEY_STASH) {
        const uint32_t bucket = which == VH_MONEY_WALLET ? kWalletPathset : 0xA1768710u;
        if (!invoke_game_ctx(vise::core::cash_native_hash, {bucket, 0u}, call) || call.return_count == 0u)
            return -1;
        return static_cast<int64_t>(call.returns[0]);
    }
    if (which == VH_MONEY_CHECKING) {
        if (!invoke_game_ctx(vise::core::bank_balance_native_hash, {}, call) || call.return_count == 0u)
            return -1;
        return static_cast<int64_t>(call.returns[0]);
    }
    return -1;
}
VH_API BOOL moneyAdd(int which, int64_t amount)
{
    if (!script_context() || amount == 0 || amount < -999999999 || amount > 999999999) return FALSE;
    if (which == VH_MONEY_WALLET) {
        vise_native_ctx_v1 call{};
        return invoke_game_ctx(vise::core::cash_native_hash, {kWalletPathset, static_cast<uint64_t>(amount)}, call) &&
               (call.return_count == 0u || static_cast<int64_t>(call.returns[0]) >= 0);
    }
    if (which == VH_MONEY_STASH) {
        if (amount < 1) return FALSE;
        vise_native_ctx_v1 call{};
        return invoke_game_ctx(vise::core::cash_native_hash, {0xA1768710u, static_cast<uint64_t>(amount)}, call) &&
               (call.return_count == 0u || static_cast<int64_t>(call.returns[0]) >= 0);
    }
    if (which == VH_MONEY_CHECKING) {
        if (!native_on_script_fiber() || amount < 1 || amount > 16777216) return FALSE;
        vise_native_ctx_v1 call{};
        return invoke_game_ctx(vise::core::bank_credit_native_hash, {static_cast<uint64_t>(amount)}, call) &&
               call.return_count > 0u && static_cast<int64_t>(call.returns[0]) > 0;
    }
    return FALSE;
}
VH_API BOOL mapMarkerInfo(int, VhMarkerInfo* out) { if (out) *out = {}; return FALSE; }
VH_API int worldGetAll(int kind, Entity* out, int cap)
{
    if (!script_context() || cap < 0 || (cap > 0 && !out))
        return -1;
    if (kind < VH_WORLD_PEDS || kind > VH_WORLD_OBJECTS)
        return -1;
    if (!nativeExists(vise::core::pool_snapshot_hash) ||
        !nativeExists(vise::core::pool_snapshot_at_hash)) {
        return -1;
    }
    vise_native_ctx_v1 snap{};
    if (!invoke_game_ctx(vise::core::pool_snapshot_hash,
                         {static_cast<uint64_t>(static_cast<uint32_t>(kind))}, snap) ||
        snap.return_count == 0u) {
        return -1;
    }
    const int total = static_cast<int>(static_cast<int32_t>(snap.returns[0]));
    if (total < 0)
        return -1;
    const int limit = std::min(total, cap);
    for (int i = 0; i < limit; ++i) {
        vise_native_ctx_v1 item{};
        if (invoke_game_ctx(vise::core::pool_snapshot_at_hash,
                            {static_cast<uint64_t>(static_cast<uint32_t>(kind)),
                             static_cast<uint64_t>(static_cast<uint32_t>(i))}, item) &&
            item.return_count >= 2u) {
            out[i] = Entity{item.returns[0], item.returns[1]};
        } else {
            out[i] = Entity{};
        }
    }
    return total;
}
VH_API uint32_t outfitSave(Ped) { return 0; }
VH_API BOOL outfitApply(Ped, uint32_t) { return FALSE; }
VH_API void outfitRelease(uint32_t) {}
VH_API BOOL spawnPedOutfit(uint64_t model, Vector3 pos, float heading, uint32_t outfit, Ped* out)
{
    return spawnPed(model, pos, heading, out) && out && outfitApply(*out, outfit);
}
VH_API float getPluginTime(int, float* most) { if (most) *most = -1; return -1; }
VH_API int presentRegister(VhPresentFn, void*) { return 0; }
VH_API BOOL presentUnregister(int) { return FALSE; }
VH_API BOOL presentSeen(void) { return FALSE; }
VH_API int hookInstall(HMODULE, void*, void*, void** original, const void*, int)
{
    if (original) *original = nullptr; return 0;
}
VH_API BOOL hookRemove(int) { return FALSE; }
VH_API void* patternFind(const char* text, int* count)
{
    if (count) *count = 0;
    if (!text) return nullptr;
    std::array<int, 256> pattern{}; size_t length = 0, fixed = 0;
    const char* p = text;
    while (*p) {
        if (*p == ' ' || *p == '\t') { ++p; continue; }
        if (length == pattern.size()) return nullptr;
        if (*p == '?') { ++p; if (*p == '?') ++p; pattern[length++] = -1; }
        else {
            if (!p[1]) return nullptr;
            unsigned value = 0;
            const auto result = std::from_chars(p, p + 2, value, 16);
            if (result.ec != std::errc{} || result.ptr != p + 2) return nullptr;
            pattern[length++] = static_cast<int>(value); ++fixed; p += 2;
        }
        if (*p && *p != ' ' && *p != '\t') return nullptr;
    }
    if (fixed < 4u) return nullptr;
    size_t size = 0; auto* base = static_cast<uint8_t*>(getGameImage(&size));
    if (!base || size < 4096u) return nullptr;
    std::array<uint8_t, 4096> header{};
    if (!memRead(base, header.data(), header.size())) return nullptr;
    IMAGE_DOS_HEADER dos{}; std::memcpy(&dos, header.data(), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 || static_cast<size_t>(dos.e_lfanew) > header.size() - sizeof(IMAGE_NT_HEADERS64)) return nullptr;
    IMAGE_NT_HEADERS64 nt{}; const size_t nt_at = static_cast<size_t>(dos.e_lfanew);
    std::memcpy(&nt, header.data() + nt_at, sizeof(nt));
    if (nt.Signature != IMAGE_NT_SIGNATURE) return nullptr;
    const size_t sections_at = nt_at + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
    if (sections_at > header.size() || nt.FileHeader.NumberOfSections > (header.size() - sections_at) / sizeof(IMAGE_SECTION_HEADER)) return nullptr;
    int hits = 0; void* first = nullptr;
    for (size_t section = 0; section < nt.FileHeader.NumberOfSections; ++section) {
        IMAGE_SECTION_HEADER sh{}; std::memcpy(&sh, header.data() + sections_at + section * sizeof(sh), sizeof(sh));
        if (!(sh.Characteristics & IMAGE_SCN_CNT_CODE) || sh.VirtualAddress >= size) continue;
        const size_t bytes = std::min(static_cast<size_t>(sh.Misc.VirtualSize), size - sh.VirtualAddress);
        if (bytes < length) continue;
        // Bounded windows keep both allocation and bad-memory handling predictable.
        for (size_t at = 0; at + length <= bytes;) {
            const size_t span = std::min<size_t>(65536u, bytes - at);
            std::vector<uint8_t> window(span);
            if (memRead(base + sh.VirtualAddress + at, window.data(), span)) {
                for (size_t i = 0; i + length <= span; ++i) {
                    bool match = true;
                    for (size_t j = 0; j < length; ++j)
                        if (pattern[j] >= 0 && window[i + j] != pattern[j]) { match = false; break; }
                    if (match) {
                        if (!first) first = base + sh.VirtualAddress + at + i;
                        if (++hits == 16) { if (count) *count = hits; return first; }
                    }
                }
            }
            if (span == bytes - at) break;
            at += span - length + 1u;
        }
    }
    if (count) *count = hits; return first;
}
VH_API int rpfModInstall(const char*) { return 0; }
VH_API int rpfModUninstall(const char*) { return 0; }
VH_API int rpfModList(void) { return 0; }
VH_API int rpfModJobState(int) { return VH_RPFMOD_UNKNOWN; }
VH_API int rpfModJobOutput(int, char* out, int cap) { copy_text({}, out, cap); return -1; }
VH_API int rpfModInfo(char* out, int cap) { return copy_text("vicerpf backend unavailable", out, cap); }
