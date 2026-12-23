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
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

static const int constSearchTimeout = 60 * 1000;
static const int constResolveTimeout = 30 * 1000;
static const int constResolveBudget = 45 * 1000;
static const int constProbeTimeout = 8 * 1000;
// Freshly issued googlevideo URLs can reject requests for several seconds.
// Probe immediately, then again after 2s and 6s before trying another client.
static const int constProbeRetryDelays[] = {2000, 4000};
static const int constMaxExtractionAttempts = 2;
static const int constMaxResults = 50;
static const char* constEnvVar = "CANTATA_YTDLP";
static const QLatin1String constScheme("cantata-stream-youtube");

static QStringList resolveArguments(const QString& videoId, const QString& excludeClient = QString())
{
	QStringList args;
	args << QLatin1String("--no-config") << QLatin1String("--no-playlist") << QLatin1String("--no-warnings")
	     << QLatin1String("--skip-download") << QLatin1String("--format") << QLatin1String("bestaudio/best")
	     << QLatin1String("--get-url");
	if (!excludeClient.isEmpty()) {
		args << QLatin1String("--extractor-args") << QStringLiteral("youtube:player_client=default,-") + excludeClient;
	}
	args << QStringLiteral("https://www.youtube.com/watch?v=") + videoId;
	return args;
}

static QString extractMediaUrl(const QByteArray& output)
{
	for (const QString& line : QString::fromUtf8(output).split(QLatin1Char('\n'))) {
		const QString url = line.trimmed();
		const QUrl parsed(url);
		if (parsed.isValid() && (QLatin1String("http") == parsed.scheme() || QLatin1String("https") == parsed.scheme())) {
			return url;
		}
	}
	return QString();
}

static QString playerClientToExclude(const QString& mediaUrl)
{
	// The media URL's "c" parameter identifies the player client that issued it.
	// On fallback, remove that client from yt-dlp's current defaults instead of
	// pinning a client name, so later yt-dlp releases remain usable.
	const QUrlQuery query{QUrl(mediaUrl)};
	const QString client = query.queryItemValue(QStringLiteral("c"));
	if (client == QLatin1String("TVHTML5")) {
		return QStringLiteral("tv_samsung");
	}
	if (client == QLatin1String("VISIONOS")) {
		return QStringLiteral("visionos");
	}
	if (client == QLatin1String("WEB")) {
		return QStringLiteral("web");
	}
	if (client == QLatin1String("MWEB")) {
		return QStringLiteral("mweb");
	}
	if (client == QLatin1String("WEB_EMBEDDED_PLAYER")) {
		return QStringLiteral("web_embedded");
	}
	if (client == QLatin1String("ANDROID")) {
		return QStringLiteral("android");
	}
	if (client == QLatin1String("ANDROID_VR")) {
		return QStringLiteral("android_vr");
	}
	if (client == QLatin1String("IOS")) {
		return QStringLiteral("ios");
	}
	return QString();
}

static bool isRetryableProbeFailure(int status)
{
	return 0 == status || 403 == status || 408 == status || 429 == status || status >= 500;
}

static const QLatin1String constRangeQueryItem("range");
static const QLatin1String constClenQueryItem("clen");

static qint64 parseContentRangeTotal(const QByteArray& contentRange)
{
	// e.g. "bytes 0-1/4304334"
	const int slash = contentRange.lastIndexOf('/');
	if (slash < 0) {
		return 0;
	}
	bool ok = false;
	const qint64 total = contentRange.mid(slash + 1).trimmed().toLongLong(&ok);
	return ok && total > 0 ? total : 0;
}

static qint64 mediaSizeFromUrl(const QString& url)
{
	bool ok = false;
	const qint64 size = QUrlQuery(QUrl(url)).queryItemValue(constClenQueryItem).toLongLong(&ok);
	return ok && size > 0 ? size : 0;
}

