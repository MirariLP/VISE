#include <vise/save_blob.hpp>
#include <vise/social_feed.hpp>

#include <csignal>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace vise::core;

int g_failures = 0;

void check(bool cond, const char* expr, int line)
{
    if (cond)
        return;
    std::cerr << "social_feed_tests.cpp:" << line << " " << expr << "\n";
    ++g_failures;
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __LINE__)

SocialProfileDesc profile_desc(const char* handle, const char* name)
{
    SocialProfileDesc desc;
    desc.handle = handle;
    desc.display_name = name;
    return desc;
}

SocialPostDesc post_desc(uint32_t profile_id, const char* caption)
{
    SocialPostDesc desc;
    desc.profile_id = profile_id;
    desc.caption = caption;
    desc.image_key = 0;
    return desc;
}

bool canned_read(void*, uint32_t rva, uint8_t* out, uint32_t length) noexcept
{
    const uint8_t* src = nullptr;
    uint32_t available = 0u;
    if (rva == social_num_posts_rva) {
        src = social_num_posts_prologue.data();
        available = static_cast<uint32_t>(social_num_posts_prologue.size());
    } else if (rva == social_num_accounts_rva) {
        src = social_num_accounts_prologue.data();
        available = static_cast<uint32_t>(social_num_accounts_prologue.size());
    } else if (rva == social_post_data_rva) {
        src = social_post_data_prologue.data();
        available = static_cast<uint32_t>(social_post_data_prologue.size());
    } else if (rva == social_next_post_rva) {
        src = social_next_post_prologue.data();
        available = static_cast<uint32_t>(social_next_post_prologue.size());
    } else if (rva == social_max_local_photos_rva) {
        src = social_max_local_photos_prologue.data();
        available = static_cast<uint32_t>(social_max_local_photos_prologue.size());
    } else if (rva == social_delete_local_photo_rva) {
        src = social_delete_local_photo_prologue.data();
        available = static_cast<uint32_t>(social_delete_local_photo_prologue.size());
    }
    if (src == nullptr || length > available)
        return false;
    std::memcpy(out, src, length);
    return true;
}

bool zero_read(void*, uint32_t, uint8_t* out, uint32_t length) noexcept
{
    std::memset(out, 0, length);
    return true;
}

void trigger_fault() noexcept
{
#if defined(_WIN32)
    const volatile uintptr_t addr = 0x40u;
    *reinterpret_cast<volatile uint8_t*>(addr) = 1u;
#else
    std::raise(SIGSEGV);
#endif
}

bool fault_read(void*, uint32_t, uint8_t*, uint32_t) noexcept
{
    trigger_fault();
    return false;
}

bool fault_publish(void*, uint32_t, uint64_t) noexcept
{
    trigger_fault();
    return false;
}

struct Blob {
    std::string bytes;
};

bool blob_load(void* user, std::string& out) noexcept
{
    out = static_cast<const Blob*>(user)->bytes;
    return true;
}

bool blob_store(void* user, const void* data, std::size_t size) noexcept
{
    static_cast<Blob*>(user)->bytes.assign(static_cast<const char*>(data), size);
    return true;
}

SocialPersistIo blob_io(Blob& blob)
{
    SocialPersistIo io;
    io.load = &blob_load;
    io.store = &blob_store;
    io.user = &blob;
    return io;
}

void test_lock_and_catalog()
{
    uint32_t target = 0u;
    CHECK(social_prologue_lock_rva(social_num_posts_prologue.data(), social_num_posts_prologue.size(),
                                   social_num_posts_rva, target));
    CHECK(target == social_ui_lock_rva);
    uint8_t broken[22]{};
    CHECK(!social_prologue_lock_rva(broken, sizeof(broken), social_num_posts_rva, target));

    SocialFeed feed;
    const SocialCatalogProbe matched = feed.probe_catalog(&canned_read, nullptr);
    CHECK(matched.catalog_matched);
    CHECK(!matched.feed_writer);
    CHECK(!matched.read_faulted);
    CHECK(matched.ui_lock_rva == social_ui_lock_rva);
    CHECK(feed.catalog_matched());
    CHECK(feed.export_json().find("\"ui_lock_rva\":\"0x0AAD44E0\"") != std::string::npos);
    CHECK(feed.export_json().find("\"feed_writer\":false") != std::string::npos);

    const SocialCatalogProbe missed = feed.probe_catalog(&zero_read, nullptr);
    CHECK(!missed.catalog_matched);
    CHECK(!missed.read_faulted);
    CHECK(!feed.catalog_matched());

    const SocialCatalogProbe faulted = feed.probe_catalog(&fault_read, nullptr);
    CHECK(faulted.read_faulted);
    CHECK(!faulted.catalog_matched);
    CHECK(!feed.catalog_matched());
    CHECK(!feed.closed());
}

