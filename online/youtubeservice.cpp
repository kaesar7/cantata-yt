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
#include "mpd-interface/mpdconnection.h"
#include "mpd-interface/mpdparseutils.h"
#include "mpd-interface/song.h"
#include "support/icon.h"
#include "youtubebackend.h"
#include <QSet>

static const QLatin1String constName("youtube");

YoutubeService::YoutubeService(QObject* p)
	: OnlineSearchService(p), client(new YoutubeClient(this))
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

void YoutubeService::search(const QString& key, const QString& value)
{
	const QString query = value.trimmed();
	if (query == currentValue) {
		return;
	}

	cancel();
	clear();
	currentKey = key;
	currentValue = query;

	if (currentValue.isEmpty()) {
		return;
	}

	emit searching();
	if (!YoutubeClient::isAvailable()) {
		currentValue.clear();
		results(QList<Song>());
		emit error(tr("yt-dlp was not found. Install yt-dlp and ensure it is available in PATH."));
		return;
	}

	client->search(currentValue);
}

void YoutubeService::cancel()
{
	if (client) {
		client->cancel();
	}
}

void YoutubeService::searchFinished(const QList<YoutubeResult>& results)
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
	this->results(songs);
}

void YoutubeService::searchFailed(const QString& message)
{
	currentValue.clear();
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
