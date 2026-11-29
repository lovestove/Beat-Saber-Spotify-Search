#include <random>
#include <string>

#include "GlobalNamespace/LevelCollectionViewController.hpp"
#include "GlobalNamespace/SongPreviewPlayer.hpp"
#include "HMUI/CurvedCanvasSettings.hpp"
#include "UnityEngine/Resources.hpp"
#include "UnityEngine/Sprite.hpp"
#include "beatsaverplusplus/shared/BeatSaver.hpp"
#include "bsml/shared/BSML.hpp"
#include "bsml/shared/BSML/Components/Backgroundable.hpp"
#include "bsml/shared/BSML/Components/HotReloadFileWatcher.hpp"
#include "bsml/shared/Helpers/getters.hpp"
#include "song-details/shared/SongDetails.hpp"
#include "songcore/shared/SongCore.hpp"
#include "web-utils/shared/WebUtils.hpp"
#include <bsml/shared/BSML/Animations/AnimationStateUpdater.hpp>
#include <bsml/shared/BSML/Components/ButtonIconImage.hpp>

#include "assets.hpp"
#include "CustomSongFilter.hpp"
#include "HMUI/Touchable.hpp"
#include "Log.hpp"
#include "SpriteCache.hpp"
#include "UI/FlowCoordinators/SpotifySearchFlowCoordinator.hpp"
#include "UI/TableViewDataSources/CustomSongTableViewDataSource.hpp"
#include "UI/TableViewDataSources/DownloadHistoryTableViewDataSource.hpp"
#include "UI/TableViewDataSources/SpotifyPlaylistTableViewDataSource.hpp"
#include "UI/TableViewDataSources/SpotifyTrackTableViewDataSource.hpp"
#include "UI/ViewControllers/MainViewController.hpp"
#include "Utils.hpp"
#include "main.hpp"

DEFINE_TYPE(SpotifySearch::UI::ViewControllers, MainViewController);

using namespace SpotifySearch::UI::ViewControllers;

namespace SpotifySearch::Filter {

static std::string normalizeText(const std::string& text) {
    std::string normalized;
    normalized.reserve(text.size());
    bool previousWasSpace = true;

    for (std::size_t i = 0; i < text.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(text[i]);

        if (c < 0x80) {
            const bool isAsciiAlphaNumeric =
                (c >= 'a' && c <= 'z') ||
                (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9');

            if (isAsciiAlphaNumeric) {
                if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c + ('a' - 'A'));
                normalized.push_back(static_cast<char>(c));
                previousWasSpace = false;
            } else if (!previousWasSpace) {
                normalized.push_back(' ');
                previousWasSpace = true;
            }
            continue;
        }

        // Lowercase Cyrillic letters without depending on the device locale.
        if (c == 0xD0 && i + 1 < text.size()) {
            const unsigned char next = static_cast<unsigned char>(text[i + 1]);
            if (next >= 0x90 && next <= 0x9F) {
                normalized.push_back(static_cast<char>(0xD0));
                normalized.push_back(static_cast<char>(next + 0x20));
                ++i;
                previousWasSpace = false;
                continue;
            }
            if (next >= 0xA0 && next <= 0xAF) {
                normalized.push_back(static_cast<char>(0xD1));
                normalized.push_back(static_cast<char>(next - 0x20));
                ++i;
                previousWasSpace = false;
                continue;
            }
            if (next == 0x81) { // Ё -> ё
                normalized.push_back(static_cast<char>(0xD1));
                normalized.push_back(static_cast<char>(0x91));
                ++i;
                previousWasSpace = false;
                continue;
            }
        }

        // Keep UTF-8 letters intact (including CJK and other scripts).
        normalized.push_back(static_cast<char>(c));
        previousWasSpace = false;
    }

    if (!normalized.empty() && normalized.back() == ' ') {
        normalized.pop_back();
    }
    return normalized;
}

static std::vector<std::string> getWords(const std::string& text) {
    std::vector<std::string> words;
    const std::string normalized = normalizeText(text);

    for (auto&& word : std::views::split(normalized, ' ')) {
        if (!word.empty()) {
            words.emplace_back(word.begin(), word.end());
        }
    }
    return words;
}

static bool isMetadataNoise(const std::string& word) {
    static const std::vector<std::string> noiseWords = {
        "feat", "ft", "featuring", "official", "audio", "video",
        "lyrics", "lyric", "remaster", "remastered", "radio",
        "edit", "extended", "version", "instrumental"
    };
    return std::ranges::find(noiseWords, word) != noiseWords.end();
}

static std::vector<std::string> getMeaningfulWords(const std::string& text) {
    std::vector<std::string> words = getWords(text);
    std::erase_if(words, [](const std::string& word) {
        return isMetadataNoise(word);
    });
    return words;
}

static float tokenSimilarity(
    const std::vector<std::string>& left,
    const std::vector<std::string>& right
) {
    if (left.empty() || right.empty()) return 0.0f;

    std::vector<bool> matched(right.size(), false);
    std::size_t intersection = 0;

    for (const std::string& leftWord : left) {
        for (std::size_t i = 0; i < right.size(); ++i) {
            if (!matched[i] && leftWord == right[i]) {
                matched[i] = true;
                ++intersection;
                break;
            }
        }
    }

    return (2.0f * static_cast<float>(intersection)) /
           static_cast<float>(left.size() + right.size());
}

struct MatchScores {
    float title = 0.0f;
    float artist = 0.0f;
};

static MatchScores getMatchScores(const spotify::Track& track, const SongDetailsCache::Song& song) {
    MatchScores result;

    const std::string normalizedTrackTitle = normalizeText(track.name);
    const std::string normalizedSongTitle = normalizeText(song.songName());

    if (!normalizedTrackTitle.empty() && normalizedTrackTitle == normalizedSongTitle) {
        result.title = 1.0f;
    } else {
        result.title = tokenSimilarity(
            getMeaningfulWords(track.name),
            getMeaningfulWords(song.songName())
        );
    }

    const std::string normalizedSongArtist = normalizeText(song.songAuthorName());
    const std::vector<std::string> songArtistWords = getMeaningfulWords(song.songAuthorName());

    for (const spotify::Artist& artist : track.artists) {
        const std::string normalizedArtist = normalizeText(artist.name);
        if (!normalizedArtist.empty() && normalizedSongArtist.find(normalizedArtist) != std::string::npos) {
            result.artist = 1.0f;
            break;
        }

        result.artist = std::max(
            result.artist,
            tokenSimilarity(getMeaningfulWords(artist.name), songArtistWords)
        );
    }

    return result;
}

SongFilterFunction DEFAULT_SONG_FILTER_FUNCTION = [](const SongDetailsCache::Song* const song, const spotify::Track& track) {
    const MatchScores match = getMatchScores(track, *song);

    // Accept title variants, punctuation differences, featured artists and artist-only matches.
    return match.title >= 0.22f ||
           match.artist >= 0.66f ||
           (match.title >= 0.12f && match.artist >= 0.35f);
};

SongScoreFunction DEFAULT_SONG_SCORE_FUNCTION = [](const spotify::Track& track, const SongDetailsCache::Song& song) {
    const MatchScores match = getMatchScores(track, song);

    int score = static_cast<int>(match.title * 1800.0f + match.artist * 1600.0f);
    if (match.title >= 0.999f) {
        score += 5000;
    } else if (match.title >= 0.85f) {
        score += 900;
    }
    if (match.artist >= 0.95f) {
        score += 900;
    }

    // Community votes are only tie-breakers; they must not outrank a real title match.
    score += std::min(60, static_cast<int>(song.upvotes / 100));
    score -= std::min(60, static_cast<int>(song.downvotes / 100));

    return score;
};

} // namespace SpotifySearch::Filter

