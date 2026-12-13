# Firmware audit — 2026-12-13

This sweep covers the portable core, application features, simulator UI, the connected server's command schema, the ESP32-P4 build, and the attached display's startup logs. Passing these checks does not prove that every provider or speaker works: external services and particular unavailable tracks still need live reproduction.

## Fixed in this change

- **Search responses during typing:** an old request could complete during the next query's debounce interval, merge its results into the new query, and cache them under the wrong words. Query changes now invalidate old responses immediately, including when all request slots are occupied.
- **Search errors cached as empty success:** when full search failed before library search finished, the later library reply could replace the error with “no results” and cache it. Failed searches now retain the error/incomplete state and are not cached.
- **Paused-player playback race:** stop and play were sent without waiting for stop to finish. Playback now waits for the stop acknowledgement and checks that the selected queue has not changed.
- **Speaker-switch race:** the previous queue remained active while resolving a newly selected speaker. Old queue state is cleared immediately, and stale resolution responses are ignored.
- **Host request timeouts:** the simulator/CLI backend never advanced the protocol timeout clock. It now does, matching device behavior rather than waiting forever for lost responses.
- **Search diagnostics:** failed search requests now log the stage, server error code and details, without logging credentials.
- **Source badges:** bundled provider logos replace letter badges for Spotify, YouTube Music, TuneIn, Radio Browser, Tidal, Qobuz, Deezer, Apple Music and local files. Other sources use a generic icon; the library has its own icon. No network download is required.

- **Spotify rate limit (second sweep):** search waits 700 ms after the last key instead of 250 ms, and a one-letter query searches only the library. Both reduce Music Assistant's calls to Spotify.
- **Favourite heart out of sync:** when the server refuses a favourite change, the heart returns to its previous state.
- **Update check:** versions are compared by number (`v1.2.10` > `v1.2.9`); an older release or a build made after a release is no longer offered as an update.
- **Search after reconnect:** a search that failed or was cut off by a disconnect runs again when the panel reconnects.
- **Failed lists:** Library tabs and album/artist/playlist pages show "Couldn't load this" with a Try again button instead of "Nothing here yet".

- **New in the third round:** clear error messages from Music Assistant's error codes (busy/rate-limited, unavailable, speaker not responding, sign in again, service offline, no permission); unavailable items dimmed with an explanation on tap; "Show more results" in search; playlist overview paged (up to 2,000); podcasts (library tab, search, episode list) and audiobooks (library tab, search, play/resume); 15 more source logos; Settings → Logs; the player bar no longer flashes the previous song after a new selection.

Regression tests cover stale search replies, failure ordering/cache behavior, stop acknowledgement ordering, and playback during speaker switching.

## Feature limits and remaining issues

| Area | Current behavior / limitation | Suggested next improvement |
| --- | --- | --- |
| Spotify user profiles | Neither Spotify's public search nor Music Assistant 2.10.16 can find or open a Spotify user (no command or browse path). | Needs a Music Assistant change first (e.g. a Spotify browse path for a user's public playlists); then the panel can offer it. |
| Playlist reordering | Music Assistant 2.10.16 has no command to move a song within a playlist. | Revisit when the server adds one. |
| Search depth | 25 per type while typing; "Show more results" in a filtered view asks for 100. Whether more exist is guessed from the list length. | Use a server total if one becomes available. |
| Large collections | Library lists and queues stop at 5,000 items, playlists at 2,000; artist detail shows at most 24 albums. | Incremental loading while scrolling. |
| Audiobooks | Played as one item; Music Assistant resumes the position. Chapters and progress are not shown. | Chapter list and progress bar. |
| Podcasts | Episodes play one at a time; the panel shows no played/resume state. | Mark played episodes, "continue" row. |
| Switching speakers | Playback taps during queue resolution are safely ignored. | Show a brief loading state. |
| Logs | Panel log only (last 200 lines, lost on restart); lines over 127 characters are cut. Not the Music Assistant server log. | Optional server log view via `logging/get`, if memory allows. |

## Live verification and remaining diagnosis

The existing host `server.env` credentials were rejected by Music Assistant 2.10.16. A read-only test using the display’s saved connection authenticated successfully. The temporary settings copy was removed afterward.

- Global `Coldplay` search returned two library tracks and completed successfully.
- Direct Spotify-only searches for `Coldplay` and `Yellow` returned zero results in every category, without a command error.
- The Spotify provider reported available, advertised search support, and had no `last_error`.
- The ten recently played entries sampled were marked available (tracks and artists).
- The server's command schema matches the panel's search/playback command names and parameters.

This confirms that missing Spotify search results also occur outside the panel UI. It does not identify the provider's underlying failure: the server can catch provider failures/timeouts and still return a successful search response containing only library results. Its Spotify logs and the same query in Music Assistant's own UI are the next diagnostic step. Firmware alone cannot restore results that the server does not return.

No failed user-selected track or exact failed search was supplied during this sweep, so the intermittent playback error cannot yet be attributed to one of the fixed races. No speaker playback was triggered by the live read-only probes.

Upstream Spotify search types were checked against [SpotifyProvider](https://github.com/music-assistant/server/blob/2.10.16/music_assistant/providers/spotify/provider.py); provider-error handling was checked against [MusicController](https://github.com/music-assistant/server/blob/2.10.16/music_assistant/controllers/music/controller.py). Its user parameter in the global API selects the Music Assistant user executing a command; it does not search for Spotify listener profiles.

## Recommended feature order

1. Actionable error messages, unavailable-track handling, and retry controls.
2. Load more search results and playlists, with visible collection limits.
3. Search history improvements and direct music/playlist link entry.
4. Provider browsing, then podcast and audiobook screens with resume support.
5. Capability-aware playlist management and broader source-logo coverage.

## Root cause of missing Spotify results (from server logs, 2026-12-13)

Music Assistant logged `Search on provider Spotify failed: Not retrying, asked to wait 17061 seconds`: Spotify's Web API rate-limited the server for about 4.7 hours. The server swallows that error and returns library-only results, so the panel cannot tell it apart from "no matches".

The panel contributed: with a 250 ms debounce, touch typing (slower than 250 ms per key) fired a full provider search almost per letter. The debounce is now 700 ms. Server-side fix: give the Spotify provider your own Spotify developer Client ID in Music Assistant's provider settings, so it no longer shares the default app's quota.

Playback that resolves Spotify items through the Web API probably fails for the same reason while the block lasts; this is plausible but not confirmed, because no failed tap was captured.
