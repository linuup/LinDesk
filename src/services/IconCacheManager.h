#pragma once

#include <QHash>
#include <QIcon>
#include <QImage>
#include <QMutex>
#include <QObject>
#include <QPixmap>
#include <QSet>
#include <QString>
#include <functional>
#include <list>

class IconCacheManager : public QObject
{
    Q_OBJECT

public:
    static IconCacheManager& instance();

    // In-memory LRU cache retrieval
    QIcon getIcon(const QString& key, const std::function<QIcon()>& loader);
    QImage getImage(const QString& key, const std::function<QImage()>& loader);
    QPixmap getPixmap(const QString& key, const std::function<QPixmap()>& loader);

    // Direct put
    void putImage(const QString& key, const QImage& image);
    void putPixmap(const QString& key, const QPixmap& pixmap);

    // Invalidation
    void invalidateIcon(const QString& key);
    void invalidateIconsByPrefix(const QString& prefix);
    void invalidateImage(const QString& key);
    void invalidatePixmap(const QString& key);
    void invalidatePixmapsByPrefix(const QString& prefix);
    void invalidateItemCache(const QString& iconKey, const QString& normalizedPath = QString());
    void clear();

    void setMaxCapacity(int maxCapacity);
    int maxCapacity() const;
    void setMaxImageBytes(qint64 maxBytes);
    qint64 maxImageBytes() const;
    qint64 imageCacheBytes() const;
    int iconCount() const;
    int imageCount() const;

    // Level 2: Persistent Disk Cache (%AppData%/LinDesk/IconCache/)
    QString diskCacheDirectory() const;
    QString computeDiskKey(const QString& filePath, qint64 mtime, int sizeTier) const;
    bool hasDiskCache(const QString& diskKey) const;
    QImage loadDiskCache(const QString& diskKey) const;
    void saveDiskCache(const QString& diskKey, const QImage& image) const;
    void saveDiskCacheAsync(const QString& diskKey, const QImage& image) const;

    // 0ms Fast Generic Placeholders
    QPixmap genericFilePlaceholder(int size);
    QPixmap genericFolderPlaceholder(int size);
    QPixmap genericAppPlaceholder(int size);
    QPixmap genericPlaceholder(int objectType, const QString& suffix, int size);

    // Progressive Asynchronous Extraction via QThreadPool
    bool isPendingAsync(const QString& memKey) const;
    bool hasFailedAsync(const QString& memKey) const;
    void requestAsyncPixmap(
        const QString& memKey,
        const QString& diskKey,
        const QString& notifyPath,
        const std::function<QImage()>& workerLoader);

signals:
    void iconLoaded(const QString& memKey, const QString& notifyPath);

private:
    explicit IconCacheManager(QObject* parent = nullptr);
    ~IconCacheManager() override = default;

    template <typename T>
    struct LruCache {
        struct Entry {
            typename std::list<QString>::iterator lruIt;
            T value;
            qint64 bytes = 0;
        };

        std::list<QString> lruList;
        QHash<QString, Entry> map;
        qint64 totalBytes = 0;

        bool get(const QString& key, T& outVal) {
            auto it = map.find(key);
            if (it == map.end()) return false;
            lruList.splice(lruList.begin(), lruList, it.value().lruIt);
            outVal = it.value().value;
            return true;
        }

        void evictToByteBudget(qint64 maxBytes, bool keepAtLeastOne) {
            if (maxBytes <= 0) return;
            while (totalBytes > maxBytes && !lruList.empty()) {
                if (keepAtLeastOne && map.size() <= 1) {
                    break;
                }
                const QString oldestKey = lruList.back();
                lruList.pop_back();
                auto oldIt = map.find(oldestKey);
                if (oldIt != map.end()) {
                    totalBytes = qMax<qint64>(0, totalBytes - oldIt.value().bytes);
                    map.erase(oldIt);
                }
            }
        }

        void put(const QString& key, const T& val, int maxCap, qint64 itemBytes = 0, qint64 maxBytes = 0) {
            const qint64 safeBytes = qMax<qint64>(0, itemBytes);
            if (maxBytes > 0 && safeBytes > maxBytes) {
                remove(key);
                return;
            }
            auto it = map.find(key);
            if (it != map.end()) {
                totalBytes = qMax<qint64>(0, totalBytes - it.value().bytes) + safeBytes;
                it.value().value = val;
                it.value().bytes = safeBytes;
                lruList.splice(lruList.begin(), lruList, it.value().lruIt);
                evictToByteBudget(maxBytes, false);
                return;
            }

            while ((maxCap > 0 && map.size() >= maxCap && !lruList.empty()) ||
                   (maxBytes > 0 && totalBytes + safeBytes > maxBytes && !lruList.empty())) {
                const QString oldestKey = lruList.back();
                lruList.pop_back();
                auto oldIt = map.find(oldestKey);
                if (oldIt != map.end()) {
                    totalBytes = qMax<qint64>(0, totalBytes - oldIt.value().bytes);
                    map.erase(oldIt);
                }
            }

            lruList.push_front(key);
            Entry entry;
            entry.lruIt = lruList.begin();
            entry.value = val;
            entry.bytes = safeBytes;
            map.insert(key, entry);
            totalBytes += safeBytes;
        }

        void remove(const QString& key) {
            auto it = map.find(key);
            if (it != map.end()) {
                totalBytes = qMax<qint64>(0, totalBytes - it.value().bytes);
                lruList.erase(it.value().lruIt);
                map.erase(it);
            }
        }

        void removeByPrefix(const QString& prefix) {
            auto it = map.begin();
            while (it != map.end()) {
                if (it.key().startsWith(prefix)) {
                    totalBytes = qMax<qint64>(0, totalBytes - it.value().bytes);
                    lruList.erase(it.value().lruIt);
                    it = map.erase(it);
                } else {
                    ++it;
                }
            }
        }

        void clear() {
            lruList.clear();
            map.clear();
            totalBytes = 0;
        }

        int count() const {
            return map.size();
        }
    };

    mutable QMutex m_mutex;
    int m_maxCapacity = 2048;
    int m_maxIconCapacity = 1024;
    qint64 m_maxImageBytes = 48LL * 1024 * 1024;
    LruCache<QIcon> m_iconCache;
    LruCache<QImage> m_imageCache; // 缓存 QImage（堆内存），避免在 Windows 上占用 GDI 句柄与显存
    QSet<QString> m_inFlightKeys;
    QSet<QString> m_failedKeys;
    QHash<int, QPixmap> m_placeholderFiles;
    QHash<int, QPixmap> m_placeholderFolders;
    QHash<int, QPixmap> m_placeholderApps;
};