void MainViewController::DidActivate(const bool isFirstActivation, const bool addedToHierarchy, const bool screenSystemDisabling) {
    if (isFirstActivation) {
        BSML::parse_and_construct(IncludedAssets::MainViewController_bsml, this->get_transform(), this);

#if HOT_RELOAD
        fileWatcher->filePath = "/sdcard/MainViewController.bsml";
        fileWatcher->checkInterval = 1.0f;
#endif
    }

    SpotifySearch::Log.info("main activate, set return = false");
    SpotifySearch::returnToSpotifySearch = false;
}

void MainViewController::onTrackLoadError(const std::string& message) {
    spotifyTrackListLoadingIndicatorContainer_->get_gameObject()->set_active(false);
    spotifyListViewErrorContainer_->get_gameObject()->set_active(true);
    spotifyTrackListErrorMessageTextView_->set_text(message);
    spotifyTrackListView_->get_gameObject()->set_active(false);
    randomTrackButton_->get_gameObject()->set_active(false);
}

void MainViewController::resetListError() {
    spotifyTrackListLoadingIndicatorContainer_->get_gameObject()->set_active(true);
    spotifyListViewStatusContainer_->get_gameObject()->set_active(false);
    spotifyListViewErrorContainer_->get_gameObject()->set_active(false);
}

void MainViewController::reloadSpotifyTrackListView() {
    auto* spotifyTrackTableViewDataSource = gameObject->GetComponent<SpotifyTrackTableViewDataSource*>();
    resetListError();
    spotifyTrackListView_->get_gameObject()->set_active(true);
    randomTrackButton_->get_gameObject()->set_active(false);
    const std::string playlistId = selectedPlaylist_->id;
    isLoadingMoreSpotifyTracks_ = true;
    std::thread([this, spotifyTrackTableViewDataSource, playlistId]() {
        // Make sure the Spotify client is still valid
        if (!SpotifySearch::spotifyClient) {
            isLoadingMoreSpotifyTracks_ = false;
            return;
        }

        // Load tracks
        std::vector<spotify::PlaylistTrack> tracks;
        try {
            if (selectedPlaylist_->id == spotify::PLAYLIST_ID_LIKED_SONGS) {
                tracks = spotifyClient->getLikedSongs();
            } else {
                tracks = spotifyClient->getPlaylistTracks(selectedPlaylist_->id);
            }
        } catch (const std::exception& exception) {
            const std::string message = exception.what();
            SpotifySearch::Log.error("Failed loading tracks: {}", message);
            BSML::MainThreadScheduler::Schedule([this, message]() {
                onTrackLoadError(message);
            });
            isLoadingMoreSpotifyTracks_ = false;
            return;
        }
        BSML::MainThreadScheduler::Schedule([this, spotifyTrackTableViewDataSource, tracks, playlistId]() {
            // Check if we still have a playlist selected
            if (!selectedPlaylist_) {
                SpotifySearch::Log.warn("Ignoring track list update because the selected playlist is null!");
                isLoadingMoreSpotifyTracks_ = false;
                return;
            }

            // Check if we still have the same playlist selected
            if (selectedPlaylist_->id != playlistId) {
                SpotifySearch::Log.warn("Ignoring track list update because the selected playlist has changed! (requested = {} / current = {})", playlistId, selectedPlaylist_->id);
                isLoadingMoreSpotifyTracks_ = false;
                return;
            }

            spotifyTrackTableViewDataSource->tracks_ = tracks;
            if (spotifyTrackTableViewDataSource->tracks_.empty()) {
                spotifyListViewStatusContainer_->get_gameObject()->set_active(true);

                //spotifyTrackListView_->get_gameObject()->set_active(false);
                spotifyTrackListStatusTextView_->set_text("No tracks");
            }
            Utils::reloadDataKeepingPosition(spotifyTrackListView_->tableView);

            isLoadingMoreSpotifyTracks_ = false;
            spotifyTrackListLoadingIndicatorContainer_->get_gameObject()->set_active(false);

            if (!spotifyTrackTableViewDataSource->tracks_.empty()) {
                randomTrackButton_->get_gameObject()->set_active(true);
            }

            // Automatically select the first track
            if (!spotifyTrackTableViewDataSource->tracks_.empty()) {
                spotifyTrackListView_->tableView->SelectCellWithIdx(0, true);
            }
        });
    }).detach();
}

