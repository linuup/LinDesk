#include "desktop/RenameManager.h"
#include "desktop/ListView.h"
#include "box/BoxManager.h"
#include "services/SystemApi/SystemApi.h"
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QSet>
#include <windows.h>

namespace {

bool containsIllegalWindowsFilenameChar(const QString& name)
{
    for (const QChar ch : name) {
        const ushort code = ch.unicode();
        if (code < 32) {
            return true;
        }
        switch (code) {
        case '\\':
        case '/':
        case ':':
        case '*':
        case '?':
        case '"':
        case '<':
        case '>':
        case '|':
            return true;
        default:
            break;
        }
    }
    return false;
}

} // namespace

RenameManager* RenameManager::m_instance = nullptr;

RenameManager* RenameManager::instance() {
    if (!m_instance) {
        m_instance = new RenameManager();
    }
    return m_instance;
}

RenameManager::RenameManager(QObject* parent)
    : QObject(parent)
{
}

RenameManager::~RenameManager() {
    if (m_editor) {
        m_editor->deleteLater();
    }
}

int RenameManager::computeMaxEditableLength(const QString& filePath, bool isDirectory, const QString& extensionToRestore)
{
    QString parentDir = QDir::toNativeSeparators(QFileInfo(filePath).absolutePath());
    if (parentDir.startsWith(QStringLiteral("\\\\?\\UNC\\"), Qt::CaseInsensitive)) {
        parentDir = QStringLiteral("\\\\") + parentDir.mid(8);
    } else if (parentDir.startsWith(QStringLiteral("\\\\?\\"))) {
        parentDir = parentDir.mid(4);
    }

    const int parentPrefixLen = parentDir.endsWith(QLatin1Char('\\')) ? parentDir.size() : (parentDir.size() + 1);
    const int maxFullPathLen = isDirectory ? (MAX_PATH - 13) : (MAX_PATH - 1);
    const int maxFullNameLen = qMin(255, qMax(0, maxFullPathLen - parentPrefixLen));
    return qMax(0, maxFullNameLen - extensionToRestore.size());
}

QString RenameManager::sanitizeCommittedName(const QString& rawName, bool hasRestoredExtension)
{
    QString name = rawName;
    name.remove(QLatin1Char('\r'));
    name.remove(QLatin1Char('\n'));
    name = name.trimmed();

    if (!hasRestoredExtension) {
        while (!name.isEmpty() && (name.endsWith(QLatin1Char('.')) || name.endsWith(QLatin1Char(' ')))) {
            name.chop(1);
        }
    }
    return name;
}

bool RenameManager::isWindowsReservedName(const QString& fileName)
{
    const int dotIdx = fileName.indexOf(QLatin1Char('.'));
    const QString stem = ((dotIdx >= 0) ? fileName.left(dotIdx) : fileName).trimmed().toUpper();
    static const QSet<QString> kReserved = {
        QStringLiteral("CON"),  QStringLiteral("PRN"),  QStringLiteral("AUX"),  QStringLiteral("NUL"),
        QStringLiteral("COM1"), QStringLiteral("COM2"), QStringLiteral("COM3"), QStringLiteral("COM4"),
        QStringLiteral("COM5"), QStringLiteral("COM6"), QStringLiteral("COM7"), QStringLiteral("COM8"),
        QStringLiteral("COM9"), QStringLiteral("LPT1"), QStringLiteral("LPT2"), QStringLiteral("LPT3"),
        QStringLiteral("LPT4"), QStringLiteral("LPT5"), QStringLiteral("LPT6"), QStringLiteral("LPT7"),
        QStringLiteral("LPT8"), QStringLiteral("LPT9")
    };
    return kReserved.contains(stem);
}

bool RenameManager::isActivePath(const QString& filePath) const
{
    return !m_activeFilePath.isEmpty() &&
        QDir::toNativeSeparators(m_activeFilePath).compare(QDir::toNativeSeparators(filePath), Qt::CaseInsensitive) == 0;
}

