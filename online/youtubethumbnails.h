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

#ifndef YOUTUBE_THUMBNAILS_H
#define YOUTUBE_THUMBNAILS_H

#include <QByteArray>
#include <QCache>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>

class QTimer;
class NetworkJob;
struct Song;

// Fetches and caches 16:9 YouTube thumbnails.
//
// No yt-dlp process is used: only canonical https://i.ytimg.com/vi/<id>/<variant>
// JPEGs are requested. Video identity and stream metadata are carried in the
// stream URL fragment, so no Song/MPD schema changes are needed. Disk cache files
// are <id>_lq.jpg and <id>_hq.jpg under Cantata's cache directory.
class YoutubeThumbnails : public QObject {
	Q_OBJECT

public:
	enum Tier {
		Low = 0,// 320x180 mqdefault; list rows and quick compact cover
		High = 1// up to 1280x720; MPRIS/KDE and final compact image
	};

	enum Priority {
		NormalPriority = 0,
		HighPriority = 1
	};

	static YoutubeThumbnails* self();

	// Extract the 11-character video ID from an existing YouTube URL / pseudo URL.
	// allowBareId must only be true for values already known to be YouTube results
	// (e.g. YouTube search rows) or stream songs; it is never used for local files.
	static QString videoIdFromUrl(const QString& url, bool allowBareId = false);
	static QString videoIdFromSong(const Song& song);
	static bool isValidVideoId(const QString& id);

	// Non-blocking cache lookup. Schedules a fetch if no usable cached image
	// exists (or it is stale). May return a null QImage on the first call.
	QImage image(const QString& videoId, Tier tier, Priority priority = NormalPriority);

	// Cache-only lookup: memory, then disk. Never schedules network activity.
	QImage cachedImage(const QString& videoId, Tier tier);

	// Existing cached file path, or empty if not cached. Suitable for MPRIS artUrl.
	QString cachedFile(const QString& videoId, Tier tier) const;

	// High file if cached, otherwise Low file; empty if neither exists.
	QString bestCachedFile(const QString& videoId) const;

	// Explicitly request a fetch (coalesced with existing requests).
	void request(const QString& videoId, Tier tier, Priority priority = NormalPriority);

	// Track the current song so list cancellations do not abort its fetch.
	void setCurrentVideo(const QString& videoId);
	void clearCurrentVideo();
	// Cancel pending Low-tier requests except for the current video (new search/cancel).
	void cancelListRequests();

Q_SIGNALS:
	void ready(const QString& videoId, YoutubeThumbnails::Tier tier);
	void failed(const QString& videoId, YoutubeThumbnails::Tier tier);

public:
	YoutubeThumbnails();
	~YoutubeThumbnails() override;

private:
	struct Job {
		QString videoId;
		Tier tier = Low;
		int candidate = 0;
		int retries = 0;
		Priority priority = NormalPriority;
		NetworkJob* networkJob = nullptr;
		bool active = false;
		qint64 startTime = 0;
	};

private Q_SLOTS:
	void jobFinished();
	void maintenance();

private:
	QString cacheDir(bool create) const;
	QString cachePath(const QString& videoId, Tier tier) const;
	QString jobKey(const QString& videoId, Tier tier) const;
	QStringList candidates(Tier tier) const;
	void pump();
	bool startJob(const QString& key);
	void advanceJob(const QString& key, bool transient);
	void completeJob(const QString& key, const QImage& image);
	void failJob(const QString& key, bool permanent);
	void cancelJob(const QString& key);
	QImage decodeCandidate(const QByteArray& data, const QString& candidate, Tier tier) const;
	QString saveCacheFile(const QString& videoId, Tier tier, const QImage& image) const;
	bool isNegativeCached(const QString& key) const;
	void rememberFailure(const QString& key, bool permanent);
	void pruneCacheIfNeeded();
	bool isStale(const QString& file) const;

private:
	QCache<QString, QImage> memoryCache;
	QHash<QString, Job> jobs;
	QHash<NetworkJob*, QString> activeJobs;
	QStringList queue;
	QHash<QString, qint64> failedUntil;
	QString currentVideoId;
	QTimer* maintenanceTimer;
	qint64 lastPrune;
};

#endif