void MainViewController::PostParse() {

    Utils::setIconScale(playlistsMenuButton_, 1.5f);

    randomTrackButton_->get_gameObject()->set_active(false);

    if (isLoadingMoreSpotifyPlaylists_ || isLoadingMoreSpotifyTracks_) {
        spotifyTrackListLoadingIndicatorContainer_->get_gameObject()->set_active(true);
    } else {
        spotifyTrackListLoadingIndicatorContainer_->get_gameObject()->set_active(false);
    }

    // todo: if active error
    spotifyListViewErrorContainer_->get_gameObject()->set_active(false);
    spotifyListViewStatusContainer_->get_gameObject()->set_active(false);

    searchResultsListViewErrorContainer_->get_gameObject()->set_active(false);
    if (isSearchInProgress_) {
        searchResultsListLoadingIndicatorContainer_->get_gameObject()->set_active(true);
    } else {
        searchResultsListLoadingIndicatorContainer_->get_gameObject()->set_active(false);
    }

    // Set up the Spotify playlist list
    auto* spotifyPlaylistTableViewDataSource = gameObject->GetComponent<SpotifyPlaylistTableViewDataSource*>();
    if (!spotifyPlaylistTableViewDataSource) {
        spotifyPlaylistTableViewDataSource = gameObject->AddComponent<SpotifyPlaylistTableViewDataSource*>();
        reloadSpotifyPlaylistListView();
    }
    spotifyPlaylistListView_->tableView->SetDataSource(reinterpret_cast<HMUI::TableView::IDataSource*>(spotifyPlaylistTableViewDataSource), true);

    // Set up the Spotify track list
    auto* spotifyTrackTableViewDataSource = gameObject->GetComponent<SpotifyTrackTableViewDataSource*>();
    if (!spotifyTrackTableViewDataSource) {
        spotifyTrackTableViewDataSource = gameObject->AddComponent<SpotifyTrackTableViewDataSource*>();
        if (selectedPlaylist_) {
            reloadSpotifyTrackListView();
        }
    }
    spotifyTrackListView_->tableView->SetDataSource(reinterpret_cast<HMUI::TableView::IDataSource*>(spotifyTrackTableViewDataSource), true);

    // Set up the search results list
    auto* customSongTableViewDataSource = gameObject->GetComponent<CustomSongTableViewDataSource*>();
    if (!customSongTableViewDataSource) {
        customSongTableViewDataSource = gameObject->AddComponent<CustomSongTableViewDataSource*>();
    }
    searchResultsList_->tableView->SetDataSource(reinterpret_cast<HMUI::TableView::IDataSource*>(customSongTableViewDataSource), true);

    if (selectedPlaylist_) {
        // Set title
        spotifyColumnTitleTextView_->set_text(selectedPlaylist_->name);

        // Enable button
        playlistsMenuButton_->get_gameObject()->set_active(true);

        randomTrackButton_->get_gameObject()->set_active(true);

        // Set up the Spotify track list
        //spotifyTrackListView_->get_gameObject()->set_active(true);
        //spotifyPlaylistListView_->get_gameObject()->set_active(false);
    } else {
        // Set title
        spotifyColumnTitleTextView_->set_text("Select a Playlist");

        // Disable back button
        playlistsMenuButton_->get_gameObject()->set_active(false);

        // Set up the Spotify playlist list
        //spotifyTrackListView_->get_gameObject()->set_active(false);
        //spotifyPlaylistListView_->get_gameObject()->set_active(true);
    }

    // Set the icon
    static constexpr std::string_view KEY_DL_ICON = "show-downloaded-songs-icon";
    UnityW<UnityEngine::Sprite> sprite = SpriteCache::getInstance().get(KEY_DL_ICON);
    if (!sprite) {
        sprite = BSML::Lite::ArrayToSprite(IncludedAssets::show_downloaded_songs_png);
        SpriteCache::getInstance().add(KEY_DL_ICON, sprite);
    }
    hideDownloadedMapsButton_->GetComponent<BSML::ButtonIconImage*>()->SetIcon(sprite);
    static constexpr float scale = 1.5f;
    hideDownloadedMapsButton_->get_transform()->Find("Content/Icon")->set_localScale({scale, scale, scale});

    setSelectedSongUi(previewSong_);

    Utils::removeRaycastFromButtonIcon(playlistsMenuButton_);
    Utils::removeRaycastFromButtonIcon(randomTrackButton_);
    Utils::removeRaycastFromButtonIcon(showAllByArtistButton_);
    Utils::removeRaycastFromButtonIcon(hideDownloadedMapsButton_);
}

void MainViewController::onRandomTrackButtonClicked() {
    if (!selectedPlaylist_) {
        return;
    }

    auto* spotifyTrackTableViewDataSource = gameObject->GetComponent<SpotifyTrackTableViewDataSource*>();

    const size_t trackCount = spotifyTrackTableViewDataSource->tracks_.size();
    if (trackCount < 2) {
        return;
    }

    std::random_device randomDevice;
    std::mt19937 randomGenerator(randomDevice());

    std::uniform_int_distribution<> dist(0, trackCount - 1);

    static int lastRandomIndex = -1;

    int index = lastRandomIndex;
    while (index == lastRandomIndex) {
        index = dist(randomGenerator);
    }
    lastRandomIndex = index;

    spotifyTrackListView_->tableView->SelectCellWithIdx(index, true);
    spotifyTrackListView_->tableView->ScrollToCellWithIdx(index, HMUI::TableView_ScrollPositionType::Center, true);
}

void MainViewController::onSpotifyTrackListRetryButtonClicked() {
    if (selectedPlaylist_) {
        reloadSpotifyTrackListView();
    } else {
        reloadSpotifyPlaylistListView();
    }
}

void MainViewController::setFilter(const CustomSongFilter& customSongFilter) {
    customSongFilter_ = customSongFilter;
    customSongFilter_.includeDownloadedSongs_ = isShowingDownloadedMaps_;
    if (selectedTrack_) {
        doSongSearch(*selectedTrack_);
    }
}

void MainViewController::ctor() {
    previewSong_ = nullptr;
    selectedPlaylist_ = nullptr;
    isDownloadThreadRunning_ = false;
    isLoadingMoreSpotifyTracks_ = false;
    isLoadingMoreSpotifyPlaylists_ = false;
    customSongFilter_ = CustomSongFilter();
    isShowingAllTracksByArtist_ = false;
    isShowingDownloadedMaps_ = true;
    currentSongFilter_ = Filter::DEFAULT_SONG_FILTER_FUNCTION;
    currentSongScore_ = Filter::DEFAULT_SONG_SCORE_FUNCTION;
}

void MainViewController::showSpotifyTrackLoadingIndicator() {
    // Hide the list views
    spotifyTrackListView_->get_gameObject()->set_active(false);
    spotifyPlaylistListView_->get_gameObject()->set_active(false);

    // Hide the error message container
    spotifyListViewErrorContainer_->get_gameObject()->set_active(false);

    // Show the loading indicator
    spotifyTrackListLoadingIndicatorContainer_->get_gameObject()->set_active(true);
}

