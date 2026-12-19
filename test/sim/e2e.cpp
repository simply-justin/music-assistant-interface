// End-to-end tests: the real UI and the real core on the mock server, headless, driven the way a
// person drives the panel: taps and drags go through LVGL's own input device (hit testing,
// gestures, scrolling), and checks read what is on screen.
//
//   test/sim/build/panel_e2e            # all scenarios; exit code 0 when every check passes
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../host/check.hpp"
#include "../../components/ui/kit.hpp"
#include "app/app.hpp"
#include "backend/mock_backend.hpp"
#include "fake_platform.hpp"
#include "host_ma_backend.hpp"  // host_now_ms()
#include "fonts/assets.hpp"
#include "lvgl.h"
#include "ui/ui.hpp"

namespace {

constexpr int W = 1280, H = 800;
std::vector<uint16_t> g_frame(W * H);

// The finger: the pointer input device reads this.
struct Finger {
    lv_point_t at{0, 0};
    bool down = false;
} g_finger;

// One panel: LVGL display + touch, the core on the mock server, and the UI. The UI can start only
// once per process, so the first-time setup scenario runs in its own process (--setup).
struct Panel {
    backend::MockBackend mock;
    app::MemorySettings settings;
    FakePlatform platform;
    std::vector<app::Update> inbox;
    std::unique_ptr<app::App> core;
    std::shared_ptr<const app::PlayersView> players;  // newest, for checks
    std::shared_ptr<const core::QueueState> queue;
    std::shared_ptr<const app::PanelView> panel;

    explicit Panel(bool first_time_setup) {
        if (first_time_setup) {
            mock.set_unconfigured();
        } else {
            settings.set("server_url", "mock");
            settings.set("token", "mock-token");
            settings.set("setup_done", "1");
        }
        core = std::make_unique<app::App>(mock, settings, platform, [this](app::Update u) {
            if (auto* p = std::get_if<std::shared_ptr<const app::PlayersView>>(&u)) players = *p;
            if (auto* q = std::get_if<std::shared_ptr<const core::QueueState>>(&u)) queue = *q;
            if (auto* v = std::get_if<std::shared_ptr<const app::PanelView>>(&u)) panel = *v;
            inbox.push_back(std::move(u));
        });
        core->start();
        ui::start([this](app::Command c) { core->handle(std::move(c)); });
        run(1500);
    }

    void run(uint32_t ms) {
        uint32_t end = host_now_ms() + ms;
        while (host_now_ms() < end) {
            platform.tick(host_now_ms());
            core->tick(host_now_ms());
            auto batch = std::move(inbox);
            inbox.clear();
            for (auto& u : batch) ui::apply(std::move(u));
            lv_timer_handler();
            usleep(2000);
        }
    }
};

Panel* g_panel = nullptr;

// ---- Finding things on screen

bool visible(lv_obj_t* o) {
    for (; o; o = lv_obj_get_parent(o))
        if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return false;
    return true;
}

lv_area_t area(lv_obj_t* o) {
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    return a;
}

bool clip_to(lv_area_t& a, const lv_area_t& b) {
    a = {std::max(a.x1, b.x1), std::max(a.y1, b.y1), std::min(a.x2, b.x2), std::min(a.y2, b.y2)};
    return a.x1 <= a.x2 && a.y1 <= a.y2;
}

// Visible and not clipped away: what is left after every parent's clip, at least half its height.
bool on_screen(lv_obj_t* o) {
    if (!visible(o)) return false;
    lv_area_t a = area(o);
    int32_t full_h = a.y2 - a.y1 + 1;
    lv_area_t screen{0, 0, W - 1, H - 1};
    if (!clip_to(a, screen)) return false;
    for (lv_obj_t* p = lv_obj_get_parent(o); p; p = lv_obj_get_parent(p)) {
        lv_area_t clip = area(p);
        if (!clip_to(a, clip)) return false;
    }
    return (a.y2 - a.y1 + 1) * 2 >= full_h;
}

void walk(lv_obj_t* o, const std::function<void(lv_obj_t*)>& fn) {
    fn(o);
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); ++i) walk(lv_obj_get_child(o, static_cast<int32_t>(i)), fn);
}

// The visible label with exactly this text (overlays first: they sit on top).
lv_obj_t* find_text(const std::string& text, bool contains = false) {
    lv_obj_t* found = nullptr;
    auto match = [&](lv_obj_t* o) {
        if (found || !lv_obj_check_type(o, &lv_label_class) || !on_screen(o)) return;
        std::string t = lv_label_get_text(o);
        if (contains ? t.find(text) != std::string::npos : t == text) found = o;
    };
    walk(lv_layer_top(), match);
    if (!found) walk(lv_screen_active(), match);
    return found;
}

lv_obj_t* find_type(const lv_obj_class_t* cls) {
    lv_obj_t* found = nullptr;
    auto match = [&](lv_obj_t* o) {
        if (!found && lv_obj_check_type(o, cls) && on_screen(o)) found = o;
    };
    walk(lv_layer_top(), match);
    if (!found) walk(lv_screen_active(), match);
    return found;
}

