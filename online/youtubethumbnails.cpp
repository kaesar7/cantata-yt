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

#include "youtubethumbnails.h"
#include "gui/settings.h"
#include "mpd-interface/song.h"
#include "network/networkaccessmanager.h"
#include "online/youtubebackend.h"
#include "support/globalstatic.h"
#include "support/utils.h"
#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <cmath>

static const int constLowMaxWidth = 480;
static const int constLowMaxHeight = 270;
static const int constHighMaxWidth = 1280;
static const int constHighMaxHeight = 720;
static const int constLowTimeoutMs = 8000;
static const int constHighTimeoutMs = 12000;
static const int constMaxConcurrent = 4;
static const qint64 constMaxJobMs = 25000;
static const qint64 constCacheTtlMs = 7LL * 24 * 60 * 60 * 1000;
static const qint64 constPermanentFailureMs = 24LL * 60 * 60 * 1000;
static const qint64 constTransientFailureMs = 5LL * 60 * 1000;
static const qint64 constMaxCacheBytes = 256LL * 1024 * 1024;
static const qint64 constPruneToBytes = 200LL * 1024 * 1024;
static const int constMaxImageBytes = 4 * 1024 * 1024;

GLOBAL_STATIC(YoutubeThumbnails, instance)

static bool isSixteenNine(int width, int height)
{
	return width >= 160 && height >= 90 && width <= 4096 && height <= 4096 &&
	       std::fabs((double)width / (double)height - (16.0 / 9.0)) <= 0.04;
}

static bool isBlankImage(const QImage& image)
{
	const QImage sample = image.scaled(16, 9, Qt::IgnoreAspectRatio, Qt::FastTransformation).convertToFormat(QImage::Format_Grayscale8);
	int minVal = 255;
	int maxVal = 0;
	qint64 sum = 0;
	int count = 0;
	for (int y = 0; y < sample.height(); ++y) {
		const uchar* line = sample.constScanLine(y);
		for (int x = 0; x < sample.width(); ++x) {
			const int v = line[x];
			minVal = qMin(minVal, v);
			maxVal = qMax(maxVal, v);
			sum += v;
			++count;
		}
	}
	return count == 0 || (maxVal - minVal) < 10 || (sum / count) < 8;
}

YoutubeThumbnails::YoutubeThumbnails()
	: QObject(nullptr), maintenanceTimer(new QTimer(this)), lastPrune(0)
{
	memoryCache.setMaxCost(64 * 1024 * 1024);
	maintenanceTimer->setInterval(24 * 60 * 60 * 1000);
	connect(maintenanceTimer, &QTimer::timeout, this, &YoutubeThumbnails::maintenance);
	maintenanceTimer->start();
	QTimer::singleShot(60000, this, &YoutubeThumbnails::maintenance);
}

YoutubeThumbnails::~YoutubeThumbnails()
{
	for (auto it = activeJobs.constBegin(); it != activeJobs.constEnd(); ++it) {
		if (NetworkJob* job = it.key()) {
			job->disconnect(this);
			job->cancelAndDelete();
		}
	}
	activeJobs.clear();
}

