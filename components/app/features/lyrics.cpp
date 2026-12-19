// The lyrics of a song, from Music Assistant's lyrics providers (LRCLIB, Genius...). The server
// wants the whole track object, so this asks for the track first and hands it back.
#include "backend/ma_commands.hpp"
#include "features/features.hpp"

namespace app {
namespace {

class Lyrics : public Feature {
public:
    explicit Lyrics(Context& ctx) : ctx_(ctx) {}

    void on_command(const Command& c) override {
        auto* l = std::get_if<cmd::LoadLyrics>(&c);
        if (!l) return;
        // The same song again (Now Playing reopened): the answer we have, unless it failed.
        if (view_ && view_->uri == l->item.uri && !view_->failed) return publish(*view_);
        LyricsView v;
        v.uri = l->item.uri;
        publish(v);
        std::string uri = v.uri;
        // No error toast: a missing text is shown in place, it is not something the user did wrong.
        ctx_.backend.request(ma::cmd::item_by_uri(uri), [this, uri](backend::Response&& r) {
            if (!current(uri)) return;
            if (!r.ok || !cJSON_IsObject(r.result.get())) return fail(uri);
            ctx_.backend.request(ma::cmd::track_lyrics(r.result.get()), [this, uri](backend::Response&& r2) {
                if (!current(uri)) return;
                if (!r2.ok) return fail(uri);
                LyricsView done;
                done.uri = uri;
                done.loading = false;
                done.lyrics = ma::parse::lyrics(r2.result.get());
                publish(done);
            });
        });
    }

private:
    bool current(const std::string& uri) const { return view_ && view_->uri == uri; }
    void fail(const std::string& uri) {
        LyricsView v;
        v.uri = uri;
        v.loading = false;
        v.failed = true;
        publish(v);
    }
    void publish(const LyricsView& v) {
        view_ = std::make_shared<const LyricsView>(v);
        ctx_.publish(view_);
    }

    Context& ctx_;
    std::shared_ptr<const LyricsView> view_;  // the last one sent
};

}  // namespace

std::unique_ptr<Feature> make_lyrics(Context& ctx) { return std::make_unique<Lyrics>(ctx); }

}  // namespace app