lv_point_t center(lv_obj_t* o) {
    lv_area_t a = area(o);
    return {(a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2};
}

// ---- Touch

void press_at(lv_point_t p, uint32_t hold_ms) {
    g_finger.at = p;
    g_finger.down = true;
    g_panel->run(hold_ms);
    g_finger.down = false;
    g_panel->run(150);
}

// What a press at this label would hit, when that is something that acts on a tap (it has an
// event handler): the label's row or button, not a screen-wide container behind a plain label.
// Has a handler other than kit's scroll tracking (which every scroll area carries).
bool acts(lv_obj_t* o) {
    for (uint32_t i = 0; i < lv_obj_get_event_count(o); ++i)
        if (lv_event_dsc_get_cb(lv_obj_get_event_dsc(o, i)) != ui::kit::note_scroll) return true;
    return false;
}

lv_obj_t* tap_target(lv_obj_t* label) {
    lv_point_t p = center(label);
    lv_obj_t* hit = lv_indev_search_obj(lv_layer_top(), &p);
    if (!hit) hit = lv_indev_search_obj(lv_screen_active(), &p);
    for (lv_obj_t* o = label; o; o = lv_obj_get_parent(o))
        if (o == hit) return acts(hit) ? hit : nullptr;
    return nullptr;
}

// Taps the visible text that leads somewhere (the same words can also sit on a plain label).
bool tap(const std::string& text) {
    lv_obj_t* first = nullptr;
    lv_obj_t* actionable = nullptr;
    auto match = [&](lv_obj_t* o) {
        if (actionable || !lv_obj_check_type(o, &lv_label_class) || !on_screen(o) || text != lv_label_get_text(o)) return;
        if (!first) first = o;
        if (tap_target(o)) actionable = o;
    };
    walk(lv_layer_top(), match);
    if (!actionable) walk(lv_screen_active(), match);
    lv_obj_t* l = actionable ? actionable : first;
    if (!l) {
        std::printf("    (nothing on screen reads \"%s\")\n", text.c_str());
        return false;
    }
    press_at(center(l), 80);
    g_panel->run(250);
    return true;
}

void drag(lv_point_t from, lv_point_t to) {
    g_finger.at = from;
    g_finger.down = true;
    g_panel->run(60);
    for (int i = 1; i <= 12; ++i) {
        g_finger.at = {from.x + (to.x - from.x) * i / 12, from.y + (to.y - from.y) * i / 12};
        g_panel->run(20);
    }
    g_finger.down = false;
    g_panel->run(300);
}

// The on-screen keyboard is a button matrix: pick the key by its label and fire it, exactly as a
// press on that key does.
void type(const std::string& keys) {
    lv_obj_t* kb = find_type(&lv_buttonmatrix_class);
    if (!kb) {
        std::printf("    (no keyboard on screen)\n");
        return;
    }
    auto press_key = [kb](const std::string& key) {
        for (uint32_t id = 0;; ++id) {
            const char* t = lv_buttonmatrix_get_button_text(kb, id);
            if (!t) break;
            if (key == t) {
                lv_buttonmatrix_set_selected_button(kb, id);
                lv_obj_send_event(kb, LV_EVENT_VALUE_CHANGED, nullptr);
                g_panel->run(30);
                return;
            }
        }
        std::printf("    (no key \"%s\")\n", key.c_str());
    };
    for (char c : keys) press_key(std::string(1, c));
}

void key(const std::string& label) {
    lv_obj_t* kb = find_type(&lv_buttonmatrix_class);
    for (uint32_t id = 0; kb; ++id) {
        const char* t = lv_buttonmatrix_get_button_text(kb, id);
        if (!t) break;
        if (label == t) {
            lv_buttonmatrix_set_selected_button(kb, id);
            lv_obj_send_event(kb, LV_EVENT_VALUE_CHANGED, nullptr);
            g_panel->run(300);
            return;
        }
    }
    std::printf("    (no key \"%s\")\n", label.c_str());
}

lv_obj_t* scroll_parent(lv_obj_t* o) {
    while (o && !(lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE) && lv_obj_get_scroll_bottom(o) + lv_obj_get_scroll_y(o) > 0))
        o = lv_obj_get_parent(o);
    return o;
}

void close_overlays() {
    lv_obj_clean(lv_layer_top());
    g_panel->run(100);
}


// The newest command the mock server received with this name, with its args as JSON ("" = none).
std::string last_args(const std::string& command) {
    const auto& m = g_panel->mock;
    for (size_t i = m.received.size(); i-- > 0;)
        if (m.received[i] == command) return m.received_args[i];
    return "";
}

size_t open_sheets() {
    size_t n = 0;
    for (uint32_t i = 0; i < lv_obj_get_child_count(lv_layer_top()); ++i)
        if (lv_obj_get_user_data(lv_obj_get_child(lv_layer_top(), static_cast<int32_t>(i))) == reinterpret_cast<void*>(0x5CA1)) ++n;
    return n;
}

// Press, move in steps, release: a drag that starts on `o` (a handle, a slider knob).
void drag_from(lv_obj_t* o, int32_t dx, int32_t dy) {
    lv_point_t from = center(o);
    drag(from, {from.x + dx, from.y + dy});
}

// ---- Scenarios (mock data: speakers Living Room + Kitchen, Viva La Vida in three sources)

TEST(home_shows_the_main_sections) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(500);
    CHECK(find_text("Recently played"));
    CHECK(find_text("Your stations"));
    CHECK(find_text("Radio Paradise"));
}

TEST(sidebar_navigates_between_screens) {
    CHECK(tap("Library"));
    CHECK(find_text("Favourites"));  // the first Library tab
    CHECK(tap("Queue"));
    CHECK(find_text("Viva La Vida"));  // the mock queue's current song
    CHECK(tap("Home"));
    CHECK(find_text("Recently played"));
}

TEST(drag_scrolls_home) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(300);
    lv_obj_t* stations = find_text("Your stations");
    lv_obj_t* page = stations ? scroll_parent(stations) : nullptr;
    CHECK(page);
    if (!page) return;
    drag({700, 600}, {700, 250});
    CHECK(lv_obj_get_scroll_y(page) > 0);
    drag({700, 250}, {700, 650});
    CHECK(lv_obj_get_scroll_y(page) == 0);
}

TEST(speaker_button_switches_the_speaker) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(300);
    CHECK(g_panel->players && g_panel->players->selected_id == "living");
    CHECK(tap(ui::icon::speaker));
    CHECK(find_text("Kitchen"));
    CHECK(tap("Kitchen"));
    CHECK(!find_text("Kitchen"));  // the sheet closed on pick
    CHECK(g_panel->players && g_panel->players->selected_id == "kitchen");
    CHECK(g_panel->settings.get("player") == "kitchen");
    // And back, so later scenarios start from the default.
    tap(ui::icon::speaker);
    tap("Living Room");
    close_overlays();
}

