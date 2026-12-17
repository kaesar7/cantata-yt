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

#ifndef YOUTUBE_WIDGET_H
#define YOUTUBE_WIDGET_H

#include "widgets/singlepagewidget.h"

class YoutubeService;
class SqueezedTextLabel;

class YoutubeWidget : public SinglePageWidget {
	Q_OBJECT

public:
	YoutubeWidget(YoutubeService* s, QWidget* p);
	~YoutubeWidget() override;

	QStringList selectedFiles(bool allowPlaylists) const override;
	QList<Song> selectedSongs(bool allowPlaylists) const override;
	void addSelectionToPlaylist(const QString& name = QString(), int action = MPDConnection::Append, quint8 priority = 0, bool decreasePriority = false) override;
	void setView(int) override {}
	void showEvent(QShowEvent* e) override;

private Q_SLOTS:
	void headerClicked(int level);
	void statsUpdated(int songs, quint32 time);
	void searching();
	void searchError(const QString& message);
	void controlActions() override;

private:
	void doSearch() override;

private:
	YoutubeService* srv;
	SqueezedTextLabel* statsLabel;
};

#endif