void test_profiles_and_contacts()
{
    SocialFeed feed;
    SocialStatus status = SocialStatus::ok;
    SocialProfileDesc ada = profile_desc("@Ada_W", "Ada");
    ada.bio = "photographer";
    ada.avatar_key = 0xA11CE;
    ada.verified = true;
    ada.followers = 12u;
    ada.following = 3u;
    ada.contact_id = 7u;
    ada.contact_hash = 0x0ABC1234u;
    ada.persist = true;
    const uint32_t ada_id = feed.register_profile(ada, &status);
    CHECK(status == SocialStatus::ok);
    CHECK(ada_id == 1u);

    SocialProfile found;
    CHECK(feed.find_profile(ada_id, found));
    CHECK(found.handle == "Ada_W");
    CHECK(found.verified);
    CHECK(found.avatar_key == 0xA11CEull);
    CHECK(found.contact_id == 7u);
    CHECK(feed.find_profile_by_handle("ada_w", found));
    CHECK(feed.find_profile_by_contact(7u, 0u, found));
    CHECK(feed.find_profile_by_contact(0u, 0x0ABC1234u, found));
    CHECK(feed.find_profile_by_contact(7u, 0x0ABC1234u, found));
    CHECK(!feed.find_profile_by_contact(7u, 1u, found));

    SocialProfileDesc again = profile_desc("ADA_W", "Other");
    CHECK(feed.register_profile(again, &status) == 0u);
    CHECK(status == SocialStatus::duplicate);
    SocialProfileDesc same_contact = profile_desc("Bea", "Bea");
    same_contact.contact_id = 7u;
    CHECK(feed.register_profile(same_contact, &status) == 0u);
    CHECK(status == SocialStatus::duplicate);

    SocialProfileDesc bad = profile_desc("a", "A");
    CHECK(feed.register_profile(bad, &status) == 0u);
    CHECK(status == SocialStatus::invalid);
    SocialProfileDesc huge = profile_desc("Count", "Count");
    huge.followers = social_max_count + 5u;
    const uint32_t count_id = feed.register_profile(huge, &status);
    CHECK(count_id != 0u);
    CHECK(feed.find_profile(count_id, found));
    CHECK(found.followers == social_max_count);

    CHECK(feed.remove(SocialRecordKind::profile, ada_id, &status));
    CHECK(!feed.find_profile(ada_id, found));
    CHECK(!feed.find_profile_by_contact(7u, 0u, found));
    CHECK(feed.profile_count() == 1u);
}