// Previous/next use Music Assistant's queue, so they show for a speaker that has no next/previous
// of its own (Kitchen in the mock; on the panel they were missing).
TEST(previous_and_next_show_for_every_speaker) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(300);
    tap(ui::icon::speaker);
    tap("Kitchen");
    g_panel->run(300);
    CHECK(g_panel->players && g_panel->players->selected_id == "kitchen");
    CHECK(find_text(ui::icon::next) && find_text(ui::icon::prev));
    CHECK(tap(ui::icon::next));  // and they act
    tap(ui::icon::speaker);
    tap("Living Room");
    close_overlays();
}

// A label with exactly this text inside the given screen band (y from..to), in an object tree.
bool label_in(lv_obj_t* root, const char* text, int32_t from_y, int32_t to_y) {
    bool hit = false;
    walk(root, [&](lv_obj_t* o) {
        if (hit || !lv_obj_check_type(o, &lv_label_class) || !visible(o)) return;
        lv_area_t a;
        lv_obj_get_coords(o, &a);
        hit = a.y1 >= from_y && a.y1 <= to_y && std::string(lv_label_get_text(o)) == text;
    });
    return hit;
}
bool in_bar(const char* text) { return label_in(lv_screen_active(), text, 704, H); }  // the bar: bottom 96 px

// A stopped speaker keeps its last item in MA's queue (often an old radio station): the bar is empty.
TEST(a_stopped_speaker_shows_an_empty_player_bar) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(300);
    CHECK(in_bar("Viva La Vida"));  // Living Room plays it
    tap(ui::icon::speaker);
    tap("Kitchen");  // idle in the mock, same queue item underneath
    g_panel->run(300);
    CHECK(!in_bar("Viva La Vida"));
    tap(ui::icon::speaker);
    tap("Living Room");
    close_overlays();
    g_panel->run(300);
    CHECK(in_bar("Viva La Vida"));
}

TEST(search_by_typing_merges_duplicates) {
    CHECK(tap("Search"));
    CHECK(find_type(&lv_buttonmatrix_class));
    type("viva");
    g_panel->run(1500);
    CHECK(find_text("Viva La Vida"));
    CHECK(find_text("Viva La Vida (Live in Buenos Aires)"));  // a different version stays separate
    CHECK(find_text("+2", true));                           // three sources, one row
    tap("Home");
}

// Search: the action key hides the keyboard so the results are visible; tapping the field brings
// it back. Pressed with the finger on the real key (not the shortcut that fires the key event).
TEST(search_key_hides_keyboard_and_field_brings_it_back) {
    CHECK(tap("Search"));
    lv_obj_t* input = find_type(&lv_textarea_class);
    CHECK(input);
    if (!input) return;
    press_at(center(input), 80);  // with text from an earlier search the keyboard starts hidden
    g_panel->run(300);
    lv_obj_t* kb = find_type(&lv_buttonmatrix_class);
    CHECK(kb);
    if (!kb) return;
    type("a");
    lv_area_t a = area(kb);
    int32_t row_h = (lv_area_get_height(&a) - 32 - 3 * 10) / 4;
    press_at({a.x2 - 80, a.y1 + 16 + row_h + 10 + row_h / 2}, 80);  // the action key, end of row 2
    g_panel->run(400);
    CHECK(!find_type(&lv_buttonmatrix_class));  // hidden
    lv_obj_t* field = find_type(&lv_textarea_class);
    CHECK(field);
    if (field) press_at(center(field), 80);
    g_panel->run(300);
    CHECK(find_type(&lv_buttonmatrix_class));  // back
    tap("Home");
}

// The keyboard slides up from the bottom edge, and a press anywhere outside it and its field puts
// it away (here a filter chip, which also does its own job).
TEST(the_keyboard_slides_in_and_a_press_outside_puts_it_away) {
    ui::open(ui::ScreenId::Search);
    g_panel->run(300);
    lv_obj_t* input = find_type(&lv_textarea_class);
    CHECK(input);
    if (!input) return;
    press_at(center(input), 60);  // press + 150 ms: the slide (200 ms) is still running
    lv_obj_t* kb = find_type(&lv_buttonmatrix_class);
    CHECK(kb);
    if (!kb) return;
    CHECK(lv_obj_get_style_translate_y(kb, LV_PART_MAIN) > 0);  // on its way up
    g_panel->run(300);
    CHECK(lv_obj_get_style_translate_y(kb, LV_PART_MAIN) == 0);  // in place
    CHECK(tap("Tracks"));
    g_panel->run(300);
    CHECK(!find_type(&lv_buttonmatrix_class));  // slid away
    CHECK(!lv_obj_has_state(input, LV_STATE_FOCUSED));
    tap("All");
    press_at(center(input), 60);
    g_panel->run(300);
    CHECK(find_type(&lv_buttonmatrix_class));  // the field brings it back
    tap("Home");
}

TEST(tapping_a_favourite_plays_it) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(300);
    CHECK(tap("Radio Paradise"));  // the favourite tile (it comes before the stations row)
    // Shown in the player bar at once, before the server answers.
    int at_once = 0;
    walk(lv_screen_active(), [&](lv_obj_t* o) {
        if (lv_obj_check_type(o, &lv_label_class) && on_screen(o) && std::string(lv_label_get_text(o)) == "Radio Paradise" &&
            area(o).y1 >= H - 96)
            ++at_once;
    });
    CHECK(at_once == 1);
    g_panel->run(800);
    // Play replaces the queue with what was tapped, and the player bar shows it.
    CHECK(g_panel->queue && g_panel->queue->items.size() == 1 && g_panel->queue->items[0].name == "Radio Paradise");
    lv_obj_t* title = find_text("Radio Paradise");
    int bar_hits = 0;
    walk(lv_screen_active(), [&](lv_obj_t* o) {
        if (lv_obj_check_type(o, &lv_label_class) && on_screen(o) && std::string(lv_label_get_text(o)) == "Radio Paradise" &&
            area(o).y1 >= H - 96)  // the player bar
            ++bar_hits;
    });
    CHECK(title && bar_hits == 1);
}