void MainViewController::showSpotifyTrackListView() {
    // Hide the error message container
    spotifyListViewErrorContainer_->get_gameObject()->set_active(false);

    // Hide the loading indicator
    spotifyTrackListLoadingIndicatorContainer_->get_gameObject()->set_active(false);

    // Show the playlist list view
    spotifyTrackListView_->get_gameObject()->set_active(true);
    spotifyPlaylistListView_->get_gameObject()->set_active(false);
}

void MainViewController::showSpotifyPlaylistListView() {
    // Hide the error message container
    spotifyListViewErrorContainer_->get_gameObject()->set_active(false);

    // Hide the loading indicator
    spotifyTrackListLoadingIndicatorContainer_->get_gameObject()->set_active(false);

    // Show the playlist list view
    spotifyTrackListView_->get_gameObject()->set_active(false);
    spotifyPlaylistListView_->get_gameObject()->set_active(true);
}

void MainViewController::onSpotifyTrackLoadingError(const std::string& message) {
    // Hide the loading indicator
    spotifyTrackListLoadingIndicatorContainer_->get_gameObject()->set_active(false);

    // Hide the list views
    spotifyTrackListView_->get_gameObject()->set_active(false);
    spotifyPlaylistListView_->get_gameObject()->set_active(false);

    // Show the error message
    spotifyListViewErrorContainer_->get_gameObject()->set_active(true);
    spotifyTrackListErrorMessageTextView_->set_text(message);
}

void MainViewController::reloadSpotifyPlaylistListView() {
    spotifyListViewStatusContainer_->get_gameObject()->set_active(false);

    showSpotifyTrackLoadingIndicator();
    auto* spotifyPlaylistTableViewDataSource = gameObject->GetComponent<SpotifyPlaylistTableViewDataSource*>();
    isLoadingMoreSpotifyPlaylists_ = true;
    std::thread([this, spotifyPlaylistTableViewDataSource]() {
        // Make sure the Spotify client is still valid
        if (!SpotifySearch::spotifyClient) {
            isLoadingMoreSpotifyPlaylists_ = false;
            // TODO: update vis
            return;
        }

        // Load playlists
        std::vector<spotify::Playlist> playlists;
        try {
            playlists = spotifyClient->getPlaylists();
            playlists.insert(playlists.begin(), spotifyClient->getLikedSongsPlaylist());
        } catch (const std::exception& exception) {
            isLoadingMoreSpotifyPlaylists_ = false;
            SpotifySearch::Log.error("Failed loading playlists: {}", exception.what());
            BSML::MainThreadScheduler::Schedule([this]() {
                onSpotifyTrackLoadingError("Loading Error");
            });
            return;
        }
        BSML::MainThreadScheduler::Schedule([this, spotifyPlaylistTableViewDataSource, playlists]() {
            showSpotifyPlaylistListView();
            spotifyPlaylistTableViewDataSource->playlists_.insert(spotifyPlaylistTableViewDataSource->playlists_.end(), playlists.begin(), playlists.end());
            Utils::reloadDataKeepingPosition(spotifyPlaylistListView_->tableView);
            isLoadingMoreSpotifyPlaylists_ = false;
        });
    }).detach();
}

void MainViewController::onPlaylistsMenuButtonClicked() {
    selectedPlaylist_ = nullptr;
    selectedTrack_ = nullptr;

    // Hide tracks list
    spotifyTrackListView_->get_gameObject()->set_active(false);

    // Set title
    spotifyColumnTitleTextView_->set_text("Select a Playlist");

    // Disable button
    playlistsMenuButton_->get_gameObject()->set_active(false);

    // Load playlists
    spotifyPlaylistListView_->tableView->ClearSelection();
    spotifyPlaylistListView_->get_gameObject()->set_active(true);

    // Hide the search results
    searchResultsList_->get_gameObject()->set_active(false);
    searchResultsListLoadingIndicatorContainer_->get_gameObject()->set_active(false);
    searchResultsListViewErrorContainer_->get_gameObject()->set_active(false);

    setSelectedSongUi(nullptr);

    spotifyListViewStatusContainer_->get_gameObject()->set_active(false);

    showAllByArtistButton_->get_gameObject()->set_active(false);
    hideDownloadedMapsButton_->get_gameObject()->set_active(false);

    randomTrackButton_->get_gameObject()->set_active(false);

    resetListError();
    spotifyTrackListLoadingIndicatorContainer_->get_gameObject()->set_active(false);
}

void MainViewController::onPlaylistSelected(UnityW<HMUI::TableView> table, int id) {
    const auto* const spotifyPlaylistTableViewDataSource = gameObject->GetComponent<SpotifyPlaylistTableViewDataSource*>();
    selectedPlaylist_ = std::make_unique<spotify::Playlist>(spotifyPlaylistTableViewDataSource->playlists_.at(id));
    SpotifySearch::Log.info("Selected playlist: {}", selectedPlaylist_->id);

    // Hide playlists list
    spotifyPlaylistListView_->get_gameObject()->set_active(false);

    // Enable button
    playlistsMenuButton_->get_gameObject()->set_active(true);

    // Set title
    spotifyColumnTitleTextView_->set_text(selectedPlaylist_->name);

    // Load tracks list
    auto* spotifyTrackTableViewDataSource = gameObject->GetComponent<SpotifyTrackTableViewDataSource*>();
    if (spotifyTrackTableViewDataSource) {
        spotifyTrackTableViewDataSource->tracks_.clear();
        spotifyTrackListView_->tableView->ReloadData();
        spotifyTrackListView_->tableView->ClearSelection();
    }
    spotifyTrackListView_->get_gameObject()->set_active(true);
    reloadSpotifyTrackListView();
}

