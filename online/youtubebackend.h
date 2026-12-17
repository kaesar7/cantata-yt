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

#ifndef YOUTUBE_BACKEND_H
#define YOUTUBE_BACKEND_H

#include <QList>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

struct YoutubeResult {
	QString id;
	QString title;
	QString channel;
	int duration = 0;
};

class YoutubeClient : public QObject {
	Q_OBJECT

public:
	enum Operation {
		None,
		Search,
		Resolve
	};

	explicit YoutubeClient(QObject* parent = nullptr);
	~YoutubeClient() override;

	static QString executable();
	static bool isAvailable();
	static QString pseudoUrl(const QString& videoId);
	static bool isPseudoUrl(const QString& url);
	static QString videoIdFromPseudoUrl(const QString& url);
	static bool isValidVideoId(const QString& id);
	static QString resolveSync(const QString& videoId, QString* errorMessage = nullptr, int timeoutMs = 45000);
	static constexpr int constSearchPageSize = 25;

	// offset is the number of search results to skip.
	void search(const QString& query, int maxResults = constSearchPageSize, int offset = 0);
	void resolve(const QString& videoId);
	void cancel();

Q_SIGNALS:
	// hasMore is true if the page was full and further results may exist.
	void searchFinished(const QList<YoutubeResult>& results, bool hasMore);
	void resolveFinished(const QString& url);
	void error(const QString& message);

private Q_SLOTS:
	void processFinished(int exitCode, QProcess::ExitStatus exitStatus);
	void processError(QProcess::ProcessError error);
	void timeout();
	void probeMetaDataChanged();
	void probeFinished();
	void probeTimeout();

private:
	void startProcess(Operation op, const QStringList& args);
	void cleanupProcess();
	void stopProbe();
	void cleanup();
	void startProbe();
	void finishProbeSuccess();
	void probeFailed(int status, const QString& detail, bool retryable);
	void startFallbackResolution();
	static QString errorText(const QByteArray& stderrData, int exitCode);

private:
	QProcess* process;
	QTimer* timeoutTimer;
	QTimer* probeTimer;
	QTimer* retryTimer;
	QNetworkAccessManager* network;
	QNetworkReply* probeReply;
	Operation operation;
	QString videoId;
	QString mediaUrl;
	int searchRequested;
	int extractionAttempt;
	int probeAttempt;
};

#endif