void test_posts_images_and_order()
{
    SocialFeed feed;
    SocialStatus status = SocialStatus::ok;
    const uint32_t profile = feed.register_profile(profile_desc("lens", "Lens"), &status);
    SocialPostDesc empty = post_desc(profile, "");
    CHECK(feed.add_post(empty, &status) == 0u);
    CHECK(status == SocialStatus::invalid);

    SocialPostDesc first = post_desc(profile, "morning");
    first.image_key = 0x1001u;
    first.location = "Leonida";
    first.timestamp_label = "08:00";
    first.key = "dawn";
    const uint32_t first_id = feed.add_post(first, &status);
    SocialPostDesc second = post_desc(profile, "");
    second.image_key = 0x2002u;
    second.key = "noon";
    const uint32_t second_id = feed.add_post(second, &status);
    CHECK(first_id != 0u);
    CHECK(second_id != 0u);
    CHECK(feed.add_post(second, &status) == 0u);
    CHECK(status == SocialStatus::duplicate);

    std::vector<SocialPost> posts;
    feed.copy_posts(posts);
    CHECK(posts.size() == 2u);
    CHECK(posts[0].id == second_id);
    CHECK(posts[1].id == first_id);
    CHECK(posts[1].location == "Leonida");

    CHECK(feed.set_image(second_id, 0x3003u, 0.25f, 0.25f, 0.5f, 0.5f, &status));
    SocialPost image;
    CHECK(feed.find_post(second_id, image));
    CHECK(image.image_key == 0x3003u);
    CHECK(image.has_uv);
    CHECK(image.uv_u == 0.25f);
    CHECK(!feed.set_image(second_id, 1u, -0.1f, 0.f, 0.2f, 0.2f, &status));
    CHECK(status == SocialStatus::invalid);
    CHECK(feed.set_image(second_id, 0x3003u, 0.f, 0.f, 0.f, 0.f, &status));
    CHECK(feed.find_post(second_id, image));
    CHECK(!image.has_uv);

    CHECK(feed.set_interact(first_id, "open-map", &status));
    CHECK(feed.interact(first_id, &status));
    SocialEvent event;
    bool saw_interact = false;
    while (feed.poll(event)) {
        if (event.kind == SocialEventKind::interacted && event.primary_id == first_id)
            saw_interact = true;
    }
    CHECK(saw_interact);
    CHECK(!feed.poll(event));

    const std::string json = feed.export_json();
    CHECK(json.find("\"image_key\":\"0x3003\"") != std::string::npos);
    CHECK(json.find("\"caption\":\"morning\"") != std::string::npos);
    CHECK(json.find("open-map") != std::string::npos);
}

void test_comments_likes_and_events()
{
    SocialFeed feed;
    SocialStatus status = SocialStatus::ok;
    const uint32_t profile = feed.register_profile(profile_desc("sam", "Sam"), &status);
    SocialPostDesc post = post_desc(profile, "look");
    post.image_key = 9u;
    post.allow_comments = true;
    const uint32_t post_id = feed.add_post(post, &status);

    SocialCommentDesc player;
    player.post_id = post_id;
    player.is_player = true;
    player.body = "was here";
    player.timestamp_label = "now";
    const uint32_t player_comment = feed.add_comment(player, &status);
    CHECK(player_comment != 0u);

    SocialCommentDesc authored;
    authored.post_id = post_id;
    authored.author_profile_id = profile;
    authored.body = "owner";
    const uint32_t owner_comment = feed.add_comment(authored, &status);
    CHECK(owner_comment != 0u);
    std::vector<SocialComment> comments;
    feed.copy_comments(post_id, comments);
    CHECK(comments.size() == 2u);
    CHECK(comments[0].id == player_comment);
    CHECK(comments[0].author_handle == "player");
    CHECK(comments[0].is_player);
    CHECK(comments[1].author_handle == "sam");

    SocialCommentDesc mismatch;
    mismatch.post_id = post_id;
    mismatch.author_profile_id = profile;
    mismatch.author_handle = "other";
    mismatch.body = "nope";
    CHECK(feed.add_comment(mismatch, &status) == 0u);
    CHECK(status == SocialStatus::invalid);

    const int32_t likes = feed.set_like(SocialRecordKind::post, post_id, true, &status);
    CHECK(likes == 1);
    CHECK(feed.set_like(SocialRecordKind::post, post_id, true, &status) == 1);
    CHECK(feed.event_count() > 0u);
    uint32_t like_events = 0u;
    SocialEvent event;
    while (feed.poll(event)) {
        if (event.kind == SocialEventKind::post_liked)
            ++like_events;
    }
    CHECK(like_events == 1u);
    CHECK(feed.set_like(SocialRecordKind::post, post_id, false, &status) == 0);
    SocialPost stored;
    CHECK(feed.find_post(post_id, stored));
    CHECK(!stored.liked_by_player);

    const int32_t comment_likes =
        feed.set_like(SocialRecordKind::comment, player_comment, true, &status);
    CHECK(comment_likes == 1);
    CHECK(feed.set_like(SocialRecordKind::profile, profile, true, &status) == -1);
    CHECK(status == SocialStatus::invalid);

    SocialPostDesc closed_post = post_desc(profile, "quiet");
    closed_post.allow_comments = false;
    const uint32_t quiet = feed.add_post(closed_post, &status);
    SocialCommentDesc blocked = player;
    blocked.post_id = quiet;
    CHECK(feed.add_comment(blocked, &status) == 0u);
    CHECK(status == SocialStatus::comments_closed);

    feed.clear();
    CHECK(!feed.closed());
    CHECK(feed.profile_count() == 0u);
    CHECK(feed.poll(event));
    CHECK(event.kind == SocialEventKind::cleared);
    CHECK(!feed.poll(event));
    CHECK(feed.register_profile(profile_desc("sam", "Sam"), &status) == 1u);
}

