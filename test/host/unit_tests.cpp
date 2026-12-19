// Unit tests: pure functions and single classes, no App, no timing.
#include <optional>
#include <string>
#include <vector>

#include "app/feature.hpp"
#include "backend/backoff.hpp"
#include "backend/ma_commands.hpp"
#include "backend/ma_session.hpp"
#include "check.hpp"
#include "core/dedupe.hpp"
#include "core/repeat_guard.hpp"
#include "core/search.hpp"
#include "core/text.hpp"
#include "i18n/i18n.hpp"
#include "img/artwork.hpp"
#include "pairing/pairing.hpp"
#include "text.hpp"

using namespace core;

static MediaItem track(std::string provider, std::string id, std::string name, std::string artist, uint32_t dur,
                       std::string isrc = "") {
    MediaItem m;
    m.type = MediaType::Track;
    m.provider = provider;
    m.item_id = id;
    m.name = name;
    m.uri = provider + "://track/" + id;
    m.duration_s = dur;
    m.isrc = isrc;
    m.artists.push_back({"a", provider, artist, ""});
    m.mappings.push_back({id, provider, provider + "--1", true, provider == "library"});
    return m;
}

static MediaItem named(MediaType type, std::string provider, std::string id, std::string name) {
    MediaItem m;
    m.type = type;
    m.provider = provider;
    m.item_id = id;
    m.name = name;
    m.uri = provider + "://x/" + id;
    return m;
}

TEST(test_text) {
    auto t = split_title("Song (2011 Remaster) [feat. Someone]");
    CHECK(t.base == "song");
    CHECK((t.markers == std::vector<std::string>{"2011", "remaster"}));
    CHECK(split_title("Song - Remastered 2011").markers == t.markers);
    CHECK(split_title("Song", "Radio Edit").markers == std::vector<std::string>{"edit"});
    CHECK(split_title("Song (Special Edition)").markers != split_title("Song (Edit)").markers);
    CHECK(split_title("Song (Live at A)").markers != split_title("Song (Live at B)").markers);
    CHECK(split_title("Song (Taylor's Version)").markers != split_title("Song").markers);
    CHECK(normalize("  Hello,   WORLD! ") == "hello world");
}

TEST(lyrics_follow_the_lrc_timestamps) {
    // Tags are skipped, a line with two stamps is sung twice, blank lines stay (they pace the song).
    auto l = core::parse_lyrics("plain", "[ar:Someone]\r\n[00:12.50]First\n[00:05.00][01:00.1]Chorus\n[00:20.00]\n");
    CHECK(l.synced);
    CHECK(l.lines.size() == 4);
    CHECK(l.lines[0].at_ms == 5000 && l.lines[0].text == "Chorus");
    CHECK(l.lines[1].at_ms == 12500 && l.lines[1].text == "First");
    CHECK(l.lines[2].text.empty());
    CHECK(l.lines[3].at_ms == 60100);
    CHECK(core::lyric_line_at(l, 4999) == -1);
    CHECK(core::lyric_line_at(l, 5000) == 0);
    CHECK(core::lyric_line_at(l, 13000) == 1);
    CHECK(core::lyric_line_at(l, 999999) == 3);

    auto plain = core::parse_lyrics("One\nTwo\n\n", "");
    CHECK(!plain.synced);
    CHECK(plain.lines.size() == 2);
    CHECK(core::lyric_line_at(plain, 1000) == -1);
    CHECK(core::parse_lyrics("", "").lines.empty());

    // The server's answer: [plain, lrc], either may be null.
    backend::Json r(cJSON_Parse(R"([null, "[00:01.00]Hi"])"));
    auto parsed = ma::parse::lyrics(r.get());
    CHECK(parsed.synced && parsed.lines.size() == 1 && parsed.lines[0].text == "Hi");
    backend::Json none(cJSON_Parse("[null, null]"));
    CHECK(ma::parse::lyrics(none.get()).lines.empty());
}

TEST(dislike_sets_favorite_false) {
    auto r = ma::cmd::favorite_set("spotify://track/1", false);
    CHECK(r.command == "music/favorites/set_item");
    CHECK(backend::json_str(r.args.get(), "item") == "spotify://track/1");
    const cJSON* f = cJSON_GetObjectItemCaseSensitive(r.args.get(), "favorite");
    CHECK(cJSON_IsFalse(f));
}

