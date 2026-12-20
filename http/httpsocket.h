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

#ifndef _HTTP_SOCKET_H_
#define _HTTP_SOCKET_H_

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>

struct Song;
class QHostAddress;
class YoutubeClient;

class HttpSocket : public QTcpServer {
	Q_OBJECT

public:
	HttpSocket(const QString& iface, quint16 port, bool allowFallback = true);
	~HttpSocket() override;

	QString configuredInterface() { return cfgInterface; }
	quint16 boundPort();

public Q_SLOTS:
	void terminate();
	void mpdAddress(const QString& a);

Q_SIGNALS:
	void youtubeResolveStarted(const QString& videoId);
	void youtubeResolveFinished(const QString& videoId);
	void error(const QString& message);

private:
	struct YoutubeJob;

	bool openPort(quint16 p);
	bool isCantataStream(const QString& file) const;
	void sendErrorResponse(QTcpSocket* socket, int code);
	void startYoutubeRequest(QTcpSocket* socket, const QString& videoId);
	void finishYoutubeJob(YoutubeJob* job, const QString& mediaUrl, const QString& errorMessage);
	void cancelYoutubeJob(YoutubeJob* job);
	void cancelYoutubeJobs();
	void sendYoutubeRedirect(QTcpSocket* socket, const QString& mediaUrl);
	void sendYoutubeError(QTcpSocket* socket);
	void closeYoutubeSocket(QTcpSocket* socket);

private Q_SLOTS:
	void handleNewConnection();
	void readClient();
	void discardClient();
	void youtubeSocketDisconnected();
	void cantataStreams(const QStringList& files);
	void cantataStreams(const QList<Song>& songs, bool isUpdate);
	void removedIds(const QSet<qint32>& ids);

private:
	bool write(QTcpSocket* socket, char* buffer, qint32 bytesRead, bool& stop);
	void setUrlAddress();

private:
	struct YoutubeJob {
		QString videoId;
		YoutubeClient* client = nullptr;
		QList<QPointer<QTcpSocket>> sockets;
	};

	struct CachedResolution {
		QString mediaUrl;
		qint64 timestamp = 0;
	};

	QSet<QString> newlyAddedFiles;  // Holds cantata strema filenames as added to MPD via "add"
	QMap<qint32, QString> streamIds;// Maps MPD playqueue song ID to fileName
	QString cfgInterface;
	QString mpdAddr;
	bool terminated;
	QElapsedTimer youtubeCacheTimer;
	QList<YoutubeJob*> youtubeJobs;
	QHash<QString, CachedResolution> youtubeCache;
};

#endif
