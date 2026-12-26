#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QVector>

#include <optional>

struct GenerationResult;

struct ReviewAnchor {
    QString generationId;
    QString relativePath;
    QString candidateSha256;
    int firstLine = 0;
    int lastLine = 0;
};

struct ReviewComment {
    QString id;
    ReviewAnchor anchor;
    QString text;
    QString submissionId;
};

struct ReviewFile {
    QString relativePath;
    QString candidateSha256;
    QString baselineSha256;
    std::optional<QByteArray> baselineContent;
};

struct ReviewVersion {
    QString generationId;
    QString parentGenerationId;
    QString summary;
    QVector<ReviewFile> files;
    QString submissionId;
};

struct ReviewSession {
    QString id;
    QString nodeId;
    QString blueprintSha256;
    QString sourceIdentity;
    qint64 revision = 0;
    QVector<ReviewVersion> versions;
    QVector<ReviewComment> comments;
};

// Review metadata is local to the workspace. The generation manifest remains the
// authority for candidate files and decisions. Line ranges are 1-based and inclusive.
class ReviewStore final {
public:
    enum class InitialStatus { Ready, HistoryFull, PendingBatch, Invalid };
    // File decisions live in the manifest and need not change the review revision.
    struct InitialRevision {
        QString reviewId;
        QString generationId;
        qint64 revision = 0;
        QJsonObject batch;

        bool operator==(const InitialRevision &other) const {
            return reviewId == other.reviewId && generationId == other.generationId
                && revision == other.revision && batch == other.batch;
        }
        bool operator!=(const InitialRevision &other) const { return !(*this == other); }
    };
    struct InitialInspection {
        InitialStatus status = InitialStatus::Invalid;
        QString metadataPath;
        QString metadataSha256; // Empty if this module has no review on disk.
        InitialRevision revision;
        std::optional<ReviewSession> session;
    };
    // Reuse the plan's validated manifest and read the review only once. The current
    // session remains available even when starting another lineage is blocked.
    static InitialInspection inspectInitial(const QString &workspace, const QString &nodeId,
                                             const QJsonObject &manifest, QString *error = nullptr);
    // Read-only preflight for a new lineage. Never gate resuming or regenerating a review on this.
    static InitialStatus initialStatus(const QString &workspace, const QString &nodeId,
                                       QString *error = nullptr, InitialRevision *revision = nullptr);
    // An absent record returns nullopt with an empty error. An invalid record is an error.
    static std::optional<ReviewSession> loadLatest(const QString &workspace, const QString &nodeId,
                                                   QString *error = nullptr);
    // Starts a new lineage for a persisted initial batch, retaining previous history.
    static std::optional<ReviewSession> openInitial(const QString &workspace, const QString &generationId,
                                                    const GenerationResult &result, const QString &sourceIdentity,
                                                    QString *error = nullptr);
    // Mutations compare the caller's session ID and revision under a per-node lock.
    // On success they refresh session; on failure they leave the caller's session unchanged.
    // An existing comment ID updates the current draft in the same transaction.
    static bool saveComment(const QString &workspace, ReviewSession &session, const ReviewAnchor &anchor,
                            const QString &text, const QString &commentId = {}, QString *error = nullptr);
    static bool deleteComment(const QString &workspace, ReviewSession &session, const QString &commentId,
                              QString *error = nullptr);
    // A full lineage may still be reviewed and applied, but cannot be regenerated.
    static bool atVersionLimit(const ReviewSession &session);
    static bool submit(const QString &workspace, ReviewSession &session, QString *error = nullptr);
    static bool verifySubmission(const QString &workspace, const ReviewSession &session, QString *error = nullptr);
    // Read-only. The caller holds the node lock across the final check and candidate write.
    static bool canRegenerate(const QString &workspace, const ReviewSession &session, QString *error = nullptr);
    static bool appendVersion(const QString &workspace, ReviewSession &session, const QString &generationId,
                              const GenerationResult &result, QString *error = nullptr);

    static std::optional<QByteArray> readCandidate(const QString &workspace, const QString &nodeId,
                                                   const QString &generationId, const ReviewFile &file,
                                                   QString *error = nullptr);
    static bool canApply(const QString &workspace, const QString &nodeId, const QString &generationId,
                         QString *error = nullptr, const ReviewSession *expectedReview = nullptr);
    static bool isCurrentAnchor(const QString &workspace, const ReviewSession &session,
                                const ReviewAnchor &anchor);
private:
    friend class GenerationService;
    // The caller holds the node lock. For a not-yet-published batch the
    // manifest lock is also held, and writes contains all validated candidates.
    static std::optional<ReviewSession> stageInitial(
        const QString &workspace, const QString &generationId, const GenerationResult &result,
        const QString &sourceIdentity, QMap<QString, QByteArray> &writes, QMap<QString, QString> &expected,
        const QJsonObject *stagedManifest, QString *error);
};