TEST(test_dedupe) {
    // ISRC equal merges across providers; different ISRC never does.
    CHECK(same_item(track("spotify", "1", "A", "X", 200, "I1"), track("ytmusic", "2", "A", "X", 200, "I1")));
    CHECK(!same_item(track("spotify", "1", "A", "X", 200, "I1"), track("ytmusic", "2", "A", "X", 200, "I2")));
    // Heuristic: needs both durations within 2 s and matching markers.
    CHECK(same_item(track("spotify", "1", "A", "X", 200), track("ytmusic", "2", "A", "x", 202)));
    CHECK(!same_item(track("spotify", "1", "A", "X", 200), track("ytmusic", "2", "A", "X", 203)));
    CHECK(!same_item(track("spotify", "1", "A", "X", 0), track("ytmusic", "2", "A", "X", 0)));
    CHECK(!same_item(track("spotify", "1", "A", "X", 200), track("ytmusic", "2", "A (Live)", "X", 200)));
    CHECK(!same_item(track("spotify", "1", "A", "X", 200), track("ytmusic", "2", "A", "Y", 200)));
    // Playlists and radio never merge by name.
    CHECK(!same_item(named(MediaType::Playlist, "spotify", "1", "Mix"), named(MediaType::Playlist, "ytmusic", "2", "Mix")));
    CHECK(!same_item(named(MediaType::Radio, "tunein", "1", "Joe"), named(MediaType::Radio, "radiobrowser", "2", "Joe")));

    // Library takes over the row, position is stable, others kept for "Play from".
    std::vector<MediaItem> shown;
    merge_into(shown, {track("spotify", "1", "A", "X", 200), track("spotify", "9", "B", "X", 100)}, {});
    merge_into(shown, {track("library", "5", "A", "X", 201)}, {});
    CHECK(shown.size() == 2);
    CHECK(shown[0].provider == "library");
    CHECK(shown[0].alternatives.size() == 1 && shown[0].alternatives[0].provider == "spotify");
    CHECK(shown[1].name == "B");
    // Exact same uri is dropped, not kept as an alternative.
    merge_into(shown, {track("spotify", "1", "A", "X", 200)}, {});
    CHECK(shown[0].alternatives.size() == 1);
    // Preferred-source order decides between two non-library sources.
    std::vector<MediaItem> pref;
    merge_into(pref, {track("spotify", "1", "A", "X", 200)}, {{"ytmusic", "spotify"}});
    merge_into(pref, {track("ytmusic", "2", "A", "X", 200)}, {{"ytmusic", "spotify"}});
    CHECK(pref[0].provider == "ytmusic");

    // Artists: merge by name only when unambiguous in both batches.
    std::vector<MediaItem> artists;
    merge_into(artists, {named(MediaType::Artist, "spotify", "1", "Nirvana")}, {});
    merge_into(artists, {named(MediaType::Artist, "ytmusic", "2", "Nirvana")}, {});
    CHECK(artists.size() == 1);
    std::vector<MediaItem> ambiguous;
    merge_into(ambiguous, {named(MediaType::Artist, "spotify", "1", "Nirvana")}, {});
    merge_into(ambiguous, {named(MediaType::Artist, "ytmusic", "2", "Nirvana"), named(MediaType::Artist, "ytmusic", "3", "Nirvana")}, {});
    CHECK(ambiguous.size() == 3);
}