void MainViewController::setSelectedSongUi(const SongDetailsCache::Song* const song) {
    if (!song) {
        // Song name
        previewSongNameTextView_->set_text("-");

        // Song author
        previewSongAuthorTextView_->set_text("-");

        // Loading sprite
        const UnityW<UnityEngine::Sprite> placeholderSprite = Utils::getAlbumPlaceholderSprite();
        previewSongImage_->set_sprite(placeholderSprite);

        // Song uploader
        previewSongUploaderTextView_->set_text("-");

        // Song length
        previewSongLengthTextView_->set_text("-");

        // NPS and NJS
        previewSongNPSTextView_->set_text("-");
        previewSongNJSTextView_->set_text("-");

        // Download and Play buttons
        downloadButton_->get_gameObject()->set_active(false);
        playButton_->get_gameObject()->set_active(false);

        UnityW<GlobalNamespace::SongPreviewPlayer> songPreviewPlayer = BSML::Helpers::GetDiContainer()->Resolve<GlobalNamespace::SongPreviewPlayer*>();
        if (songPreviewPlayer) {
            songPreviewPlayer->CrossfadeToDefault();
        }

        return;
    }

    // Try to load the beatmap. It will be null if it is not loaded locally.
    const std::string songHash = song->hash();
    SongCore::SongLoader::CustomBeatmapLevel* beatmap = SongCore::API::Loading::GetLevelByHash(songHash);

    // Song name
    previewSongNameTextView_->set_text(song->songName());

    // Song author
    previewSongAuthorTextView_->set_text(song->songAuthorName());

    // Loading sprite
    const UnityW<UnityEngine::Sprite> placeholderSprite = Utils::getAlbumPlaceholderSprite();
    previewSongImage_->set_sprite(placeholderSprite);

    // Load cover image
    Utils::getCoverImageSprite(songHash, [this, songHash](const UnityW<UnityEngine::Sprite> sprite) {
        // Check if the selected song has changed
        if (!previewSong_ || previewSong_->hash() != songHash) {
            SpotifySearch::Log.warn("Cancelled sprite update");
            return;
        }

        // Update UI
        if (sprite) {
            previewSongImage_->set_sprite(sprite);
        } else {
            SpotifySearch::Log.warn("Failed loading cover image for song with hash: {}", songHash);
        }
    });

    // Song uploader
    previewSongUploaderTextView_->set_text(previewSong_->uploaderName());

    // Song length
    const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(previewSong_->songDuration());
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(previewSong_->songDuration() - minutes);
    // Using bolded "Small Colon" because the normal one doesn't render correctly
    previewSongLengthTextView_->set_text(std::format("{:%M<b>\uFE55</b> %S}", previewSong_->songDuration()));

    // NPS and NJS
    uint32_t minNotes = std::numeric_limits<uint32_t>::max();
    uint32_t maxNotes = 0;
    float minNjs = std::numeric_limits<float>::max();
    float maxNjs = 0;
    for (auto& x : *previewSong_) {
        minNotes = std::min(minNotes, x.notes);
        maxNotes = std::max(maxNotes, x.notes);
        minNjs = std::min(minNjs, x.njs);
        maxNjs = std::max(maxNjs, x.njs);
    }
    const float minNotesPerSecond = static_cast<float>(minNotes) / static_cast<float>(previewSong_->songDurationSeconds);
    const float maxNotesPerSecond = static_cast<float>(maxNotes) / static_cast<float>(previewSong_->songDurationSeconds);
    if (std::fabs(maxNotesPerSecond - minNotesPerSecond) <= 1e-6) {
        previewSongNPSTextView_->set_text(std::format("{:.2f}", minNotesPerSecond));
    } else {
        previewSongNPSTextView_->set_text(std::format("{:.2f} - {:.2f}", minNotesPerSecond, maxNotesPerSecond));
    }
    if (fabs(maxNjs - minNjs) <= 1e-6) {
        previewSongNJSTextView_->set_text(std::format("{:.2f}", minNjs));
    } else {
        previewSongNJSTextView_->set_text(std::format("{:.2f} - {:.2f}", minNjs, maxNjs));
    }

    // Download and Play buttons
    if (beatmap) {
        downloadButton_->set_interactable(false);
        downloadButton_->get_gameObject()->set_active(false);
        playButton_->get_gameObject()->set_active(true);
    } else {
        // Check if this song is pending download
        bool isPendingDownload = false;
        HMUI::FlowCoordinator* parentFlow = BSML::Helpers::GetMainFlowCoordinator()->YoungestChildFlowCoordinatorOrSelf();
        auto flow = static_cast<SpotifySearch::UI::FlowCoordinators::SpotifySearchFlowCoordinator*>(parentFlow);
        auto* downloadHistoryTableViewDataSource = flow->downloadHistoryViewController_->GetComponent<DownloadHistoryTableViewDataSource*>();
        for (const std::shared_ptr<DownloadHistoryItem>& downloadHistoryItem : downloadHistoryTableViewDataSource->downloadHistoryItems_) {
            if (downloadHistoryItem->song == song) {
                isPendingDownload = true;
            }
        }

        if (isPendingDownload) {
            downloadButton_->set_interactable(false);
            playButton_->get_gameObject()->set_active(false);
        } else {
            downloadButton_->set_interactable(true);
            downloadButton_->get_gameObject()->set_active(true);
            playButton_->get_gameObject()->set_active(false);
        }
    }
}

