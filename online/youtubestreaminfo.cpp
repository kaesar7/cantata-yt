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

#include "youtubestreaminfo.h"
#include "mpd-interface/song.h"
#include "online/youtubebackend.h"
#include "support/utils.h"
#include <QMap>
#include <QSet>
#include <QUrl>
#include <QUrlQuery>

static const QLatin1String constKeyVideoId("YoutubeId");
static const QLatin1String constKeyTitle("YoutubeTitle");
static const QLatin1String constKeyArtist("YoutubeArtist");
static const QLatin1String constKeyDuration("YoutubeDuration");

QString YoutubeStreamInfo::displayName() const
{
	if (!artist.isEmpty() && !title.isEmpty()) {
		return artist + Song::constSep + title;
	}
	if (!title.isEmpty()) {
		return title;
	}
	if (!artist.isEmpty()) {
		return artist;
	}
	return videoId;
}

void YoutubeStreamInfo::applyToSong(Song& song) const
{
	if (!hasMetadata()) {
		return;
	}
	if (!title.isEmpty()) {
		song.title = title;
	}
	if (!artist.isEmpty()) {
		song.artist = artist;
	}
	if (duration > 0) {
		song.time = duration;
	}
	const QString name = displayName();
	if (!name.isEmpty()) {
		song.setName(name);
	}
}

YoutubeStreamInfo YoutubeStreamInfo::fromUrl(const QString& url)
{
	YoutubeStreamInfo info;
	info.videoId = videoIdFromUrl(url);
	if (info.videoId.isEmpty()) {
		return info;
	}

	const QMap<QString, QString> params = Utils::hashParams(url);
	info.title = params.value(constKeyTitle).trimmed();
	info.artist = params.value(constKeyArtist).trimmed();
	bool durationOk = false;
	const uint duration = params.value(constKeyDuration).toUInt(&durationOk);
	if (durationOk) {
		info.duration = duration;
	}
	return info;
}

QString YoutubeStreamInfo::encodeUrl(const QString& baseUrl, const YoutubeStreamInfo& info)
{
	if (!isValidVideoId(info.videoId)) {
		return baseUrl;
	}
	QString url = Utils::addHashParam(baseUrl, constKeyVideoId, info.videoId);
	if (!info.title.isEmpty()) {
		url = Utils::addHashParam(url, constKeyTitle, info.title);
	}
	if (!info.artist.isEmpty()) {
		url = Utils::addHashParam(url, constKeyArtist, info.artist);
	}
	if (info.duration > 0) {
		url = Utils::addHashParam(url, constKeyDuration, QString::number(info.duration));
	}
	return url;
}

QString YoutubeStreamInfo::videoIdFromUrl(const QString& raw, bool allowBareId)
{
	QString s = raw.trimmed();
	if (s.isEmpty()) {
		return QString();
	}
	if (allowBareId && YoutubeClient::isValidVideoId(s)) {
		return s;
	}

	// Identity hint for direct-fallback URLs: ...#YoutubeId=<id>&YoutubeTitle=...
	const QString hinted = Utils::hashParams(s).value(constKeyVideoId);
	if (YoutubeClient::isValidVideoId(hinted)) {
		return hinted;
	}

	if (YoutubeClient::isPseudoUrl(s)) {
		const QString id = YoutubeClient::videoIdFromPseudoUrl(Utils::removeHash(s));
		return YoutubeClient::isValidVideoId(id) ? id : QString();
	}

	static const QLatin1String streamPrefix("cantata-stream-");
	if (s.startsWith(streamPrefix)) {
		const QString unwrapped = s.mid(streamPrefix.length());
		if (unwrapped.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
		    unwrapped.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
			s = unwrapped;
		}
	}

	s = Utils::removeHash(s);
	if (!s.contains(QLatin1String("://"))) {
		static const QLatin1String hostPrefixes[] = {
			QLatin1String("youtube.com/"), QLatin1String("www.youtube.com/"), QLatin1String("m.youtube.com/"),
			QLatin1String("music.youtube.com/"), QLatin1String("youtu.be/"), QLatin1String("www.youtu.be/")
		};
		bool hostLike = false;
		for (const QLatin1String& prefix : hostPrefixes) {
			if (s.startsWith(prefix, Qt::CaseInsensitive)) {
				hostLike = true;
				break;
			}
		}
		if (!hostLike) {
			return QString();
		}
		s = QLatin1String("https://") + s;
	}

	const QUrl u(s);
	if (!u.isValid()) {
		return QString();
	}
	const QString scheme = u.scheme().toLower();
	if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) {
		return QString();
	}
	const QString host = u.host().toLower();
	const QString path = u.path();

	// Cantata local resolver URL: /youtube/<id>, independent of host/port so old saved links survive IP changes.
	if (path.startsWith(QLatin1String("/youtube/"))) {
		QString id = path.mid(9);
		while (id.endsWith(QLatin1Char('/'))) {
			id.chop(1);
		}
		return YoutubeClient::isValidVideoId(id) ? id : QString();
	}

	if (host == QLatin1String("googlevideo.com") || host.endsWith(QLatin1String(".googlevideo.com"))) {
		return QString();
	}

	if (host == QLatin1String("youtu.be") || host == QLatin1String("www.youtu.be")) {
		QString id = path.mid(1);
		const int slash = id.indexOf(QLatin1Char('/'));
		if (slash >= 0) {
			id = id.left(slash);
		}
		return YoutubeClient::isValidVideoId(id) ? id : QString();
	}

	static const QSet<QString> youtubeHosts = {
		QStringLiteral("youtube.com"), QStringLiteral("www.youtube.com"), QStringLiteral("m.youtube.com"),
		QStringLiteral("music.youtube.com"), QStringLiteral("youtube-nocookie.com"), QStringLiteral("www.youtube-nocookie.com")
	};
	if (!youtubeHosts.contains(host)) {
		return QString();
	}

	if (path == QLatin1String("/watch") || path == QLatin1String("/watch/")) {
		const QString id = QUrlQuery(u).queryItemValue(QStringLiteral("v"), QUrl::FullyDecoded);
		return YoutubeClient::isValidVideoId(id) ? id : QString();
	}

	static const QLatin1String pathPrefixes[] = {
		QLatin1String("/shorts/"), QLatin1String("/live/"), QLatin1String("/embed/"), QLatin1String("/v/"), QLatin1String("/vi/")
	};
	for (const QLatin1String& prefix : pathPrefixes) {
		if (path.startsWith(prefix)) {
			QString id = path.mid(prefix.length());
			const int slash = id.indexOf(QLatin1Char('/'));
			if (slash >= 0) {
				id = id.left(slash);
			}
			return YoutubeClient::isValidVideoId(id) ? id : QString();
		}
	}
	return QString();
}

bool YoutubeStreamInfo::isValidVideoId(const QString& id)
{
	return YoutubeClient::isValidVideoId(id);
}