// The panel publishes its status (uptime, Wi-Fi) every 30 s. A tap that is in progress when one
// arrives must still land: the screen under the finger must not be rebuilt for data it doesn't show.
TEST(tap_survives_a_status_update) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(300);
    lv_obj_t* tile = find_text("NPO Radio 2");
    CHECK(tile && g_panel->panel);
    if (!tile || !g_panel->panel) return;
    auto status = std::make_shared<app::PanelView>(*g_panel->panel);
    status->system.uptime_s += 30;
    g_finger.at = center(tile);
    g_finger.down = true;
    g_panel->run(60);
    ui::apply(std::shared_ptr<const app::PanelView>(status));  // arrives mid-press
    g_panel->run(60);
    g_finger.down = false;
    g_panel->run(800);
    CHECK(g_panel->queue && !g_panel->queue->items.empty() && g_panel->queue->items[0].name == "NPO Radio 2");
}

// A station never ends, so the hold menu offers no Play next / Add to queue for it.
TEST(radio_hold_menu_has_no_queue_actions) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(300);
    lv_obj_t* tile = find_text("NPO Radio 2");
    CHECK(tile);
    if (!tile) return;
    press_at(center(tile), 900);
    g_panel->run(300);
    CHECK(find_text("Remove from favourites"));  // the menu is open
    CHECK(!find_text("Add to queue") && !find_text("Play next"));
    close_overlays();
}

// A song in a playlist plays the playlist from that song, so the rest follows.
TEST(a_song_in_a_playlist_plays_on_through_the_playlist) {
    core::MediaItem pl;
    pl.type = core::MediaType::Playlist;
    pl.item_id = "1";
    pl.provider = "library";
    pl.name = "Friday Night Mix";
    pl.uri = "library://playlist/1";
    ui::open_detail(pl);
    g_panel->run(600);
    CHECK(tap("Yellow"));
    std::string args = last_args("player_queues/play_media");
    CHECK(args.find("\"media\":[\"library://playlist/1\"]") != std::string::npos);
    CHECK(args.find("\"start_item\":\"spotify://track/7\"") != std::string::npos);
    g_panel->run(400);
    CHECK(g_panel->queue && g_panel->queue->items.size() > 1);  // the list came along
}

// A reopened playlist shows its songs at once, not "Loading…" until the server answers again.
TEST(a_reopened_playlist_shows_its_songs_at_once) {
    core::MediaItem pl;
    pl.type = core::MediaType::Playlist;
    pl.item_id = "1";
    pl.provider = "library";
    pl.name = "Friday Night Mix";
    pl.uri = "library://playlist/1";
    ui::open_detail(pl);
    g_panel->run(600);
    CHECK(find_text("Viva La Vida (Live in Buenos Aires)"));
    ui::open(ui::ScreenId::Home);
    g_panel->run(200);
    ui::open_detail(pl);
    g_panel->run(1);  // the "loading" update is in, the server's answer not yet
    lv_obj_update_layout(lv_screen_active());
    CHECK(find_text("Viva La Vida (Live in Buenos Aires)"));
    g_panel->run(600);
    CHECK(find_text("Viva La Vida (Live in Buenos Aires)"));
}

// A tap that stops a gliding list only stops it: it must not also play the song under the finger.
TEST(a_tap_on_a_gliding_list_does_not_play) {
    core::MediaItem pl;
    pl.type = core::MediaType::Playlist;
    pl.item_id = "1";
    pl.provider = "library";
    pl.name = "Friday Night Mix";
    pl.uri = "library://playlist/1";
    ui::open_detail(pl);
    g_panel->run(600);
    g_panel->mock.received.clear();
    g_panel->mock.received_args.clear();
    // A quick flick: the list keeps gliding after the finger lifts.
    g_finger.at = {900, 700};
    g_finger.down = true;
    g_panel->run(20);
    for (int i = 1; i <= 6; ++i) {
        g_finger.at = {900, 700 - 80 * i};
        g_panel->run(10);
    }
    g_finger.down = false;
    g_panel->run(40);
    lv_obj_t* row = find_text("Yellow");
    CHECK(row);
    if (row) press_at(center(row), 60);
    CHECK(last_args("player_queues/play_media").empty());
    // Once it has stopped, a tap plays as usual.
    g_panel->run(1500);
    row = find_text("Yellow");
    if (row) press_at(center(row), 60);
    CHECK(!last_args("player_queues/play_media").empty());
}

core::MediaItem yellow() {
    core::MediaItem t;
    t.type = core::MediaType::Track;
    t.item_id = "7";
    t.provider = "spotify--a1";
    t.name = "Yellow";
    t.uri = "spotify://track/7";
    return t;
}

int sent(const std::string& command) {
    const auto& r = g_panel->mock.received;
    return static_cast<int>(std::count(r.begin(), r.end(), command));
}

TEST(the_song_menu_plays_next_and_adds_to_the_queue) {
    core::MediaItem live = yellow();
    live.item_id = "fix1";
    live.name = "Fix You";
    live.uri = "spotify://track/fix1";  // not in the mock catalog, so never queued by other scenarios
    ui::open(ui::ScreenId::Home);
    g_panel->run(300);
    ui::open_track_menu(live);
    g_panel->run(300);
    CHECK(tap("Play next"));
    std::string args = last_args("player_queues/play_media");
    CHECK(args.find("\"option\":\"next\"") != std::string::npos && args.find("fix1") != std::string::npos);
    g_panel->run(400);
    // A song already in the queue: the panel asks before adding it twice.
    int before = sent("player_queues/play_media");
    ui::open_track_menu(yellow());
    g_panel->run(300);
    CHECK(tap("Add to queue"));
    g_panel->run(300);
    CHECK(sent("player_queues/play_media") == before);
    CHECK(find_text("is already in the queue", true));
}

