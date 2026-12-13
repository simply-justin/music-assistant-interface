// Playlists: the library list (Home shelf + "Add to playlist" picker), add, create, remove, delete.
#include "backend/ma_commands.hpp"
#include "core/repeat_guard.hpp"
#include "features/features.hpp"

namespace app {
namespace {

constexpr int kPage = 200;            // playlists per request
constexpr size_t kMaxPlaylists = 2000;  // a longer list is cut off

class Playlists : public Feature {
public:
    explicit Playlists(Context& ctx) : ctx_(ctx) {}

    void on_connected() override { load(); }

    void on_event(const backend::Event& ev) override {
        // A playlist was created, renamed or deleted elsewhere: refresh the list.
        if (ev.name == "media_item_added" || ev.name == "media_item_updated" || ev.name == "media_item_deleted") {
            const cJSON* type = cJSON_GetObjectItemCaseSensitive(ev.data.get(), "media_type");
            if (cJSON_IsString(type) && std::string(type->valuestring) == "playlist") load();
        }
    }

    void on_command(const Command& c) override {
        if (std::holds_alternative<cmd::LoadPlaylists>(c)) {
            load();
        } else if (auto* a = std::get_if<cmd::AddToPlaylist>(&c)) {
            if (!guard_.allow("pl|" + a->playlist.item_id + "|" + a->item.uri, ctx_.now_ms)) return;
            auto playlist = a->playlist;
            ctx_.send(ma::cmd::playlist_add_tracks(playlist.item_id, {a->item.uri}), [this, playlist](backend::Response&&) {
                ctx_.toast(i18n::tr(i18n::Str::toast_added_to_playlist, playlist.name));
                ctx_.dispatch(cmd::Browse{cmd::BrowseKind::PlaylistTracks, playlist});  // refresh an open detail
            });
        } else if (auto* n = std::get_if<cmd::CreatePlaylist>(&c)) {
            create(*n);
        } else if (auto* r = std::get_if<cmd::RemoveFromPlaylist>(&c)) {
            // Positions shift with every removal, and the list on screen only catches up after the
            // refresh: one at a time, or a second quick × would hit the song below the one tapped.
            if (removing_) return;
            removing_ = true;
            auto playlist = r->playlist;
            ctx_.backend.request(ma::cmd::playlist_remove_tracks(playlist.item_id, {r->position}),
                                 [this, playlist](backend::Response&& res) {
                if (!res.ok) {
                    removing_ = false;
                    ctx_.publish(Toast{i18n::tr(error_text(res.error_code, res.details)), std::nullopt, {}, true});
                    return;
                }
                ctx_.backend.request(ma::cmd::playlist_tracks(playlist), [this, playlist](backend::Response&& list) {
                    removing_ = false;
                    if (!list.ok) return;
                    auto view = std::make_shared<BrowseView>();
                    view->kind = cmd::BrowseKind::PlaylistTracks;
                    view->of_uri = playlist.uri;
                    view->loading = false;
                    view->items = ma::parse::media_items(list.result.get());
                    ctx_.publish(std::shared_ptr<const BrowseView>(view));
                });
            });
        } else if (auto* d = std::get_if<cmd::DeletePlaylist>(&c)) {
            ctx_.send(ma::cmd::playlist_delete(d->playlist.item_id), [this](backend::Response&&) {
                ctx_.toast(i18n::tr(i18n::Str::toast_playlist_deleted));
                load();
            });
        }
    }

private:
    // Page by page, published once complete (a half list would reorder under the finger).
    void load() {
        auto list = std::make_shared<std::vector<core::MediaItem>>();
        fetch(list, ++load_gen_);
    }
    void fetch(std::shared_ptr<std::vector<core::MediaItem>> list, uint32_t gen) {
        ctx_.send(ma::cmd::library_items(core::MediaType::Playlist, false, kPage, static_cast<int>(list->size()), "last_played_desc"),
                  [this, list, gen](backend::Response&& r) {
                      if (gen != load_gen_) return;  // a newer load started
                      auto page = ma::parse::media_items(r.result.get());
                      list->insert(list->end(), std::make_move_iterator(page.begin()), std::make_move_iterator(page.end()));
                      if (page.size() == static_cast<size_t>(kPage) && list->size() < kMaxPlaylists) return fetch(list, gen);
                      view_.playlists = std::move(*list);
                      ctx_.publish(std::make_shared<const PlaylistsView>(view_));
                  });
    }

    void create(const cmd::CreatePlaylist& n) {
        auto first = n.first_item;
        std::string name = n.name;
        ctx_.send(ma::cmd::playlist_create(name), [this, first, name](backend::Response&& r) {
            core::MediaItem created = ma::parse::media_item(r.result.get());
            ctx_.toast(i18n::tr(i18n::Str::toast_playlist_created, name));
            if (first && !created.item_id.empty()) ctx_.send(ma::cmd::playlist_add_tracks(created.item_id, {first->uri}));
            load();
        });
    }

    Context& ctx_;
    PlaylistsView view_;
    core::RepeatGuard guard_;
    bool removing_ = false;  // a removal and its refresh are in flight
    uint32_t load_gen_ = 0;
};

}  // namespace

std::unique_ptr<Feature> make_playlists(Context& ctx) { return std::make_unique<Playlists>(ctx); }

}  // namespace app