TEST(test_search_session) {
    SearchSession s;
    s.set_query("cold", 0);
    CHECK(s.poll(400).requests.empty());  // debounced
    s.set_query("coldplay", 800);
    CHECK(s.poll(1200).requests.empty());
    auto p = s.poll(1800);
    CHECK(p.requests.size() == 2 && p.requests[0].stage == SearchStage::Library);
    uint32_t gen = p.requests[0].generation;

    SearchResult lib;
    lib.tracks.push_back(track("library", "1", "Yellow", "Coldplay", 269));
    CHECK(s.on_result(gen, SearchStage::Library, lib, {}, 2000));
    CHECK(s.view().status == SearchStatus::Partial);

    // A newer query makes the old generation stale.
    s.set_query("coldplay yellow", 2080);
    auto p2 = s.poll(3200);
    CHECK(p2.requests.size() == 2);
    CHECK(!s.on_result(gen, SearchStage::Full, lib, {}, 3240));  // dropped
    uint32_t gen2 = p2.requests[0].generation;
    CHECK(s.on_result(gen2, SearchStage::Full, lib, {}, 3600));
    CHECK(s.on_result(gen2, SearchStage::Library, lib, {}, 3800));
    CHECK(s.view().status == SearchStatus::Done && s.view().result.tracks.size() == 1);
    CHECK(s.view().result.top && s.view().result.top->name == "Yellow");

    // Cached: no new requests for a repeat query.
    s.set_query("", 4000);
    CHECK(s.view().status == SearchStatus::Idle);
    s.set_query("Coldplay  Yellow", 4400);
    auto p3 = s.poll(5600);
    CHECK(p3.requests.empty() && p3.view_changed && s.view().status == SearchStatus::Done);

    // In-flight cap: the latest query waits until a slot frees up.
    SearchSession busy;
    busy.set_query("aa", 0);
    auto b1 = busy.poll(1200);
    busy.set_query("aab", 1200);
    auto b2 = busy.poll(2400);
    busy.set_query("aabc", 2400);
    CHECK(busy.poll(3600).requests.empty());
    busy.on_error(b1.requests[0].generation, SearchStage::Library);
    busy.on_error(b1.requests[1].generation, SearchStage::Full);
    CHECK(busy.poll(3640).requests.size() == 2);
    (void)b2;
}

TEST(search_ignores_old_replies_during_debounce) {
    SearchSession s;
    s.set_query("old", 0);
    auto requests = s.poll(1200).requests;
    s.set_query("new", 1240);
    SearchResult old;
    old.tracks.push_back(track("spotify", "1", "Old", "Artist", 100));
    CHECK(!s.on_result(requests[0].generation, SearchStage::Library, old, {}, 1280));
    CHECK(!s.on_result(requests[1].generation, SearchStage::Full, old, {}, 1320));
    CHECK(s.view().result.empty());
    CHECK(s.poll(2400).requests.size() == 2);
}

TEST(search_failure_is_not_cached_as_empty_success) {
    SearchSession s;
    s.set_query("query", 0);
    auto gen = s.poll(1200).requests[0].generation;
    CHECK(s.on_error(gen, SearchStage::Full));
    CHECK(s.on_result(gen, SearchStage::Library, {}, {}, 1600));
    CHECK(s.view().status == SearchStatus::Error);
    s.set_query("query", 2000);
    CHECK(s.poll(3200).requests.size() == 2);
}

TEST(one_letter_searches_only_the_library) {
    SearchSession s;
    s.set_query("c", 0);
    auto r = s.poll(SearchSession::kDebounceMs).requests;
    CHECK(r.size() == 1 && r[0].stage == SearchStage::Library);
    CHECK(s.on_result(r[0].generation, SearchStage::Library, {}, {}, 1000));
    CHECK(s.view().status == SearchStatus::Done);
    s.set_query("co", 1000);
    CHECK(s.poll(1000 + SearchSession::kDebounceMs).requests.size() == 2);
}

TEST(failed_search_runs_again_after_reconnect) {
    SearchSession s;
    s.set_query("yellow", 0);
    auto r = s.poll(SearchSession::kDebounceMs).requests;
    s.on_error(r[0].generation, SearchStage::Library);
    s.on_error(r[1].generation, SearchStage::Full);
    s.retry(2000);
    CHECK(s.poll(2000 + SearchSession::kDebounceMs).requests.size() == 2);
    SearchSession idle;
    idle.retry(0);
    CHECK(idle.poll(SearchSession::kDebounceMs).requests.empty());
}

TEST(server_errors_get_a_clear_message) {
    using S = i18n::Str;
    CHECK(app::error_text("25", "") == S::err_busy);
    CHECK(app::error_text("999", "Not retrying, asked to wait 17061 seconds") == S::err_busy);
    CHECK(app::error_text("13", "") == S::err_unavailable);
    CHECK(app::error_text("10", "") == S::err_speaker);
    CHECK(app::error_text("21", "") == S::err_sign_in);
    CHECK(app::error_text("999", "something odd") == S::toast_command_failed);
}

