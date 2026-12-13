#include "app/log.hpp"
#include "app/app.hpp"

#include <cstdio>
#include <cstdlib>

#include <sstream>

namespace app {

// What a failed command means to the person who tapped, from Music Assistant's error codes
// (music_assistant_models/errors.py) and, for provider errors it wraps, the details text.
i18n::Str error_text(const std::string& code, const std::string& details) {
    using S = i18n::Str;
    if (details.find("asked to wait") != std::string::npos || details.find("rate limit") != std::string::npos)
        return S::err_busy;
    int c = std::atoi(code.c_str());
    switch (c) {
        case 16: case 17: case 24: case 25: return S::err_busy;
        case 2: case 13: case 14: return S::err_unavailable;
        case 10: case 11: return S::err_speaker;
        case 6: case 20: case 21: case 23: return S::err_sign_in;
        case 1: return S::err_source_offline;
        case 18: case 22: return S::err_permission;
        default: return S::toast_command_failed;
    }
}

void Context::send(backend::Request req, std::function<void(backend::Response&&)> on_ok, std::function<void()> on_fail) {
    std::string command = req.command;
    std::string args;  // for the log: which item the server refused to play
    if (command == "player_queues/play_media" && req.args) {
        char* text = cJSON_PrintUnformatted(req.args.get());
        if (text) args = text;
        cJSON_free(text);
    }
    backend.request(std::move(req), [this, command, args, on_ok = std::move(on_ok), on_fail = std::move(on_fail)](backend::Response&& r) {
        if (!r.ok) {
            // The toast is generic; the log says what the server answered (serial log on the panel).
            log::printf("command %s failed: %s %s %s\n", command.c_str(), r.error_code.c_str(), r.details.c_str(),
                        args.c_str());
            if (r.error_code != "disconnected")
                publish(Toast{i18n::tr(error_text(r.error_code, r.details)), std::nullopt, {}, true});
            if (on_fail) on_fail();
            return;  // disconnects are shown by the connection banner instead
        }
        if (on_ok) on_ok(std::move(r));
    });
}

App::App(backend::Backend& backend, Settings& settings, Platform& platform, std::function<void(Update)> publish)
    : ctx_{backend, settings, platform, std::move(publish), {}, 0, {}, {}, false, {}} {
    ctx_.dispatch = [this](Command c) { handle(c); };
}

void App::start() {
    i18n::Lang lang;
    if (i18n::language_from_code(ctx_.settings.get("lang", "en"), lang)) i18n::set_language(lang);

    std::stringstream order(ctx_.settings.get("source_order", ""));  // "spotify,ytmusic"
    for (std::string p; std::getline(order, p, ',');)
        if (!p.empty()) ctx_.prefs.provider_order.push_back(p);

    features_ = make_features(ctx_);
    ctx_.backend.set_listener({
        [this](backend::Event&& ev) {
            for (auto& f : features_) f->on_event(ev);
        },
        [this](backend::Connection c, const backend::ServerInfo& info) {
            // Remember the first server we trusted; ma::Session refuses a different one later.
            if (c == backend::Connection::Connected && !info.server_id.empty() && ctx_.settings.get("server_id").empty())
                ctx_.settings.set("server_id", info.server_id);
            ctx_.publish(ConnectionView{c, info});  // the UI reloads its lists when this says Connected
            for (auto& f : features_) f->on_connection(c);
            if (c == backend::Connection::Connected)
                for (auto& f : features_) f->on_connected();
        },
    });
    // Saved server (empty until first-time setup has run).
    std::string url = ctx_.settings.get("server_url");
    if (!url.empty()) ctx_.backend.configure(url, ctx_.settings.get("token"));
    ctx_.backend.start();
}

void App::handle(const Command& command) {
    for (auto& f : features_) f->on_command(command);
}

void App::tick(uint32_t now_ms) {
    ctx_.now_ms = now_ms;
    ctx_.backend.tick(now_ms);
    for (auto& f : features_) f->tick();
}

}  // namespace app
