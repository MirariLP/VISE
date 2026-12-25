#include <vise/pose_weapon_natives.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                   \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

bool nearf(float a, float b, float eps = 1e-4f) noexcept
{
    return std::fabs(a - b) <= eps;
}

// ---------------------------------------------------------------------------
// Mock AnimPoseApiExt backed by a real vise::AnimPoseManager
// ---------------------------------------------------------------------------

struct MockPosePed {
    uint64_t lo = 0u;
    uint64_t hi = 0u;
    uint64_t state_addr = 0u;
    uint32_t bone_count = 0u;
};

struct MockPoseEntry {
    uint64_t owner = 0u;
    uint64_t state_addr = 0u;
    float weight = 1.0f;
    std::vector<vise::BoneOverride> bones;
};

struct MockPoseBridge {
    std::vector<MockPosePed> peds;
    std::vector<MockPoseEntry> entries;
    vise::AnimPoseManager manager{};
    vise::AnimPoseApiExt api{};
    bool active = true;

    MockPoseBridge()
    {
        api.base.size = static_cast<uint32_t>(sizeof(api));
        api.base.ctx = this;
        api.base.set_override = &c_set_override;
        api.base.clear_ped = &c_clear_ped;
        api.base.clear_owner = &c_clear_owner;
        api.base.is_hook_active = &c_is_hook_active;
        api.set_override_handle = &c_set_override_handle;
        api.clear_ped_handle = &c_clear_ped_handle;
        api.clear_bone_handle = &c_clear_bone_handle;
        api.bone_count = &c_bone_count;
    }

    const MockPosePed* find_ped(uint64_t lo, uint64_t hi) const noexcept
    {
        for (const auto& p : peds) {
            if (p.lo == lo && p.hi == hi)
                return &p;
        }
        return nullptr;
    }

    static vise_status_t VISE_CALL c_set_override(void* ctx, uint64_t ped, uint64_t owner,
                                                  const vise_anim_pose_override_v1* ov) noexcept
    {
        return c_set_override_handle(ctx, ped, 0u, owner, ov);
    }

    static vise_status_t VISE_CALL c_set_override_handle(void* ctx, uint64_t ped_lo, uint64_t ped_hi,
                                                         uint64_t owner,
                                                         const vise_anim_pose_override_v1* ov) noexcept
    {
        auto& self = *static_cast<MockPoseBridge*>(ctx);
        if (!ov || owner == 0u)
            return VISE_ERR_INVALID_ARG;
        const auto* ped = self.find_ped(ped_lo, ped_hi);
        if (!ped || ov->bone >= ped->bone_count)
            return VISE_ERR_NOT_FOUND;

        vise::BoneOverride b{};
        b.bone = ov->bone;
        b.write_rotation = (ov->flags & VISE_ANIM_POSE_WRITE_ROTATION) != 0u;
        b.write_translation = (ov->flags & VISE_ANIM_POSE_WRITE_TRANSLATION) != 0u;
        b.write_scale = (ov->flags & VISE_ANIM_POSE_WRITE_SCALE) != 0u;
        b.rotation = {ov->rot_x, ov->rot_y, ov->rot_z, ov->rot_w};
        b.translation = {ov->pos_x, ov->pos_y, ov->pos_z};
        b.scale = {ov->scale_x, ov->scale_y, ov->scale_z};

        MockPoseEntry* target = nullptr;
        for (auto& e : self.entries) {
            if (e.owner == owner && e.state_addr == ped->state_addr) {
                target = &e;
                break;
            }
        }
        if (!target) {
            self.entries.push_back(MockPoseEntry{owner, ped->state_addr, ov->weight, {}});
            target = &self.entries.back();
        } else {
            target->weight = ov->weight;
        }
        bool updated = false;
        for (auto& existing : target->bones) {
            if (existing.bone == b.bone) {
                existing = b;
                updated = true;
                break;
            }
        }
        if (!updated)
            target->bones.push_back(b);

        vise::PoseOverrideDesc desc{};
        desc.ped = ped->state_addr;
        desc.owner = owner;
        desc.weight = target->weight;
        desc.blend = vise::PoseBlend::replace;
        desc.mask = vise::PoseMask::full;
        desc.ttl_ms = 0;
        desc.bones = target->bones.data();
        desc.bone_count = target->bones.size();
        return self.manager.set_override(desc) == vise::PoseStatus::ok ? VISE_OK
                                                                       : VISE_ERR_INVALID_ARG;
    }