void test_caps_publish_and_shutdown()
{
    SocialFeed feed;
    SocialStatus status = SocialStatus::ok;
    const uint32_t profile = feed.register_profile(profile_desc("cap", "Cap"), &status);
    SocialPostDesc post = post_desc(profile, "only");
    const uint32_t post_id = feed.add_post(post, &status);
    while (feed.event_count() > 0u) {
        SocialEvent ignored;
        CHECK(feed.poll(ignored));
    }
    for (uint32_t index = 0u; index < 70u; ++index)
        CHECK(feed.interact(post_id, &status));
    CHECK(feed.event_count() == social_max_events);
    for (uint32_t index = 0u; index < social_max_events; ++index) {
        SocialEvent event;
        CHECK(feed.poll(event));
        CHECK(event.kind == SocialEventKind::interacted);
    }
    SocialEvent empty;
    CHECK(!feed.poll(empty));

    uint32_t made = 1u;
    while (feed.profile_count() < social_max_profiles) {
        const std::string handle = "u" + std::to_string(made);
        CHECK(feed.register_profile(profile_desc(handle.c_str(), "U"), &status) != 0u);
        ++made;
    }
    CHECK(feed.register_profile(profile_desc("overflow", "Over"), &status) == 0u);
    CHECK(status == SocialStatus::full);

    SocialFeed bounded;
    const uint32_t owner = bounded.register_profile(profile_desc("owner", "Owner"), &status);
    SocialPostDesc host = post_desc(owner, "thread");
    const uint32_t host_id = bounded.add_post(host, &status);
    for (uint32_t index = 0u; index < social_max_comments_per_post; ++index) {
        SocialCommentDesc comment;
        comment.post_id = host_id;
        comment.is_player = true;
        comment.body = "c" + std::to_string(index);
        CHECK(bounded.add_comment(comment, &status) != 0u);
    }
    SocialCommentDesc extra;
    extra.post_id = host_id;
    extra.is_player = true;
    extra.body = "past-cap";
    CHECK(bounded.add_comment(extra, &status) == 0u);
    CHECK(status == SocialStatus::full);

    SocialFeed hooked;
    hooked.set_publish_hook(&fault_publish, nullptr);
    const uint32_t who = hooked.register_profile(profile_desc("hook", "Hook"), &status);
    const uint32_t kept = hooked.add_post(post_desc(who, "stays"), &status);
    CHECK(kept != 0u);
    CHECK(hooked.push_disabled());
    SocialPost still;
    CHECK(hooked.find_post(kept, still));
    CHECK(still.caption == "stays");
    const uint32_t second = hooked.add_post(post_desc(who, "also"), &status);
    CHECK(second != 0u);

    hooked.shutdown();
    CHECK(hooked.closed());
    CHECK(hooked.profile_count() == 0u);
    CHECK(hooked.post_count() == 0u);
    CHECK(hooked.event_count() == 0u);
    CHECK(hooked.register_profile(profile_desc("after", "After"), &status) == 0u);
    CHECK(status == SocialStatus::closed);
    CHECK(hooked.export_json().find("\"closed\":true") != std::string::npos);
}