TEST(unavailable_items_are_not_playable_unless_a_duplicate_is) {
    cJSON* o = cJSON_Parse(R"({"media_type":"track","item_id":"9","provider":"spotify","name":"Gone","uri":"spotify://track/9","available":false})");
    core::MediaItem m = ma::parse::media_item(o);
    cJSON_Delete(o);
    CHECK(!m.playable());
    core::MediaItem other;
    m.alternatives.push_back(other);  // available by default
    CHECK(m.playable());
}

TEST(show_more_asks_again_with_longer_lists) {
    SearchSession s;
    s.set_query("coldplay", 0);
    auto r = s.poll(SearchSession::kDebounceMs).requests;
    CHECK(r.size() == 2 && r[0].limit == SearchSession::kLimit);
    s.on_result(r[0].generation, SearchStage::Library, {}, {}, 800);
    s.on_result(r[1].generation, SearchStage::Full, {}, {}, 900);  // cached, short lists
    CHECK(s.more(1000));
    auto m = s.poll(1000).requests;  // not the cached short result, and no waiting
    CHECK(m.size() == 2 && m[1].limit == SearchSession::kMoreLimit);
    CHECK(!s.more(1100));  // already long
    s.set_query("coldplay yellow", 1200);
    CHECK(s.poll(1200 + SearchSession::kDebounceMs).requests[0].limit == SearchSession::kLimit);
}

TEST(test_ma_session) {
    std::vector<std::string> sent;
    ma::Session s([&](const std::string& t) { sent.push_back(t); return true; }, "secret");
    std::vector<backend::Connection> states;
    s.set_listener({[](backend::Event&&) {}, [&](backend::Connection c, const backend::ServerInfo&) { states.push_back(c); }});

    // Before the socket is up: fails at once. After it opened but before auth: waits.
    std::string early;
    s.request(ma::cmd::players_all(), [&](backend::Response&& r) { early = r.error_code; });
    CHECK(early == "disconnected" && sent.empty());
    s.on_open();
    bool waited = false;
    s.request(ma::cmd::players_all(), [&](backend::Response&& r) { waited = r.ok; });
    CHECK(sent.empty());
    s.on_text(R"({"server_id":"x","server_version":"2.7.0","schema_version":28})");
    CHECK(sent.size() == 1 && sent[0].find("\"command\":\"auth\"") != std::string::npos);
    CHECK(sent[0].find("\"token\":\"secret\"") != std::string::npos);
    s.on_text(R"({"message_id":"1","result":{}})");
    CHECK(s.connection() == backend::Connection::Connected);
    CHECK(sent.size() == 2 && sent[1].find("players/all") != std::string::npos);  // flushed after auth
    s.on_text(R"({"message_id":"2","result":[]})");
    CHECK(waited);
    CHECK(s.server_info().server_version == "2.7.0");

    // Partial results are joined; errors are reported; unknown ids ignored.
    int total = -1;
    s.request(ma::cmd::players_all(), [&](backend::Response&& r) { total = cJSON_GetArraySize(r.result.get()); });
    s.on_text(R"({"message_id":"3","result":[1,2],"partial":true})");
    s.on_text(R"({"message_id":"3","result":[3]})");
    CHECK(total == 3);
    std::string err;
    s.request(ma::cmd::players_all(), [&](backend::Response&& r) { err = r.error_code; });
    s.on_text(R"({"message_id":"4","error_code":"invalid_command","details":"nope"})");
    CHECK(err == "invalid_command");
    s.on_text(R"({"message_id":"99","result":1})");
    s.on_text("not json");

    // Disconnect fails pending requests.
    std::string lost;
    s.request(ma::cmd::players_all(), [&](backend::Response&& r) { lost = r.error_code; });
    s.on_closed();
    CHECK(lost == "disconnected");
    CHECK(states.back() == backend::Connection::Disconnected);

    // Rejected token.
    ma::Session bad([](const std::string&) { return true; }, "wrong");
    bad.on_open();
    bad.on_text(R"({"server_version":"2.7.0","schema_version":28})");
    bad.on_text(R"({"message_id":"1","error_code":"unauthorized","details":""})");
    CHECK(bad.connection() == backend::Connection::AuthFailed);

    // A different server at the same address never receives the token.
    std::vector<std::string> out;
    ma::Session other([&](const std::string& t) { out.push_back(t); return true; }, "secret", "abc");
    other.on_open();
    other.on_text(R"({"server_id":"evil","server_version":"2.10.13","schema_version":65})");
    CHECK(out.empty() && other.connection() == backend::Connection::WrongServer);
    // Too old: before mandatory auth.
    ma::Session old([](const std::string&) { return true; }, "secret");
    old.on_open();
    old.on_text(R"({"server_id":"x","server_version":"2.0.0","schema_version":25})");
    CHECK(old.connection() == backend::Connection::IncompatibleServer);
}

TEST(an_unanswered_request_times_out) {
    ma::Session s([](const std::string&) { return true; }, "secret");
    s.on_open();
    s.on_text(R"({"server_id":"x","server_version":"2.10.13","schema_version":65})");
    s.on_text(R"({"message_id":"1","result":{}})");  // auth ok
    std::string err;
    s.tick(1000);
    s.request(ma::cmd::players_all(), [&](backend::Response&& r) { err = r.error_code; });
    s.tick(1000 + ma::Session::kTimeoutMs - 1);
    CHECK(err.empty());
    s.on_text(R"({"message_id":"2","result":[1],"partial":true})");  // still arriving: alive again
    s.tick(1000 + ma::Session::kTimeoutMs + 10);
    CHECK(err.empty());
    s.tick(1000 + 2 * ma::Session::kTimeoutMs);
    CHECK(err == "timeout");
}

TEST(test_parse) {
    backend::Json j(cJSON_Parse(R"({"media_type":"track","item_id":5,"provider":"library","name":"Yellow","uri":"library://track/5",
      "duration":269,"favorite":true,"external_ids":[["isrc","GBAYE0000267"]],
      "artists":[{"item_id":"1","provider":"library","name":"Coldplay","uri":"library://artist/1"}],
      "provider_mappings":[{"item_id":"7","provider_domain":"spotify","provider_instance":"spotify--a","available":true,"in_library":true}],
      "metadata":{"images":[{"path":"http://x/y.jpg","provider":"spotify","remotely_accessible":true}]}})"));
    MediaItem m = ma::parse::media_item(j.get());
    CHECK(m.type == MediaType::Track && m.item_id == "5" && m.isrc == "GBAYE0000267");
    CHECK(m.duration_s == 269 && m.favorite && m.in_library());
    CHECK(m.artists.size() == 1 && m.artists[0].name == "Coldplay");
    CHECK(m.badge_provider() == "spotify");
    CHECK(m.image && m.image->remotely_accessible);

    // MA 2.11: a track without images of its own takes its album's cover; a queue item its own.
    backend::Json aj(cJSON_Parse(R"({"media_type":"track","item_id":"9","provider":"spotify--a","name":"Ali Baba",
      "uri":"spotify--a://track/9","metadata":{"images":null},"image":null,
      "album":{"item_id":"3","provider":"spotify--a","name":"Hits","uri":"spotify--a://album/3",
               "image":{"type":"thumb","path":"https://i.scdn.co/a","provider":"spotify--a","proxy_id":"p1"}}})"));
    MediaItem am = ma::parse::media_item(aj.get());
    CHECK(am.image && am.image->path == "https://i.scdn.co/a" && am.image->proxy_id == "p1");
    backend::Json qj(cJSON_Parse(R"({"queue_item_id":"q1","name":"Ali Baba","image":{"type":"thumb","path":"https://i.scdn.co/q"},
      "media_item":{"media_type":"track","item_id":"9","provider":"spotify--a","name":"Ali Baba","uri":"spotify--a://track/9"}})"));
    auto qi = ma::parse::queue_item(qj.get());
    CHECK(qi.media && qi.media->image && qi.media->image->path == "https://i.scdn.co/q");

    backend::Json pj(cJSON_Parse(R"({"player_id":"b8:27","name":"Cafe","available":true,"playback_state":"paused",
      "volume_level":40,"group_volume":55,"group_members":["a","b"],"supported_features":["pause","volume_set"]})"));
    PlayerState p = ma::parse::player(pj.get());
    CHECK(p.name == "Cafe" && p.state == PlaybackState::Paused && p.group_volume == 55);
    CHECK(p.group_members.size() == 2 && p.can_pause && p.can_set_volume && !p.can_seek);
    auto clear = ma::cmd::queue_clear("q");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(clear.args.get(), "skip_stop")));

    auto req = ma::cmd::search("x", SearchStage::Library, 10);
    CHECK(req.command == "music/search");
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(req.args.get(), "providers")) == 1);
    CHECK(!cJSON_GetObjectItem(ma::cmd::search("x", SearchStage::Full, 10).args.get(), "providers"));
    auto rm = ma::cmd::playlist_remove_tracks("7", {0});  // first song → MA position 1
    CHECK(cJSON_GetArrayItem(cJSON_GetObjectItem(rm.args.get(), "positions_to_remove"), 0)->valueint == 1);
}