TEST(the_song_menu_adds_to_a_playlist) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(300);
    int before = sent("music/playlists/add_playlist_tracks");
    ui::open_track_menu(yellow());
    g_panel->run(300);
    CHECK(tap("Add to playlist"));
    g_panel->run(300);
    CHECK(tap("Friday Night Mix"));
    g_panel->run(400);
    CHECK(sent("music/playlists/add_playlist_tracks") == before + 1);
    CHECK(find_text("Added to Friday Night Mix"));
}

TEST(library_tabs_show_their_lists) {
    ui::open(ui::ScreenId::Library);
    g_panel->run(400);
    CHECK(tap("Albums"));
    g_panel->run(400);
    CHECK(find_text("Parachutes"));
    CHECK(tap("Artists"));
    g_panel->run(400);
    CHECK(find_text("Coldplay"));
    CHECK(tap("Radio"));
    g_panel->run(400);
    CHECK(find_text("Radio Paradise"));
    CHECK(tap("Playlists"));
    g_panel->run(400);
    CHECK(find_text("Friday Night Mix"));
    CHECK(find_text("Playlist · Spotify"));  // who made it: users can't be searched, so this tells lists apart
}

// "See all" opens the Library at the list the row on Home shows, not at whatever tab was last open.
TEST(see_all_opens_the_matching_library_tab) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(400);
    lv_obj_t* all = nullptr;  // the "See all" in the row of "Your stations"
    walk(lv_screen_active(), [&](lv_obj_t* o) {
        if (all || !visible(o) || !lv_obj_check_type(o, &lv_label_class) || std::string(lv_label_get_text(o)) != "Your stations") return;
        walk(lv_obj_get_parent(o), [&](lv_obj_t* l) {
            if (lv_obj_check_type(l, &lv_label_class) && std::string(lv_label_get_text(l)) == "See all") all = l;
        });
    });
    CHECK(all);
    if (!all) return;
    lv_obj_scroll_to_view_recursive(all, LV_ANIM_OFF);
    g_panel->run(200);
    press_at(center(all), 80);
    g_panel->run(400);
    CHECK(find_text("Radio Paradise"));  // Home is hidden now: this is the Library's Radio tab
}

TEST(clear_up_next_keeps_the_current_song) {
    ui::open(ui::ScreenId::Queue);
    g_panel->run(400);
    int before = sent("player_queues/delete_item");
    CHECK(tap("Clear"));
    g_panel->run(300);
    CHECK(tap("Clear up next"));
    g_panel->run(600);
    CHECK(sent("player_queues/delete_item") > before);
    CHECK(sent("player_queues/clear") == 0);  // that would stop the song (MA 2.10)
}

// The sleep screen wakes on any touch, also a finger held down, and the touch presses nothing underneath.
// The song changes on the server (next from the panel, Music Assistant or the end of a song):
// the player bar and the sleep screen follow.
TEST(the_bar_and_the_sleep_screen_follow_the_song) {
    ui::open(ui::ScreenId::Home);
    core::MediaItem yellow;
    yellow.type = core::MediaType::Track;
    yellow.uri = "spotify://track/7";
    yellow.name = "Yellow";
    g_panel->core->handle(app::cmd::AddToQueue{yellow, true, true});  // up next, so the queue has two songs
    g_panel->run(400);
    auto current = [] { return g_panel->queue && g_panel->queue->current ? g_panel->queue->current->name : std::string(); };
    std::string first = current();
    CHECK(!first.empty() && in_bar(first.c_str()));
    CHECK(tap(ui::icon::next));
    g_panel->run(300);
    std::string second = current();
    CHECK(second != first && in_bar(second.c_str()));
    ui::show_ambient();
    g_panel->run(300);
    CHECK(label_in(lv_layer_top(), second.c_str(), 0, 704));
    g_panel->core->handle(app::cmd::Previous{});  // as if from Music Assistant: the panel is asleep
    g_panel->run(300);
    CHECK(current() == first);
    CHECK(label_in(lv_layer_top(), first.c_str(), 0, 704));
    CHECK(!label_in(lv_layer_top(), second.c_str(), 0, 704));
    press_at({640, 300}, 100);
    g_panel->run(300);
    CHECK(in_bar(first.c_str()));
}

TEST(the_sleep_screen_wakes_on_any_touch) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(300);
    int plays = sent("player_queues/play_media");
    ui::show_ambient();
    g_panel->run(300);
    CHECK(find_text("Tap anywhere to wake"));
    press_at({640, 300}, 900);  // held: no tap, still wakes
    CHECK(!find_text("Tap anywhere to wake"));
    CHECK(sent("player_queues/play_media") == plays);
}

// The song changing must not throw the list back to the top while someone is scrolling it.
TEST(a_detail_list_keeps_its_place_when_the_song_changes) {
    core::MediaItem pl;
    pl.type = core::MediaType::Playlist;
    pl.item_id = "1";
    pl.provider = "library";
    pl.name = "Friday Night Mix";
    pl.uri = "library://playlist/1";
    ui::open_detail(pl);
    g_panel->run(600);
    lv_obj_t* row = find_text("Yellow");
    lv_obj_t* list = row ? scroll_parent(row) : nullptr;
    CHECK(list);
    if (!list) return;
    drag({900, 650}, {900, 250});
    int32_t y = lv_obj_get_scroll_y(list);
    CHECK(y > 0);
    g_panel->core->handle(app::cmd::Next{});  // any queue change rebuilds the page
    auto q = std::make_shared<core::QueueState>(*g_panel->queue);
    q->current_index = q->current_index + 1;
    if (q->current_index < static_cast<int>(q->items.size())) q->current = q->items[static_cast<size_t>(q->current_index)];
    ui::apply(std::shared_ptr<const core::QueueState>(q));
    g_panel->run(200);
    row = find_text("Yellow");
    list = row ? scroll_parent(row) : nullptr;
    CHECK(list && lv_obj_get_scroll_y(list) == y);
}