    static vise_status_t VISE_CALL c_clear_ped(void* ctx, uint64_t ped) noexcept
    {
        return c_clear_ped_handle(ctx, ped, 0u);
    }

    static vise_status_t VISE_CALL c_clear_ped_handle(void* ctx, uint64_t ped_lo,
                                                      uint64_t ped_hi) noexcept
    {
        auto& self = *static_cast<MockPoseBridge*>(ctx);
        const auto* ped = self.find_ped(ped_lo, ped_hi);
        if (!ped)
            return VISE_ERR_NOT_FOUND;
        for (auto it = self.entries.begin(); it != self.entries.end();) {
            if (it->state_addr == ped->state_addr)
                it = self.entries.erase(it);
            else
                ++it;
        }
        (void)self.manager.clear_ped(ped->state_addr);
        return VISE_OK;
    }

    static vise_status_t VISE_CALL c_clear_bone_handle(void* ctx, uint64_t ped_lo, uint64_t ped_hi,
                                                       uint32_t bone) noexcept
    {
        auto& self = *static_cast<MockPoseBridge*>(ctx);
        const auto* ped = self.find_ped(ped_lo, ped_hi);
        if (!ped || bone >= ped->bone_count)
            return VISE_ERR_NOT_FOUND;
        for (auto it = self.entries.begin(); it != self.entries.end();) {
            if (it->state_addr != ped->state_addr) {
                ++it;
                continue;
            }
            for (auto bit = it->bones.begin(); bit != it->bones.end();) {
                if (bit->bone == bone)
                    bit = it->bones.erase(bit);
                else
                    ++bit;
            }
            if (it->bones.empty())
                it = self.entries.erase(it);
            else
                ++it;
        }
        (void)self.manager.clear_bone(ped->state_addr, bone);
        return VISE_OK;
    }

    static vise_status_t VISE_CALL c_clear_owner(void* ctx, uint64_t owner) noexcept
    {
        auto& self = *static_cast<MockPoseBridge*>(ctx);
        for (auto it = self.entries.begin(); it != self.entries.end();) {
            if (it->owner == owner)
                it = self.entries.erase(it);
            else
                ++it;
        }
        (void)self.manager.clear_owner(owner);
        return VISE_OK;
    }

    static int32_t VISE_CALL c_is_hook_active(void* ctx) noexcept
    {
        return static_cast<const MockPoseBridge*>(ctx)->active ? 1 : 0;
    }

    static vise_status_t VISE_CALL c_bone_count(void* ctx, uint64_t ped_lo, uint64_t ped_hi,
                                                uint32_t* out_count) noexcept
    {
        auto& self = *static_cast<MockPoseBridge*>(ctx);
        const auto* ped = self.find_ped(ped_lo, ped_hi);
        if (!ped || !out_count)
            return VISE_ERR_NOT_FOUND;
        *out_count = ped->bone_count;
        return VISE_OK;
    }

    static vise_status_t count_ped_overrides(void* user, uint64_t ped_lo, uint64_t ped_hi,
                                             uint32_t* out_count) noexcept
    {
        auto& self = *static_cast<MockPoseBridge*>(user);
        const auto* ped = self.find_ped(ped_lo, ped_hi);
        if (!ped || !out_count)
            return VISE_ERR_NOT_FOUND;
        std::vector<uint32_t> bones;
        for (const auto& e : self.entries) {
            if (e.state_addr != ped->state_addr)
                continue;
            for (const auto& b : e.bones)
                bones.push_back(b.bone);
        }
        std::sort(bones.begin(), bones.end());
        bones.erase(std::unique(bones.begin(), bones.end()), bones.end());
        *out_count = static_cast<uint32_t>(bones.size());
        return VISE_OK;
    }
};