QString YoutubeThumbnails::videoIdFromUrl(const QString& raw, bool allowBareId)
{
	QString s = raw.trimmed();
	if (s.isEmpty()) {
		return QString();
	}
	if (allowBareId && YoutubeClient::isValidVideoId(s)) {
		return s;
	}

	// Optional identity hint for direct-fallback URLs: ...#StreamName=...&YoutubeId=<id>
	const QString hinted = Utils::hashParams(s).value(QLatin1String("YoutubeId"));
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

QString YoutubeThumbnails::videoIdFromSong(const Song& song)
{
	return videoIdFromUrl(song.file, song.isStream());
}

bool YoutubeThumbnails::isValidVideoId(const QString& id)
{
	return YoutubeClient::isValidVideoId(id);
}

QString YoutubeThumbnails::cacheDir(bool create) const
{
	return Utils::cacheDir(QLatin1String("youtube-thumbnails/"), create);
}

QString YoutubeThumbnails::cachePath(const QString& videoId, Tier tier) const
{
	if (!isValidVideoId(videoId)) {
		return QString();
	}
	const QString dir = cacheDir(false);
	if (dir.isEmpty()) {
		return QString();
	}
	return dir + videoId + (tier == Low ? QLatin1String("_lq.jpg") : QLatin1String("_hq.jpg"));
}

QString YoutubeThumbnails::jobKey(const QString& videoId, Tier tier) const
{
	return videoId + (tier == Low ? QLatin1String("|l") : QLatin1String("|h"));
}

QStringList YoutubeThumbnails::candidates(Tier tier) const
{
	if (tier == Low) {
		return QStringList() << QStringLiteral("mqdefault.jpg");
	}
	return QStringList() << QStringLiteral("maxresdefault.jpg") << QStringLiteral("hq720.jpg")
	                     << QStringLiteral("maxres1.jpg") << QStringLiteral("maxres2.jpg")
	                     << QStringLiteral("maxres3.jpg") << QStringLiteral("oar2.jpg")
	                     << QStringLiteral("mqdefault.jpg");
}

QImage YoutubeThumbnails::cachedImage(const QString& videoId, Tier tier)
{
	if (!isValidVideoId(videoId)) {
		return QImage();
	}
	const QString key = jobKey(videoId, tier);
	if (QImage* cached = memoryCache.object(key)) {
		return *cached;
	}
	const QString file = cachedFile(videoId, tier);
	if (file.isEmpty()) {
		return QImage();
	}
	QImage image(file);
	if (image.isNull() || !isSixteenNine(image.width(), image.height())) {
		QFile::remove(file);
		return QImage();
	}
	memoryCache.insert(key, new QImage(image), qMax(1, (int)image.sizeInBytes()));
	return image;
}

QString YoutubeThumbnails::cachedFile(const QString& videoId, Tier tier) const
{
	const QString file = cachePath(videoId, tier);
	if (file.isEmpty()) {
		return QString();
	}
	const QFileInfo info(file);
	return info.exists() && info.isFile() && info.size() >= 64 ? file : QString();
}

QString YoutubeThumbnails::bestCachedFile(const QString& videoId) const
{
	const QString high = cachedFile(videoId, High);
	return !high.isEmpty() ? high : cachedFile(videoId, Low);
}

bool YoutubeThumbnails::isStale(const QString& file) const
{
	const QFileInfo info(file);
	return info.exists() && info.lastModified().msecsTo(QDateTime::currentDateTime()) > constCacheTtlMs;
}

QImage YoutubeThumbnails::image(const QString& videoId, Tier tier, Priority priority)
{
	if (!isValidVideoId(videoId)) {
		return QImage();
	}
	const QImage cached = cachedImage(videoId, tier);
	const QString file = cachedFile(videoId, tier);
	if (cached.isNull() || (!file.isEmpty() && isStale(file))) {
		request(videoId, tier, priority);
	}
	return cached;
}

void YoutubeThumbnails::request(const QString& videoId, Tier tier, Priority priority)
{
	if (!isValidVideoId(videoId)) {
		return;
	}
	// Existing user preference: "Fetch covers" is the opt-out for all network artwork.
	if (!Settings::self()->fetchCovers()) {
		return;
	}
	const QString key = jobKey(videoId, tier);
	auto existing = jobs.find(key);
	if (existing != jobs.end()) {
		if (priority > existing.value().priority) {
			existing.value().priority = priority;
		}
		pump();
		return;
	}

	const QString file = cachedFile(videoId, tier);
	if (!file.isEmpty() && !isStale(file)) {
		return;
	}
	if (isNegativeCached(key)) {
		return;
	}
	if (priority < HighPriority && videoId == currentVideoId) {
		priority = HighPriority;
	}

	Job job;
	job.videoId = videoId;
	job.tier = tier;
	job.priority = priority;
	job.startTime = QDateTime::currentMSecsSinceEpoch();
	jobs.insert(key, job);
	queue.append(key);
	pump();
}

void YoutubeThumbnails::setCurrentVideo(const QString& videoId)
{
	currentVideoId = isValidVideoId(videoId) ? videoId : QString();
	if (currentVideoId.isEmpty()) {
		return;
	}
	for (auto it = jobs.begin(); it != jobs.end(); ++it) {
		if (it.value().videoId == currentVideoId && it.value().priority < HighPriority) {
			it.value().priority = HighPriority;
		}
	}
	pump();
}

void YoutubeThumbnails::clearCurrentVideo()
{
	currentVideoId.clear();
}

void YoutubeThumbnails::cancelListRequests()
{
	QStringList toCancel;
	for (auto it = jobs.constBegin(); it != jobs.constEnd(); ++it) {
		if (it.value().tier == Low && it.value().videoId != currentVideoId) {
			toCancel.append(it.key());
		}
	}
	for (const QString& key : toCancel) {
		cancelJob(key);
		jobs.remove(key);
		queue.removeAll(key);
	}
	if (!toCancel.isEmpty()) {
		pump();
	}
}

bool YoutubeThumbnails::isNegativeCached(const QString& key) const
{
	const auto it = failedUntil.constFind(key);
	return it != failedUntil.constEnd() && it.value() > QDateTime::currentMSecsSinceEpoch();
}

void YoutubeThumbnails::rememberFailure(const QString& key, bool permanent)
{
	failedUntil.insert(key, QDateTime::currentMSecsSinceEpoch() + (permanent ? constPermanentFailureMs : constTransientFailureMs));
}

void YoutubeThumbnails::pump()
{
	if (!queue.isEmpty() && !Settings::self()->fetchCovers()) {
		for (const QString& key : queue) {
			cancelJob(key);
			jobs.remove(key);
		}
		queue.clear();
		return;
	}
	while (activeJobs.count() < constMaxConcurrent && !queue.isEmpty()) {
		int bestIndex = -1;
		int bestScore = -1;
		for (int i = 0; i < queue.count(); ++i) {
			const QString key = queue.at(i);
			auto it = jobs.find(key);
			if (it == jobs.end() || it.value().active) {
				queue.removeAt(i);
				--i;
				continue;
			}
			if (isNegativeCached(key)) {
				jobs.erase(it);
				queue.removeAt(i);
				--i;
				continue;
			}
			int score = it.value().priority;
			if (it.value().videoId == currentVideoId) {
				score += 10;
			}
			if (score > bestScore) {
				bestScore = score;
				bestIndex = i;
			}
		}
		if (bestIndex < 0) {
			break;
		}
		const QString key = queue.takeAt(bestIndex);
		startJob(key);
	}
}

bool YoutubeThumbnails::startJob(const QString& key)
{
	auto it = jobs.find(key);
	if (it == jobs.end()) {
		return false;
	}
	Job& job = it.value();
	const QStringList chain = candidates(job.tier);
	if (job.candidate < 0 || job.candidate >= chain.count()) {
		failJob(key, true);
		return false;
	}
	if (job.startTime > 0 && QDateTime::currentMSecsSinceEpoch() - job.startTime > constMaxJobMs) {
		failJob(key, false);
		return false;
	}

	QUrl url;
	url.setScheme(QLatin1String("https"));
	url.setHost(QLatin1String("i.ytimg.com"));
	url.setPath(QLatin1String("/vi/") + job.videoId + QLatin1Char('/') + chain.at(job.candidate));
	QNetworkRequest req(url);
	req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);

	NetworkJob* reply = NetworkAccessManager::self()->get(req, job.tier == Low ? constLowTimeoutMs : constHighTimeoutMs);
	if (!reply) {
		failJob(key, false);
		return false;
	}
	job.networkJob = reply;
	job.active = true;
	activeJobs.insert(reply, key);
	connect(reply, &NetworkJob::finished, this, &YoutubeThumbnails::jobFinished);
	return true;
}