TEST(an_artist_shows_their_albums) {
    core::MediaItem artist;
    artist.type = core::MediaType::Artist;
    artist.item_id = "3";
    artist.provider = "library";
    artist.name = "Coldplay";
    artist.uri = "library://artist/3";
    ui::open_detail(artist);
    g_panel->run(600);
    CHECK(find_text("Albums"));
    CHECK(find_text("Parachutes"));
    ui::open(ui::ScreenId::Home);
}

// The progress line in the player bar seeks.
TEST(dragging_the_progress_line_seeks) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(400);
    lv_obj_t* progress = find_type(&lv_slider_class);  // the first slider: the bar's progress (volume is right of it)
    CHECK(progress);
    if (!progress) return;
    g_panel->mock.received.clear();
    g_panel->mock.received_args.clear();
    lv_area_t a;
    lv_obj_get_coords(progress, &a);
    press_at({a.x1 + (a.x2 - a.x1) / 4, (a.y1 + a.y2) / 2}, 120);
    std::string args = last_args("player_queues/seek");
    CHECK(!args.empty() && args.find("\"position\"") != std::string::npos);
}

// The volume sheet waits for the hand to leave, not 4 s from opening.
TEST(the_volume_sheet_stays_while_used) {
    ui::open(ui::ScreenId::Home);
    g_panel->run(300);
    CHECK(tap(ui::icon::volume));
    CHECK(open_sheets() == 1);
    g_panel->run(2500);
    lv_obj_t* slider = find_type(&lv_slider_class);  // the sheet's slider (overlays come first)
    CHECK(slider);
    if (slider) press_at(center(slider), 2500);  // still touching after 4 s since it opened
    CHECK(open_sheets() == 1);
    g_panel->run(4500);  // hands off
    CHECK(open_sheets() == 0);
}

// The handle drags a song further down the queue.
TEST(the_queue_handle_moves_a_song) {
    for (const char* uri : {"library://track/t5", "ytmusic://track/live1"}) {
        core::MediaItem m;
        m.type = core::MediaType::Track;
        m.uri = uri;
        g_panel->core->handle(app::cmd::AddToQueue{m, false, true});
    }
    g_panel->run(800);
    CHECK(tap("Queue"));
    g_panel->run(300);
    lv_obj_t* handle = find_text(ui::icon::drag);
    CHECK(handle);
    if (!handle) return;
    g_panel->mock.received.clear();
    g_panel->mock.received_args.clear();
    drag_from(handle, 0, 85);  // one row (76 + 4 px) down
    std::string args = last_args("player_queues/move_item");
    CHECK(args.find("\"pos_shift\":1") != std::string::npos);
    tap("Home");
}

TEST(search_remembers_what_was_searched) {
    CHECK(tap("Search"));
    lv_obj_t* input = find_type(&lv_textarea_class);
    CHECK(input);
    if (!input) return;
    lv_textarea_set_text(input, "");
    press_at(center(input), 80);  // the field brings the keyboard
    type("yellow");
    g_panel->run(1200);
    lv_obj_t* kb = find_type(&lv_buttonmatrix_class);
    CHECK(kb);
    if (!kb) return;
    lv_area_t a = area(kb);
    int32_t row_h = (lv_area_get_height(&a) - 32 - 3 * 10) / 4;
    press_at({a.x2 - 80, a.y1 + 16 + row_h + 10 + row_h / 2}, 80);  // the Search key, end of row 2
    g_panel->run(300);
    CHECK(g_panel->settings.get("recent_searches").find("\"q\":\"yellow\"") != std::string::npos);
    // A song played from the results goes to the top of the history.
    lv_textarea_set_text(input, "yellow");
    g_panel->run(1500);
    CHECK(tap("Yellow"));
    lv_textarea_set_text(input, "");
    g_panel->run(600);
    CHECK(find_text("Recent searches"));
    CHECK(find_text("Song · Coldplay"));  // the played song, full-width row with its cover
    CHECK(find_text("Clear recent searches"));
    CHECK(tap("yellow"));  // the typed search searches again
    CHECK(std::string(lv_textarea_get_text(input)) == "yellow");
    lv_textarea_set_text(input, "");
    g_panel->run(400);
    tap("Home");
}

TEST(sleep_timer_from_now_playing) {
    ui::open(ui::ScreenId::NowPlaying);
    g_panel->run(400);
    CHECK(tap(ui::icon::moon));
    CHECK(tap("30 min"));
    g_panel->run(300);
    CHECK(find_text("Stops in 30 min"));
    CHECK(tap(ui::icon::moon));
    CHECK(tap("Off"));
    g_panel->run(300);
    CHECK(!find_text("Stops in 30 min"));
    ui::open(ui::ScreenId::Home);
}

TEST(now_playing_shows_the_lyrics) {
    core::MediaItem viva;
    viva.type = core::MediaType::Track;
    viva.item_id = "12";
    viva.provider = "library";
    viva.name = "Viva La Vida";
    viva.uri = "library://track/12";
    g_panel->core->handle(app::cmd::Play{viva});
    g_panel->run(600);
    ui::open(ui::ScreenId::NowPlaying);
    g_panel->run(300);
    CHECK(find_text("Up next"));
    CHECK(tap(ui::icon::lyrics));
    g_panel->run(400);
    CHECK(sent("metadata/get_track_lyrics") >= 1);
    CHECK(find_text("Test line two"));
    CHECK(!find_text("Up next"));
    // Back to "Up next"; the choice stays for the next visit.
    CHECK(tap(ui::icon::lyrics));
    g_panel->run(200);
    CHECK(find_text("Up next"));
    ui::open(ui::ScreenId::Home);
}

