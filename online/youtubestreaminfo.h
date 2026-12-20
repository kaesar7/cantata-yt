/*
 * Cantata
 *
 * Copyright (c) 2011-2022 Craig Drummond <craig.p.drummond@gmail.com>
 *
 * ----
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; see the file COPYING.  If not, write to
 * the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301, USA.
 */

#ifndef YOUTUBE_STREAM_INFO_H
#define YOUTUBE_STREAM_INFO_H

#include <QString>
#include <QtGlobal>

struct Song;

// Canonical metadata for a YouTube stream, carried in the stream URL fragment.
// Keys: YoutubeId, YoutubeTitle, YoutubeArtist, YoutubeDuration (seconds).
// MPD ignores unknown fragment keys and preserves the URI in its queue and
// stored playlists; the HTTP request to the media server never sees the hash.
class YoutubeStreamInfo {
public:
	QString videoId;
	QString title;
	QString artist;
	quint32 duration = 0;

	bool isValid() const { return !videoId.isEmpty(); }
	bool hasMetadata() const { return isValid() && (!title.isEmpty() || !artist.isEmpty() || duration > 0); }
	QString displayName() const;
	void applyToSong(Song& song) const;

	// Extract identity and structured metadata from an existing YouTube URL.
	static YoutubeStreamInfo fromUrl(const QString& url);

	// Append the structured fields to a resolver/pseudo/direct stream URL.
	static QString encodeUrl(const QString& baseUrl, const YoutubeStreamInfo& info);

	// Extract the 11-character video ID from a YouTube URL / pseudo URL / YoutubeId hint.
	// allowBareId must only be true for values already known to be YouTube results
	// (e.g. YouTube search rows) or stream songs; it is never used for local files.
	static QString videoIdFromUrl(const QString& url, bool allowBareId = false);
	static bool isValidVideoId(const QString& id);
};

#endif