TEST(test_i18n) {
    i18n::Lang nl;
    CHECK(i18n::language_from_code("nl", nl));
    i18n::set_language(nl);
    CHECK(i18n::tr(i18n::Str::toast_added_to_queue, "Yellow") == "Yellow toegevoegd aan de wachtrij");
    i18n::set_language(i18n::Lang::en);
    CHECK(i18n::tr(i18n::Str::toast_added_to_queue, "Yellow") == "Added Yellow to the queue");
}

TEST(firmware_versions_compare_by_number) {
    CHECK(core::version_newer("v1.2.10", "v1.2.9"));
    CHECK(core::version_newer("1.3.0", "v1.2.9-4-gabc1234-dirty"));
    CHECK(!core::version_newer("v1.2.0", "v1.2.0"));
    CHECK(!core::version_newer("v1.1.0", "v1.2.0"));  // an older release is not an update
    CHECK(!core::version_newer("v1.2.0", "1.2.0-3-gabc1234"));  // already past that release
    CHECK(core::version_newer("v1.0.0", "88c1483-dirty"));  // dev build: any release differs
    CHECK(!core::version_newer("88c1483", "88c1483"));
}

TEST(test_display_text) {
    CHECK(ui::clean("Daydreams💭😌") == "Daydreams");
    CHECK(ui::clean("My Childhood Mixtape👦🏽💽") == "My Childhood Mixtape");
    CHECK(ui::clean("A 🍻 Night") == "A Night");
    CHECK(ui::clean("Beyoncé – Déjà Vu") == "Beyoncé – Déjà Vu");  // accents and dashes stay
    CHECK(ui::duration(242) == "4:02" && ui::duration(3723) == "1:02:03" && ui::duration(0) == "0:00");
    CHECK(ui::total_duration(242) == "4 min" && ui::total_duration(103380) == "28 hr 43 min");
    CHECK(ui::total_duration(7200) == "2 hr" && ui::total_duration(3599) == "1 hr" && ui::total_duration(0) == "0 min");
}