// ---------------------------------------------------------------------------
// Synthetic 1.0.2.1 Weapon Catalog World
// ---------------------------------------------------------------------------

struct SyntheticWeaponWorld {
    alignas(16) std::array<uint8_t, 0x20000> arena{};
    std::size_t cursor = 0x100u;

    uintptr_t db_base_ptr = 0u;
    uintptr_t weapon_header_ptr = 0u;
    uintptr_t fake_vtable = 0x1463EA430ull;

    vise::core::WeaponCatalogHeader header{};

    static constexpr uint32_t kWeaponPistol = 0x5875B5DCu; // weaponspec_pistol_polymer_default
    static constexpr uint32_t kWeaponKnife = 0x4969611Cu;  // weaponspec_melee_knife_combat
    static constexpr uint32_t kGroupPistol = 0x18D5FA97u;  // GROUP_PISTOL
    static constexpr uint32_t kGroupMelee = 0xD49321D4u;   // GROUP_MELEE
    static constexpr uint32_t kAmmo9mm = 0x743D4F54u;

    uint8_t* pistol_spec = nullptr;
    uint8_t* knife_spec = nullptr;

    uint8_t* alloc(std::size_t bytes)
    {
        cursor = (cursor + 15u) & ~std::size_t{15u};
        uint8_t* ptr = arena.data() + cursor;
        cursor += bytes;
        return ptr;
    }

    template <typename T>
    static void write_at(uint8_t* base, std::size_t offset, T val)
    {
        std::memcpy(base + offset, &val, sizeof(T));
    }

    template <typename T>
    static T read_at(const uint8_t* base, std::size_t offset)
    {
        T val{};
        std::memcpy(&val, base + offset, sizeof(T));
        return val;
    }