void MainViewController::doSongSearch(const spotify::Track& track) {
    SpotifySearch::Log.info("Searching for track: {}", track.id);

    // Show loading indicator
    searchResultsListLoadingIndicatorContainer_->get_gameObject()->set_active(true);
    searchResultsList_->get_gameObject()->set_active(false);
    searchResultsListViewErrorContainer_->get_gameObject()->set_active(false);

    isSearchInProgress_ = true;
    const CustomSongFilter customSongFilter = customSongFilter_;
    const Filter::SongFilterFunction songFilterFunction = currentSongFilter_;
    const Filter::SongScoreFunction songScoreFunction = currentSongScore_;
    std::thread([this, track, customSongFilter, songFilterFunction, songScoreFunction]() {
        // Refresh the shared map index if its last scrape is older than one hour.
        SongDetailsCache::SongDetails* songDetails = SongDetailsCache::SongDetails::Init(1).get();

        const auto collectSongs = [&](const bool applyDifficultyFilter) {
            return songDetails->FindSongs([&](const SongDetailsCache::SongDifficulty& songDifficulty) {
                if (applyDifficultyFilter && !customSongFilter.difficulties_.empty()) {
                    const SongDetailsCache::MapDifficulty mapDifficulty = songDifficulty.difficulty;
                    if (!std::ranges::contains(customSongFilter.difficulties_, mapDifficulty)) {
                        return false;
                    }
                }

                if (!customSongFilter.includeDownloadedSongs_ &&
                    SongCore::API::Loading::GetLevelByHash(songDifficulty.song().hash())) {
                    return false;
                }

                return true;
            });
        };

        auto filterMatches = [&](std::vector<const SongDetailsCache::Song*>& candidates) {
            candidates.erase(
                std::remove_if(
                    candidates.begin(), candidates.end(),
                    [songFilterFunction, track](const SongDetailsCache::Song* song) {
                        return !songFilterFunction(song, track);
                    }),
                candidates.end());
        };

        const auto filterStartTime = std::chrono::high_resolution_clock::now();
        std::vector<const SongDetailsCache::Song*> songs = collectSongs(true);
        filterMatches(songs);

        // The selected difficulty is a preference, not a reason to hide a song completely.
        if (songs.empty() && !customSongFilter.difficulties_.empty()) {
            SpotifySearch::Log.info("No match at the selected difficulty; retrying with any available difficulty");
            songs = collectSongs(false);
            filterMatches(songs);
        }

        SpotifySearch::Log.info(
            "Local fuzzy search: songs = {} time = {} ms.",
            songs.size(),
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::high_resolution_clock::now() - filterStartTime
            ).count()
        );

        int bestLocalScore = 0;
        for (const SongDetailsCache::Song* song : songs) {
            bestLocalScore = std::max(bestLocalScore, songScoreFunction(track, *song));
        }

        // The local SongDetails snapshot is fast, but it can lag behind BeatSaver.
        // Ask BeatSaver directly when the local candidates are missing or weak, then
        // resolve returned hashes against SongDetails so the existing UI/download flow
        // can continue to use the same stable Song objects.
        if (songs.empty() || bestLocalScore < 3000) {
            const auto appendLiveResults = [&](const std::string& query) {
                try {
                    BeatSaver::API::SearchQueryOptions options;
                    options.query = query;
                    options.sortOrder = BeatSaver::API::SearchSortOrder::Relevance;
                    options.automapper = BeatSaver::API::Filter::Exclude;

                    const auto response = BeatSaver::API::GetPage(0, options);
                    if (!response.IsSuccessful() || !response.responseData) {
                        SpotifySearch::Log.warn("Live BeatSaver search failed for query: {}", query);
                        return std::size_t{0};
                    }

                    std::size_t added = 0;
                    std::size_t notIndexed = 0;
                    for (const auto& map : response.responseData->Docs) {
                        for (const auto& version : map.Versions) {
                            const SongDetailsCache::Song* cachedSong = nullptr;
                            if (songDetails->songs.FindByHash(version.Hash, cachedSong) && cachedSong) {
                                if (songFilterFunction(cachedSong, track) &&
                                    std::ranges::find(songs, cachedSong) == songs.end()) {
                                    songs.push_back(cachedSong);
                                    ++added;
                                }
                            } else {
                                ++notIndexed;
                            }
                        }
                    }

                    SpotifySearch::Log.info(
                        "Live BeatSaver search: query='{}', maps={}, cached matches={}, not in local index={}",
                        query,
                        response.responseData->Docs.size(),
                        added,
                        notIndexed
                    );
                    return added;
                } catch (const std::exception& exception) {
                    SpotifySearch::Log.warn("Live BeatSaver search exception: {}", exception.what());
                    return std::size_t{0};
                }
            };

            std::string liveQuery = track.name;
            for (const spotify::Artist& artist : track.artists) {
                if (!artist.name.empty()) {
                    liveQuery += " " + artist.name;
                }
            }

            const std::size_t liveMatches = appendLiveResults(liveQuery);
            if (liveMatches == 0 && !track.name.empty()) {
                appendLiveResults(track.name);
            }
        }

        // Rank once, then keep only the best results. The old comparator recalculated
        // the score repeatedly while sorting the entire database.
        std::vector<std::pair<int, const SongDetailsCache::Song*>> rankedSongs;
        rankedSongs.reserve(songs.size());
        for (const SongDetailsCache::Song* song : songs) {
            rankedSongs.emplace_back(songScoreFunction(track, *song), song);
        }

        constexpr std::size_t MAX_SEARCH_RESULTS = 40;
        const std::size_t resultCount = std::min(MAX_SEARCH_RESULTS, rankedSongs.size());
        std::partial_sort(
            rankedSongs.begin(),
            rankedSongs.begin() + resultCount,
            rankedSongs.end(),
            [](const auto& a, const auto& b) {
                return a.first > b.first;
            }
        );
        rankedSongs.resize(resultCount);

        songs.clear();
        songs.reserve(rankedSongs.size());
        for (const auto& [score, song] : rankedSongs) {
            songs.push_back(song);
        }

        SpotifySearch::Log.info("Search completed with {} results", songs.size());

        BSML::MainThreadScheduler::Schedule([this, track, songs]() {
            // Check if the user canceled the selection
            if (selectedTrack_ == nullptr) {
                SpotifySearch::Log.warn("Ignoring search results because the selected track is null!");
                isSearchInProgress_ = false;
                return;
            }

            // Check if the user selected a different track
            if (*selectedTrack_ != track) {
                SpotifySearch::Log.warn("Ignoring search results because the selected track has changed! (requested = {} / current = {})", track.id, selectedTrack_->id);
                isSearchInProgress_ = false;
                return;
            }

            // Update the list view
            auto customSongTableViewDataSource = gameObject->GetComponent<CustomSongTableViewDataSource*>();
            customSongTableViewDataSource->setSource(songs);
            searchResultsList_->tableView->SetDataSource(reinterpret_cast<HMUI::TableView::IDataSource*>(customSongTableViewDataSource), true);
            searchResultsList_->tableView->ClearSelection();

            searchResultsListLoadingIndicatorContainer_->get_gameObject()->set_active(false);
            searchResultsList_->get_gameObject()->set_active(true);

            if (songs.empty()) {
                searchResultsListViewErrorContainer_->get_gameObject()->set_active(true);
                searchResultsList_->get_gameObject()->set_active(false);
                searchResultsListStatusTextView_->set_text("No Maps Found");
            }

            searchResultItems_ = songs;

            isSearchInProgress_ = false;

            // Automatically select the first search result
            if (!searchResultItems_.empty()) {
                searchResultsList_->tableView->SelectCellWithIdx(0, true);
            }
        });
    }).detach();
}