void test_persist_roundtrip()
{
    Blob blob;
    SocialFeed first;
    first.set_persist_io(blob_io(blob));
    SocialStatus status = SocialStatus::ok;
    SocialProfileDesc owner = profile_desc("River", "River");
    const uint32_t profile = first.register_profile(owner, &status);
    SocialPostDesc post = post_desc(profile, "bridge");
    post.image_key = 4u;
    post.key = "span";
    post.persist = true;
    const uint32_t post_id = first.add_post(post, &status);
    CHECK(first.set_like(SocialRecordKind::post, post_id, true, &status) == 1);
    SocialCommentDesc comment;
    comment.post_id = post_id;
    comment.is_player = true;
    comment.persist = true;
    comment.body = "nice light";
    comment.timestamp_label = "dusk";
    CHECK(first.add_comment(comment, &status) != 0u);
    CHECK(blob.bytes.size() >= 12u);
    CHECK(static_cast<unsigned char>(blob.bytes[0]) == 0x56u);
    CHECK(static_cast<unsigned char>(blob.bytes[1]) == 0x53u);
    CHECK(static_cast<unsigned char>(blob.bytes[2]) == 0x4Fu);
    CHECK(static_cast<unsigned char>(blob.bytes[3]) == 0x43u);

    SocialFeed second;
    second.set_persist_io(blob_io(blob));
    second.reload_persist();
    const uint32_t again = second.register_profile(owner, &status);
    SocialPostDesc replay = post;
    replay.profile_id = again;
    replay.likes = 5u;
    replay.liked_by_player = true;
    const uint32_t replay_id = second.add_post(replay, &status);
    SocialPost restored;
    CHECK(second.find_post(replay_id, restored));
    CHECK(restored.liked_by_player);
    CHECK(restored.likes == 5u);
    std::vector<SocialComment> comments;
    second.copy_comments(replay_id, comments);
    CHECK(comments.size() == 1u);
    CHECK(comments[0].body == "nice light");
    CHECK(comments[0].is_player);
    CHECK(comments[0].timestamp_label == "dusk");

    SocialFeed third;
    third.set_persist_io(blob_io(blob));
    third.reload_persist();
    const uint32_t third_profile = third.register_profile(owner, &status);
    SocialPostDesc fresh = post;
    fresh.profile_id = third_profile;
    fresh.likes = 0u;
    fresh.liked_by_player = false;
    const uint32_t fresh_id = third.add_post(fresh, &status);
    SocialPost liked;
    CHECK(third.find_post(fresh_id, liked));
    CHECK(liked.liked_by_player);
    CHECK(liked.likes == 1u);
    CHECK(third.set_like(SocialRecordKind::post, fresh_id, false, &status) == 0);

    SocialFeed fourth;
    fourth.set_persist_io(blob_io(blob));
    fourth.reload_persist();
    const uint32_t fourth_profile = fourth.register_profile(owner, &status);
    SocialPostDesc gone = post;
    gone.profile_id = fourth_profile;
    const uint32_t gone_id = fourth.add_post(gone, &status);
    SocialPost unliked;
    CHECK(fourth.find_post(gone_id, unliked));
    CHECK(!unliked.liked_by_player);
    CHECK(unliked.likes == 0u);

    Blob memory_only;
    memory_only.bytes = "KEEP";
    SocialFeed transient;
    transient.set_persist_io(blob_io(memory_only));
    const uint32_t who = transient.register_profile(owner, &status);
    SocialPostDesc nokey = post_desc(who, "memory");
    nokey.persist = true;
    const uint32_t memory_id = transient.add_post(nokey, &status);
    CHECK(transient.set_like(SocialRecordKind::post, memory_id, true, &status) == 1);
    CHECK(memory_only.bytes == "KEEP");
}

void test_persist_overflow_keeps_previous()
{
    Blob blob;
    blob.bytes = "KEEP";
    SocialFeed feed;
    feed.set_persist_io(blob_io(blob));
    SocialStatus status = SocialStatus::ok;
    const std::string handle(social_max_handle, 'a');
    const uint32_t profile = feed.register_profile(profile_desc(handle.c_str(), "Long"), &status);
    CHECK(profile != 0u);
    bool grew = false;
    bool froze = false;
    std::string stable = blob.bytes;
    for (uint32_t index = 0u; index < social_max_posts; ++index) {
        SocialPostDesc post = post_desc(profile, "row");
        post.persist = true;
        post.liked_by_player = true;
        post.likes = 1u;
        std::string key = "k" + std::to_string(index);
        key.resize(social_max_key, 'x');
        post.key = std::move(key);
        CHECK(feed.add_post(post, &status) != 0u);
        if (blob.bytes != "KEEP")
            grew = true;
        if (!froze) {
            if (grew && blob.bytes == stable)
                froze = true;
            else
                stable = blob.bytes;
        } else {
            CHECK(blob.bytes == stable);
        }
    }
    CHECK(grew);
    CHECK(froze);
    CHECK(feed.post_count() == social_max_posts);
}