TEST(test_artwork) {
    CHECK(img::proxy_size(52) == 80 && img::proxy_size(160) == 160 && img::proxy_size(224) == 256 && img::proxy_size(520) == 512 && img::proxy_size(600) == 1024);
    core::Image im{"p", "spotify", "abc", true};
    CHECK(img::proxy_url("http://h:8095", im, 52) == "http://h:8095/imageproxy/abc?size=80&fmt=jpeg");
    CHECK(img::proxy_url("http://h:8095", core::Image{}, 52).empty());
    // 4×4 red → 2×2, average red, corners rounded to the background.
    std::vector<uint8_t> red(4 * 4 * 3, 0);
    for (size_t i = 0; i < red.size(); i += 3) red[i] = 255;
    auto b = img::scale(red.data(), 4, 4, 2, 2, 0, 0);
    CHECK(b->w == 2 && b->rgb565[0] == 0xF800 && b->average == 0xFF0000);
    auto r = img::scale(red.data(), 4, 4, 16, 16, 6, 0x000000);
    CHECK(r->rgb565[0] == 0 && r->rgb565[15] == 0 && r->rgb565[8 * 16 + 8] == 0xF800);
    // Art background: bright saturated red → dark, muted red within L ≤ 16 %, S ≤ 45 %.
    uint32_t pale = img::art_background_light(0xFF0000);
    CHECK((pale >> 16 & 0xFF) >= 0xE5 && (pale & 0xFF) >= 0xD8 && (pale >> 16 & 0xFF) > (pale & 0xFF));  // pale, still reddish
    uint32_t dark = img::art_background(0xFF0000);
    CHECK((dark >> 16 & 0xFF) > (dark & 0xFF) && (dark >> 16 & 0xFF) <= 0x3B && img::art_background(0x101010) == 0x101010);
    // LRU: over budget evicts the oldest unpinned entry.
    img::Cache cache(3 * (b->bytes()));
    cache.put("a", b);
    cache.put("b", img::scale(red.data(), 4, 4, 2, 2, 0, 0));
    cache.pin("a");
    cache.put("c", img::scale(red.data(), 4, 4, 2, 2, 0, 0));
    cache.put("d", img::scale(red.data(), 4, 4, 2, 2, 0, 0));
    CHECK(cache.get("a") && !cache.get("b") && cache.get("c") && cache.get("d"));
}