void MainViewController::onTrackSelected(UnityW<HMUI::TableView> table, int id) {
    // Clear UI
    setSelectedSongUi(nullptr);

    // Get the selected track
    const SpotifyTrackTableViewDataSource* const spotifyTrackTableViewDataSource = gameObject->GetComponent<SpotifyTrackTableViewDataSource*>();
    const spotify::Track& track = spotifyTrackTableViewDataSource->tracks_.at(id);
    selectedTrack_ = std::make_unique<const spotify::Track>(track);

    // Start search
    doSongSearch(track);

    // Enable the artist search button
    showAllByArtistButton_->get_gameObject()->set_active(true);
    hideDownloadedMapsButton_->get_gameObject()->set_active(true);

    // Update the artist search button
    if (isShowingAllTracksByArtist_) {
        std::stringstream stringStream;
        stringStream << "Showing all songs by";
        for (const spotify::Artist& artist : selectedTrack_->artists) {
            stringStream << "\n<color=blue>" << artist.name << "</color>";
        }
        UnityW<HMUI::HoverHint> hoverHintComponent = showAllByArtistButton_->GetComponent<HMUI::HoverHint*>();
        hoverHintComponent->set_text(stringStream.str());

        UnityW<HMUI::ImageView> iconImageView = showAllByArtistButton_->get_transform()->Find("Content/Icon")->GetComponent<HMUI::ImageView*>();
        UnityW<HMUI::ImageView> underlineImageView = showAllByArtistButton_->get_transform()->Find("Underline")->GetComponent<HMUI::ImageView*>();
        const UnityEngine::Color color(0.0f, 0.8118f, 1.0f, 1.0f);
        iconImageView->set_color(color);
        underlineImageView->set_color(color);
    }
}

void MainViewController::onSearchResultSelected(UnityW<HMUI::TableView> table, int id) {
    previewSong_ = searchResultItems_.at(id);

    setSelectedSongUi(previewSong_);

    // Try to load the beatmap. It will be null if it is not loaded locally.
    const std::string songHash = previewSong_->hash();
    SongCore::SongLoader::CustomBeatmapLevel* beatmap = SongCore::API::Loading::GetLevelByHash(songHash);

    // Get audio preview
    if (beatmap) {
        auto* levelCollectionViewController = BSML::Helpers::GetDiContainer()->Resolve<GlobalNamespace::LevelCollectionViewController*>();
        levelCollectionViewController->SongPlayerCrossfadeToLevelAsync(beatmap, System::Threading::CancellationToken::get_None());
    } else {
        Utils::getAudioClipForSongHash(songHash, [this, songHash](UnityW<UnityEngine::AudioClip> audioClip) {
            // Check if the selected song has changed
            if (!previewSong_ || previewSong_->hash() != songHash) {
                SpotifySearch::Log.warn("Cancelled audio update");
                UnityEngine::Object::Destroy(audioClip);
                return;
            }

            const std::function<void()> onFadeOutCallback = [audioClip]() {
                if (!audioClip) {
                    return;
                }
                try {
                    UnityEngine::Object::Destroy(audioClip);
                } catch (...) {
                    SpotifySearch::Log.error("Error destroying clip");
                }
            };

            auto* spp = BSML::Helpers::GetDiContainer()->Resolve<GlobalNamespace::SongPreviewPlayer*>();
            spp->CrossfadeTo(audioClip, -5, 0, audioClip->length, BSML::MakeDelegate<System::Action*>(onFadeOutCallback));
        });
    }
}

void MainViewController::onPlayButtonClicked() {
    SpotifySearch::Utils::goToLevelSelect(previewSong_->hash());
}

void MainViewController::startDownloadThread() {
    if (isDownloadThreadRunning_) {
        return;
    }
    isDownloadThreadRunning_ = true;
    std::thread([this]() {
        // Process download queue
        while (true) {
            // Get next item in queue
            std::shared_ptr<DownloadHistoryItem> downloadHistoryItem = nullptr;
            {
                std::unique_lock lock(pendingDownloadsMutex_);
                if (pendingDownloads_.empty()) {
                    break;
                }
                downloadHistoryItem = pendingDownloads_.front();
                pendingDownloads_.pop();
            }

            const std::string songHash = downloadHistoryItem->song->hash();

            downloadHistoryItem->onDownloadStarted();

            // Download beatmap info
            auto response = WebUtils::Get<BeatSaver::API::BeatmapResponse>(BeatSaver::API::GetBeatmapByHashURLOptions(songHash));
            if (!response.IsSuccessful()) {
                SpotifySearch::Log.info("Failed to download beatmap info for song with hash {}", songHash);
                downloadHistoryItem->onDownloadStopped(false);
                continue;
            }

            // Get beatmap info
            const std::optional<BeatSaver::Models::Beatmap> beatmap = response.responseData;
            if (!beatmap) {
                SpotifySearch::Log.info("Empty response when downloading beatmap for song with hash {}", songHash);
                downloadHistoryItem->onDownloadStopped(false);
                continue;
            }

            // Create download progress callback
            const std::function<void(float)> onDownloadProgress = [downloadHistoryItem](const float progress) {
                downloadHistoryItem->onDownloadProgress(progress);
            };

            // Download beatmap
            const BeatSaver::API::BeatmapDownloadInfo beatmapDownloadInfo(*beatmap);
            const std::pair<WebUtils::URLOptions, BeatSaver::API::DownloadBeatmapResponse> urlOptionsAndResponse = BeatSaver::API::DownloadBeatmapURLOptionsAndResponse(beatmapDownloadInfo);
            BeatSaver::API::DownloadBeatmapResponse downloadBeatmapResponse = urlOptionsAndResponse.second;
            BeatSaver::API::GetBeatsaverDownloader().GetInto(urlOptionsAndResponse.first, &downloadBeatmapResponse, onDownloadProgress);
            const bool isSuccessful = downloadBeatmapResponse.IsSuccessful();

            downloadHistoryItem->onDownloadStopped(isSuccessful);

            if (!isSuccessful) {
                SpotifySearch::Log.info("Failed to download beatmap for song with hash {}", songHash);
                continue;
            }
        }

        // Refresh songs
        std::shared_future<void> future = SongCore::API::Loading::RefreshSongs(false);
        future.wait();
        isDownloadThreadRunning_ = false;

        // Refreshing songs can take a while, so if we've requested more downloads since then, start up the thread again
        {
            std::lock_guard lock(pendingDownloadsMutex_);
            if (!pendingDownloads_.empty()) {
                startDownloadThread();
            }
        }

        // Update UI
        BSML::MainThreadScheduler::Schedule([this]() {
            setSelectedSongUi(previewSong_);

            UnityW<HMUI::FlowCoordinator> parentFlowCoordinator = BSML::Helpers::GetMainFlowCoordinator()->YoungestChildFlowCoordinatorOrSelf();
            auto flow = parentFlowCoordinator.cast<SpotifySearch::UI::FlowCoordinators::SpotifySearchFlowCoordinator>();
            Utils::reloadDataKeepingPosition(flow->downloadHistoryViewController_->customSongsList_->tableView);

            // Update the search results for green
            Utils::reloadDataKeepingPosition(searchResultsList_->tableView);
        });
    }).detach();
}