    void init()
    {
        arena.fill(0u);
        cursor = 0x100u;
        db_base_ptr = reinterpret_cast<uintptr_t>(arena.data());

        // Entry 0: Pistol (with 1 ammo slot)
        uint8_t* pistol_entry = alloc(vise::core::kWeaponEntrySize);
        uint8_t* pistol_info = alloc(0x200u);
        pistol_spec = alloc(0x400u);
        uint8_t* pistol_slot0 = alloc(0x40u);
        uint8_t* pistol_ammo0 = alloc(0x40u);
        uint8_t* pistol_slots_arr = alloc(0x10u);

        write_at<uint32_t>(pistol_ammo0, vise::core::kWeaponEntryKey, kAmmo9mm);
        write_at<uint64_t>(pistol_slot0, vise::core::kWeaponSlotAmmoOffset,
                           reinterpret_cast<uint64_t>(pistol_ammo0));
        write_at<uint64_t>(pistol_slots_arr, 0u, reinterpret_cast<uint64_t>(pistol_slot0));

        write_at<uint32_t>(pistol_spec, vise::core::kWeaponSpecGroupHashOffset, kGroupPistol);
        write_at<uint32_t>(pistol_spec, vise::core::kWeaponSpecCarryClassOffset, 2u); // shortarm
        write_at<uint32_t>(pistol_spec, vise::core::kWeaponSpecInfiniteAmmoFlagOffset, 0u);
        write_at<uint32_t>(pistol_spec, vise::core::kWeaponSpecFlags348Offset, 0x00000010u);
        write_at<uint8_t>(pistol_spec, vise::core::kWeaponSpecSublethalByteOffset, 0xD5u); // bit 5 == 0

        write_at<uint64_t>(pistol_info, vise::core::kWeaponInfoSpecOffset,
                           reinterpret_cast<uint64_t>(pistol_spec));
        write_at<uint64_t>(pistol_info, vise::core::kWeaponInfoAmmoSlotsOffset,
                           reinterpret_cast<uint64_t>(pistol_slots_arr));
        write_at<uint16_t>(pistol_info, vise::core::kWeaponInfoAmmoSlotCountOffset, 1u);

        write_at<uint8_t>(pistol_entry, vise::core::kWeaponEntryValid, 1u);
        write_at<uint32_t>(pistol_entry, vise::core::kWeaponEntryKey, kWeaponPistol);
        write_at<uint64_t>(pistol_entry, vise::core::kWeaponEntryInfo,
                           reinterpret_cast<uint64_t>(pistol_info));

        // Entry 1: Knife (melee, 0 ammo slots, sublethal bit set)
        uint8_t* knife_entry = alloc(vise::core::kWeaponEntrySize);
        uint8_t* knife_info = alloc(0x200u);
        knife_spec = alloc(0x400u);

        write_at<uint32_t>(knife_spec, vise::core::kWeaponSpecGroupHashOffset, kGroupMelee);
        write_at<uint32_t>(knife_spec, vise::core::kWeaponSpecCarryClassOffset, 1u);
        write_at<uint32_t>(knife_spec, vise::core::kWeaponSpecInfiniteAmmoFlagOffset, 1u);
        write_at<uint32_t>(knife_spec, vise::core::kWeaponSpecFlags348Offset, 0x00000410u);
        write_at<uint8_t>(knife_spec, vise::core::kWeaponSpecSublethalByteOffset, 0xA3u); // bit 5 == 1

        write_at<uint64_t>(knife_info, vise::core::kWeaponInfoSpecOffset,
                           reinterpret_cast<uint64_t>(knife_spec));
        write_at<uint64_t>(knife_info, vise::core::kWeaponInfoAmmoSlotsOffset, 0u);
        write_at<uint16_t>(knife_info, vise::core::kWeaponInfoAmmoSlotCountOffset, 0u);

        write_at<uint8_t>(knife_entry, vise::core::kWeaponEntryValid, 1u);
        write_at<uint32_t>(knife_entry, vise::core::kWeaponEntryKey, kWeaponKnife);
        write_at<uint64_t>(knife_entry, vise::core::kWeaponEntryInfo,
                           reinterpret_cast<uint64_t>(knife_info));

        // Entry 2: Invalid row (valid == 0)
        uint8_t* invalid_entry = alloc(vise::core::kWeaponEntrySize);
        write_at<uint8_t>(invalid_entry, vise::core::kWeaponEntryValid, 0u);
        write_at<uint32_t>(invalid_entry, vise::core::kWeaponEntryKey, 0x11223344u);

        uint8_t* offsets = alloc(3u * sizeof(uint32_t));
        write_at<uint32_t>(offsets, 0u, static_cast<uint32_t>(pistol_entry - arena.data()));
        write_at<uint32_t>(offsets, 4u, static_cast<uint32_t>(knife_entry - arena.data()));
        write_at<uint32_t>(offsets, 8u, static_cast<uint32_t>(invalid_entry - arena.data()));

        header = {};
        header.vtable = fake_vtable;
        header.tag = vise::core::kWeaponCatalogTypeTag;
        header.capacity = 8u;
        header.count = 3u;
        header.offsets = reinterpret_cast<uint64_t>(offsets);
        header.sorted = 1u;
        weapon_header_ptr = reinterpret_cast<uintptr_t>(&header);
    }
};

bool mock_read(uintptr_t addr, void* dst, std::size_t size) noexcept
{
    if (addr < 0x10000u || !dst || size == 0u)
        return false;
    std::memcpy(dst, reinterpret_cast<const void*>(addr), size);
    return true;
}

bool mock_write(uintptr_t addr, const void* src, std::size_t size) noexcept
{
    if (addr < 0x10000u || !src || size == 0u)
        return false;
    std::memcpy(reinterpret_cast<void*>(addr), src, size);
    return true;
}

bool g_thread_ok = true;
bool mock_thread_ready() noexcept { return g_thread_ok; }

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

