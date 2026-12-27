#pragma once
#include <QObject>
#include <QString>
#include "desktop/FilenameEditor.h"

class RenameManager : public QObject {
    Q_OBJECT

public:
    static RenameManager* instance();

    static int computeMaxEditableLength(const QString& filePath, bool isDirectory, const QString& extensionToRestore);
    static QString sanitizeCommittedName(const QString& rawName, bool hasRestoredExtension);
    static bool isWindowsReservedName(const QString& fileName);

    void startRename(const QString& filePath);
    void finishRename();
    void cancelRename();

    bool isRenaming() const { return !m_activeFilePath.isEmpty(); }
    QString activeFilePath() const { return m_activeFilePath; }
    bool isActivePath(const QString& filePath) const;

private slots:
    void onCommit();
    void onCancel();

private:
    RenameManager(QObject* parent = nullptr);
    ~RenameManager();

    static RenameManager* m_instance;

    QString m_activeFilePath;
    FilenameEditor* m_editor = nullptr;
    QString m_extensionToRestore; // Reserved extension for shortcuts
    QString m_originalDisplayName;
    bool m_isActiveDirectory = false;
    bool m_isFinishing = false;
    qint64 m_lastRejectTipMs = 0;
};
