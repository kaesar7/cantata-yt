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

#include "youtubeservice.h"
#include "http/httpserver.h"
#include "models/roles.h"
#include "mpd-interface/mpdconnection.h"
#include "mpd-interface/mpdparseutils.h"
#include "mpd-interface/song.h"
#include "support/icon.h"
#include "youtubebackend.h"
#include "youtubethumbnails.h"
#include <QSet>

static const QLatin1String constName("youtube");

YoutubeService::YoutubeService(QObject* p)
	: OnlineSearchService(p), client(new YoutubeClient(this)), nextOffset(0), loading(false), fetchingMore(false), moreAvailable(false)
{
	icn = Icon::fa(fa::fa_brands, fa::fa_youtube);
	connect(client, &YoutubeClient::searchFinished, this, &YoutubeService::searchFinished);
	connect(client, &YoutubeClient::error, this, &YoutubeService::searchFailed);
}

YoutubeService::~YoutubeService()
{
	cancel();
}

QString YoutubeService::name() const
{
	return constName;
}

QString YoutubeService::title() const
{
	return QLatin1String("YouTube");
}

QString YoutubeService::descr() const
{
	return tr("Search and play music from YouTube");
}

QVariant YoutubeService::data(const QModelIndex& index, int role) const
{
	if (index.isValid() && Cantata::Role_ThumbnailId == role) {
		const Song* song = toSong(index);
		return song ? QVariant(YoutubeThumbnails::videoIdFromSong(*song)) : QVariant();
	}
	return OnlineSearchService::data(index, role);
}

void YoutubeService::search(const QString& key, const QString& value)
{
	const QString query = value.trimmed();
	if (query == currentValue) {
		return;
	}

	cancel();
	clear();
	nextOffset = 0;
	moreAvailable = false;
	fetchingMore = false;
	pendingResults.clear();
	seenIds.clear();
	currentKey = key;
	currentValue = query;

	if (currentValue.isEmpty()) {
		return;
	}

	emit searching();
	if (!YoutubeClient::isAvailable()) {
		currentValue.clear();
		moreAvailable = false;
		pendingResults.clear();
		seenIds.clear();
		results(QList<Song>());
		emit error(tr("yt-dlp was not found. Install yt-dlp and ensure it is available in PATH."));
		return;
	}

	loading = true;
	client->search(currentValue, YoutubeClient::constSearchPageSize, 0);
}

void YoutubeService::cancel()
{
	if (client) {
		client->cancel();
	}
	YoutubeThumbnails::self()->cancelListRequests();
	loading = false;
	fetchingMore = false;
}

bool YoutubeService::canLoadMore() const
{
	return !currentValue.isEmpty() && !loading && (moreAvailable || !pendingResults.isEmpty());
}

void YoutubeService::loadMore()
{
	if (!canLoadMore()) {
		return;
	}
	loading = true;
	fetchingMore = true;
	emit loadingMore();
	if (pendingResults.count() >= YoutubeClient::constSearchPageSize || !moreAvailable) {
		finishPage(false);
		return;
	}
	client->search(currentValue, YoutubeClient::constSearchPageSize, nextOffset);
}

void YoutubeService::bufferResults(const QList<YoutubeResult>& results)
{
	for (const YoutubeResult& result : results) {
		if (seenIds.contains(result.id)) {
			continue;
		}
		seenIds.insert(result.id);
		pendingResults.append(result);
	}
}

QList<Song> YoutubeService::toSongs(const QList<YoutubeResult>& results) const
{
	QList<Song> songs;
	songs.reserve(results.count());
	for (const YoutubeResult& result : results) {
		Song song;
		song.file = result.id;
		song.title = result.title;
		song.artist = result.channel;
		song.album = title();
		song.time = result.duration;
		song.type = Song::Stream;
		songs.append(song);
	}
	return songs;
}

void YoutubeService::finishPage(bool initial)
{
	const int count = qMin(YoutubeClient::constSearchPageSize, pendingResults.count());
	const QList<YoutubeResult> page = pendingResults.mid(0, count);
	pendingResults.erase(pendingResults.begin(), pendingResults.begin() + count);
	const QList<Song> songs = toSongs(page);
	if (initial) {
		this->results(songs);
	}
	else {
		appendResults(songs);
	}
	loading = false;
	fetchingMore = false;
}

void YoutubeService::searchFinished(const QList<YoutubeResult>& results, bool hasMore)
{
	bufferResults(results);
	nextOffset += YoutubeClient::constSearchPageSize;
	moreAvailable = hasMore;
	if (pendingResults.count() < YoutubeClient::constSearchPageSize && moreAvailable) {
		// Results can shift between requests, so skip duplicates and keep
		// fetching until a full page is available or the search is exhausted.
		client->search(currentValue, YoutubeClient::constSearchPageSize, nextOffset);
		return;
	}
	finishPage(!fetchingMore);
}

void YoutubeService::searchFailed(const QString& message)
{
	const bool append = fetchingMore;
	loading = false;
	fetchingMore = false;
	if (append) {
		// Keep the results already loaded so the user can retry by scrolling again.
		emit error(message);
		return;
	}
	currentValue.clear();
	moreAvailable = false;
	nextOffset = 0;
	pendingResults.clear();
	seenIds.clear();
	results(QList<Song>());
	emit error(message);
}

Song& YoutubeService::fixPath(Song& s) const
{
	const QString id = s.file;
	QString streamName = s.title;
	if (!s.artist.isEmpty()) {
		streamName = s.title.isEmpty() ? s.artist : s.artist + Song::constSep + s.title;
	}
	if (streamName.isEmpty()) {
		streamName = id;
	}
	const QSet<QString> handlers = MPDConnection::self()->urlHandlers();
	const bool canResolve = handlers.isEmpty() || handlers.contains(QLatin1String("https"));
	const QByteArray endpoint = canResolve ? HttpServer::self()->encodeYoutubeUrl(id) : QByteArray();
	const QString baseUrl = endpoint.isEmpty() ? YoutubeClient::pseudoUrl(id) : QString::fromUtf8(endpoint);
	s.file = MPDParseUtils::addStreamName(baseUrl, streamName);
	s.type = Song::Stream;
	s.setIsFromOnlineService(name());
	return s;
}

#include "moc_youtubeservice.cpp"