void test_euler_to_quat()
{
    const auto id = vise::core::pose_euler_deg_to_quat(0.0f, 0.0f, 0.0f);
    CHECK(nearf(id.x, 0.0f) && nearf(id.y, 0.0f) && nearf(id.z, 0.0f) && nearf(id.w, 1.0f));

    constexpr float kHalfSqrt2 = 0.70710678f;
    const auto rx90 = vise::core::pose_euler_deg_to_quat(90.0f, 0.0f, 0.0f);
    CHECK(nearf(rx90.x, kHalfSqrt2) && nearf(rx90.y, 0.0f) && nearf(rx90.z, 0.0f) &&
          nearf(rx90.w, kHalfSqrt2));

    const auto ry90 = vise::core::pose_euler_deg_to_quat(0.0f, 90.0f, 0.0f);
    CHECK(nearf(ry90.x, 0.0f) && nearf(ry90.y, kHalfSqrt2) && nearf(ry90.z, 0.0f) &&
          nearf(ry90.w, kHalfSqrt2));

    const auto rz90 = vise::core::pose_euler_deg_to_quat(0.0f, 0.0f, 90.0f);
    CHECK(nearf(rz90.x, 0.0f) && nearf(rz90.y, 0.0f) && nearf(rz90.z, kHalfSqrt2) &&
          nearf(rz90.w, kHalfSqrt2));

    const auto full = vise::core::pose_euler_deg_to_quat(360.0f, 0.0f, 0.0f);
    CHECK(full.w >= 0.0f && nearf(full.w, 1.0f));
    const float norm = std::sqrt(full.x * full.x + full.y * full.y + full.z * full.z + full.w * full.w);
    CHECK(nearf(norm, 1.0f));
}

