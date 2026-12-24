#pragma once
#include <QAbstractListModel>
#include <QCache>
#include <QStringList>
#include <ToolpathPreviewDB.hpp>

class GCodeLineModel final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int highlightedLine READ highlightedLine NOTIFY inspectionChanged)
    Q_PROPERTY(QString description READ description NOTIFY inspectionChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(bool pinned READ pinned WRITE setPinned NOTIFY pinnedChanged)
    Q_PROPERTY(bool hasFiberRoute READ hasFiberRoute NOTIFY inspectionChanged)
public:
    explicit GCodeLineModel(QObject* parent = nullptr);
    ~GCodeLineModel() override;
    enum Role { LineNumberRole = Qt::UserRole + 1,
                TextRole,
                HighlightRole };
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    void setPreview(std::shared_ptr<GeoPlatform::ToolpathPreviewDB> preview);
    void inspect(std::uint32_t line, const QString& description, int elementIndex = -1);
    void clearInspection();
    // Explicit layer/Step navigation takes precedence over hover and its pin.
    void navigate(std::uint32_t line, const QString& description);
    int highlightedLine() const {
        return m_line;
    }
    QString description() const {
        return m_description;
    }
    QString status() const {
        return m_status;
    }
    bool pinned() const {
        return m_pinned;
    }
    void setPinned(bool value);
    Q_INVOKABLE void copyHighlightedLine();
    bool hasFiberRoute() const;
    Q_INVOKABLE void navigateFiberEvent(bool depleted);
signals:
    void inspectionChanged();
    void navigationRequested();
    void statusChanged();
    void pinnedChanged();

private:
    void applyInspection(std::uint32_t line, const QString& description, int elementIndex = -1);
    void install(std::shared_ptr<const GeoPlatform::GCodeSource> source);
    QString lineText(int row) const;
    std::weak_ptr<GeoPlatform::ToolpathPreviewDB> m_preview;
    std::shared_ptr<const GeoPlatform::GCodeSource> m_source;
    mutable QCache<int, QStringList> m_blocks{16};
    std::uint64_t m_generation{0};
    int m_line{0};
    QString m_description, m_status;
    bool m_pinned{false};
    std::size_t m_listener{0};
};