static bool signatureAllowsRange(const QUrl& url)
{
	const QUrlQuery query(url);
	// A googlevideo signature only covers the parameters listed in its
	// corresponding *params parameter. Appending range is safe only when
	// each present signature has such a list and none of them includes range.
	struct SignatureParams {
		const char* signature;
		const char* params;
	};
	static const SignatureParams pairs[] = {
			{"sig", "sparams"},
			{"signature", "sparams"},
			{"lsig", "lsparams"}};
	for (const SignatureParams& pair : pairs) {
		if (!query.hasQueryItem(QLatin1String(pair.signature))) {
			continue;
		}
		if (!query.hasQueryItem(QLatin1String(pair.params))) {
			return false;
		}
		const QString params = query.queryItemValue(QLatin1String(pair.params), QUrl::FullyDecoded);
		for (const QString& param : params.split(QLatin1Char(','))) {
			if (param.trimmed() == constRangeQueryItem) {
				return false;
			}
		}
	}
	return true;
}

static bool isPlaylistUrl(const QUrl& url)
{
	if (url.path().endsWith(QLatin1String(".m3u8"), Qt::CaseInsensitive)) {
		return true;
	}
	const QString mime = QUrlQuery(url).queryItemValue(QLatin1String("mime"), QUrl::FullyDecoded).toLower();
	return mime.contains(QLatin1String("mpegurl"));
}

// YouTube's googlevideo servers can reset an unbounded GET before the end of
// the file. MPD's curl input plugin only sends a Range header when seeking,
// so normal playback used to receive a truncated stream, which ffmpeg
// reported as a premature end and MPD turned into a skip to the next track.
// Asking for the complete byte range explicitly (as yt-dlp's DASH downloads
// and the YouTube web player do) keeps the transfer complete. A Range request
// header, such as the one MPD sends when seeking, still takes precedence over
// this query parameter.
static QString addFullByteRange(const QString& url, qint64 totalSize)
{
	if (totalSize <= 0) {
		return url;
	}
	const QUrl parsed(url);
	if (!parsed.isValid()) {
		return url;
	}
	const QString scheme = parsed.scheme().toLower();
	const QString host = parsed.host().toLower();
	if ((scheme != QLatin1String("http") && scheme != QLatin1String("https"))
	    || (host != QLatin1String("googlevideo.com") && !host.endsWith(QLatin1String(".googlevideo.com")))) {
		return url;
	}
	const QString path = parsed.path();
	// Direct googlevideo media files use /videoplayback. HLS manifests and
	// live segment paths (e.g. /videoplayback/id/.../file/seg.ts) are not
	// direct files and must not receive this parameter.
	if (path != QLatin1String("/videoplayback") || isPlaylistUrl(parsed)) {
		return url;
	}
	// yt-dlp's direct googlevideo formats do not carry a range parameter.
	// Leave an existing one alone rather than risking a signed-URL mismatch
	// or the first of two duplicate range parameters silently winning.
	if (QUrlQuery(parsed).hasQueryItem(constRangeQueryItem) || !signatureAllowsRange(parsed)) {
		return url;
	}
	// Media URLs normally have no fragment; keep one intact if it ever does.
	const int hashPos = url.indexOf(QLatin1Char('#'));
	const QString base = hashPos >= 0 ? url.left(hashPos) : url;
	const QString fragment = hashPos >= 0 ? url.mid(hashPos) : QString();
	const QChar separator = base.contains(QLatin1Char('?')) ? QLatin1Char('&') : QLatin1Char('?');
	return base + separator + QLatin1String("range=0-") + QString::number(totalSize - 1) + fragment;
}