void RenameManager::startRename(const QString& filePath) {
    if (filePath.isEmpty()) return;

    ListView* lv = ListView::instance();
    if (!lv) {
        return;
    }

    if (!m_activeFilePath.isEmpty()) {
        finishRename();
    }

    DesktopRootItemModel model;
    if (!lv->resolveItemModelByPath(filePath, model)) {
        return;
    }

    const QString targetPath = QDir::toNativeSeparators(model.filePath);
    const ListItemData& data = model.itemData;
    const QString editorText = data.displayNameForRename();
    const QString extensionToRestore = data.extensionForRename();
    const bool isDirectory = model.fileInfo.isDir() || (CSystemApi::GetPathType(targetPath) == PathType::DirectoryPath);

    const int maxEditableLen = computeMaxEditableLength(targetPath, isDirectory, extensionToRestore);
    if (maxEditableLen <= 0) {
        lv->showTransientTip(QStringLiteral("目标路径过长，无法重命名"), 2800);
        return;
    }

    m_activeFilePath = targetPath;
    m_originalDisplayName = editorText;
    m_extensionToRestore = extensionToRestore;
    m_isActiveDirectory = isDirectory;
    lv->setItemRenaming(m_activeFilePath, true);

    if (!m_editor) {
        m_editor = new FilenameEditor(nullptr);
        connect(m_editor, &FilenameEditor::commitRequested, this, &RenameManager::onCommit);
        connect(m_editor, &FilenameEditor::cancelRequested, this, &RenameManager::onCancel);
        connect(m_editor, &FilenameEditor::inputRejected, this, [this](FilenameEditor::InputRejectReason reason, int maxLength) {
            if (!m_editor) {
                return;
            }
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - m_lastRejectTipMs < 700) {
                return;
            }
            m_lastRejectTipMs = now;

            ListView* lv = ListView::instance();
            if (!lv) {
                return;
            }

            const QString msg = (reason == FilenameEditor::InputRejectReason::InvalidCharacters)
                ? QStringLiteral("文件名不能包含下列任何字符: \\ / : * ? \" < > |")
                : QStringLiteral("文件名已达到系统路径长度上限，最多可输入 %1 个字符").arg(maxLength);
            const QRect editorGlobalRect(m_editor->mapToGlobal(QPoint(0, 0)), m_editor->size());
            lv->showTransientTipNear(msg, editorGlobalRect, 2600);
        });
        connect(m_editor, &QTextEdit::textChanged, this, [this]() {
            if (m_activeFilePath.isEmpty() || !m_editor) {
                return;
            }

            ListView* lv = ListView::instance();
            if (!lv) {
                return;
            }

            lv->setItemExpandedPreviewText(m_activeFilePath, m_editor->text());

            const QRect globalEditorRect = lv->globalRenameEditorRectForPath(m_activeFilePath);
            const QRect localEditorRect(lv->mapFromGlobal(globalEditorRect.topLeft()), globalEditorRect.size());
            const int maxEditorHeight = qMax(60, qMin(220, lv->height() - localEditorRect.top() - 8));
            m_editor->setMaxEditorHeight(maxEditorHeight);
            m_editor->setGeometry(localEditorRect);
            m_editor->adjustHeightToContents(maxEditorHeight);

            QRect editorGeometry = m_editor->geometry();
            editorGeometry.moveTopLeft(localEditorRect.topLeft());
            m_editor->setGeometry(editorGeometry);
            m_editor->raise();
        });
    }

    m_editor->setParent(lv);
    const QRect globalEditorRect = lv->globalRenameEditorRectForPath(m_activeFilePath);
    const QRect localEditorRect(lv->mapFromGlobal(globalEditorRect.topLeft()), globalEditorRect.size());
    const int maxEditorHeight = qMax(60, qMin(220, lv->height() - localEditorRect.top() - 8));
    m_editor->setGeometry(localEditorRect);
    m_editor->setMaxLength(maxEditableLen);
    m_editor->setMaxEditorHeight(maxEditorHeight);
    m_editor->setInitialText(editorText, data.fullName(), m_isActiveDirectory);
    m_editor->adjustHeightToContents(maxEditorHeight);
    QRect editorGeometry = m_editor->geometry();
    editorGeometry.moveTopLeft(localEditorRect.topLeft());
    m_editor->setGeometry(editorGeometry);
    m_editor->show();
    m_editor->raise();
    m_editor->viewport()->raise();
    m_editor->setFocusPolicy(Qt::StrongFocus);
    m_editor->setTextInteractionFlags(Qt::TextEditorInteraction);
    m_editor->setFocus();
}

