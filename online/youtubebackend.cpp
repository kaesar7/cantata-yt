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

#include "youtubebackend.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

static const int constSearchTimeout = 60 * 1000;
static const int constResolveTimeout = 30 * 1000;
static const int constMaxResults = 50;
static const char* constEnvVar = "CANTATA_YTDLP";
static const QLatin1String constScheme("cantata-stream-youtube");

YoutubeClient::YoutubeClient(QObject* parent)
	: QObject(parent), process(nullptr), timeoutTimer(new QTimer(this)), operation(None)
{
	timeoutTimer->setSingleShot(true);
	connect(timeoutTimer, &QTimer::timeout, this, &YoutubeClient::timeout);
}

YoutubeClient::~YoutubeClient()
{
	cancel();
}

QString YoutubeClient::executable()
{
	const QString env = qEnvironmentVariable(constEnvVar).trimmed();
	return env.isEmpty() ? QStandardPaths::findExecutable(QStringLiteral("yt-dlp")) : env;
}

bool YoutubeClient::isAvailable()
{
	return !executable().isEmpty();
}

bool YoutubeClient::validVideoId(const QString& id)
{
	static const QRegularExpression regex(QLatin1String("^[A-Za-z0-9_-]{11}$"));
	return regex.match(id).hasMatch();
}

QString YoutubeClient::pseudoUrl(const QString& videoId)
{
	return QLatin1String("cantata-stream-youtube:///") + videoId;
}

bool YoutubeClient::isPseudoUrl(const QString& url)
{
	return constScheme == QUrl(url).scheme();
}

QString YoutubeClient::videoIdFromPseudoUrl(const QString& url)
{
	QUrl u(url);
	if (u.scheme() != constScheme) {
		return QString();
	}
	QString id = u.path();
	if (id.startsWith(QLatin1Char('/'))) {
		id.remove(0, 1);
	}
	return validVideoId(id) ? id : QString();
}

void YoutubeClient::search(const QString& query, int maxResults)
{
	QStringList args;
	args << QLatin1String("--no-config") << QLatin1String("--flat-playlist") << QLatin1String("--dump-json")
	     << QLatin1String("--skip-download") << QLatin1String("--no-warnings");
	args << QStringLiteral("ytsearch%1:%2").arg(qBound(1, maxResults, constMaxResults)).arg(query);
	start(Search, args);
}

void YoutubeClient::resolve(const QString& videoId)
{
	if (!validVideoId(videoId)) {
		cleanup();
		Q_EMIT error(tr("Invalid YouTube video identifier."));
		return;
	}
	QStringList args;
	args << QLatin1String("--no-config") << QLatin1String("--no-playlist") << QLatin1String("--no-warnings")
	     << QLatin1String("--skip-download") << QLatin1String("--format") << QLatin1String("bestaudio/best")
	     << QLatin1String("--get-url") << QStringLiteral("https://www.youtube.com/watch?v=") + videoId;
	start(Resolve, args);
}

void YoutubeClient::start(Operation op, const QStringList& args)
{
	cancel();
	const QString exe = executable();
	if (exe.isEmpty()) {
		Q_EMIT error(tr("yt-dlp was not found. Install yt-dlp and ensure it is available in PATH."));
		return;
	}

	operation = op;
	process = new QProcess(this);
	process->setProcessChannelMode(QProcess::SeparateChannels);
	connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, &YoutubeClient::processFinished);
	connect(process, &QProcess::errorOccurred, this, &YoutubeClient::processError);
	process->start(exe, args);
	timeoutTimer->start(Search == op ? constSearchTimeout : constResolveTimeout);
}

void YoutubeClient::cancel()
{
	cleanup();
}

void YoutubeClient::cleanup()
{
	timeoutTimer->stop();
	if (process) {
		QProcess* p = process;
		process = nullptr;
		disconnect(p, nullptr, this, nullptr);
		if (QProcess::NotRunning != p->state()) {
			p->kill();
		}
		p->deleteLater();
	}
	operation = None;
}

void YoutubeClient::processError(QProcess::ProcessError err)
{
	QProcess* p = qobject_cast<QProcess*>(sender());
	if (p != process || QProcess::FailedToStart != err) {
		return;
	}
	const QString message = tr("Unable to run yt-dlp: %1").arg(p->errorString());
	cleanup();
	Q_EMIT error(message);
}

void YoutubeClient::timeout()
{
	if (!process) {
		return;
	}
	const QString message = Search == operation ? tr("yt-dlp search timed out.") : tr("yt-dlp took too long to resolve the stream.");
	cleanup();
	Q_EMIT error(message);
}

QString YoutubeClient::errorText(const QByteArray& stderrData, int exitCode)
{
	QStringList lines = QString::fromUtf8(stderrData).split(QLatin1Char('\n'));
	QString message;
	for (int i = lines.count() - 1; i >= 0; --i) {
		QString line = lines.at(i).trimmed();
		if (line.startsWith(QLatin1String("ERROR:"))) {
			message = line.mid(6).trimmed();
			break;
		}
		if (message.isEmpty() && !line.isEmpty()) {
			message = line;
		}
	}
	if (message.isEmpty()) {
		message = tr("yt-dlp exited with code %1.").arg(exitCode);
	}
	if (message.length() > 300) {
		message = message.left(297) + QLatin1String("...");
	}
	return message;
}

void YoutubeClient::processFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
	QProcess* p = qobject_cast<QProcess*>(sender());
	if (p != process) {
		return;
	}

	const QByteArray out = p->readAllStandardOutput();
	const QByteArray err = p->readAllStandardError();
	const Operation op = operation;
	cleanup();

	if (QProcess::NormalExit != exitStatus || 0 != exitCode) {
		Q_EMIT error(errorText(err, exitCode));
		return;
	}

	if (Search == op) {
		QList<YoutubeResult> results;
		QSet<QString> seen;
		for (const QString& line : QString::fromUtf8(out).split(QLatin1Char('\n'))) {
			QJsonParseError parseError;
			const QJsonDocument doc = QJsonDocument::fromJson(line.trimmed().toUtf8(), &parseError);
			if (QJsonParseError::NoError != parseError.error || !doc.isObject()) {
				continue;
			}
			const QJsonObject obj = doc.object();
			YoutubeResult result;
			result.id = obj.value(QStringLiteral("id")).toString();
			if (!validVideoId(result.id) || seen.contains(result.id)) {
				continue;
			}
			result.title = obj.value(QStringLiteral("title")).toString().trimmed();
			result.channel = obj.value(QStringLiteral("channel")).toString().trimmed();
			if (result.channel.isEmpty()) {
				result.channel = obj.value(QStringLiteral("uploader")).toString().trimmed();
			}
			result.duration = qRound(obj.value(QStringLiteral("duration")).toDouble());
			if (result.title.isEmpty()) {
				result.title = result.id;
			}
			if (result.channel.isEmpty()) {
				result.channel = QLatin1String("YouTube");
			}
			seen.insert(result.id);
			results.append(result);
		}
		Q_EMIT searchFinished(results);
		return;
	}

	if (Resolve == op) {
		for (const QString& line : QString::fromUtf8(out).split(QLatin1Char('\n'))) {
			const QString url = line.trimmed();
			const QUrl parsed(url);
			if (parsed.isValid() && (QLatin1String("http") == parsed.scheme() || QLatin1String("https") == parsed.scheme())) {
				Q_EMIT resolveFinished(url);
				return;
			}
		}
		Q_EMIT error(tr("yt-dlp did not return a playable stream URL."));
	}
}