void YoutubeThumbnails::jobFinished()
{
	NetworkJob* reply = qobject_cast<NetworkJob*>(sender());
	if (!reply) {
		return;
	}
	auto activeIt = activeJobs.find(reply);
	if (activeIt == activeJobs.end()) {
		reply->deleteLater();
		return;
	}
	const QString key = activeIt.value();
	activeJobs.erase(activeIt);

	const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	const QNetworkReply::NetworkError error = reply->error();
	const QByteArray data = reply->readAll();
	reply->deleteLater();

	auto jobIt = jobs.find(key);
	if (jobIt == jobs.end()) {
		pump();
		return;
	}
	jobIt.value().active = false;
	jobIt.value().networkJob = nullptr;

	if (status == 200 && QNetworkReply::NoError == error) {
		const QString candidate = candidates(jobIt.value().tier).value(jobIt.value().candidate);
		const QImage image = decodeCandidate(data, candidate, jobIt.value().tier);
		if (!image.isNull()) {
			completeJob(key, image);
			pump();
			return;
		}
		advanceJob(key, false);
		return;
	}
	if (status == 404 || status == 410 || status == 403) {
		advanceJob(key, false);
		return;
	}
	const bool transient = status == 0 || status == 408 || status == 429 || status >= 500 || QNetworkReply::NoError != error;
	advanceJob(key, transient);
}