void test_natives_and_bridge()
{
    SocialFeed feed;
    NativeRegistry registry;
    CHECK(register_social_natives(registry, feed) == VISE_OK);

    NativeCallContext ctx;
    ctx.push_ptr("native_user");
    ctx.push_ptr("Native");
    ctx.push_ptr("");
    ctx.push_u64(0x55u);
    ctx.push_u64(1u);
    ctx.push_u64(2u);
    ctx.push_u64(9u);
    ctx.push_u64(0x10u);
    ctx.push_u64(1u);
    CHECK(registry.invoke(social_register_profile_hash, ctx) == VISE_OK);
    const uint32_t profile = static_cast<uint32_t>(ctx.return_u64());
    CHECK(profile == 1u);

    ctx.reset();
    ctx.push_ptr(reinterpret_cast<void*>(static_cast<uintptr_t>(1)));
    ctx.push_ptr("Bad");
    ctx.push_ptr(nullptr);
    ctx.push_u64(0u);
    ctx.push_u64(0u);
    ctx.push_u64(0u);
    ctx.push_u64(0u);
    ctx.push_u64(0u);
    ctx.push_u64(0u);
    CHECK(registry.invoke(social_register_profile_hash, ctx) == VISE_ERR_INTERNAL);
    CHECK(ctx.return_u64() == 0u);
    CHECK(feed.profile_count() == 1u);

    ctx.reset();
    ctx.push_u64(profile);
    ctx.push_u64(0x42u);
    ctx.push_ptr("caption");
    ctx.push_ptr("dock");
    ctx.push_ptr("noon");
    ctx.push_u64(0u);
    ctx.push_u64(4u);
    ctx.push_ptr("dock-key");
    CHECK(registry.invoke(social_add_post_hash, ctx) == VISE_OK);
    const uint32_t post = static_cast<uint32_t>(ctx.return_u64());
    CHECK(post != 0u);

    ctx.reset();
    ctx.push_u64(post);
    ctx.push_u64(0u);
    ctx.push_ptr("");
    ctx.push_ptr("hello");
    ctx.push_ptr("later");
    ctx.push_u64(2u);
    CHECK(registry.invoke(social_add_comment_hash, ctx) == VISE_OK);
    CHECK(ctx.return_u64() != 0u);

    ctx.reset();
    ctx.push_u64(static_cast<uint64_t>(SocialRecordKind::post));
    ctx.push_u64(post);
    ctx.push_u64(1u);
    CHECK(registry.invoke(social_set_like_hash, ctx) == VISE_OK);
    CHECK(ctx.return_i32() == 1);

    ctx.reset();
    CHECK(registry.invoke(social_poll_event_hash, ctx) == VISE_OK);
    CHECK(ctx.return_u64(0) == static_cast<uint64_t>(SocialEventKind::profile_added));

    char small[4] = {};
    ctx.reset();
    ctx.push_ptr(small);
    ctx.push_i32(static_cast<int32_t>(sizeof(small)));
    CHECK(registry.invoke(social_snapshot_hash, ctx) == VISE_OK);
    const int32_t need = ctx.return_i32();
    CHECK(need > static_cast<int32_t>(sizeof(small)));
    std::vector<char> buffer(static_cast<std::size_t>(need), '\0');
    ctx.reset();
    ctx.push_ptr(buffer.data());
    ctx.push_i32(need);
    CHECK(registry.invoke(social_snapshot_hash, ctx) == VISE_OK);
    CHECK(ctx.return_i32() == need);
    const std::string json(buffer.data());
    CHECK(json.find("native_user") != std::string::npos);
    CHECK(json.find("hello") != std::string::npos);
    CHECK(json.find("\"image_key\":\"0x42\"") != std::string::npos);

    feed.attach_bridge();
    CHECK(social_bridge_json().find("native_user") != std::string::npos);
    SocialFeed other;
    other.attach_bridge();
    CHECK(social_bridge_json().find("native_user") == std::string::npos);
    CHECK(social_bridge_json().find("\"profiles\":[]") != std::string::npos);
    other.detach_bridge();
    CHECK(social_bridge_json().find("\"profiles\":[]") != std::string::npos);

    ctx.reset();
    ctx.push_u64(static_cast<uint64_t>(SocialRecordKind::post));
    ctx.push_u64(post);
    CHECK(registry.invoke(social_remove_hash, ctx) == VISE_OK);
    CHECK(ctx.return_u64() == 1u);
    CHECK(feed.post_count() == 0u);

    ctx.reset();
    CHECK(registry.invoke(social_clear_hash, ctx) == VISE_OK);
    CHECK(ctx.return_u64() == 1u);
    CHECK(feed.profile_count() == 0u);
}

