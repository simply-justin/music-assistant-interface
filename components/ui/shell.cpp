#include "shell.hpp"

#include <algorithm>
#include <vector>

#include <ctime>

#include "artwork.hpp"
#include "text.hpp"

namespace ui {

namespace {

struct Shell {
    Send send;
    State state;
    std::vector<std::unique_ptr<Screen>> screens;  // indexed by ScreenId
    std::vector<lv_obj_t*> roots;
    std::vector<ScreenId> stack;                   // back stack, max 8
    ScreenId current = ScreenId::Home;
    lv_obj_t* base = nullptr;
    lv_obj_t* side = nullptr;      // sidebar: speaker, menu, playlists, settings
    lv_obj_t* bar = nullptr;       // player bar along the bottom
    lv_obj_t* progress = nullptr;  // player bar progress (animated between 1 Hz ticks)
    lv_obj_t* elapsed = nullptr;
    core::MediaItem detail;
    SettingsPage page = SettingsPage::Appearance;
    lv_obj_t* ambient = nullptr;
    lv_obj_t* ambient_clock = nullptr;
    lv_obj_t* ambient_np = nullptr;      // the sleep screen's "now playing", rebuilt when the song changes
    std::string ambient_np_key;
    bool touches_hooked = false;
    std::string players_sig, queue_sig;  // signature() of the shown snapshot, kept to compare once
    std::string bar_key;                 // what the player bar was last built from
    std::deque<std::string> detail_keys; // album/artist/playlist lists kept, oldest first
    // Screens keep their widgets while hidden; what changed meanwhile is replayed when shown.
    std::vector<uint32_t> dirty;         // per screen: bit per Topic (All = rebuild)
    std::vector<std::pair<ScreenId, lv_obj_t*>> nav;  // sidebar menu items, for the highlight
};

// Album, artist and playlist lists kept for going back; library lists are always kept.
constexpr size_t kKeptDetailLists = 8;

Shell& shell() {
    static Shell s;
    return s;
}

Screen& screen(ScreenId id) { return *shell().screens[static_cast<size_t>(id)]; }

void build_sidebar();
void refresh_bar();
std::string bar_key();
void follow_now_playing();

constexpr uint32_t bit(Topic t) { return 1u << static_cast<unsigned>(t); }

// A hidden screen missed this topic: it catches up when next shown.
void mark_hidden(Topic t) {
    auto& s = shell();
    for (size_t i = 0; i < s.dirty.size(); ++i)
        if (i != static_cast<size_t>(s.current)) s.dirty[i] |= bit(t);
}

void highlight_nav() {
    auto& s = shell();
    ScreenId tab = screen(s.current).tab();
    for (auto& [id, r] : s.nav) {
        bool on = id == tab;
        lv_obj_set_style_bg_opa(r, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_color_t fg = on ? theme::text() : theme::text3();
        for (uint32_t i = 0; i < lv_obj_get_child_count(r); ++i) lv_obj_set_style_text_color(lv_obj_get_child(r, i), fg, 0);
    }
}

void layout_for(Screen& scr) {
    auto& s = shell();
    if (scr.full_screen()) lv_obj_add_flag(s.side, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(s.side, LV_OBJ_FLAG_HIDDEN);
    if (scr.player_bar()) lv_obj_remove_flag(s.bar, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s.bar, LV_OBJ_FLAG_HIDDEN);
}

void show(ScreenId id) {
    auto& s = shell();
    s.current = id;
    Screen& scr = screen(id);
    for (size_t i = 0; i < s.roots.size(); ++i) {
        if (i == static_cast<size_t>(id)) lv_obj_remove_flag(s.roots[i], LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s.roots[i], LV_OBJ_FLAG_HIDDEN);
    }
    layout_for(scr);
    kit::close_sheets();
    scr.on_open();
    // Only what changed since it was last shown: rebuilding a screen per tap cost 50–400 ms.
    uint32_t d = s.dirty[static_cast<size_t>(id)] | bit(Topic::Progress);  // the clock moved while hidden
    s.dirty[static_cast<size_t>(id)] = 0;
    if (d & bit(Topic::All)) scr.refresh(Topic::All);
    else
        for (unsigned t = 1; t <= static_cast<unsigned>(Topic::Update); ++t)
            if (d & (1u << t)) scr.refresh(static_cast<Topic>(t));
    if (s.nav.empty()) build_sidebar();
    else highlight_nav();  // selected item follows the screen
    if (bar_key() != s.bar_key) refresh_bar();
}

void build_all() {
    auto& s = shell();
    for (auto* r : s.roots) lv_obj_delete(r);
    s.roots.clear();
    s.dirty.assign(s.screens.size(), bit(Topic::All));
    s.bar_key.clear();
    s.nav.clear();
    if (s.side) lv_obj_delete(s.side);
    if (s.bar) lv_obj_delete(s.bar);
    lv_obj_set_style_bg_color(s.base, theme::bg(), 0);

    for (auto& scr : s.screens) {
        // Every page scrolls when its content is taller than the screen (screens with their own
        // scroll area simply never overflow here). Settings opts out for its two panes.
        lv_obj_t* root = kit::scroll_column(s.base);
        lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLL_ELASTIC);  // spec: no overscroll, smaller redraws
        bool full = scr->full_screen();
        lv_obj_set_pos(root, full ? 0 : theme::kSideW, 0);
        lv_obj_set_size(root, full ? theme::kScreenW : theme::kScreenW - theme::kSideW,
                        theme::kScreenH - (scr->player_bar() ? theme::kBarH : 0));
        lv_obj_add_flag(root, LV_OBJ_FLAG_HIDDEN);
        scr->build(root);
        s.roots.push_back(root);
    }
    s.side = kit::column(s.base, 0);
    lv_obj_set_size(s.side, theme::kSideW, theme::kScreenH - theme::kBarH);
    lv_obj_set_style_pad_hor(s.side, 12, 0);
    lv_obj_set_style_pad_top(s.side, 20, 0);
    lv_obj_set_style_pad_bottom(s.side, 12, 0);
    lv_obj_set_style_bg_color(s.side, theme::side(), 0);
    lv_obj_set_style_bg_opa(s.side, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(s.side, LV_BORDER_SIDE_RIGHT, 0);
    lv_obj_set_style_border_width(s.side, 1, 0);
    lv_obj_set_style_border_color(s.side, theme::hairline(), 0);

    s.bar = kit::row(s.base, 24);
    lv_obj_set_pos(s.bar, 0, theme::kScreenH - theme::kBarH);
    lv_obj_set_size(s.bar, theme::kScreenW, theme::kBarH);
    lv_obj_set_style_pad_hor(s.bar, 24, 0);
    lv_obj_set_style_bg_color(s.bar, theme::side(), 0);
    lv_obj_set_style_bg_opa(s.bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(s.bar, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(s.bar, 1, 0);
    lv_obj_set_style_border_color(s.bar, theme::hairline(), 0);
}

// A sidebar menu item: 40 px visible (selected = filled block), 52 px tap area.
lv_obj_t* side_item(lv_obj_t* parent, const char* glyph, const std::string& label, bool selected, kit::Action action) {
    lv_obj_t* r = kit::row(parent, 12);
    lv_obj_set_size(r, lv_pct(100), theme::kNavH);
    lv_obj_set_ext_click_area(r, theme::kNavHit);
    lv_obj_set_style_margin_bottom(r, 4, 0);
    lv_obj_set_style_pad_hor(r, 12, 0);
    lv_obj_set_style_radius(r, theme::r_control(), 0);
    lv_obj_set_style_bg_color(r, theme::elevated(), 0);
    lv_obj_set_style_bg_opa(r, selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(r, theme::surface(), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_color_t fg = selected ? theme::text() : theme::text3();
    kit::icon(r, glyph, 22, fg);
    kit::text(r, label, theme::meta(), fg);
    kit::on_click(r, std::move(action));
    return r;
}

void build_sidebar() {
    auto& s = shell();
    lv_obj_clean(s.side);
    s.nav.clear();
    ScreenId tab = screen(s.current).tab();

    // The mark: three bars, the equalizer motif, drawn here (no image file). Not Music Assistant's logo.
    lv_obj_t* mark = kit::row(s.side, 0);
    lv_obj_set_size(mark, lv_pct(100), 56);
    lv_obj_set_style_pad_left(mark, 14, 0);
    lv_obj_set_style_margin_bottom(mark, 12, 0);
    lv_obj_t* bars = kit::row(mark, 3);  // centred in the row; the bars stand on its bottom edge
    lv_obj_set_height(bars, 24);
    lv_obj_set_flex_align(bars, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    for (int32_t h : {13, 24, 18}) {
        lv_obj_t* bar = lv_obj_create(bars);
        lv_obj_remove_style_all(bar);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(bar, 5, h);
        lv_obj_set_style_radius(bar, 1, 0);
        lv_obj_set_style_bg_color(bar, theme::text(), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    }

    struct Item { ScreenId id; const char* glyph; i18n::Str label; };
    for (const Item& it : {Item{ScreenId::Home, icon::home, i18n::Str::nav_home}, Item{ScreenId::Search, icon::search, i18n::Str::nav_search},
                           Item{ScreenId::Library, icon::library, i18n::Str::nav_library}, Item{ScreenId::Queue, icon::queue, i18n::Str::nav_queue}}) {
        ScreenId id = it.id;
        s.nav.push_back({id, side_item(s.side, it.glyph, tr(it.label), tab == id, [id] { open(id); })});
    }

    // Your playlists (as many as fit).
    if (s.state.playlists && !s.state.playlists->playlists.empty()) {
        lv_obj_t* ov = kit::overline(s.side, tr(i18n::Str::side_playlists), theme::text3());
        lv_obj_set_style_margin_top(ov, 18, 0);
        lv_obj_set_style_margin_bottom(ov, 4, 0);
        lv_obj_set_style_pad_left(ov, 12, 0);
        size_t n = 0;
        for (const auto& pl : s.state.playlists->playlists) {
            if (++n > 6) break;
            lv_obj_t* r = kit::row(s.side, 12);
            lv_obj_set_size(r, lv_pct(100), 44);
            lv_obj_set_ext_click_area(r, 6);  // 56 px tap target
            lv_obj_set_style_pad_hor(r, 6, 0);
            lv_obj_set_style_radius(r, theme::r_control(), 0);
            lv_obj_set_style_bg_color(r, theme::surface(), LV_STATE_PRESSED);
            lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_STATE_PRESSED);
            kit::art(r, pl, 32, std::min<int32_t>(theme::r_art(), 6), theme::side());
            lv_obj_t* name = kit::text(r, pl.name, theme::label(), theme::text2());
            lv_obj_set_flex_grow(name, 1);
            lv_obj_set_width(name, 1);
            auto item = pl;
            kit::on_click(r, [item] { open_detail(item); });
        }
    }
    kit::spacer(s.side);
    s.nav.push_back({ScreenId::Settings, side_item(s.side, icon::settings, tr(i18n::Str::nav_settings), tab == ScreenId::Settings,
                                                   [] { open(ScreenId::Settings); })});
}

// Everything the player bar shows except the clock: equal keys = nothing to redraw.
std::string bar_key() {
    const State& st = shell().state;
    auto item = st.now_playing();
    const core::PlayerState* p = st.selected();
    const core::QueueState* q = st.queue.get();
    std::string k = item ? item->uri + '|' + item->name + '|' + kit::subtitle(*item) + '|' + std::to_string(item->duration_s) : "-";
    k += st.playing() ? "|P" : "|-";
    if (p) k += '|' + p->player_id + '|' + std::to_string(p->volume_level) + (p->can_set_volume ? "v" : "");
    if (q) k += std::string(q->shuffle ? "|s" : "|") + std::to_string(static_cast<int>(q->repeat));
    return k;
}

// Player bar (96 px, full width): what's playing | transport + progress | queue, volume.
void refresh_bar() {
    auto& s = shell();
    if (!s.bar || lv_obj_has_flag(s.bar, LV_OBJ_FLAG_HIDDEN)) return;
    s.bar_key = bar_key();
    lv_obj_clean(s.bar);
    s.progress = s.elapsed = nullptr;
    auto item = s.state.now_playing();
    const core::PlayerState* p = s.state.selected();

    lv_obj_t* info = kit::row(s.bar, 14);
    lv_obj_set_width(info, 320);
    if (item) {
        kit::art(info, *item, 64, theme::r_art(), theme::side());
        lv_obj_t* col = kit::column(info, 2);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_width(col, 1);
        kit::text(col, item->name, theme::meta(), theme::text());
        lv_obj_t* sub = kit::row(col, 8);
        kit::text(sub, kit::subtitle(*item), theme::label(), theme::text2());
        kit::badge(sub, item->badge_provider());
        kit::on_click(info, [] { open(ScreenId::NowPlaying); });
    } else {  // same shape as when playing, so nothing jumps when music starts
        lv_obj_t* ph = kit::row(info, 0);
        lv_obj_set_size(ph, 64, 64);
        lv_obj_set_style_radius(ph, theme::r_art(), 0);
        lv_obj_set_style_bg_color(ph, theme::surface(), 0);
        lv_obj_set_style_bg_opa(ph, LV_OPA_COVER, 0);
        lv_obj_set_flex_align(ph, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        kit::icon(ph, icon::album, 28, theme::text3());
        lv_obj_t* col = kit::column(info, 2);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_width(col, 1);
        kit::text(col, tr(i18n::Str::home_nothing_playing), theme::meta(), theme::text());
        kit::text(col, tr(i18n::Str::bar_idle_sub), theme::label(), theme::text3());
    }

    lv_obj_t* mid = kit::column(s.bar, 4);
    lv_obj_set_flex_grow(mid, 1);
    lv_obj_set_flex_align(mid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t* controls = kit::row(mid, 16);
    bool radio = item && item->type == core::MediaType::Radio;
    const auto* q = s.state.queue.get();
    if (!radio) {
        bool on = q && q->shuffle;
        kit::icon_button(controls, icon::shuffle, [on] { send(app::cmd::SetShuffle{!on}); }, 48, 22, false,
                         on ? theme::accent() : theme::text3());
    }
    // Previous/next go to Music Assistant's queue (player_queues/next), which works for every
    // speaker: the player's own next_previous feature doesn't matter here. Radio has no tracks.
    if (!radio) kit::icon_button(controls, icon::prev, [] { send(app::cmd::Previous{}); }, 48, 28);
    kit::play_button(controls, s.state.playing(), [] { send(app::cmd::PlayPause{}); }, 52);
    if (!radio) kit::icon_button(controls, icon::next, [] { send(app::cmd::Next{}); }, 48, 28);
    if (!radio) {
        core::RepeatMode mode = q ? q->repeat : core::RepeatMode::Off;
        core::RepeatMode next = mode == core::RepeatMode::Off ? core::RepeatMode::All : mode == core::RepeatMode::All ? core::RepeatMode::One : core::RepeatMode::Off;
        kit::icon_button(controls, mode == core::RepeatMode::One ? icon::repeat_one : icon::repeat,
                         [next] { send(app::cmd::SetRepeat{next}); }, 48, 22, false,
                         mode == core::RepeatMode::Off ? theme::text3() : theme::accent());
    }
    if (!item) {  // nothing playing: controls shown but dimmed and inert (WCAG: disabled, not hidden)
        lv_obj_set_style_opa(controls, LV_OPA_40, 0);
        for (uint32_t i = 0; i < lv_obj_get_child_count(controls); ++i) {
            lv_obj_t* b = lv_obj_get_child(controls, i);
            lv_obj_add_state(b, LV_STATE_DISABLED);
            lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE);
        }
        lv_obj_t* prog = kit::row(mid, 10);
        lv_obj_set_size(prog, 480, 26);  // same height as when playing: nothing jumps when music starts
        lv_obj_set_style_opa(prog, LV_OPA_40, 0);
        kit::text(prog, "0:00", theme::label(), theme::text3());
        lv_obj_t* track = kit::row(prog, 0);
        lv_obj_set_flex_grow(track, 1);
        lv_obj_set_height(track, 4);
        lv_obj_set_style_radius(track, 2, 0);
        lv_obj_set_style_bg_color(track, theme::elevated(), 0);
        lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
        kit::text(prog, "0:00", theme::label(), theme::text3());
    }
    if (item && !radio && item->duration_s) {
        lv_obj_t* prog = kit::row(mid, 10);
        lv_obj_set_size(prog, 480, 26);  // as tall as the pressed knob, so the column doesn't clip it
        s.elapsed = kit::text(prog, duration(s.state.elapsed_s), theme::label(), theme::text3());
        // Drag to seek: the position is sent when the finger lifts.
        s.progress = kit::slider(prog, 0, [](int v) {
            shell().state.elapsed_s = static_cast<uint32_t>(v);
            send(app::cmd::Seek{v});
        }, theme::text());
        lv_obj_set_flex_grow(s.progress, 1);
        // The knob (20 px, 26 px pressed) sticks out past both ends: room so it never covers the times.
        lv_obj_set_style_margin_left(s.progress, 14, 0);
        lv_obj_set_style_margin_right(s.progress, 14, 0);
        lv_obj_set_style_anim_duration(s.progress, 1000, 0);  // glides between the 1 Hz ticks
        lv_slider_set_range(s.progress, 0, static_cast<int32_t>(item->duration_s));
        lv_slider_set_value(s.progress, static_cast<int32_t>(s.state.elapsed_s), LV_ANIM_OFF);
        kit::text(prog, duration(item->duration_s), theme::label(), theme::text3());
    }

    lv_obj_t* right = kit::row(s.bar, 8);
    lv_obj_set_width(right, 320);
    lv_obj_set_style_pad_right(right, 12, 0);  // room for the volume knob at 100 %
    lv_obj_set_flex_align(right, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    kit::icon_button(right, icon::queue, [] { open(ScreenId::Queue); }, 48, 22, false, theme::text2());
    // Speaker (Spotify-style): icon only, in the accent while it plays; tap = pick or group speakers.
    kit::icon_button(right, icon::speaker, [] { open_speakers(); }, 48, 22, false, s.state.playing() ? theme::accent() : theme::text2());
    kit::icon_button(right, icon::volume, [] { open_volume(); }, 48, 22, false, theme::text2());
    if (p && p->can_set_volume) {
        std::string id = p->player_id;
        lv_obj_t* vol = kit::slider(right, p->volume_level, [id](int v) { send(app::cmd::SetVolume{id, v}); }, theme::text2());
        lv_obj_set_width(vol, 120);
    }
}

bool in_setup() {
    auto& s = shell();
    return s.current == ScreenId::Setup || s.current == ScreenId::Boot;
}

void tick_ambient() {
    auto& s = shell();
    if (s.ambient) {
        std::time_t t = std::time(nullptr);
        std::tm* lt = std::localtime(&t);
        if (s.ambient_clock) lv_label_set_text(s.ambient_clock, clock_text(lt->tm_hour * 60 + lt->tm_min).c_str());
        return;
    }
    const app::PanelView* p = s.state.panel.get();
    if (!p || p->display.dim_after_s <= 0 || in_setup()) return;
    if (lv_display_get_inactive_time(nullptr) >= static_cast<uint32_t>(p->display.dim_after_s) * 1000) show_ambient();
}

// Diagnostics: a dot where each touch lands (Settings › About & diagnostics).
void on_touch(lv_event_t* e) {
    const app::PanelView* p = shell().state.panel.get();
    if (!p || !p->diagnostics.touches) return;
    lv_point_t pt;
    lv_indev_get_point(static_cast<lv_indev_t*>(lv_event_get_target(e)), &pt);
    lv_obj_t* dot = lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 24, 24);
    lv_obj_set_pos(dot, pt.x - 12, pt.y - 12);
    lv_obj_set_style_radius(dot, 12, 0);
    lv_obj_set_style_bg_color(dot, theme::warning(), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_delete_delayed(dot, 400);
}

void apply_diagnostics() {
    auto& s = shell();
    const app::PanelView* p = s.state.panel.get();
    if (!p) return;
#if LV_USE_PERF_MONITOR
    if (p->diagnostics.fps) lv_sysmon_show_performance(nullptr);
    else lv_sysmon_hide_performance(nullptr);
#endif
    if (p->diagnostics.touches && !s.touches_hooked) {
        for (lv_indev_t* i = lv_indev_get_next(nullptr); i; i = lv_indev_get_next(i))
            if (lv_indev_get_type(i) == LV_INDEV_TYPE_POINTER) lv_indev_add_event_cb(i, on_touch, LV_EVENT_PRESSED, nullptr);
        s.touches_hooked = true;
    }
}

// What the screens draw from players / the queue; equal signatures = nothing visible changed.
std::string signature(const app::PlayersView& v) {
    std::string k = v.selected_id;
    for (const auto& p : v.players) {
        k += '|' + p.player_id + ',' + p.name + ',' + std::to_string(static_cast<int>(p.state)) + ',' +
             std::to_string(p.volume_level) + ',' + std::to_string(p.group_volume) + ',' + (p.available ? '1' : '0') +
             (p.can_seek ? '1' : '0') + (p.can_next_previous ? '1' : '0') + (p.can_set_volume ? '1' : '0') +
             (p.can_pause ? '1' : '0') + ',' + p.synced_to + ',' + p.media_title + ',' + p.media_artist + ',' + p.media_image_url;
        for (const auto& m : p.group_members) k += ';' + m;
        k += '/';
        for (const auto& m : p.can_group_with) k += ';' + m;
    }
    return k;
}

std::string signature(const core::QueueState& q) {
    auto item = [](const core::QueueItem& i) {
        return i.queue_item_id + ',' + i.name + ',' + (i.media ? i.media->uri + (i.media->favorite ? "*" : "") : "");
    };
    std::string k = q.queue_id + '|' + std::to_string(q.current_index) + (q.shuffle ? "s" : "") +
                    std::to_string(static_cast<int>(q.repeat)) + '|' + (q.current ? item(*q.current) : "");
    for (const auto& i : q.items) k += '|' + item(i);
    return k;
}

// What a list screen draws of each item; equal = a refreshed list needs no rebuild.
bool same_items(const std::vector<core::MediaItem>& a, const std::vector<core::MediaItem>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const auto &x = a[i], &y = b[i];
        if (x.uri != y.uri || x.name != y.name || x.favorite != y.favorite || x.editable != y.editable ||
            x.duration_s != y.duration_s || x.image.has_value() != y.image.has_value() ||
            (x.image && x.image->path != y.image->path) || kit::subtitle(x) != kit::subtitle(y))
            return false;
    }
    return true;
}

// The clock moved (from the server or the local 1 Hz tick): progress only, never a rebuild.
void show_elapsed() {
    auto& s = shell();
    screen(s.current).refresh(Topic::Progress);
    bool dragging = s.progress && lv_obj_has_state(s.progress, LV_STATE_PRESSED);  // the finger owns it
    if (s.progress && !dragging) lv_slider_set_value(s.progress, static_cast<int32_t>(s.state.elapsed_s), LV_ANIM_ON);
    if (s.elapsed) lv_label_set_text(s.elapsed, duration(s.state.elapsed_s).c_str());
}

void tick_progress(lv_timer_t*) {
    auto& s = shell();
    tick_ambient();
    if (s.state.pending && !s.state.pending_active()) {
        // Settled, or never confirmed (the server refused it): show the real queue again.
        s.state.pending.reset();
        follow_now_playing();
    }
    if (s.state.pending && !s.state.confirmed_at_ms) return;  // don't run the clock before the song has started
    if (!s.state.playing()) return;
    ++s.state.elapsed_s;
    show_elapsed();
}

}  // namespace

// ---- State

const core::PlayerState* State::selected() const {
    if (!players) return nullptr;
    for (const auto& p : players->players)
        if (p.player_id == players->selected_id) return &p;
    return nullptr;
}

bool State::pending_active() const {
    if (!pending) return false;
    return confirmed_at_ms ? lv_tick_elaps(confirmed_at_ms) < kSettleMs : lv_tick_elaps(pending_at_ms) < kPendingMs;
}

bool State::is_pending(const core::MediaItem& m) const {
    if (!pending) return false;
    if (pending_is_context) return !m.uri.empty() && m.uri != pending_old_uri;  // any new song: the album started
    auto same = [&m](const core::MediaItem& p) {
        if (p.uri == m.uri) return true;
        for (const auto& r : m.mappings)
            if ((r.provider_instance == p.provider || r.provider_domain == p.provider) && r.item_id == p.item_id) return true;
        return false;
    };
    if (same(*pending)) return true;
    for (const auto& alt : pending->alternatives)
        if (same(alt)) return true;
    return false;
}

std::optional<core::MediaItem> State::now_playing() const {
    if (pending_active()) {
        if (!pending_is_context) return pending;
        if (!confirmed_at_ms) return std::nullopt;  // album/playlist still loading: not the old song
    }
    // A stopped speaker: MA keeps its last item as "current" (often an old radio station); show nothing.
    if (const core::PlayerState* p = selected(); p && p->state == core::PlaybackState::Idle) return std::nullopt;
    if (queue && queue->current && queue->current->media) return queue->current->media;
    if (queue && queue->current_index >= 0 && static_cast<size_t>(queue->current_index) < queue->items.size() &&
        queue->items[queue->current_index].media)
        return queue->items[queue->current_index].media;
    return std::nullopt;
}

bool State::playing() const {
    if (pending_active()) return true;
    const core::PlayerState* p = selected();
    return p && p->state == core::PlaybackState::Playing;
}

std::string browse_key(app::cmd::BrowseKind kind, const std::string& of_uri) {
    return std::to_string(static_cast<int>(kind)) + "|" + of_uri;
}

const app::BrowseView* State::list(app::cmd::BrowseKind kind, const std::string& of_uri) const {
    auto it = lists.find(browse_key(kind, of_uri));
    return it == lists.end() ? nullptr : it->second.get();
}

State& state() { return shell().state; }
void send(app::Command command) { shell().send(std::move(command)); }

// ---- Navigation

void open(ScreenId id) {
    auto& s = shell();
    bool is_tab = id == ScreenId::Home || id == ScreenId::Search || id == ScreenId::Library ||
                  id == ScreenId::Queue || id == ScreenId::Settings;
    if (is_tab) s.stack.clear();  // the rail starts a fresh history
    else if (s.current != id) {
        s.stack.push_back(s.current);
        if (s.stack.size() > 8) s.stack.erase(s.stack.begin());
    }
    show(id);
}

void back() {
    auto& s = shell();
    if (s.stack.empty()) return show(screen(s.current).tab());
    ScreenId prev = s.stack.back();
    s.stack.pop_back();
    show(prev);
}

std::string back_label() {
    auto& s = shell();
    return s.stack.empty() ? screen(screen(s.current).tab()).title() : screen(s.stack.back()).title();
}

void set_detail_item(const core::MediaItem& item) {
    shell().detail = item;
    shell().dirty[static_cast<size_t>(ScreenId::Detail)] |= bit(Topic::All);  // another item: build it anew
}
SettingsPage settings_page() { return shell().page; }

void open_settings_page(SettingsPage page) {
    if (shell().page != page) shell().dirty[static_cast<size_t>(ScreenId::Settings)] |= bit(Topic::All);
    shell().page = page;
    open(ScreenId::Settings);
}

std::string clock_text(int minutes) {
    char buf[8];
    snprintf(buf, sizeof buf, "%02d:%02d", (minutes / 60) % 24, minutes % 60);
    return buf;
}

// ---- Grouped rows (Settings, setup): a titled card on `surface`, rows split by hairlines.


lv_obj_t* group(lv_obj_t* parent, const std::string& title) {
    lv_obj_t* g = kit::column(parent, 10);
    lv_obj_set_width(g, lv_pct(100));
    if (!title.empty()) {
        lv_obj_t* t = kit::overline(g, title, theme::text3());
        lv_obj_set_style_pad_left(t, kRowPad, 0);
    }
    lv_obj_t* c = kit::column(g, 0);
    lv_obj_set_width(c, lv_pct(100));
    lv_obj_set_style_pad_hor(c, kRowPad, 0);
    lv_obj_set_style_radius(c, theme::r_card(), 0);
    lv_obj_set_style_bg_color(c, theme::surface(), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    return c;
}

// Grey text under a group, aligned with the row text.
void footnote(lv_obj_t* card, const std::string& s) {
    lv_obj_t* t = kit::text(lv_obj_get_parent(card), s, theme::label(), theme::text3(), true);
    lv_obj_set_width(t, lv_pct(100));
    lv_obj_set_style_pad_hor(t, kRowPad, 0);
}

// A row in a group; rows after the first get a hairline on top.
lv_obj_t* line(lv_obj_t* card, int32_t height) {
    bool first = lv_obj_get_child_count(card) == 0;
    lv_obj_t* r = kit::row(card, 16);
    lv_obj_set_width(r, lv_pct(100));
    lv_obj_set_height(r, height > 0 ? height : LV_SIZE_CONTENT);  // 0 = as tall as its content (preview tiles)
    lv_obj_set_style_pad_ver(r, 4, 0);  // controls (56 px hit areas) fit inside the 64 px row
    if (!first) {
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, theme::hairline(), 0);
    }
    return r;
}

lv_obj_t* grow_text(lv_obj_t* r, const std::string& s, const std::string& sub) {
    lv_obj_t* col = kit::column(r, 2);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_width(col, 1);
    kit::text(col, s, theme::meta(), theme::text());
    if (!sub.empty()) kit::text(col, sub, theme::label(), theme::text2());
    return col;
}

void value_row(lv_obj_t* card, const std::string& label, const std::string& value, lv_color_t colour) {
    lv_obj_t* r = line(card);
    grow_text(r, label);
    lv_obj_t* v = kit::text(r, value, theme::meta(), colour);
    lv_obj_set_style_max_width(v, 360, 0);
}

void toggle_row(lv_obj_t* card, const std::string& label, const std::string& sub, bool on, std::function<void(bool)> changed) {
    lv_obj_t* r = line(card, sub.empty() ? 64 : 72);
    grow_text(r, label, sub);
    kit::toggle(r, on, std::move(changed));
}

// Whole row is the button (text in the accent, or warning for destructive ones).
void action_row(lv_obj_t* card, const char* glyph, const std::string& label, kit::Action action, bool danger) {
    lv_obj_t* r = line(card);
    lv_obj_set_style_bg_color(r, theme::elevated(), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_color_t c = danger ? theme::warning() : theme::accent();
    if (glyph) kit::icon(r, glyph, 22, c);
    kit::text(r, label, theme::meta(), c);
    kit::on_click(r, std::move(action));
}

lv_obj_t* card(lv_obj_t* parent, const std::string& title) {
    lv_obj_t* c = kit::column(parent, 12);
    lv_obj_set_width(c, lv_pct(100));
    lv_obj_set_style_pad_hor(c, 12, 0);
    lv_obj_set_style_pad_ver(c, 16, 0);
    lv_obj_set_style_pad_row(c, 2, 0);
    lv_obj_set_style_radius(c, theme::r_card(), 0);
    lv_obj_set_style_bg_color(c, theme::surface(), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    if (!title.empty()) {
        lv_obj_t* t = kit::overline(c, title, theme::text2());
        lv_obj_set_style_pad_left(t, 12, 0);
        lv_obj_set_style_pad_bottom(t, 6, 0);
    }
    return c;
}

lv_obj_t* nav_row(lv_obj_t* parent, const char* glyph, const std::string& title, const std::string& sub, kit::Action action,
                  bool chevron) {
    lv_obj_t* r = kit::row(parent, 16);
    lv_obj_set_size(r, lv_pct(100), sub.empty() ? 60 : 68);
    lv_obj_set_style_pad_hor(r, 12, 0);
    lv_obj_set_style_radius(r, theme::r_control(), 0);
    lv_obj_set_style_bg_color(r, theme::elevated(), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_STATE_PRESSED);
    if (glyph) kit::icon(r, glyph, 26, theme::text2());
    lv_obj_t* col = kit::column(r, 2);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_width(col, 1);
    kit::text(col, title, theme::meta(), theme::text());
    if (!sub.empty()) kit::text(col, sub, theme::label(), theme::text2());
    if (chevron) kit::icon(r, icon::chevron_right, 22, theme::text3());
    kit::on_click(r, std::move(action));
    return r;
}

lv_obj_t* banner(lv_obj_t* parent, const std::string& title, const std::string& body) {
    lv_obj_t* b = kit::row(parent, 20);
    lv_obj_set_width(b, lv_pct(100));
    lv_obj_set_style_pad_all(b, 20, 0);
    lv_obj_set_style_radius(b, theme::r_card(), 0);
    // A warning tint of the page, in either theme (was a fixed dark brown, wrong in light mode).
    lv_obj_set_style_bg_color(b, lv_color_mix(theme::warning(), theme::bg(), 28), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_mix(theme::warning(), theme::bg(), 90), 0);
    kit::icon(b, icon::warning, 32, theme::warning());
    lv_obj_t* col = kit::column(b, 4);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_width(col, 1);
    kit::text(col, title, theme::body(), theme::text());
    kit::text(col, body, theme::meta(), theme::text2(), true);
    return b;
}

namespace {

// What the sleep screen shows of the music: equal keys = nothing to redraw.
std::string ambient_key() {
    const State& st = shell().state;
    auto item = st.now_playing();
    const core::PlayerState* p = st.selected();
    return item && st.playing() ? item->uri + '|' + item->name + '|' + kit::subtitle(*item) + '|' + (p ? p->name : "") : "-";
}

void build_ambient_now_playing() {
    auto& s = shell();
    if (!s.ambient_np) return;
    lv_obj_clean(s.ambient_np);
    s.ambient_np_key = ambient_key();
    auto item = s.state.now_playing();
    if (!item || !s.state.playing()) return;
    bool night = s.state.panel && s.state.panel->night_now;
    lv_color_t fg = night ? lv_color_hex(0x8F8F8F) : lv_color_white();
    lv_color_t fg2 = night ? lv_color_hex(0x6E6E6E) : lv_color_hex(0xA3A3A3);
    // No cover at night: a bright cover in a dark room glares.
    if (!night) kit::art(s.ambient_np, *item, 120, theme::r_art(), lv_color_black());
    lv_obj_t* col = kit::column(s.ambient_np, 6);
    lv_obj_set_width(col, 300);
    lv_obj_t* who = kit::row(col, 8);
    kit::equalizer(who, fg2, !night);
    const core::PlayerState* pl = s.state.selected();
    kit::text(who, pl ? pl->name : "", theme::label(), fg2);
    kit::text(col, item->name, theme::h2(), fg);
    kit::text(col, kit::subtitle(*item), theme::meta(), fg2);
}

// The song (or the speaker's state) changed: the player bar and the sleep screen follow.
void follow_now_playing() {
    auto& s = shell();
    if (bar_key() != s.bar_key) refresh_bar();
    if (s.ambient_np && ambient_key() != s.ambient_np_key) build_ambient_now_playing();
}

}  // namespace

void show_ambient() {
    auto& s = shell();
    if (s.ambient) return;
    kit::close_sheets();
    const app::PanelView* p = s.state.panel.get();
    bool clock = !p || p->display.clock_when_dimmed;
    bool night = p && p->night_now;
    lv_obj_t* a = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(a);
    lv_obj_set_size(a, theme::kScreenW, theme::kScreenH);
    lv_obj_set_style_bg_color(a, lv_color_black(), 0);  // always black: it's the sleep screen, in both themes
    lv_obj_set_style_bg_opa(a, LV_OPA_COVER, 0);
    lv_obj_add_flag(a, LV_OBJ_FLAG_CLICKABLE);  // swallows the waking tap
    s.ambient = a;
    s.ambient_clock = nullptr;
    // Fixed dark-theme colours (the panel may be in light mode); dimmer at night.
    lv_color_t fg = night ? lv_color_hex(0x8F8F8F) : lv_color_white();
    lv_color_t fg2 = night ? lv_color_hex(0x6E6E6E) : lv_color_hex(0xA3A3A3);

    if (clock) {
        // Bottom-left: the time, the date under it.
        std::time_t t = std::time(nullptr);
        std::tm* lt = std::localtime(&t);
        lv_obj_t* left = kit::column(a, 14);
        lv_obj_align(left, LV_ALIGN_BOTTOM_LEFT, 72, -64);
        s.ambient_clock = kit::text(left, clock_text(lt->tm_hour * 60 + lt->tm_min), theme::clock(), fg);
        lv_obj_set_style_text_letter_space(s.ambient_clock, -4, 0);
        std::string date = std::string(tr(static_cast<i18n::Str>(static_cast<int>(i18n::Str::day_0) + lt->tm_wday))) + " " +
                           std::to_string(lt->tm_mday) + " " +
                           tr(static_cast<i18n::Str>(static_cast<int>(i18n::Str::month_1) + lt->tm_mon));
        lv_obj_t* d = kit::text(left, date, theme::h2(), fg2);
        lv_obj_set_style_pad_left(d, 8, 0);

        // Bottom-right: what's playing; it follows the song while the panel sleeps.
        s.ambient_np = kit::row(a, 20);
        lv_obj_align(s.ambient_np, LV_ALIGN_BOTTOM_RIGHT, -72, -80);
        build_ambient_now_playing();
    }
    lv_obj_t* hint = kit::text(a, tr(i18n::Str::ambient_tap), theme::label(), lv_color_hex(0x4A4A4A));
    lv_obj_align(hint, LV_ALIGN_TOP_RIGHT, -40, 32);
    send(app::cmd::SetDimmed{true});
    // Any touch wakes it (a swipe or a held finger too, not only a clean tap); the overlay takes
    // that touch, so nothing underneath is pressed.
    lv_obj_add_event_cb(a, [](lv_event_t*) {
        auto& sh = shell();
        if (!sh.ambient) return;
        lv_obj_delete_async(sh.ambient);
        sh.ambient = nullptr;
        sh.ambient_clock = nullptr;
        sh.ambient_np = nullptr;
        lv_display_trigger_activity(nullptr);
        send(app::cmd::SetDimmed{false});
    }, LV_EVENT_PRESSED, nullptr);
}
const core::MediaItem& detail_item() { return shell().detail; }

void open_detail(const core::MediaItem& item) {
    set_detail_item(item);
    if (shell().current == ScreenId::Detail) return show(ScreenId::Detail);  // detail → detail: rebind
    open(ScreenId::Detail);
}

bool State::favourite(const core::MediaItem& m) const {
    auto it = favourite_override.find(m.uri);
    return it == favourite_override.end() ? m.favorite : it->second;
}

void set_favourite(const core::MediaItem& item, bool on) {
    shell().state.favourite_override[item.uri] = on;
    send(app::cmd::SetFavourite{item, on});
    for (auto& d : shell().dirty) d |= bit(Topic::All);  // the heart shows on other screens too
    kit::later([] {
        shell().dirty[static_cast<size_t>(shell().current)] = 0;
        screen(shell().current).refresh(Topic::All);  // repaint the heart
    });
}

void dislike(const core::MediaItem& item) {
    auto now = shell().state.now_playing();
    send(app::cmd::Dislike{item});
    if (now && now->uri == item.uri) send(app::cmd::Next{});
}

void play(const core::MediaItem& item, const std::optional<core::MediaItem>& context, bool radio) {
    // Songs and stations show in the player bar at once; albums and playlists wait for the queue
    // (the bar would otherwise show the album's name as if it were a song).
    auto& s = shell();
    auto old = s.state.now_playing();
    s.state.pending = item;
    // Albums, playlists, artists, podcasts: a list starts, its first item not yet known.
    s.state.pending_is_context = item.type == core::MediaType::Album || item.type == core::MediaType::Playlist ||
                                 item.type == core::MediaType::Artist || item.type == core::MediaType::Podcast;
    s.state.pending_old_uri = old ? old->uri : "";
    s.state.pending_at_ms = lv_tick_get();
    s.state.confirmed_at_ms = 0;
    s.state.elapsed_s = 0;
    refresh_bar();
    send(app::cmd::Play{item, context, radio});
}

std::string songs(size_t count) {
    return i18n::tr(count == 1 ? i18n::Str::count_song : i18n::Str::count_songs, std::to_string(count));
}

void open_item(const core::MediaItem& item) {
    if (item.type == core::MediaType::Track || item.type == core::MediaType::Radio || item.type == core::MediaType::Episode)
        play(item);
    else open_detail(item);
}

lv_obj_t* speaker_chip(lv_obj_t* parent) {
    const core::PlayerState* p = state().selected();
    return kit::chip(parent, icon::speaker, p ? p->name : tr(i18n::Str::speaker_none), false, [] { open_speakers(); });
}

// ---- Entry points

void start(Send send_fn) {
    auto& s = shell();
    s.send = std::move(send_fn);
    s.base = lv_screen_active();
    lv_obj_remove_style_all(s.base);
    lv_obj_set_style_bg_color(s.base, theme::bg(), 0);
    lv_obj_set_style_bg_opa(s.base, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s.base, LV_OBJ_FLAG_SCROLLABLE);
    s.screens.push_back(make_home());
    s.screens.push_back(make_search());
    s.screens.push_back(make_library());
    s.screens.push_back(make_queue());
    s.screens.push_back(make_settings());
    s.screens.push_back(make_now_playing());
    s.screens.push_back(make_detail());
    s.screens.push_back(make_setup());
    s.screens.push_back(make_boot());
    build_all();
    lv_timer_create(tick_progress, 1000, nullptr);
    show(ScreenId::Boot);  // until connected (or the setup flow takes over)
}

void apply(app::Update update) {
    auto& s = shell();
    Topic topic = Topic::All;
    if (auto* c = std::get_if<app::ConnectionView>(&update)) {
        bool came_up = c->state == backend::Connection::Connected && s.state.connection.state != backend::Connection::Connected;
        s.state.connection = *c;
        topic = Topic::Connection;
        if (came_up) {
            s.state.ever_connected = true;
            ++s.state.connected_epoch;
            if (s.current == ScreenId::Boot) {
                mark_hidden(Topic::Connection);  // Home may have been built offline
                return open(ScreenId::Home);
            }
            screen(s.current).on_open();  // (re)connected: reload what the screen shows
        }
    } else if (auto* sv = std::get_if<std::shared_ptr<const app::SetupView>>(&update)) {
        s.state.setup = *sv;
        bool setting_up = (*sv)->step != app::SetupStep::Finished;
        mark_hidden(Topic::Setup);  // a Setup screen built before (signed out again) must catch up
        if (setting_up && s.current != ScreenId::Setup) return show(ScreenId::Setup);
        if (!setting_up && s.current == ScreenId::Setup) return open(s.state.connected() ? ScreenId::Home : ScreenId::Boot);
        topic = Topic::Setup;
    } else if (auto* pv = std::get_if<std::shared_ptr<const app::PanelView>>(&update)) {
        bool restyle = !(theme::appearance() == (*pv)->appearance);
        s.state.panel = *pv;
        if (restyle) {  // dark/light, accent or rounding changed: rebuild everything in the new look
            theme::apply((*pv)->appearance);
            build_all();
            show(s.current);
        }
        if (!(*pv)->server_address.empty()) art::set_base("http://" + (*pv)->server_address);
        apply_diagnostics();
        // Status arrives every 30 s (uptime, Wi-Fi). Only Settings and the start-up screen show it;
        // rebuilding any other screen would cancel a tap in progress for nothing.
        if (s.current != ScreenId::Settings && s.current != ScreenId::Boot) return mark_hidden(Topic::Panel);
        topic = Topic::Panel;
    } else if (auto* p = std::get_if<std::shared_ptr<const app::PlayersView>>(&update)) {
        std::string sig = signature(**p);
        bool same = s.state.players && sig == s.players_sig;
        s.state.players = *p;
        s.players_sig = std::move(sig);
        if (same) return;  // MA repeats player_updated (elapsed time, other fields we don't show)
        topic = Topic::Players;
    } else if (auto* q = std::get_if<std::shared_ptr<const core::QueueState>>(&update)) {
        std::string sig = signature(**q);
        bool same = s.state.queue && sig == s.queue_sig;
        s.state.queue = *q;
        s.queue_sig = std::move(sig);
        bool stale = false;
        if (s.state.pending_active()) {
            const auto& cur = (*q)->current;
            bool now_tapped = cur && cur->media && s.state.is_pending(*cur->media);
            if (now_tapped && !s.state.confirmed_at_ms) s.state.confirmed_at_ms = lv_tick_get() | 1;  // the tap took
            stale = !now_tapped;  // still the old song: its time is not the new song's
        }
        if (!stale) s.state.elapsed_s = (*q)->elapsed_s;
        if (same) return show_elapsed();  // only the time moved: no rebuild (it reset scroll and re-faded every cover)
        topic = Topic::Queue;
    } else if (auto* t = std::get_if<app::QueueTime>(&update)) {
        if (!s.state.queue || s.state.queue->queue_id != t->queue_id) return;
        s.state.elapsed_s = t->elapsed_s;
        return show_elapsed();
    } else if (auto* st = std::get_if<app::SleepTimerView>(&update)) {
        s.state.sleep_minutes = st->minutes_left;
        topic = Topic::Sleep;
    } else if (auto* rs = std::get_if<app::RecentSearches>(&update)) {
        s.state.recent_searches = rs->entries;
        topic = Topic::Search;
    } else if (auto* lv = std::get_if<std::shared_ptr<const app::LyricsView>>(&update)) {
        s.state.lyrics = *lv;
        // Only Now Playing shows them, and it asks again when opened: nothing to mark elsewhere.
        if (s.current == ScreenId::NowPlaying) screen(s.current).refresh(Topic::Lyrics);
        return;
    } else if (auto* uv = std::get_if<app::UpdateView>(&update)) {
        s.state.update = *uv;
        topic = Topic::Update;
    } else if (auto* sv = std::get_if<std::shared_ptr<const core::SearchView>>(&update)) {
        s.state.search = *sv;
        topic = Topic::Search;
    } else if (auto* pl = std::get_if<std::shared_ptr<const app::PlaylistsView>>(&update)) {
        bool same = s.state.playlists && same_items(s.state.playlists->playlists, (*pl)->playlists);
        s.state.playlists = *pl;
        if (same) return;  // reloaded on every Library visit: unchanged = nothing to rebuild
        topic = Topic::Playlists;
    } else if (auto* b = std::get_if<std::shared_ptr<const app::BrowseView>>(&update)) {
        std::string key = browse_key((*b)->kind, (*b)->of_uri);
        auto& kept = s.state.lists[key];
        // A reopened list shows what it had at once; the refresh replaces it when it arrives (or not, if it fails).
        bool keep = kept && !kept->items.empty() && (*b)->items.empty() && ((*b)->loading || (*b)->failed);
        if (keep) return;
        // A refresh that brings the same list changes nothing on screen: no rebuild.
        bool same = kept && !kept->loading && !(*b)->loading && kept->failed == (*b)->failed && same_items(kept->items, (*b)->items);
        kept = *b;
        if (!(*b)->of_uri.empty()) {  // bounded: every album opened would otherwise stay in memory
            s.detail_keys.erase(std::remove(s.detail_keys.begin(), s.detail_keys.end(), key), s.detail_keys.end());
            s.detail_keys.push_back(key);
            while (s.detail_keys.size() > kKeptDetailLists) {
                s.state.lists.erase(s.detail_keys.front());
                s.detail_keys.pop_front();
            }
        }
        if (same) return;
        topic = Topic::Browse;
    } else if (auto* t = std::get_if<app::Toast>(&update)) {
        auto action = t->action;
        kit::toast(t->text, t->action_label, action ? kit::Action([action] { send(*action); }) : kit::Action(), t->error);
        return;
    } else if (auto* f = std::get_if<app::FavouriteFailed>(&update)) {
        s.state.favourite_override.erase(f->uri);
        topic = Topic::All;  // the heart shows on several screens
    } else if (std::holds_alternative<app::LanguageChanged>(update)) {
        build_all();  // every label is re-created in the new language
        show(s.current);
        return;
    }
    if (topic == Topic::All) {
        for (auto& d : s.dirty) d |= bit(Topic::All);
        s.dirty[static_cast<size_t>(s.current)] = 0;
    } else {
        mark_hidden(topic);
    }
    lv_obj_t* root = s.roots[static_cast<size_t>(s.current)];
    int32_t y = lv_obj_get_scroll_y(root);
    screen(s.current).refresh(topic);
    if (y > 0) {  // a rebuild must not jump the page back to the top
        lv_obj_update_layout(root);
        lv_obj_scroll_to_y(root, y, LV_ANIM_OFF);
    }
    // The sidebar shows only the playlists; the bar only what bar_key() covers. Rebuilding them for
    // every speaker or queue update cost a full bar (cover included) several times a minute.
    if (topic == Topic::Playlists) build_sidebar();
    if (topic == Topic::Queue || topic == Topic::Players) follow_now_playing();
}

}  // namespace ui