YoutubeClient::YoutubeClient(QObject* parent)
	: QObject(parent), process(nullptr), timeoutTimer(new QTimer(this)), resolveTimer(new QTimer(this)), probeTimer(new QTimer(this)), retryTimer(new QTimer(this)), network(nullptr), probeReply(nullptr),
	  operation(None), searchRequested(0), extractionAttempt(0), probeAttempt(0)
{
	timeoutTimer->setSingleShot(true);
	connect(timeoutTimer, &QTimer::timeout, this, &YoutubeClient::timeout);
	resolveTimer->setSingleShot(true);
	connect(resolveTimer, &QTimer::timeout, this, &YoutubeClient::resolveTimeout);
	probeTimer->setSingleShot(true);
	connect(probeTimer, &QTimer::timeout, this, &YoutubeClient::probeTimeout);
	retryTimer->setSingleShot(true);
	connect(retryTimer, &QTimer::timeout, this, &YoutubeClient::startProbe);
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

bool YoutubeClient::isValidVideoId(const QString& id)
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
	return isValidVideoId(id) ? id : QString();
}

void YoutubeClient::search(const QString& query, int maxResults, int offset)
{
	cancel();
	const int count = qBound(1, maxResults, constMaxResults);
	const int start = qMax(0, offset);
	QStringList args;
	args << QLatin1String("--no-config") << QLatin1String("--flat-playlist") << QLatin1String("--dump-json")
	     << QLatin1String("--skip-download") << QLatin1String("--no-warnings");
	if (start > 0) {
		args << QLatin1String("--playlist-items") << QStringLiteral("%1-%2").arg(start + 1).arg(start + count);
	}
	args << QStringLiteral("ytsearch%1:%2").arg(start + count).arg(query);
	searchRequested = count;
	startProcess(Search, args);
}

void YoutubeClient::resolve(const QString& id)
{
	cancel();
	if (!isValidVideoId(id)) {
		Q_EMIT error(tr("Invalid YouTube video identifier."));
		return;
	}
	videoId = id;
	extractionAttempt = 0;
	resolveTimer->start(constResolveBudget);
	startProcess(Resolve, resolveArguments(videoId));
}