void RenameManager::cancelRename() {
    if (m_activeFilePath.isEmpty()) return;

    const QString activePath = m_activeFilePath;
    m_activeFilePath.clear();
    m_originalDisplayName.clear();
    m_extensionToRestore.clear();
    m_isActiveDirectory = false;

    if (m_editor) {
        m_editor->hide();
    }

    if (ListView* lv = ListView::instance()) {
        lv->setItemExpandedPreviewText(activePath, QString());
        lv->setItemRenaming(activePath, false);
    }
}

void RenameManager::finishRename() {
    if (m_isFinishing || m_activeFilePath.isEmpty() || !m_editor) return;

    m_isFinishing = true;
    struct FinishGuard {
        bool& flag;
        ~FinishGuard() { flag = false; }
    } guard{m_isFinishing};

    const QString rawEditedText = m_editor->text();
    const QString oldPath = m_activeFilePath;
    const QString originalDisplayName = m_originalDisplayName;
    const QString extensionToRestore = m_extensionToRestore;
    const bool isDir = m_isActiveDirectory;
    const QRect editorGlobalRect(m_editor->mapToGlobal(QPoint(0, 0)), m_editor->size());

    // Clear active state before hiding so synchronous focusOutEvent cannot re-enter commit
    m_activeFilePath.clear();
    m_originalDisplayName.clear();
    m_extensionToRestore.clear();
    m_isActiveDirectory = false;

    m_editor->hide();

    ListView* lv = ListView::instance();
    if (lv) {
        lv->setItemExpandedPreviewText(oldPath, QString());
        lv->setItemRenaming(oldPath, false);
    }

    const QString sanitized = sanitizeCommittedName(rawEditedText, !extensionToRestore.isEmpty());
    if (sanitized.isEmpty() ||
        sanitized == QStringLiteral(".") ||
        sanitized == QStringLiteral("..") ||
        sanitized == originalDisplayName) {
        return;
    }

    const QString newFileName = sanitized + extensionToRestore;
    if (containsIllegalWindowsFilenameChar(newFileName)) {
        if (lv) {
            lv->showTransientTipNear(
                QStringLiteral("文件名不能包含下列任何字符: \\ / : * ? \" < > |"),
                editorGlobalRect,
                2800);
        }
        return;
    }

    if (isWindowsReservedName(newFileName)) {
        if (lv) {
            lv->showTransientTipNear(
                QStringLiteral("指定的设备名无效，请使用其他文件名"),
                editorGlobalRect,
                2800);
        }
        return;
    }

    const QFileInfo oldInfo(oldPath);
    QString parentDir = QDir::toNativeSeparators(oldInfo.absolutePath());
    if (parentDir.startsWith(QStringLiteral("\\\\?\\UNC\\"), Qt::CaseInsensitive)) {
        parentDir = QStringLiteral("\\\\") + parentDir.mid(8);
    } else if (parentDir.startsWith(QStringLiteral("\\\\?\\"))) {
        parentDir = parentDir.mid(4);
    }
    const QString newPathNative = QDir::toNativeSeparators(QDir(parentDir).filePath(newFileName));
    const int maxFullPathLen = isDir ? (MAX_PATH - 13) : (MAX_PATH - 1);
    if (newFileName.size() > 255 || newPathNative.size() > maxFullPathLen) {
        if (lv) {
            lv->showTransientTipNear(
                QStringLiteral("文件名对于目标文件夹过长，请缩短文件名后重试"),
                editorGlobalRect,
                3000);
        }
        return;
    }

    if (oldPath != newPathNative) {
        QString errorMessage;
        const HWND ownerHwnd = lv ? reinterpret_cast<HWND>(lv->winId()) : nullptr;
        if (CSystemApi::RenameItem(oldPath, newFileName, ownerHwnd, &errorMessage)) {
            qDebug() << "[RenameManager] Successfully renamed" << oldPath << "to" << newPathNative;
        } else {
            qWarning() << "[RenameManager] Failed to rename" << oldPath << "to" << newPathNative << errorMessage;
            if (lv && !errorMessage.isEmpty()) {
                lv->showTransientTipNear(errorMessage, editorGlobalRect, 3000);
            }
        }
    }
}

void RenameManager::onCommit() {
    finishRename();
}

void RenameManager::onCancel() {
    cancelRename();
}
