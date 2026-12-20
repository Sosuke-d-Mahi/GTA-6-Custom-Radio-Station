// youtube.hpp  --  YouTube / YouTube Music playlists for the Custom station (no game code here).
//
// Uses three free tools the mod downloads on first use into plugins\gta6-custom-radio\tools:
//   yt-dlp  (lists playlists, finds a song's audio)   github.com/yt-dlp/yt-dlp
//   deno    (JavaScript runtime yt-dlp needs for YouTube)   github.com/denoland/deno
//   ffmpeg  (decodes the audio to PCM for the player)   github.com/yt-dlp/FFmpeg-Builds
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fm {

using LogFn = void (*)(const char* fmt, ...);

// SoundCloud links (in youtube.txt too) use the same machinery: yt-dlp lists them and saves the songs.
// A SoundCloud song's id is "sc-" + SoundCloud's track number (like Plex's "plex-" ids).
inline bool soundcloud_track(const std::string& id)
{
    return id.size() > 3 && id.rfind("sc-", 0) == 0 && id.find_first_not_of("0123456789", 3) == std::string::npos;
}
// The page yt-dlp reads a song from: a YouTube video, or a SoundCloud track.
std::string yt_page_url(const std::string& id);

struct YtTrack {
    std::string id;        // YouTube video id, or "sc-" + a SoundCloud track number
    std::string title;
    std::string artist;    // channel, without " - Topic"
    double duration = 0;   // seconds, 0 = unknown
};

struct YtConfig {
    std::wstring dir;           // plugins\gta6-custom-radio
    bool auto_download = true;  // fetch missing tools
    bool auto_update = true;    // run yt-dlp -U once per start
    int cache_mb = 2048;        // song cache size limit (0 = don't cache)
};

// Starts a background thread: makes sure the tools are there, then lists every link and calls
// on_list(index, tracks) for each (an empty list = the link failed; see radio.log).
void yt_start(LogFn log, const YtConfig& cfg, std::vector<std::string> urls,
              std::function<void(int, std::vector<YtTrack>)> on_list);
void yt_stop();
bool yt_started();
// Reads one more link after the ones above (e.g. added in game); done(tracks, name) runs on the
// background thread when it's read: an empty list = it failed. name = the playlist's / video's title.
// Needs yt_start first (an empty url list is fine).
void yt_add(const std::string& url, std::function<void(std::vector<YtTrack>, std::string)> done, bool retry_tools=false);

// Searches YouTube via yt-dlp ("ytsearchN:<query>"). Blocking; call from a worker thread.
std::vector<YtTrack> yt_search(const std::string& query, int max_results = 8);

// Independent of the downloader: resizing an existing cache never starts a network job.
void yt_cache_init(const std::wstring& dir,int mb);
void yt_set_cache_limit(int mb);
void yt_pin_cache(const std::string& id,bool pin);
bool yt_tools_ready();
// A finished cached copy of the song, if there is one.
bool yt_cached(const std::string& id, std::wstring& path);
// Queue songs for the disk cache (the current one first). Ignored when caching is off.
void yt_prefetch(const std::vector<std::string>& ids);
// True while the song is being downloaded to the cache, or waits its turn to be.
bool yt_downloading(const std::string& id);
// Preload (mode 0 off, 1 = a number of songs, 2 = a size in MiB; never more than the cache holds).
// Changing it runs the preload again for the source playing now.
void yt_set_preload(int mode, int songs, int mb);
// The playing source and its songs from the one playing now, in play order. Starts a preload of
// them the first time a source plays (and follows the play order until it is done); the usual
// look-ahead of yt_prefetch has priority over it.
void yt_preload(const std::string& source, const std::vector<std::string>& upcoming);

// ffmpeg decoding a cached file, or a YouTube page (yt-dlp downloads it into ffmpeg), to 48 kHz
// stereo s16 PCM on a pipe. YouTube refuses ffmpeg fetching the audio URL by itself (403).
class PcmProcess {
public:
    ~PcmProcess() { stop(); }
    // background: measuring, not playing; runs at the lowest priority so it never holds up the song
    // that plays.
    bool start(const std::string& input, double start_seconds, bool is_page, bool background = false);
    // False while a download is starting and there is no sound yet (read() would wait for it).
    bool ready();
    // Throws away up to `frames` frames that have already arrived, without waiting (counts them off).
    // False when the sound has ended.
    bool discard(uint64_t& frames);
    size_t read(int16_t* out, size_t frames);   // 0 = ended / failed
    void stop();

private:
    void* job_ = nullptr;    // yt-dlp and ffmpeg (and their children): ended together
    void* proc_ = nullptr;   // ffmpeg
    void* pipe_ = nullptr;
    unsigned long long started_ms_ = 0;
    bool has_sound_ = false;
};

} // namespace fm
