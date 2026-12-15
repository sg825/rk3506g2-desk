using Windows.Media.Control;
using MediaSession = Windows.Media.Control.GlobalSystemMediaTransportControlsSession;
using PlaybackState = Windows.Media.Control.GlobalSystemMediaTransportControlsSessionPlaybackStatus;
using SessionManager = Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager;

// This adapter uses only the current Windows system media session. The board
// refreshes its music_open request every two seconds while the page is visible.
sealed class MediaSource
{
    readonly bool enabled = Environment.GetEnvironmentVariable("HWORB_MEDIA") == "1";
    long leaseEnd;
    long nextRefresh;
    SessionManager? manager;
    string? identity;
    string track = "";
    Dictionary<string, object?>? last;

    public bool MusicActive => Environment.TickCount64 < Interlocked.Read(ref leaseEnd);

    public void SetActive(bool active) =>
        Interlocked.Exchange(ref leaseEnd, active ? Environment.TickCount64 + 5500 : 0);

    public void Reset()
    {
        SetActive(false);
        identity = null;
        last = null;
        nextRefresh = 0;
    }

    static string Trim(string? text) => string.IsNullOrWhiteSpace(text) ? "" :
        string.Concat(text.Trim().EnumerateRunes().Take(80).Select(r => r.ToString()));

    static async Task<(string Title, string Artist, string Key)> Metadata(MediaSession session)
    {
        var props = await session.TryGetMediaPropertiesAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(2));
        var key = string.Join('\0', session.SourceAppUserModelId, props.Title, props.Artist, props.AlbumTitle);
        return (Trim(props.Title), Trim(props.Artist), key);
    }

    public async Task<Dictionary<string, object?>> Read(CancellationToken token)
    {
        var empty = new Dictionary<string, object?> { ["available"] = false };
        if (!enabled || !MusicActive)
        {
            last = null;
            identity = null;
            return empty;
        }
        if (last != null && Environment.TickCount64 < nextRefresh) return new(last);
        last = null;
        try
        {
            manager ??= await SessionManager.RequestAsync().AsTask(token).WaitAsync(TimeSpan.FromSeconds(2));
            var session = manager.GetCurrentSession();
            if (session == null) { identity = null; return empty; }
            var (title, artist, key) = await Metadata(session);
            if (!MusicActive) return empty;
            if (identity != key)
            {
                identity = key;
                track = Convert.ToHexString(System.Security.Cryptography.RandomNumberGenerator.GetBytes(8)).ToLowerInvariant();
            }
            var info = session.GetPlaybackInfo();
            var caps = info.Controls;
            bool playing = info.PlaybackStatus == PlaybackState.Playing;
            bool known = playing || info.PlaybackStatus is PlaybackState.Paused or PlaybackState.Stopped;
            var time = session.GetTimelineProperties();
            long duration = (long)(time.EndTime - time.StartTime).TotalMilliseconds;
            if (duration is < 1 or >= 10000000000) duration = 0;
            double position = (time.Position - time.StartTime).TotalMilliseconds;
            bool valid = duration > 0 && position >= 0 && position <= duration;
            double elapsed = (DateTimeOffset.UtcNow - time.LastUpdatedTime).TotalMilliseconds;
            if (playing && valid && elapsed >= 0 && elapsed < duration)
                position += elapsed * (info.PlaybackRate ?? 1.0);

            last = new() {
                ["available"] = true, ["track_id"] = track, ["title"] = title, ["artist"] = artist,
                ["playing"] = playing, ["playing_known"] = known, ["position_known"] = valid,
                ["position_ms"] = valid ? (long)Math.Clamp(position, 0, duration) : 0,
                ["duration_ms"] = duration, ["can_seek"] = valid && caps.IsPlaybackPositionEnabled,
                ["can_play_pause"] = caps.IsPlayPauseToggleEnabled, ["can_next"] = caps.IsNextEnabled,
                ["can_previous"] = caps.IsPreviousEnabled,
                ["can_control"] = caps.IsPlayPauseToggleEnabled && caps.IsPreviousEnabled && caps.IsNextEnabled
            };
            nextRefresh = Environment.TickCount64 + 500;
            return new(last);
        }
        catch (Exception) when (!token.IsCancellationRequested)
        {
            identity = null;
            manager = null;
            return empty;
        }
    }

    public async Task<bool> Command(string action, long? positionMs, string? expectedTrack, CancellationToken token)
    {
        if (!enabled || !MusicActive || manager?.GetCurrentSession() is not { } session) return false;
        string? key = identity;
        if (key == null || (await Metadata(session)).Key != key || !MusicActive) return false;
        var caps = session.GetPlaybackInfo().Controls;
        var timeout = TimeSpan.FromSeconds(2);
        if (action == "seek")
        {
            var time = session.GetTimelineProperties();
            if (expectedTrack != track || !caps.IsPlaybackPositionEnabled || positionMs is null or < 0 or >= 10000000000 ||
                positionMs > (time.EndTime - time.StartTime).TotalMilliseconds)
                return false;
            var target = time.StartTime + TimeSpan.FromMilliseconds(positionMs.Value);
            return await session.TryChangePlaybackPositionAsync(target.Ticks).AsTask(token).WaitAsync(timeout);
        }
        return action switch {
            "play_pause" when caps.IsPlayPauseToggleEnabled => await session.TryTogglePlayPauseAsync().AsTask(token).WaitAsync(timeout),
            "next" when caps.IsNextEnabled => await session.TrySkipNextAsync().AsTask(token).WaitAsync(timeout),
            "previous" when caps.IsPreviousEnabled => await session.TrySkipPreviousAsync().AsTask(token).WaitAsync(timeout),
            _ => false
        };
    }
}