struct LazySaveBlobFixture {
    int calls = 0;
    std::string payload;
};

LazySaveBlobFixture* g_lazy_blob = nullptr;

SaveBlobLateRead lazy_save_blob_reader(const std::string&, const std::string& name, std::string& data)
{
    if (!g_lazy_blob || name != social_persist_blob_name)
        return SaveBlobLateRead::absent;
    ++g_lazy_blob->calls;
    data = g_lazy_blob->payload;
    return data.empty() ? SaveBlobLateRead::absent : SaveBlobLateRead::found;
}

void test_lazy_save_blob_persist()
{
    // Encode a real persisted social payload using a temporary feed.
    Blob encoded;
    {
        SocialFeed seed;
        seed.set_persist_io(blob_io(encoded));
        SocialStatus st = SocialStatus::ok;
        const uint32_t prof = seed.register_profile(profile_desc("River", "River"), &st);
        SocialPostDesc p = post_desc(prof, "bridge");
        p.key = "span";
        p.persist = true;
        const uint32_t pid = seed.add_post(p, &st);
        CHECK(seed.set_like(SocialRecordKind::post, pid, true, &st) == 1);
        CHECK(!encoded.bytes.empty());
    }

    LazySaveBlobFixture fx{0, encoded.bytes};
    g_lazy_blob = &fx;
    save_blob_state::reset();
    save_blob_state::set_late_reader(&lazy_save_blob_reader);
    CHECK(save_blob_state::loaded("SARC0001", {}, 100000u));

    // Unused or unkeyed social feed must NOT register vise.social.player in save_blob.
    SocialFeed live;
    SocialStatus st = SocialStatus::ok;
    const uint32_t prof = live.register_profile(profile_desc("River", "River"), &st);
    CHECK(prof != 0u);
    CHECK(live.add_post(post_desc(prof, "ephemeral"), &st) != 0u);
    CHECK(save_blob_state::names().empty());
    CHECK(fx.calls == 0);

    // First keyed post lazily loads persisted state via save_blob late reader.
    SocialPostDesc keyed = post_desc(prof, "bridge");
    keyed.key = "span";
    keyed.persist = true;
    const uint32_t pid = live.add_post(keyed, &st);
    CHECK(pid != 0u);
    CHECK(fx.calls == 1);
    CHECK(save_blob_state::names().count(social_persist_blob_name) == 1u);
    SocialPost restored;
    CHECK(live.find_post(pid, restored));
    CHECK(restored.liked_by_player && restored.likes == 1u);

    save_blob_state::set_late_reader(nullptr);
    save_blob_state::reset();
    g_lazy_blob = nullptr;
}

} // namespace

int main()
{
    test_lock_and_catalog();
    test_profiles_and_contacts();
    test_posts_images_and_order();
    test_comments_likes_and_events();
    test_caps_publish_and_shutdown();
    test_persist_roundtrip();
    test_persist_overflow_keeps_previous();
    test_natives_and_bridge();
    test_lazy_save_blob_persist();
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "social_feed_tests ok\n";
    return 0;
}