void YoutubeClient::startProcess(Operation op, const QStringList& args)
{
	const QString exe = executable();
	if (exe.isEmpty()) {
		cleanup();
		Q_EMIT error(tr("yt-dlp was not found. Install yt-dlp and ensure it is available in PATH."));
		return;
	}

	cleanupProcess();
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

void YoutubeClient::cleanupProcess()
{
	timeoutTimer->stop();
	if (process) {
		QProcess* p = process;
		process = nullptr;
		disconnect(p, nullptr, this, nullptr);
		if (QProcess::NotRunning != p->state()) {
			p->kill();
			p->waitForFinished(1000);
		}
		p->deleteLater();
	}
}

void YoutubeClient::stopProbe()
{
	probeTimer->stop();
	retryTimer->stop();
	if (probeReply) {
		QNetworkReply* r = probeReply;
		probeReply = nullptr;
		disconnect(r, nullptr, this, nullptr);
		r->abort();
		r->deleteLater();
	}
}

void YoutubeClient::cleanup()
{
	cleanupProcess();
	stopProbe();
	resolveTimer->stop();
	operation = None;
	videoId.clear();
	mediaUrl.clear();
	searchRequested = 0;
	extractionAttempt = 0;
	probeAttempt = 0;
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

void YoutubeClient::resolveTimeout()
{
	if (Resolve != operation) {
		return;
	}
	cleanup();
	Q_EMIT error(tr("YouTube resolution timed out."));
}

void YoutubeClient::startProbe()
{
	if (mediaUrl.isEmpty()) {
		cleanup();
		Q_EMIT error(tr("yt-dlp did not return a playable stream URL."));
		return;
	}
	if (!network) {
		network = new QNetworkAccessManager(this);
	}

	QNetworkRequest request{QUrl(mediaUrl)};
	request.setRawHeader("Range", "bytes=0-1");
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
	request.setMaximumRedirectsAllowed(5);
	probeReply = network->get(request);
	connect(probeReply, &QNetworkReply::metaDataChanged, this, &YoutubeClient::probeMetaDataChanged);
	connect(probeReply, &QNetworkReply::finished, this, &YoutubeClient::probeFinished);
	probeTimer->start(constProbeTimeout);
}

void YoutubeClient::probeMetaDataChanged()
{
	QNetworkReply* reply = qobject_cast<QNetworkReply*>(sender());
	if (!reply || reply != probeReply) {
		return;
	}
	const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	if (status >= 200 && status < 300) {
		finishProbeSuccess();
	}
	else if (status >= 400) {
		probeFailed(status, reply->errorString(), isRetryableProbeFailure(status));
	}
}

void YoutubeClient::probeFinished()
{
	QNetworkReply* reply = qobject_cast<QNetworkReply*>(sender());
	if (!reply || reply != probeReply) {
		return;
	}
	const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	if (status >= 200 && status < 300) {
		finishProbeSuccess();
	}
	else {
		probeFailed(status, reply->errorString(), isRetryableProbeFailure(status));
	}
}

void YoutubeClient::probeTimeout()
{
	if (!probeReply) {
		return;
	}
	probeFailed(0, tr("request timed out"), true);
}

void YoutubeClient::finishProbeSuccess()
{
	// The probe's 206 response reports the total media size; fall back to the
	// URL's clen parameter when Content-Range is unavailable.
	qint64 totalSize = probeReply ? parseContentRangeTotal(probeReply->rawHeader("Content-Range")) : 0;
	if (totalSize <= 0) {
		totalSize = mediaSizeFromUrl(mediaUrl);
	}
	const QString url = addFullByteRange(mediaUrl, totalSize);
	cleanup();
	Q_EMIT resolveFinished(url);
}

void YoutubeClient::probeFailed(int status, const QString& detail, bool retryable)
{
	stopProbe();

	if (retryable && probeAttempt < static_cast<int>(sizeof(constProbeRetryDelays) / sizeof(constProbeRetryDelays[0]))) {
		retryTimer->start(constProbeRetryDelays[probeAttempt++]);
		return;
	}

	QString message;
	if (403 == status) {
		message = tr("YouTube rejected the resolved media URL (HTTP 403).");
	}
	else if (429 == status) {
		message = tr("YouTube rate-limited the resolved media URL (HTTP 429).");
	}
	else if (status > 0) {
		message = tr("YouTube media URL validation failed (HTTP %1).").arg(status);
	}
	else {
		message = tr("Could not validate the resolved YouTube media URL: %1").arg(detail.isEmpty() ? tr("request failed") : detail);
	}

	if (extractionAttempt + 1 < constMaxExtractionAttempts) {
		startFallbackResolution();
		return;
	}

	cleanup();
	Q_EMIT error(message);
}

void YoutubeClient::startFallbackResolution()
{
	const QString excludeClient = playerClientToExclude(mediaUrl);
	++extractionAttempt;
	mediaUrl.clear();
	probeAttempt = 0;
	startProcess(Resolve, resolveArguments(videoId, excludeClient));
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
	const int searchCount = searchRequested;
	cleanupProcess();

	if (QProcess::NormalExit != exitStatus || 0 != exitCode) {
		cleanup();
		Q_EMIT error(errorText(err, exitCode));
		return;
	}

	if (Search == op) {
		cleanup();
		QList<YoutubeResult> results;
		QSet<QString> seen;
		int returned = 0;
		for (const QString& line : QString::fromUtf8(out).split(QLatin1Char('\n'))) {
			QJsonParseError parseError;
			const QJsonDocument doc = QJsonDocument::fromJson(line.trimmed().toUtf8(), &parseError);
			if (QJsonParseError::NoError != parseError.error || !doc.isObject()) {
				continue;
			}
			++returned;
			const QJsonObject obj = doc.object();
			YoutubeResult result;
			result.id = obj.value(QStringLiteral("id")).toString();
			if (!isValidVideoId(result.id) || seen.contains(result.id)) {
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
		Q_EMIT searchFinished(results, searchCount > 0 && returned >= searchCount);
		return;
	}

	if (Resolve == op) {
		const QString url = extractMediaUrl(out);
		if (!url.isEmpty()) {
			mediaUrl = url;
			probeAttempt = 0;
			startProbe();
			return;
		}
		cleanup();
		Q_EMIT error(tr("yt-dlp did not return a playable stream URL."));
	}
}
