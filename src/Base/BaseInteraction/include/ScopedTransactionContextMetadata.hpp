#pragma once

#include <BaseDocument/BaseDocument.hpp>
#include <IDocumentRegistry.hpp>
#include <utility>

#include <QString>
#include <QVariantMap>

inline GeoPlatform::Document::TransactionMetadata buildActionTransactionMetadata(
    const QString& actionCode,
    const QVariantMap& metadata) {
    GeoPlatform::Document::TransactionMetadata transactionMetadata;
    transactionMetadata.emplace("actionCode", actionCode.toStdString());

    const auto addIfPresent = [&metadata, &transactionMetadata](const char* key) {
        const QString value = metadata.value(QString::fromLatin1(key)).toString().trimmed();
        if (!value.isEmpty()) {
            transactionMetadata.emplace(key, value.toStdString());
        }
    };
    addIfPresent("source");
    addIfPresent("turnId");
    addIfPresent("traceId");
    addIfPresent("toolCallId");
    addIfPresent("requestId");
    addIfPresent("invocationId");
    return transactionMetadata;
}

class ScopedTransactionContextMetadata final {
public:
    explicit ScopedTransactionContextMetadata(
        const GeoPlatform::Document::TransactionMetadata& metadata,
        bool enabled = true) {
        auto* registry = enabled ? documentRegistry() : nullptr;
        if (!registry) return;
        m_document = registry->transactionDocumentPort();
        if (!m_document) return;
        m_previous = m_document->currentContextMetadata();
        m_document->setCurrentContextMetadata(metadata);
    }

    ScopedTransactionContextMetadata(const QString& actionCode,
                                     const QVariantMap& metadata,
                                     bool enabled = true)
        : ScopedTransactionContextMetadata(
              buildActionTransactionMetadata(actionCode, metadata), enabled) {
    }

    ~ScopedTransactionContextMetadata() {
        if (m_document) m_document->setCurrentContextMetadata(std::move(m_previous));
    }

    ScopedTransactionContextMetadata(const ScopedTransactionContextMetadata&) = delete;
    ScopedTransactionContextMetadata& operator=(const ScopedTransactionContextMetadata&) = delete;

private:
    GeoPlatform::Document::BaseDocument* m_document = nullptr;
    GeoPlatform::Document::TransactionMetadata m_previous;
};