void test_ped_bone_pose_natives()
{
    MockPoseBridge bridge{};
    constexpr uint64_t kPed1Lo = 0x1111222233334444ull;
    constexpr uint64_t kPed1Hi = 0x5555666677778888ull;
    constexpr uint64_t kPed2Lo = 0xAAAABBBBCCCCDDDDull;
    constexpr uint64_t kPed2Hi = 0x123456789ABCDEF0ull;
    bridge.peds.push_back(MockPosePed{kPed1Lo, kPed1Hi, 0x20001000ull, 16u});
    bridge.peds.push_back(MockPosePed{kPed2Lo, kPed2Hi, 0x20002000ull, 8u});

    vise::core::NativeRegistry registry;
    vise::core::PoseWeaponNativesState state{};
    state.thread_ready = &mock_thread_ready;
    state.pose_api = &bridge.api;
    state.count_ped_overrides = &MockPoseBridge::count_ped_overrides;
    state.count_ped_overrides_user = &bridge;
    CHECK(vise::core::register_ped_bone_pose_natives(registry, state) == VISE_OK);

    // 1. Bone count query
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        CHECK(registry.invoke(vise::core::ped_bone_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 16);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(0xDEADu);
        ctx.push_u64(0xBEEFu);
        CHECK(registry.invoke(vise::core::ped_bone_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == -1);
    }

    // 2. Set rotation, then set offset, then set scale on bone 3 -> all 3 channels merge
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        ctx.push_i32(3);
        ctx.push_f32(90.0f);
        ctx.push_f32(0.0f);
        ctx.push_f32(0.0f);
        ctx.push_f32(1.0f);
        CHECK(registry.invoke(vise::core::ped_bone_set_rotation_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        ctx.push_i32(3);
        ctx.push_f32(0.25f);
        ctx.push_f32(-0.5f);
        ctx.push_f32(1.25f);
        ctx.push_f32(1.0f);
        CHECK(registry.invoke(vise::core::ped_bone_set_offset_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        ctx.push_i32(3);
        ctx.push_f32(1.5f);
        ctx.push_f32(2.0f);
        ctx.push_f32(0.5f);
        ctx.push_f32(1.0f);
        CHECK(registry.invoke(vise::core::ped_bone_set_scale_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
    }

    // Verify all 3 channels apply cleanly to a real AnimPoseManager frame!
    {
        std::array<vise::ChannelRecord, 16> records{};
        std::array<float, 256> frame{};
        for (std::size_t i = 0; i < 16; ++i) {
            records[i].translation = static_cast<uint16_t>(i * 12u + 0u);
            records[i].rotation = static_cast<uint16_t>(i * 12u + 4u);
            records[i].scale = static_cast<uint16_t>(i * 12u + 8u);
            frame[i * 12u + 7u] = 1.0f;  // identity quat w
            frame[i * 12u + 8u] = 1.0f;  // default scale xyz
            frame[i * 12u + 9u] = 1.0f;
            frame[i * 12u + 10u] = 1.0f;
            frame[i * 12u + 11u] = 7.0f; // w lane sentinel preserved
        }
        CHECK(bridge.manager.apply_to_frame(frame.data(), frame.size(), records.data(),
                                            records.size(), 0x20001000ull));
        const std::size_t base = 3u * 12u;
        CHECK(nearf(frame[base + 0u], 0.25f) && nearf(frame[base + 1u], -0.5f) &&
              nearf(frame[base + 2u], 1.25f));
        CHECK(nearf(frame[base + 4u], 0.70710678f) && nearf(frame[base + 7u], 0.70710678f));
        CHECK(nearf(frame[base + 8u], 1.5f) && nearf(frame[base + 9u], 2.0f) &&
              nearf(frame[base + 10u], 0.5f) && nearf(frame[base + 11u], 7.0f));
    }

    // 3. Reject invalid inputs (negative bone, out-of-range bone, NaN, blend > 1)
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        ctx.push_i32(-1);
        ctx.push_f32(0.0f);
        ctx.push_f32(0.0f);
        ctx.push_f32(0.0f);
        ctx.push_f32(1.0f);
        CHECK(registry.invoke(vise::core::ped_bone_set_rotation_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        ctx.push_i32(16); // out of range
        ctx.push_f32(0.0f);
        ctx.push_f32(0.0f);
        ctx.push_f32(0.0f);
        ctx.push_f32(1.0f);
        CHECK(registry.invoke(vise::core::ped_bone_set_rotation_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        ctx.push_i32(4);
        ctx.push_f32(std::numeric_limits<float>::quiet_NaN());
        ctx.push_f32(0.0f);
        ctx.push_f32(0.0f);
        ctx.push_f32(1.0f);
        CHECK(registry.invoke(vise::core::ped_bone_set_offset_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        ctx.push_i32(4);
        ctx.push_f32(0.0f);
        ctx.push_f32(0.0f);
        ctx.push_f32(0.0f);
        ctx.push_f32(1.5f); // blend > 1
        CHECK(registry.invoke(vise::core::ped_bone_set_rotation_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }

    // 4. Add second bone on ped 1, one bone on ped 2, plus an external-owner bone on ped 1
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        ctx.push_i32(5);
        ctx.push_f32(10.0f);
        ctx.push_f32(20.0f);
        ctx.push_f32(30.0f);
        ctx.push_f32(0.5f);
        CHECK(registry.invoke(vise::core::ped_bone_set_rotation_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed2Lo);
        ctx.push_u64(kPed2Hi);
        ctx.push_i32(2);
        ctx.push_f32(1.0f);
        ctx.push_f32(2.0f);
        ctx.push_f32(3.0f);
        ctx.push_f32(1.0f);
        CHECK(registry.invoke(vise::core::ped_bone_set_offset_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
    }
    // External caller (e.g. Luau) adds bone 7 on ped 1
    {
        vise_anim_pose_override_v1 ext_ov{};
        ext_ov.size = static_cast<uint32_t>(sizeof(ext_ov));
        ext_ov.bone = 7u;
        ext_ov.flags = VISE_ANIM_POSE_WRITE_ROTATION;
        ext_ov.weight = 1.0f;
        ext_ov.rot_w = 1.0f;
        CHECK(bridge.api.set_override_handle(&bridge, kPed1Lo, kPed1Hi, 0xCAFEu, &ext_ov) == VISE_OK);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        CHECK(registry.invoke(vise::core::ped_bone_override_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 3); // bones 3, 5, 7
    }

    // 5. Clear single bone 3 on ped 1 -> count drops to 2
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        ctx.push_i32(3);
        CHECK(registry.invoke(vise::core::ped_bone_clear_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        CHECK(registry.invoke(vise::core::ped_bone_override_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 2);
    }

    // 6. Clear all on ped 1 -> ped 1 becomes 0, ped 2 stays 1
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        CHECK(registry.invoke(vise::core::ped_bone_clear_all_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed1Lo);
        ctx.push_u64(kPed1Hi);
        CHECK(registry.invoke(vise::core::ped_bone_override_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed2Lo);
        ctx.push_u64(kPed2Hi);
        CHECK(registry.invoke(vise::core::ped_bone_override_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 1);
    }

    // 7. Off-game-thread guard
    g_thread_ok = false;
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kPed2Lo);
        ctx.push_u64(kPed2Hi);
        CHECK(registry.invoke(vise::core::ped_bone_override_count_hash, ctx) == VISE_ERR_UNAVAILABLE);
    }
    g_thread_ok = true;
}

void test_weapon_info_natives()
{
    SyntheticWeaponWorld world{};
    world.init();

    vise::core::NativeRegistry registry;
    vise::core::PoseWeaponNativesState state{};
    state.thread_ready = &mock_thread_ready;
    state.db_base_ptr_addr = reinterpret_cast<uintptr_t>(&world.db_base_ptr);
    state.weapon_catalog_ptr_addr = reinterpret_cast<uintptr_t>(&world.weapon_header_ptr);
    state.expected_vtable_addr = world.fake_vtable;
    state.expected_type_tag = vise::core::kWeaponCatalogTypeTag;
    state.read_bytes = &mock_read;
    state.write_bytes = &mock_write;
    CHECK(vise::core::register_weapon_info_natives(registry, state) == VISE_OK);

    // 1. Catalog count & hash enumeration
    {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(vise::core::weapon_info_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 3);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(0);
        CHECK(registry.invoke(vise::core::weapon_info_hash_at_hash, ctx) == VISE_OK);
        CHECK(static_cast<uint32_t>(ctx.return_u64()) == SyntheticWeaponWorld::kWeaponPistol);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(1);
        CHECK(registry.invoke(vise::core::weapon_info_hash_at_hash, ctx) == VISE_OK);
        CHECK(static_cast<uint32_t>(ctx.return_u64()) == SyntheticWeaponWorld::kWeaponKnife);
    }
    // Entry 2 has valid==0 -> returns 0; out-of-range / negative -> returns 0
    for (int32_t bad_idx : {2, 3, -1}) {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(bad_idx);
        CHECK(registry.invoke(vise::core::weapon_info_hash_at_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }

    // 2. Read all 7 verified fields on pistol & knife
    auto get_u32 = [&](uint32_t weapon, uint32_t field, uint32_t& out) -> bool {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(weapon);
        ctx.push_u64(field);
        if (registry.invoke(vise::core::weapon_info_get_u32_hash, ctx) != VISE_OK)
            return false;
        out = static_cast<uint32_t>(ctx.return_u64(1u));
        return ctx.return_u64(0u) != 0u;
    };
    auto set_u32 = [&](uint32_t weapon, uint32_t field, uint32_t val) -> bool {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(weapon);
        ctx.push_u64(field);
        ctx.push_u64(val);
        if (registry.invoke(vise::core::weapon_info_set_u32_hash, ctx) != VISE_OK)
            return false;
        return ctx.return_u64() != 0u;
    };
    auto reset_field = [&](uint32_t weapon, uint32_t field) -> bool {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(weapon);
        ctx.push_u64(field);
        if (registry.invoke(vise::core::weapon_info_reset_hash, ctx) != VISE_OK)
            return false;
        return ctx.return_u64() != 0u;
    };
    auto reset_all = [&](uint32_t weapon) -> bool {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(weapon);
        if (registry.invoke(vise::core::weapon_info_reset_all_hash, ctx) != VISE_OK)
            return false;
        return ctx.return_u64() != 0u;
    };

    uint32_t val = 0u;
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_group_hash, val) &&
          val == SyntheticWeaponWorld::kGroupPistol);
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_carry_class, val) &&
          val == 2u);
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_infinite_ammo_flag, val) &&
          val == 0u);
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_weapon_flags, val) &&
          val == 0x10u);
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_sublethal, val) &&
          val == 0u);
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_default_ammo, val) &&
          val == SyntheticWeaponWorld::kAmmo9mm);
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_ammo_slot_count, val) &&
          val == 1u);

    CHECK(get_u32(SyntheticWeaponWorld::kWeaponKnife, vise::core::weapon_field_sublethal, val) &&
          val == 1u);
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponKnife, vise::core::weapon_field_default_ammo, val) &&
          val == 0u);
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponKnife, vise::core::weapon_field_ammo_slot_count, val) &&
          val == 0u);

    // Unknown weapon or unknown field
    CHECK(!get_u32(0xDEADBEEFu, vise::core::weapon_field_group_hash, val));
    CHECK(!get_u32(SyntheticWeaponWorld::kWeaponPistol, 0x12345678u, val));

    // 3. Reject read-only writes and out-of-range writes
    CHECK(!set_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_default_ammo, 123u));
    CHECK(!set_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_ammo_slot_count, 5u));
    CHECK(!set_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_carry_class, 0u));
    CHECK(!set_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_carry_class, 4u));
    CHECK(!set_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_sublethal, 2u));

    // 4. Write twice & verify original stock value is preserved on reset; verify sublethal bitmask preserves other 7 bits
    CHECK(set_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_carry_class, 3u));
    CHECK(set_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_carry_class, 1u));
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_carry_class, val) &&
          val == 1u);

    CHECK(set_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_sublethal, 1u));
    CHECK(SyntheticWeaponWorld::read_at<uint8_t>(world.pistol_spec,
                                                 vise::core::kWeaponSpecSublethalByteOffset) == 0xF5u);
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_sublethal, val) &&
          val == 1u);

    // Reset single field (carry_class) -> restores original 2, second reset returns false
    CHECK(reset_field(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_carry_class));
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_carry_class, val) &&
          val == 2u);
    CHECK(!reset_field(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_carry_class));

    // Also modify knife group_hash, then reset_all(pistol) -> pistol restored, knife untouched
    CHECK(set_u32(SyntheticWeaponWorld::kWeaponKnife, vise::core::weapon_field_group_hash,
                  SyntheticWeaponWorld::kGroupPistol));
    CHECK(reset_all(SyntheticWeaponWorld::kWeaponPistol));
    CHECK(SyntheticWeaponWorld::read_at<uint8_t>(world.pistol_spec,
                                                 vise::core::kWeaponSpecSublethalByteOffset) == 0xD5u);
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponKnife, vise::core::weapon_field_group_hash, val) &&
          val == SyntheticWeaponWorld::kGroupPistol);

    // reset_all(0) restores all remaining weapons
    CHECK(reset_all(0u));
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponKnife, vise::core::weapon_field_group_hash, val) &&
          val == SyntheticWeaponWorld::kGroupMelee);
    CHECK(!reset_all(0u));

    // 5. Shutdown restore_all_weapon_overrides() restores everything cleanly
    CHECK(set_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_weapon_flags, 0x9999u));
    state.restore_all_weapon_overrides();
    CHECK(get_u32(SyntheticWeaponWorld::kWeaponPistol, vise::core::weapon_field_weapon_flags, val) &&
          val == 0x10u);

    // 6. Header vtable / tag validation rejects tampered catalog
    world.header.tag = 0xBAD00000u;
    {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(vise::core::weapon_info_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == -1);
    }
    world.header.tag = vise::core::kWeaponCatalogTypeTag;

    // 7. Off-game-thread guard
    g_thread_ok = false;
    {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(vise::core::weapon_info_count_hash, ctx) == VISE_ERR_UNAVAILABLE);
    }
    g_thread_ok = true;
}

} // namespace

int main()
{
    test_euler_to_quat();
    test_ped_bone_pose_natives();
    test_weapon_info_natives();
    if (g_failures != 0) {
        std::fprintf(stderr, "vise_pose_weapon_natives_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    return 0;
}