void YoutubeThumbnails::advanceJob(const QString& key, bool transient)
{
	auto it = jobs.find(key);
	if (it == jobs.end()) {
		return;
	}
	Job& job = it.value();
	queue.removeAll(key);
	if (transient) {
		if (job.retries < 1) {
			++job.retries;
			queue.append(key);
			pump();
			return;
		}
		failJob(key, false);
		return;
	}
	job.retries = 0;
	++job.candidate;
	if (job.candidate < candidates(job.tier).count()) {
		queue.append(key);
		pump();
		return;
	}
	failJob(key, true);
}

void YoutubeThumbnails::completeJob(const QString& key, const QImage& image)
{
	auto it = jobs.find(key);
	if (it == jobs.end()) {
		return;
	}
	const Job job = it.value();
	jobs.erase(it);
	queue.removeAll(key);
	failedUntil.remove(key);

	saveCacheFile(job.videoId, job.tier, image);
	memoryCache.insert(key, new QImage(image), qMax(1, (int)image.sizeInBytes()));
	emit ready(job.videoId, job.tier);
	pruneCacheIfNeeded();
}

void YoutubeThumbnails::failJob(const QString& key, bool permanent)
{
	auto it = jobs.find(key);
	if (it == jobs.end()) {
		return;
	}
	const Job job = it.value();
	cancelJob(key);
	jobs.erase(it);
	queue.removeAll(key);
	rememberFailure(key, permanent);
	emit failed(job.videoId, job.tier);
	pump();
}

void YoutubeThumbnails::cancelJob(const QString& key)
{
	auto it = jobs.find(key);
	if (it == jobs.end()) {
		return;
	}
	Job& job = it.value();
	if (job.networkJob) {
		NetworkJob* reply = job.networkJob;
		activeJobs.remove(reply);
		reply->disconnect(this);
		reply->cancelAndDelete();
		job.networkJob = nullptr;
	}
	job.active = false;
}