TEST(test_backoff) {
    backend::Backoff b;
    CHECK(b.next() == 1000 && b.next() == 2000 && b.next() == 4000);
    for (int i = 0; i < 10; ++i) b.next();
    CHECK(b.next() == 30000);
    b.reset();
    CHECK(b.next() == 1000);
}

TEST(test_repeat_guard) {
    RepeatGuard g;
    CHECK(g.allow("a", 0));
    CHECK(!g.allow("a", 1000));
    CHECK(g.allow("b", 1100));
    CHECK(g.allow("a", 1200));
    CHECK(g.allow("a", 2800));
}

TEST(every_string_is_translated) {
    for (int lang = 0; lang < i18n::kLangCount; ++lang)
        for (int id = 0; id < i18n::kStrCount; ++id) {
            const char* s = i18n::kStrings[lang][id];
            if (!s || !*s) std::printf("  missing: language %s, string %d\n", i18n::kLangCodes[lang], id);
            CHECK(s && *s);
        }
}

TEST(normalize_folds_accents) {
    CHECK(normalize("Beyoncé") == "beyonce");
    CHECK(normalize("BEYONCÉ – Déjà Vu") == "beyonce deja vu");
    CHECK(normalize("Sigur Rós") == "sigur ros");
    CHECK(normalize("Straße") == "strasse");
    CHECK(normalize("Motörhead") == "motorhead");
    CHECK(normalize("Łódź") == "lodz");
    CHECK(normalize("Œuvre") == "oeuvre");
    CHECK(normalize("Don’t Stop… Me") == "don t stop me");  // curly quote and ellipsis separate like ' and ...
    CHECK(normalize("A × B") == "a b");        // a symbol separates, it is not a letter
    CHECK(normalize("Кино") == "Кино");        // other scripts unchanged
    CHECK(normalize("\xC3") == "\xC3");        // a cut-off sequence is kept, not read past the end
}

TEST(dedupe_merges_accent_variants) {
    CHECK(same_item(track("library", "1", "Déjà Vu", "Beyoncé", 240), track("spotify", "2", "Deja Vu", "Beyonce", 241)));
    std::vector<MediaItem> shown;
    merge_into(shown, {track("spotify", "2", "Deja Vu", "Beyonce", 241)}, {});
    merge_into(shown, {track("library", "1", "Déjà Vu", "BEYONCÉ", 240)}, {});
    CHECK(shown.size() == 1 && shown[0].provider == "library");
}

TEST(pairing_reads_the_token_from_the_form) {
    using pairing::token_from_form;
    CHECK(token_from_form("token=abc.DEF-123_x") == std::optional<std::string>("abc.DEF-123_x"));
    CHECK(token_from_form("x=1&token=%20eyJhbGciOi%2B%2Fz%3D%0D%0A") == std::optional<std::string>("eyJhbGciOi+/z="));  // trimmed
    CHECK(!token_from_form("token="));
    CHECK(!token_from_form("token=+++"));          // only spaces
    CHECK(!token_from_form("token=ab+cd"));        // a space inside: not a token
    CHECK(!token_from_form("token=abc%2"));        // cut-off escape
    CHECK(!token_from_form("token=abc%zz"));
    CHECK(!token_from_form("name=abc"));
    CHECK(!token_from_form(std::string("token=") + std::string(pairing::kMaxToken + 1, 'a')));
    CHECK(token_from_form(std::string("token=") + std::string(pairing::kMaxToken, 'a')).has_value());
}

TEST(pairing_page_and_code) {
    static uint32_t n = 0;
    std::string code = pairing::new_code([] { return n++ * 7u; });
    CHECK(code.size() == 6 && code.find_first_of("01ilo") == std::string::npos);
    std::string en = pairing::form_page("en", "192.168.1.20:8095"), nl = pairing::form_page("nl", "", true);
    CHECK(en.find("<strong>192.168.1.20:8095</strong>") != std::string::npos);  // where the token goes
    CHECK(pairing::form_page("en", "<script>x</script>").find("<script>") == std::string::npos);
    CHECK(en.find("<form method=\"post\">") != std::string::npos && en.find("name=\"token\"") != std::string::npos);
    CHECK(nl.find("lang=\"nl\"") != std::string::npos && nl.find("role=\"alert\"") != std::string::npos);
    CHECK(pairing::thanks_page("en").find("close this page") != std::string::npos);
}

int main() { return check::run_all("unit"); }
