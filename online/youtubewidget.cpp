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

#include "youtubewidget.h"
#include "models/playqueuemodel.h"
#include "support/squeezedtextlabel.h"
#include "support/utils.h"
#include "widgets/itemview.h"
#include "youtubebackend.h"
#include "youtubeservice.h"
#include <QSizePolicy>

YoutubeWidget::YoutubeWidget(YoutubeService* s, QWidget* p)
	: SinglePageWidget(p), srv(s)
{
	statsLabel = new SqueezedTextLabel(this);
	view->setModel(srv);
	statsLabel->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Preferred);
	init(ReplacePlayQueue | AppendToPlayQueue, QList<QWidget*>() << statsLabel);
	view->alwaysShowHeader();
	view->setPermanentSearch();
	view->setMode(ItemView::Mode_List);
	connect(view, SIGNAL(headerClicked(int)), SLOT(headerClicked(int)));
	connect(srv, SIGNAL(statsUpdated(int, quint32)), SLOT(statsUpdated(int, quint32)));
	connect(srv, SIGNAL(searching()), SLOT(searching()));
	connect(srv, SIGNAL(error(QString)), SLOT(searchError(QString)));

	// SinglePageWidget sends additions straight to MPD. YouTube results need to go
	// through the stream fetcher so the pseudo URLs can be resolved first.
	disconnect(this, SIGNAL(add(const QStringList&, int, quint8, bool)), MPDConnection::self(), SLOT(add(const QStringList&, int, quint8, bool)));
	connect(this, SIGNAL(add(const QStringList&, int, quint8, bool)), PlayQueueModel::self(), SLOT(addItems(const QStringList&, int, quint8, bool)));
	statsLabel->setText(YoutubeClient::isAvailable() ? tr("Search for music on YouTube")
	                                                 : tr("yt-dlp is not installed; YouTube search is unavailable."));
}

YoutubeWidget::~YoutubeWidget()
{
}

void YoutubeWidget::showEvent(QShowEvent* e)
{
	SinglePageWidget::showEvent(e);
	view->focusSearch();
}

QStringList YoutubeWidget::selectedFiles(bool allowPlaylists) const
{
	QModelIndexList selected = view->selectedIndexes();
	if (selected.isEmpty()) {
		return QStringList();
	}
	return srv->filenames(selected, allowPlaylists);
}

QList<Song> YoutubeWidget::selectedSongs(bool allowPlaylists) const
{
	QModelIndexList selected = view->selectedIndexes();
	if (selected.isEmpty()) {
		return QList<Song>();
	}
	return srv->songs(selected, allowPlaylists);
}

void YoutubeWidget::addSelectionToPlaylist(const QString& name, int action, quint8 priority, bool decreasePriority)
{
	if (!name.isEmpty()) {
		view->showMessage(tr("YouTube tracks can only be added to the play queue."), 3000);
		return;
	}
	SinglePageWidget::addSelectionToPlaylist(name, action, priority, decreasePriority);
}

void YoutubeWidget::headerClicked(int level)
{
	if (0 == level) {
		emit close();
	}
}

void YoutubeWidget::statsUpdated(int songs, quint32 time)
{
	statsLabel->setText(0 == songs ? tr("No tracks found.") : tr("%n Tracks (%1)", "", songs).arg(Utils::formatDuration(time)));
}

void YoutubeWidget::searching()
{
	statsLabel->setText(tr("Searching..."));
}

void YoutubeWidget::searchError(const QString& message)
{
	statsLabel->setText(tr("Search failed: %1").arg(message));
}

void YoutubeWidget::doSearch()
{
	srv->search(QString(), view->searchText());
}

#include "moc_youtubewidget.cpp"