QImage YoutubeThumbnails::decodeCandidate(const QByteArray& data, const QString& candidate, Tier tier) const
{
	if (data.isEmpty() || data.size() > constMaxImageBytes) {
		return QImage();
	}
	QBuffer buffer;
	buffer.setData(data);
	buffer.open(QIODevice::ReadOnly);
	QImageReader reader(&buffer);
	reader.setDecideFormatFromContent(true);
	reader.setAutoTransform(true);
	QImage image = reader.read();
	if (image.isNull() || !isSixteenNine(image.width(), image.height())) {
		return QImage();
	}

	if (candidate == QLatin1String("oar2.jpg")) {
		if (image.width() < 640 || isBlankImage(image)) {
			return QImage();
		}
	}

	int capWidth = tier == Low ? constLowMaxWidth : constHighMaxWidth;
	int capHeight = tier == Low ? constLowMaxHeight : constHighMaxHeight;
	int targetHeight = qMin(image.height(), capHeight);
	int targetWidth = qRound(targetHeight * (16.0 / 9.0));
	if (targetWidth > capWidth) {
		targetWidth = capWidth;
		targetHeight = qRound(targetWidth * (9.0 / 16.0));
	}
	if (targetWidth < 160 || targetHeight < 90) {
		return QImage();
	}

	QImage out = image;
	if (out.width() != targetWidth || out.height() != targetHeight) {
		QImage scaled = out.scaled(targetWidth, targetHeight, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
		if (scaled.width() != targetWidth || scaled.height() != targetHeight) {
			const int x = qMax(0, (scaled.width() - targetWidth) / 2);
			const int y = qMax(0, (scaled.height() - targetHeight) / 2);
			scaled = scaled.copy(x, y, qMin(targetWidth, scaled.width()), qMin(targetHeight, scaled.height()));
		}
		if (scaled.width() != targetWidth || scaled.height() != targetHeight) {
			scaled = scaled.scaled(targetWidth, targetHeight, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		}
		if (scaled.width() != targetWidth || scaled.height() != targetHeight) {
			return QImage();
		}
		out = scaled;
	}
	return out;
}

QString YoutubeThumbnails::saveCacheFile(const QString& videoId, Tier tier, const QImage& image) const
{
	const QString dir = cacheDir(true);
	if (dir.isEmpty()) {
		return QString();
	}
	QByteArray jpeg;
	QBuffer buffer(&jpeg);
	if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "JPG", 88)) {
		return QString();
	}
	buffer.close();
	const QString file = dir + videoId + (tier == Low ? QLatin1String("_lq.jpg") : QLatin1String("_hq.jpg"));
	QSaveFile out(file);
	if (!out.open(QIODevice::WriteOnly)) {
		return QString();
	}
	if (out.write(jpeg) != jpeg.size() || !out.commit()) {
		return QString();
	}
	return file;
}

void YoutubeThumbnails::pruneCacheIfNeeded()
{
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	if (lastPrune > 0 && now - lastPrune < 60 * 1000) {
		return;
	}
	lastPrune = now;
	const QString dirPath = cacheDir(false);
	if (dirPath.isEmpty()) {
		return;
	}
	QDir dir(dirPath);
	const QFileInfoList files = dir.entryInfoList(QStringList() << QStringLiteral("*.jpg"), QDir::Files);
	qint64 total = 0;
	for (const QFileInfo& file : files) {
		total += file.size();
	}
	if (total <= constMaxCacheBytes) {
		return;
	}
	QFileInfoList sorted = files;
	std::sort(sorted.begin(), sorted.end(), [](const QFileInfo& a, const QFileInfo& b) {
		return a.lastModified() < b.lastModified();
	});
	for (const QFileInfo& file : sorted) {
		if (!currentVideoId.isEmpty() && file.fileName().startsWith(currentVideoId + QLatin1Char('_'))) {
			continue;
		}
		const qint64 size = file.size();
		if (QFile::remove(file.absoluteFilePath())) {
			total -= size;
			if (total <= constPruneToBytes) {
				break;
			}
		}
	}
}

void YoutubeThumbnails::maintenance()
{
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	for (auto it = failedUntil.begin(); it != failedUntil.end();) {
		if (it.value() <= now) {
			it = failedUntil.erase(it);
		}
		else {
			++it;
		}
	}
	pruneCacheIfNeeded();
}
