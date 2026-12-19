idf_component_register(
    SRCS "app.cpp" "log.cpp" "features.cpp"
         "features/players.cpp" "features/playback.cpp" "features/queue.cpp"
         "features/search.cpp" "features/favourites.cpp" "features/preferences.cpp"
         "features/playlists.cpp" "features/browse.cpp" "features/setup.cpp" "features/panel.cpp" "features/update.cpp" "features/lyrics.cpp"
    INCLUDE_DIRS "include" "."
    REQUIRES core backend i18n)
