#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

namespace kestrel {

/// Mirrors Raycast's `rootSearchSensitivity` setting.
enum class Sensitivity { Low, Medium, High };

inline constexpr int kNoMatch = -1;

/// Lowercases text for matching (no transliteration yet).
QString foldText(const QString &text);

bool isSeparator(QChar c);

/// True when `current` extends `previous` by one non-separator character. In that case a
/// match for the longer query implies a match for the shorter one, so only the previous
/// candidates need to be re-scored. Separators are excluded because the matcher may skip
/// them, which can make a longer query match an entry the shorter one did not.
bool canFilterIncrementally(const QString &previous, const QString &current);

/// Port of Raycast's `af()` matcher.
///
/// Returns `kNoMatch` when the query does not match. `skipped` receives the number of
/// separators in the query that had no counterpart in the target (used by the threshold).
int fuzzyScore(const QString &target, const QString &query, int *skipped = nullptr);

/// Matched character ranges (start, length) in `target`, in reading order. Used for result
/// highlighting; returns an empty list when the query does not match or folding changes the
/// string length (in which case indices would not address the original text).
QVector<QPair<qsizetype, qsizetype>> fuzzyMatchRanges(const QString &target, const QString &query);

/// Threshold check: is `score` acceptable for this query length?
bool passesThreshold(int score, int queryLength, int skipped, Sensitivity sensitivity);

/// Learned search-term class: 0 = none, 1 = overbounds, 2 = prefix, 3 = exact.
int searchTermTier(const QString &term, const QString &query);

/// Same classification on already-folded strings; allocates nothing. The search path folds
/// the query once and reuses it for every entry instead of folding per entry/term.
int searchTermTierFolded(const QString &foldedTerm, const QString &foldedQuery);

/// Frecency: exponential decay with a 10-day half-life.
/// `anchorSeconds` and `nowSeconds` are Unix timestamps.
double frecencyScore(double anchorSeconds, qint64 nowSeconds);

/// Computes the new `anchor` after a launch (+100 points).
double updatedAnchor(double anchorSeconds, qint64 nowSeconds);

} // namespace kestrel