TEST(dislike_skips_the_song_playing) {
    ui::open(ui::ScreenId::NowPlaying);
    g_panel->run(300);
    int likes = sent("music/favorites/set_item"), skips = sent("player_queues/next");
    CHECK(tap(ui::icon::dislike));
    g_panel->run(300);
    CHECK(sent("music/favorites/set_item") == likes + 1);
    CHECK(last_args("music/favorites/set_item").find("\"favorite\":false") != std::string::npos);
    CHECK(sent("player_queues/next") == skips + 1);
    CHECK(find_text("you'll hear this less", true));
    // From the song menu, a song that is not playing is only disliked.
    core::MediaItem other = yellow();
    other.uri = "spotify://track/other";
    other.name = "Other song";
    ui::open_track_menu(other);
    g_panel->run(300);
    CHECK(tap("Don't like this"));
    g_panel->run(300);
    CHECK(sent("music/favorites/set_item") == likes + 2);
    CHECK(sent("player_queues/next") == skips + 1);
    ui::open(ui::ScreenId::Home);
}

TEST(settings_finds_and_installs_an_update) {
    ui::open_settings_page(ui::SettingsPage::About);
    g_panel->run(400);
    CHECK(tap("Check for updates"));
    g_panel->run(800);
    CHECK(find_text("Version v9.9.9 is available"));
    CHECK(tap("Install and restart"));
    g_panel->run(2600);
    CHECK(g_panel->platform.restarted);
    ui::open(ui::ScreenId::Home);
}

// A heart turns at once, before the server's lists catch up.
TEST(a_heart_changes_at_once) {
    ui::open(ui::ScreenId::NowPlaying);
    g_panel->run(400);
    bool filled = find_text(ui::icon::heart_filled);
    CHECK(tap(filled ? ui::icon::heart_filled : ui::icon::heart));
    g_panel->run(100);
    CHECK(filled ? find_text(ui::icon::heart) != nullptr : find_text(ui::icon::heart_filled) != nullptr);
    CHECK(tap(filled ? ui::icon::heart : ui::icon::heart_filled));  // and back
    ui::open(ui::ScreenId::Home);
    g_panel->run(300);
}

TEST(language_switch_applies_instantly) {
    CHECK(tap("Settings"));
    CHECK(tap("Language"));
    CHECK(tap("Nederlands"));
    g_panel->run(500);
    CHECK(find_text("Bibliotheek"));
    CHECK(g_panel->settings.get("lang") == "nl");
    CHECK(tap("English"));
    g_panel->run(500);
    CHECK(find_text("Library"));
    tap("Home");
}

// A key held down while the screen replaces the keyboard (Join → the step changes) must not read
// the freed key map: crashed the panel on the device. Run under ASan in CI.
TEST(setup_keyboard_replaced_under_a_finger) {
    CHECK(tap("Get started"));
    g_panel->run(1200);
    CHECK(tap("HomeNetwork"));
    lv_obj_t* kb = find_type(&lv_buttonmatrix_class);
    CHECK(kb);
    if (!kb) return;
    lv_area_t a = area(kb);
    g_finger.at = {a.x1 + 40, a.y1 + 40};  // on the "q" key
    g_finger.down = true;
    g_panel->run(100);
    g_panel->core->handle(app::cmd::SetupGo{app::SetupStep::Wifi});  // the step changes under the finger
    g_panel->run(200);
    g_finger.down = false;
    g_panel->run(200);
    CHECK(find_text("Connect to Wi-Fi"));
    CHECK(tap("Back"));  // back to the start for the next scenario
    g_panel->run(300);
}

TEST(setup_first_time_reaches_home) {
    // A fresh panel: no server, no token. The fake phone sends the token after 3 s.
    CHECK(tap("Get started"));
    g_panel->run(1200);  // Wi-Fi scan
    CHECK(tap("HomeNetwork"));
    type("wrong");
    key("Join");
    g_panel->run(1500);
    CHECK(find_text("Check capitals", true));  // wrong password is explained
    lv_obj_t* field = find_type(&lv_textarea_class);
    if (field) lv_textarea_set_text(field, "");
    type("music");
    key("Join");
    g_panel->run(3000);
    CHECK(find_text("Find your music server"));
    CHECK(tap("Music Assistant"));
    g_panel->run(4000);  // sign-in page, then the phone delivers the token
    CHECK(find_text("Choose a speaker"));
    CHECK(tap("Continue"));
    CHECK(find_text("You're all set"));
    CHECK(tap("Start listening"));
    g_panel->run(1000);
    CHECK(find_text("Recently played"));
    CHECK(g_panel->settings.get("setup_done") == "1");
}

}  // namespace

// Setup started again after it finished (e.g. another server): the screen shows the new step,
// not the "all set" page it showed last.
TEST(setup_again_after_finishing_shows_the_new_step) {
    g_panel->core->handle(app::cmd::SetupGo{app::SetupStep::Server});
    g_panel->run(800);
    CHECK(find_text("Find your music server"));
    CHECK(!find_text("You're all set"));
}

// ---- Crawl (--crawl): press, and hold, every control on every screen, sheet and settings page.
// Finds crashes and memory errors (run it under the PANEL_SANITIZE build) and records every command
// sent, so they can be checked against the server's API (commands.json).

core::MediaItem item(core::MediaType type, const char* id, const char* name, const char* uri, bool editable = false) {
    core::MediaItem m;
    m.type = type;
    m.item_id = id;
    m.provider = "library";
    m.name = name;
    m.uri = uri;
    m.editable = editable;
    return m;
}

