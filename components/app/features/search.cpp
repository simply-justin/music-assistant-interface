// Unified search: wires core::SearchSession to the backend.
#include <algorithm>
#include <cstdio>

#include "app/log.hpp"
#include "backend/ma_commands.hpp"
#include "core/search.hpp"
#include "core/text.hpp"
#include "features/features.hpp"

namespace app {
namespace {

constexpr size_t kMaxRecent = 10;
constexpr size_t kMaxStored = 3800;  // bytes of JSON in one NVS string

class Search : public Feature {
public:
    explicit Search(Context& ctx) : ctx_(ctx), session_(ctx.prefs) {
        load();
        ctx_.publish(RecentSearches{recent_});
    }

    void on_command(const Command& c) override {
        if (auto* s = std::get_if<cmd::Search>(&c)) {
            if (session_.set_query(s->text, ctx_.now_ms)) publish();
        } else if (std::holds_alternative<cmd::SearchMore>(c)) {
            session_.more(ctx_.now_ms);
        } else if (auto* r = std::get_if<cmd::SaveRecentSearch>(&c)) {
            remember(r->text);
        } else if (auto* i = std::get_if<cmd::SaveRecentItem>(&c)) {
            RecentSearch e;
            e.item = slim(i->item);
            add(std::move(e));
        } else if (auto* rm = std::get_if<cmd::RemoveRecentSearch>(&c)) {
            recent_.erase(std::remove_if(recent_.begin(), recent_.end(), [&](const RecentSearch& e) { return e.key() == rm->key; }),
                          recent_.end());
            save();
        } else if (std::holds_alternative<cmd::ClearRecentSearches>(c)) {
            recent_.clear();
            save();
        } else if (std::holds_alternative<cmd::SetSourceOrder>(c)) {
            session_.set_prefs(ctx_.prefs);  // the panel feature already updated ctx_.prefs
        }
    }

    void on_connected() override { session_.retry(ctx_.now_ms); }

    void tick() override {
        auto poll = session_.poll(ctx_.now_ms);
        for (const auto& req : poll.requests) {
            auto gen = req.generation;
            auto stage = req.stage;
            // Not ctx_.send: a failed search shows in the results, not as a toast.
            ctx_.backend.request(ma::cmd::search(req.query, stage, req.limit), [this, gen, stage](backend::Response&& r) {
                if (!r.ok) log::printf("search %s failed: %s %s\n",
                    stage == core::SearchStage::Library ? "library" : "full", r.error_code.c_str(), r.details.c_str());
                bool changed = r.ok ? session_.on_result(gen, stage, ma::parse::search_result(r.result.get()), {}, ctx_.now_ms)
                                    : session_.on_error(gen, stage);
                if (changed) publish();
            });
        }
        if (poll.view_changed) publish();
    }

private:
    void remember(std::string text) {
        while (!text.empty() && text.back() == ' ') text.pop_back();
        while (!text.empty() && text.front() == ' ') text.erase(0, 1);
        for (auto& ch : text)
            if (ch == '\n') ch = ' ';
        if (text.empty()) return;
        RecentSearch e;
        e.query = text;
        add(std::move(e));
    }

    // Newest first; the same item (by uri) or the same words (ignoring case and accents) only once.
    void add(RecentSearch e) {
        auto same = [&](const RecentSearch& o) {
            if (e.item || o.item) return e.item && o.item && e.item->uri == o.item->uri;
            return core::normalize(o.query) == core::normalize(e.query);
        };
        recent_.erase(std::remove_if(recent_.begin(), recent_.end(), same), recent_.end());
        recent_.insert(recent_.begin(), std::move(e));
        if (recent_.size() > kMaxRecent) recent_.resize(kMaxRecent);
        save();
    }

    // What the row needs to show and to play or open it again; dedupe's alternatives and the
    // provider mappings stay out of the settings.
    static core::MediaItem slim(core::MediaItem m) {
        m.alternatives.clear();
        m.mappings.clear();
        m.isrc.clear();
        return m;
    }

    // Stored as JSON in the "recent_searches" setting (NVS strings hold up to ~4000 bytes: the
    // oldest entries go if it gets longer). An older panel stored plain lines of typed searches.
    void save() {
        std::string json;
        while (true) {
            json = to_json();
            if (json.size() <= kMaxStored || recent_.empty()) break;
            recent_.pop_back();
        }
        ctx_.settings.set("recent_searches", json);
        ctx_.publish(RecentSearches{recent_});
    }