bool containsContiguous(const std::vector<std::string>& haystack, const std::vector<std::string>& needle) {
    if (needle.empty()) return true;
    if (needle.size() > haystack.size()) return false;

    for (size_t i = 0; i <= haystack.size() - needle.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            if (haystack[i + j] != needle[j]) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

void MainViewController::onShowAllByArtistButtonClicked() {
    isShowingAllTracksByArtist_ = !isShowingAllTracksByArtist_;

    UnityW<HMUI::HoverHint> hoverHintComponent = showAllByArtistButton_->GetComponent<HMUI::HoverHint*>();
    UnityW<HMUI::ImageView> iconImageView = showAllByArtistButton_->get_transform()->Find("Content/Icon")->GetComponent<HMUI::ImageView*>();
    UnityW<HMUI::ImageView> underlineImageView = showAllByArtistButton_->get_transform()->Find("Underline")->GetComponent<HMUI::ImageView*>();

    if (isShowingAllTracksByArtist_) {

        // Update the artist search button
        std::stringstream stringStream;
        stringStream << "Showing all songs by";
        for (const spotify::Artist& artist : selectedTrack_->artists) {
            stringStream << "\n<color=blue>" << artist.name << "</color>";
        }
        hoverHintComponent->set_text(stringStream.str());
        const UnityEngine::Color color(0.0f, 0.8118f, 1.0f, 1.0f);
        iconImageView->set_color(color);
        underlineImageView->set_color(color);

        currentSongFilter_ = [](const SongDetailsCache::Song* const song, const spotify::Track& track) {
            // Remove songs that don't have at least one word from the Spotify track in the name
            bool didContainArtist = false;
            for (const spotify::Artist& artist : track.artists) {
                const std::vector<std::string> artistTokens = SpotifySearch::Filter::getWords(artist.name);
                if (containsContiguous(SpotifySearch::Filter::getWords(song->songAuthorName()), artistTokens)) {
                    didContainArtist = true;
                    break;
                }
                if (containsContiguous(SpotifySearch::Filter::getWords(song->levelAuthorName()), artistTokens)) {
                    didContainArtist = true;
                    break;
                }

                // todo: handle case where song name contains artist but not correct
                // todo: ex. artist = Luma; song name = "Luma Pools"
                //if (containsContiguous(SpotifySearch::Filter::getWords(song->songName()), artistTokens)) {
                //    didContainArtist = true;
                //    break;
                //}
            }
            return didContainArtist;
        };
        currentSongScore_ = [](const spotify::Track& track, const SongDetailsCache::Song& song) {
            int score = 0;

            // Increase score based on upvotes
            score += song.upvotes;

            // Decrease score based on downvotes
            score -= song.downvotes;

            score += song.upvotes + song.downvotes;

            return score;
        };
    } else {
        // Update the artist search button
        hoverHintComponent->set_text("Show all songs by this artist");
        iconImageView->set_color(UnityEngine::Color::get_white());
        underlineImageView->set_color(UnityEngine::Color::get_white());

        currentSongFilter_ = SpotifySearch::Filter::DEFAULT_SONG_FILTER_FUNCTION;
        currentSongScore_ = SpotifySearch::Filter::DEFAULT_SONG_SCORE_FUNCTION;
    }

    // Hide and show the hover hint to update the text
    auto* controller = UnityEngine::Object::FindObjectOfType<HMUI::HoverHintController*>();
    controller->HideHintInstant(hoverHintComponent);
    controller->SetupAndShowHintPanel(hoverHintComponent);

    doSongSearch(*selectedTrack_);
}

void MainViewController::onHideDownloadedMapsButtonClicked() {
    isShowingDownloadedMaps_ = !isShowingDownloadedMaps_;

    UnityW<HMUI::HoverHint> hoverHintComponent = hideDownloadedMapsButton_->GetComponent<HMUI::HoverHint*>();
    UnityW<HMUI::ImageView> iconImageView = hideDownloadedMapsButton_->get_transform()->Find("Content/Icon")->GetComponent<HMUI::ImageView*>();
    UnityW<HMUI::ImageView> underlineImageView = hideDownloadedMapsButton_->get_transform()->Find("Underline")->GetComponent<HMUI::ImageView*>();

    if (!isShowingDownloadedMaps_) {

        // Update the artist search button
        hoverHintComponent->set_text("Downloaded maps hidden");
        const UnityEngine::Color color(0.0f, 0.8118f, 1.0f, 1.0f);
        iconImageView->set_color(color);
        underlineImageView->set_color(color);
    } else {
        // Update the artist search button
        hoverHintComponent->set_text("Hide downloaded maps");
        iconImageView->set_color(UnityEngine::Color::get_white());
        underlineImageView->set_color(UnityEngine::Color::get_white());
    }

    // Hide and show the hover hint to update the text
    auto* controller = UnityEngine::Object::FindObjectOfType<HMUI::HoverHintController*>();
    controller->HideHintInstant(hoverHintComponent);
    controller->SetupAndShowHintPanel(hoverHintComponent);

    customSongFilter_.includeDownloadedSongs_ = isShowingDownloadedMaps_;
    setFilter(customSongFilter_);
}

void MainViewController::onDownloadButtonClicked() {
    // Add the selected song to the download queue
    const SongDetailsCache::Song* const song = previewSong_;
    const std::shared_ptr<DownloadHistoryItem> downloadHistoryItem = std::make_shared<DownloadHistoryItem>();
    downloadHistoryItem->song = song;
    {
        std::lock_guard lock(pendingDownloadsMutex_);
        pendingDownloads_.push(downloadHistoryItem);
    }

    // Start download thread if needed
    startDownloadThread();

    // Update UI
    UnityW<HMUI::FlowCoordinator> parentFlowCoordinator = BSML::Helpers::GetMainFlowCoordinator()->YoungestChildFlowCoordinatorOrSelf();
    auto flow = parentFlowCoordinator.cast<SpotifySearch::UI::FlowCoordinators::SpotifySearchFlowCoordinator>();
    auto* downloadHistoryTableViewDataSource = flow->downloadHistoryViewController_->GetComponent<DownloadHistoryTableViewDataSource*>();
    downloadHistoryTableViewDataSource->downloadHistoryItems_.push_back(downloadHistoryItem);
    flow->downloadHistoryViewController_->customSongsList_->tableView->SetDataSource(reinterpret_cast<HMUI::TableView::IDataSource*>(downloadHistoryTableViewDataSource), true);

    downloadButton_->set_interactable(false);
}