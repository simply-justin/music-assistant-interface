// Starting up: the panel's mark (three bars, moving while it works), what it is doing now, and the
// three steps Wi-Fi → Music Assistant → speaker. No hint after a while: after 20 s core shows the
// recovery screens instead (features/setup.cpp).
#include "../shell.hpp"

namespace ui {
namespace {

constexpr int32_t kBarH = 56;

void set_height(void* obj, int32_t h) { lv_obj_set_height(static_cast<lv_obj_t*>(obj), h); }

class Boot : public Screen {
public:
    void build(lv_obj_t* root) override {
        lv_obj_set_style_pad_all(root, 0, 0);
        lv_obj_set_style_pad_row(root, 0, 0);
        lv_obj_set_flex_align(root, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);

        // The mark, built once so its bars keep moving through refreshes.
        lv_obj_t* mark = kit::row(root, 7);
        lv_obj_set_height(mark, kBarH);
        lv_obj_set_flex_align(mark, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        lv_obj_set_style_margin_bottom(mark, 28, 0);
        const int32_t rest[] = {30, kBarH, 42};
        const uint32_t period[] = {900, 1000, 1200};
        for (int i = 0; i < 3; ++i) {
            lv_obj_t* b = lv_obj_create(mark);
            lv_obj_remove_style_all(b);
            lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(b, 12, rest[i]);
            lv_obj_set_style_radius(b, 2, 0);
            lv_obj_set_style_bg_color(b, theme::text(), 0);
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
            if (!theme::motion()) continue;
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, b);
            lv_anim_set_exec_cb(&a, set_height);
            lv_anim_set_values(&a, kBarH * 2 / 5, kBarH);
            lv_anim_set_duration(&a, period[i] / 2);
            lv_anim_set_playback_duration(&a, period[i] / 2);
            lv_anim_set_delay(&a, static_cast<uint32_t>(i) * 300);
            lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
            lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
            lv_anim_start(&a);
        }

        content_ = kit::column(root, 8);
        lv_obj_set_flex_align(content_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        version_ = kit::text(root, "", theme::label(), theme::text3());
        lv_obj_add_flag(version_, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_align(version_, LV_ALIGN_BOTTOM_MID, 0, -32);
    }

    void refresh(Topic t) override {
        if (t == Topic::Progress) return;
        lv_obj_clean(content_);
        const auto* p = state().panel.get();
        const auto& c = state().connection;
        bool wifi = p && p->wifi.connected;
        bool server = state().connected();
        const core::PlayerState* pl = state().selected();

        std::string now = !wifi     ? tr(i18n::Str::boot_wifi)
                        : !server   ? tr(i18n::Str::boot_server)
                        : pl        ? std::string(tr(i18n::Str::boot_restoring)) + " " + pl->name
                                    : std::string(tr(i18n::Str::boot_restoring));
        kit::text(content_, now, theme::h1(), theme::text());
        std::string sub = p && p->just_updated ? i18n::tr(i18n::Str::boot_updated, p->system.firmware)
                                               : std::string(tr(i18n::Str::boot_body));
        kit::text(content_, sub, theme::lead(), theme::text2());

        lv_obj_t* steps = kit::column(content_, 0);
        lv_obj_set_width(steps, 420);
        lv_obj_set_style_margin_top(steps, 36, 0);
        lv_obj_set_style_border_side(steps, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(steps, 1, 0);
        lv_obj_set_style_border_color(steps, theme::hairline(), 0);
        int at = !wifi ? 0 : !server ? 1 : 2;  // the step in progress
        step(steps, 0, at, tr(i18n::Str::page_wifi), p ? p->wifi.ssid : "");
        step(steps, 1, at, tr(i18n::Str::settings_server), p ? p->server_address : "");
        step(steps, 2, at, tr(i18n::Str::setup_step_speaker), pl ? pl->name : "");
        if (c.state == backend::Connection::AuthFailed) {
            lv_obj_t* e = kit::text(content_, tr(i18n::Str::conn_auth_failed), theme::body(), theme::warning());
            lv_obj_set_style_margin_top(e, 16, 0);
        }
        lv_label_set_text(version_, p ? p->system.firmware.c_str() : "");
    }

    bool full_screen() const override { return true; }
    bool player_bar() const override { return false; }
    ScreenId tab() const override { return ScreenId::Home; }
    std::string title() const override { return tr(i18n::Str::boot_title); }

private:
    // One step: a check when done, a spinner while in progress, a dim dot before; detail on the right.
    void step(lv_obj_t* parent, int index, int at, const std::string& label, const std::string& detail) {
        lv_obj_t* r = kit::row(parent, 14);
        lv_obj_set_size(r, lv_pct(100), 52);
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, theme::hairline(), 0);
        lv_obj_t* mark = lv_obj_create(r);
        lv_obj_remove_style_all(mark);
        lv_obj_remove_flag(mark, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(mark, 22, 22);
        if (index < at) {
            lv_obj_center(kit::icon(mark, icon::check, 22, theme::text()));
        } else if (index == at) {
            lv_obj_t* spin = lv_spinner_create(mark);
            lv_obj_set_size(spin, 18, 18);
            lv_obj_center(spin);
            lv_obj_set_style_arc_width(spin, 2, LV_PART_MAIN);
            lv_obj_set_style_arc_width(spin, 2, LV_PART_INDICATOR);
            lv_obj_set_style_arc_color(spin, theme::elevated(), LV_PART_MAIN);
            lv_obj_set_style_arc_color(spin, theme::text(), LV_PART_INDICATOR);
        } else {
            lv_obj_t* dot = lv_obj_create(mark);
            lv_obj_remove_style_all(dot);
            lv_obj_set_size(dot, 10, 10);
            lv_obj_center(dot);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_border_width(dot, 2, 0);
            lv_obj_set_style_border_color(dot, theme::border(), 0);
        }
        kit::text(r, label, theme::body(), index <= at ? theme::text() : theme::text3());
        kit::spacer(r);
        if (!detail.empty()) {
            lv_obj_t* d = kit::text(r, detail, theme::meta(), theme::text3());
            lv_label_set_long_mode(d, LV_LABEL_LONG_DOT);
            lv_obj_set_style_max_width(d, 220, 0);
        }
    }

    lv_obj_t* content_ = nullptr;
    lv_obj_t* version_ = nullptr;
};

}  // namespace

std::unique_ptr<Screen> make_boot() { return std::make_unique<Boot>(); }

}  // namespace ui
