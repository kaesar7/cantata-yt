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

#ifndef YOUTUBE_SERVICE_H
#define YOUTUBE_SERVICE_H

#include "onlinesearchservice.h"
#include "youtubebackend.h"
#include <QSet>

class YoutubeService : public OnlineSearchService {
	Q_OBJECT

public:
	explicit YoutubeService(QObject* p);
	~YoutubeService() override;

	QString name() const override;
	QString title() const override;
	QString descr() const override;
	QVariant data(const QModelIndex& index, int role) const override;
	void search(const QString& key, const QString& value) override;
	void cancel() override;
	bool canLoadMore() const;
	void loadMore();

Q_SIGNALS:
	void error(const QString& message);
	void loadingMore();

private Q_SLOTS:
	void searchFinished(const QList<YoutubeResult>& results, bool hasMore);
	void searchFailed(const QString& message);

private:
	void bufferResults(const QList<YoutubeResult>& results);
	QList<Song> toSongs(const QList<YoutubeResult>& results) const;
	void finishPage(bool initial);
	Song& fixPath(Song& s) const override;

private:
	YoutubeClient* client;
	QSet<QString> seenIds;
	QList<YoutubeResult> pendingResults;
	int nextOffset;
	bool loading;
	bool fetchingMore;
	bool moreAvailable;
};

#endif