    void load() {
        std::string saved = ctx_.settings.get("recent_searches");
        if (saved.empty()) return;
        if (saved[0] != '[') {  // the old format: newline-separated searches, newest first
            for (size_t at = 0; at < saved.size();) {
                size_t end = saved.find('\n', at);
                if (end == std::string::npos) end = saved.size();
                if (end > at) recent_.push_back(RecentSearch{saved.substr(at, end - at), std::nullopt});
                at = end + 1;
            }
            return;
        }
        backend::Json root(cJSON_Parse(saved.c_str()));
        const cJSON* e;
        cJSON_ArrayForEach(e, root.get()) {
            RecentSearch r;
            if (const cJSON* q = cJSON_GetObjectItemCaseSensitive(e, "q"); cJSON_IsString(q)) r.query = q->valuestring;
            else if (const cJSON* it = cJSON_GetObjectItemCaseSensitive(e, "item"); cJSON_IsObject(it)) r.item = item_from(it);
            else continue;
            if (r.item && r.item->uri.empty()) continue;
            recent_.push_back(std::move(r));
            if (recent_.size() >= kMaxRecent) break;
        }
    }

    std::string to_json() const {
        backend::Json root(cJSON_CreateArray());
        for (const auto& r : recent_) {
            cJSON* e = cJSON_CreateObject();
            if (r.item) cJSON_AddItemToObject(e, "item", item_to(*r.item));
            else cJSON_AddStringToObject(e, "q", r.query.c_str());
            cJSON_AddItemToArray(root.get(), e);
        }
        char* text = cJSON_PrintUnformatted(root.get());
        std::string out = text ? text : "[]";
        cJSON_free(text);
        return out;
    }

    static cJSON* ref_to(const core::ItemRef& r) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", r.item_id.c_str());
        cJSON_AddStringToObject(o, "p", r.provider.c_str());
        cJSON_AddStringToObject(o, "n", r.name.c_str());
        cJSON_AddStringToObject(o, "u", r.uri.c_str());
        return o;
    }
    static core::ItemRef ref_from(const cJSON* o) {
        return {backend::json_str(o, "id"), backend::json_str(o, "p"), backend::json_str(o, "n"), backend::json_str(o, "u")};
    }

    static cJSON* item_to(const core::MediaItem& m) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "t", static_cast<int>(m.type));
        cJSON_AddStringToObject(o, "id", m.item_id.c_str());
        cJSON_AddStringToObject(o, "p", m.provider.c_str());
        cJSON_AddStringToObject(o, "n", m.name.c_str());
        if (!m.version.empty()) cJSON_AddStringToObject(o, "v", m.version.c_str());
        cJSON_AddStringToObject(o, "u", m.uri.c_str());
        if (m.duration_s) cJSON_AddNumberToObject(o, "d", m.duration_s);
        if (m.image) {
            cJSON* img = cJSON_CreateObject();
            cJSON_AddStringToObject(img, "path", m.image->path.c_str());
            cJSON_AddStringToObject(img, "p", m.image->provider.c_str());
            if (!m.image->proxy_id.empty()) cJSON_AddStringToObject(img, "proxy", m.image->proxy_id.c_str());
            cJSON_AddBoolToObject(img, "remote", m.image->remotely_accessible);
            cJSON_AddItemToObject(o, "img", img);
        }
        if (!m.artists.empty()) {
            cJSON* a = cJSON_CreateArray();
            for (const auto& r : m.artists) cJSON_AddItemToArray(a, ref_to(r));
            cJSON_AddItemToObject(o, "a", a);
        }
        if (m.album) cJSON_AddItemToObject(o, "al", ref_to(*m.album));
        return o;
    }

    static core::MediaItem item_from(const cJSON* o) {
        core::MediaItem m;
        int t = static_cast<int>(backend::json_num(o, "t"));
        m.type = t >= 0 && t <= static_cast<int>(core::MediaType::Unknown) ? static_cast<core::MediaType>(t) : core::MediaType::Unknown;
        m.item_id = backend::json_str(o, "id");
        m.provider = backend::json_str(o, "p");
        m.name = backend::json_str(o, "n");
        m.version = backend::json_str(o, "v");
        m.uri = backend::json_str(o, "u");
        m.duration_s = static_cast<uint32_t>(backend::json_num(o, "d"));
        if (const cJSON* img = cJSON_GetObjectItemCaseSensitive(o, "img"); cJSON_IsObject(img)) {
            core::Image i;
            i.path = backend::json_str(img, "path");
            i.provider = backend::json_str(img, "p");
            i.proxy_id = backend::json_str(img, "proxy");
            i.remotely_accessible = backend::json_bool(img, "remote");
            m.image = i;
        }
        const cJSON* a;
        cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(o, "a")) m.artists.push_back(ref_from(a));
        if (const cJSON* al = cJSON_GetObjectItemCaseSensitive(o, "al"); cJSON_IsObject(al)) m.album = ref_from(al);
        return m;
    }

    void publish() { ctx_.publish(std::make_shared<const core::SearchView>(session_.view())); }

    Context& ctx_;
    core::SearchSession session_;
    std::vector<RecentSearch> recent_;
};

}  // namespace

std::unique_ptr<Feature> make_search(Context& ctx) { return std::make_unique<Search>(ctx); }

}  // namespace app
