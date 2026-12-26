// Now Playing (direction A): art-coloured page, big cover + title on the left, "Up next" or the
// lyrics on the right. Transport, progress and volume live in the player bar below, so they are not repeated.
#include "../shell.hpp"
#include "../text.hpp"

namespace ui {
namespace {

class NowPlaying : public Screen {
public:
    void build(lv_obj_t* root) override {
        root_ = root;
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(root, theme::bg(), 0);
    }

    void refresh(Topic t) override {
        if (t == Topic::Progress) return follow_lyrics();
        if (t == Topic::Lyrics) return build_right();
        if (t == Topic::Search || t == Topic::Browse || t == Topic::Setup || t == Topic::Update) return;
        // Speaker updates (any speaker's volume, state…) matter here only through the selected one's
        // stream title (radio) and the song itself: skip the rest, a rebuild re-tints the whole page.
        if (t == Topic::Players && players_key() == shown_key_) return;
        rebuild();
    }

    bool full_screen() const override { return true; }
    ScreenId tab() const override { return ScreenId::Home; }
    std::string title() const override { return tr(i18n::Str::np_title); }

private:
    static void sleep_sheet() {
        kit::close_sheets();
        lv_obj_t* s = kit::sheet(560);
        kit::text(s, tr(i18n::Str::sleep_title), theme::h2(), theme::text());
        lv_obj_t* opts = kit::row(s, 12);
        lv_obj_set_width(opts, lv_pct(100));
        lv_obj_set_flex_flow(opts, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_row(opts, 12, 0);
        int now = state().sleep_minutes;
        kit::chip(opts, nullptr, tr(i18n::Str::sleep_off), now == 0, [] {
            send(app::cmd::SetSleepTimer{0});
            kit::close_sheets();
        });
        for (int m : {15, 30, 45, 60, 90}) {
            kit::chip(opts, nullptr, i18n::tr(i18n::Str::sleep_minutes, std::to_string(m)), false, [m] {
                send(app::cmd::SetSleepTimer{m});
                kit::close_sheets();
            });
        }
    }

    static std::string players_key() {
        auto item = state().now_playing();
        const core::PlayerState* p = state().selected();
        return (item ? item->uri : "") + '|' + (p ? p->player_id + '|' + p->media_title + '|' + p->media_artist : "");
    }

    void rebuild() {
        shown_key_ = players_key();
        lv_obj_clean(root_);
        right_ = nullptr;
        lyric_labels_.clear();
        auto item = state().now_playing();
        const core::PlayerState* p = state().selected();

        lv_obj_t* header = kit::row(root_, 12);
        lv_obj_set_size(header, lv_pct(100), 80);
        lv_obj_set_style_pad_hor(header, 44, 0);  // the 32 px glyphs line up with the cover and the list edge
        kit::icon_button(header, icon::chevron_down, [] { back(); }, 56, 32);
        kit::spacer(header);
        // Speaker, shuffle, repeat and volume live in the player bar below: no second copy up here.
        int sleep = state().sleep_minutes;
        if (sleep > 0) kit::text(header, i18n::tr(i18n::Str::sleep_active, std::to_string(sleep)), theme::meta(), theme::text2());
        kit::icon_button(header, icon::moon, [] { sleep_sheet(); }, 56, 28, false, sleep > 0 ? theme::accent() : theme::text());
        if (item && item->type == core::MediaType::Track) {
            kit::icon_button(header, icon::lyrics, [this] {
                g_lyrics = !g_lyrics;
                kit::later([this] { rebuild(); });  // later: rebuild deletes this button mid-click
            }, 56, 28, g_lyrics, g_lyrics ? theme::accent() : theme::text());  // outlined while on: the neutral accent is white too
        }
        if (item) {
            auto it = *item;
            kit::icon_button(header, icon::more, [it] { open_track_menu(it); }, 56, 28);
        }

        if (!item) {
            lv_obj_set_style_bg_color(root_, theme::bg(), 0);
            lv_obj_t* empty = kit::column(root_, 12);
            lv_obj_set_style_pad_all(empty, 80, 0);
            kit::text(empty, tr(i18n::Str::home_nothing_playing), theme::h1(), theme::text());
            kit::text(empty, tr(i18n::Str::home_pick_favourite), theme::lead(), theme::text2());
            return;
        }
        lv_color_t tint = theme::art_tint(theme::art_colour(item->uri.c_str()));
        lv_obj_set_style_bg_color(root_, tint, 0);
        bool radio = item->type == core::MediaType::Radio;

        const auto* q = state().queue.get();
        if (q && q->current && !q->current->available) {
            lv_obj_t* wrap = kit::row(root_);
            lv_obj_set_width(wrap, lv_pct(100));
            lv_obj_set_style_pad_hor(wrap, 56, 0);
            lv_obj_t* b = banner(wrap, tr(i18n::Str::np_error_title),
                                 i18n::tr(i18n::Str::np_error_body, kit::provider_name(item->badge_provider())));
            kit::button(b, kit::Button::Secondary, icon::next, tr(i18n::Str::np_skip), [] { send(app::cmd::Next{}); });
        }

        lv_obj_t* body = kit::row(root_, 56);
        lv_obj_set_width(body, lv_pct(100));
        lv_obj_set_flex_grow(body, 1);
        lv_obj_set_style_pad_hor(body, 56, 0);
        lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

        // Left: cover + what it is. The background follows the real artwork once decoded.
        lv_obj_t* left = kit::column(body, 16);
        lv_obj_set_width(left, kArt);
        lv_obj_t* root = root_;
        kit::art(left, *item, kArt, theme::r_art(), tint, [root](uint32_t avg) {
            lv_obj_set_style_bg_color(root, theme::art_tint(lv_color_hex(avg)), 0);
        });
        lv_obj_t* titles = kit::row(left, 12);
        lv_obj_set_width(titles, lv_pct(100));
        lv_obj_t* col = kit::column(titles, 4);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_width(col, 1);
        if (radio) kit::tag(col, tr(i18n::Str::np_live), theme::text());
        kit::text(col, item->name, theme::h2(), theme::text());
        std::string sub = radio && p && !p->media_title.empty() ? p->media_title + " · " + p->media_artist : kit::subtitle(*item);
        kit::text(col, sub, theme::meta(), theme::text2());
        auto it = *item;
        if (it.type == core::MediaType::Track)
            kit::icon_button(titles, icon::dislike, [it] { dislike(it); }, 56, 28, false, theme::text());
        bool fav = state().favourite(it);
        kit::icon_button(titles, fav ? icon::heart_filled : icon::heart, [it, fav] { set_favourite(it, !fav); }, 56, 28, false,
                         theme::text());

        // Right: up next, or the lyrics.
        right_ = kit::column(body, 4);
        lv_obj_set_flex_grow(right_, 1);
        lv_obj_set_width(right_, 1);
        lv_obj_set_height(right_, kArt + 80);
        build_right();
    }

    // The right column on its own: the lyrics toggle and their arrival rebuild only this.
    void build_right() {
        if (!right_) return;
        lv_obj_clean(right_);
        lyric_labels_.clear();
        lyric_line_ = -1;
        auto item = state().now_playing();
        if (!item) return;
        const auto* q = state().queue.get();
        bool radio = item->type == core::MediaType::Radio;
        lv_obj_t* right = right_;
        bool lyrics = g_lyrics && item->type == core::MediaType::Track;
        lv_obj_t* head = kit::row(right, 12);
        lv_obj_set_width(head, lv_pct(100));
        lv_obj_set_style_margin_bottom(head, 8, 0);
        i18n::Str heading = lyrics ? i18n::Str::np_lyrics : radio ? i18n::Str::np_live_radio : i18n::Str::np_up_next;
        lv_obj_t* ht = kit::text(head, tr(heading), theme::h2(), theme::text());
        lv_obj_set_flex_grow(ht, 1);
        lv_obj_set_style_pad_left(ht, kRowInset, 0);  // in line with the row content below, not the row edge
        if (lyrics) return build_lyrics(*item);
        if (radio) {
            kit::text(right, tr(i18n::Str::np_radio_hint), theme::meta(), theme::text2(), true);
            return;
        }
        // The current song first (highlighted, equalizer), then what comes next.
        kit::RowOptions cur;
        cur.playing = true;
        kit::media_row(right, *item, cur);
        size_t first = q && q->current_index >= 0 ? static_cast<size_t>(q->current_index) + 1 : 0;
        size_t shown = 0;
        for (size_t i = first; q && i < q->items.size() && shown < 7; ++i, ++shown) {
            const core::QueueItem& qi = q->items[i];
            core::MediaItem m = qi.media ? *qi.media : core::MediaItem{};
            if (!qi.media) m.name = qi.name;
            int index = static_cast<int>(i);
            kit::RowOptions o;
            o.on_tap = [index] { send(app::cmd::PlayQueueIndex{index}); };
            kit::media_row(right, m, o);
        }
        if (!shown) kit::text(right, tr(i18n::Str::queue_empty), theme::meta(), theme::text2(), true);
    }

    void build_lyrics(const core::MediaItem& item) {
        const app::LyricsView* v = state().lyrics.get();
        if (!v || v->uri != item.uri) {
            send(app::cmd::LoadLyrics{item});  // the answer arrives as Topic::Lyrics
            v = nullptr;
        }
        auto note = [this](i18n::Str s) {
            lv_obj_t* l = kit::text(right_, tr(s), theme::lead(), theme::text2(), true);
            lv_obj_set_width(l, lv_pct(100));
            lv_obj_set_style_pad_left(l, kRowInset, 0);
        };
        if (!v || v->loading) return note(i18n::Str::lyrics_loading);
        if (v->failed) return note(i18n::Str::lyrics_failed);
        if (v->lyrics.lines.empty()) return note(i18n::Str::lyrics_none);
        lv_obj_t* scroll = kit::column(right_, 14);
        lv_obj_set_width(scroll, lv_pct(100));
        lv_obj_set_flex_grow(scroll, 1);
        lv_obj_add_flag(scroll, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
        lv_obj_set_style_pad_hor(scroll, kRowInset, 0);
        lv_obj_set_style_pad_bottom(scroll, 200, 0);  // the last lines can still scroll up to the middle
        bool synced = v->lyrics.synced;
        for (const auto& line : v->lyrics.lines) {
            lv_obj_t* l = kit::text(scroll, line.text.empty() ? " " : line.text, theme::h2(), synced ? theme::text2() : theme::text(), true);
            lv_obj_set_width(l, lv_pct(100));
            if (synced) lyric_labels_.push_back(l);
        }
        lyrics_ = state().lyrics;
        follow_lyrics();
    }

    // Synced lyrics: the line being sung lights up and scrolls to the upper third.
    // shortcut: follows the 1 Hz clock, so a line can light up to a second late; interpolate if that shows.
    void follow_lyrics() {
        if (lyric_labels_.empty() || !lyrics_) return;
        int i = core::lyric_line_at(lyrics_->lyrics, state().elapsed_s * 1000);
        if (i == lyric_line_) return;
        if (lyric_line_ >= 0 && lyric_line_ < static_cast<int>(lyric_labels_.size()))
            lv_obj_set_style_text_color(lyric_labels_[static_cast<size_t>(lyric_line_)], theme::text2(), 0);
        lyric_line_ = i;
        if (i < 0 || i >= static_cast<int>(lyric_labels_.size())) return;
        lv_obj_t* l = lyric_labels_[static_cast<size_t>(i)];
        lv_obj_set_style_text_color(l, theme::text(), 0);
        lv_obj_t* scroll = lv_obj_get_parent(l);
        lv_obj_update_layout(scroll);
        int32_t target = lv_obj_get_y(l) - lv_obj_get_height(scroll) / 3;
        lv_obj_scroll_to_y(scroll, target < 0 ? 0 : target, theme::motion() ? LV_ANIM_ON : LV_ANIM_OFF);
    }

    // 512: the size the artwork proxy delivers, and the tallest cover that leaves room for the
    // title above the player bar (704 − 80 header − 112 title and padding).
    static constexpr int32_t kArt = 512;
    static constexpr int32_t kRowInset = 8;  // media_row's own horizontal padding
    lv_obj_t* root_ = nullptr;
    lv_obj_t* right_ = nullptr;  // "Up next" / lyrics column
    std::string shown_key_;  // players_key() at the last rebuild
    std::shared_ptr<const app::LyricsView> lyrics_;  // what lyric_labels_ show
    std::vector<lv_obj_t*> lyric_labels_;            // one per synced line
    int lyric_line_ = -1;                            // the lit one
    static inline bool g_lyrics = false;             // lyrics instead of "Up next", kept while the panel runs
};

}  // namespace

std::unique_ptr<Screen> make_now_playing() { return std::make_unique<NowPlaying>(); }

}  // namespace ui