// Every tappable control on screen; the sidebar and the player bar only when `chrome`.
std::vector<lv_point_t> controls(bool chrome) {
    std::vector<lv_point_t> out;
    auto add = [&](lv_obj_t* o) {
        if (!lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE) || !acts(o) || !on_screen(o)) return;
        lv_point_t c = center(o);
        // The sidebar and the player bar: the screen's top-level containers that are not a page.
        lv_obj_t* top = o;
        while (lv_obj_get_parent(top) && lv_obj_get_parent(top) != lv_screen_active()) top = lv_obj_get_parent(top);
        bool in_chrome = false;
        if (lv_obj_get_parent(top) == lv_screen_active()) {
            lv_area_t a = area(top);
            in_chrome = (a.x1 == 0 && a.x2 - a.x1 < 300) || (a.y1 >= H - 120 && a.x2 - a.x1 >= W - 1);
        }
        if (in_chrome != chrome) return;
        for (auto& q : out)
            if (std::abs(q.x - c.x) < 6 && std::abs(q.y - c.y) < 6) return;
        out.push_back(c);
    };
    walk(lv_layer_top(), add);
    walk(lv_screen_active(), add);
    return out;
}

int g_pressed = 0;

void crawl(const char* name, const std::function<void()>& go, bool chrome = false) {
    go();
    g_panel->run(600);
    auto points = controls(chrome);
    std::printf("    %s: %zu controls\n", name, points.size());
    for (auto p : points) {
        for (uint32_t hold : {60u, 700u}) {  // a tap, then a long press
            go();
            g_panel->run(250);
            press_at(p, hold);
            g_panel->run(350);
            ++g_pressed;
            CHECK(lv_obj_get_child_count(lv_screen_active()) > 0);
        }
    }
}

TEST(crawl_every_screen) {
    using ui::ScreenId;
    using T = core::MediaType;
    auto album = item(T::Album, "a1", "Parachutes", "library://album/a1");
    auto artist = item(T::Artist, "3", "Coldplay", "library://artist/3");
    auto playlist = item(T::Playlist, "1", "Friday Night Mix", "library://playlist/1", true);
    auto track = item(T::Track, "7", "Yellow", "spotify://track/7");
    track.provider = "spotify--a1";
    auto radio = item(T::Radio, "r2", "Radio Paradise", "library://radio/r2");

    crawl("chrome", [] { ui::open(ScreenId::Home); }, true);
    crawl("home", [] { ui::open(ScreenId::Home); });
    crawl("search", [] { ui::open(ScreenId::Search); });
    crawl("library", [] { ui::open(ScreenId::Library); });
    // The queue and Now Playing with a playlist playing (a station earlier in the crawl empties Up next).
    auto play_list = [playlist] { g_panel->core->handle(app::cmd::Play{playlist}); };
    crawl("queue", [play_list] { play_list(); ui::open(ScreenId::Queue); });
    crawl("now playing", [play_list] { play_list(); ui::open(ScreenId::NowPlaying); });
    crawl("album", [album] { ui::open_detail(album); });
    crawl("artist", [artist] { ui::open_detail(artist); });
    crawl("playlist", [playlist] { ui::open_detail(playlist); });
    crawl("speakers", [] { ui::open(ScreenId::Home); ui::open_speakers(); });
    crawl("volume", [] { ui::open(ScreenId::Home); ui::open_volume(); });
    crawl("group", [] { ui::open(ScreenId::Home); ui::open_group(g_panel->players ? g_panel->players->selected_id : ""); });
    crawl("track menu", [track] { ui::open(ScreenId::Home); ui::open_track_menu(track); });
    crawl("radio menu", [radio] { ui::open(ScreenId::Home); ui::open_track_menu(radio); });
    crawl("favourite preview", [playlist] { ui::open(ScreenId::Home); ui::open_favourite_preview(playlist); });
    crawl("ambient", [] { ui::show_ambient(); });
    for (auto page : {ui::SettingsPage::Appearance, ui::SettingsPage::Display, ui::SettingsPage::Language,
                      ui::SettingsPage::Wifi, ui::SettingsPage::About, ui::SettingsPage::Server})
        crawl("settings", [page] { ui::open_settings_page(page); });
    std::printf("    %d presses\n", g_pressed);

    // Everything sent, for checking against the server's API.
    if (const char* out = std::getenv("PANEL_CRAWL_COMMANDS")) {
        if (FILE* f = std::fopen(out, "w")) {
            auto& m = g_panel->mock;
            for (size_t i = 0; i < m.received.size() && i < m.received_args.size(); ++i)
                std::fprintf(f, "%s\t%s\n", m.received[i].c_str(), m.received_args[i].c_str());
            std::fclose(f);
        }
    }
}

int main(int argc, char** argv) {
    bool setup = argc > 1 && !std::strcmp(argv[1], "--setup");
    bool crawl = argc > 1 && !std::strcmp(argv[1], "--crawl");
    lv_init();
    lv_tick_set_cb([] { return host_now_ms(); });
    lv_display_t* disp = lv_display_create(W, H);
    lv_display_set_buffers(disp, g_frame.data(), nullptr, g_frame.size() * 2, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, [](lv_display_t* d, const lv_area_t*, uint8_t*) { lv_display_flush_ready(d); });
    lv_indev_t* touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch, [](lv_indev_t*, lv_indev_data_t* d) {
        d->point = g_finger.at;
        d->state = g_finger.down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    });

    // Scenarios named setup_* need a panel that was never set up; the rest a configured one.
    auto& tests = check::registry();
    // Scenarios named crawl_* only with --crawl (slow: every control on every screen).
    tests.erase(std::remove_if(tests.begin(), tests.end(),
                               [setup, crawl](const check::Test& t) {
                                   return (std::strncmp(t.name, "setup_", 6) == 0) != setup ||
                                          (std::strncmp(t.name, "crawl_", 6) == 0) != crawl;
                               }),
                tests.end());
    Panel panel(setup);
    g_panel = &panel;
    return check::run_all(setup ? "e2e (setup)" : crawl ? "e2e (crawl)" : "e2e");
}
