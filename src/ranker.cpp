#include "ranker.h"

#include <QPair>
#include <QVector>

#include <algorithm>
#include <cmath>

namespace kestrel {
namespace {

/// ln(2) / 10 -> 10-day half-life.
constexpr double kLambda = 0.06931471805599453;
constexpr double kOverflowGuard = 709.78;
constexpr double kSecondsPerDay = 86400.0;

bool isWordStart(const QString &target, qsizetype index)
{
    if (index == 0) {
        return true;
    }
    const QChar previous = target.at(index - 1);
    if (isSeparator(previous)) {
        return true;
    }
    return previous.isLower() && target.at(index).isUpper();
}

} // namespace

bool canFilterIncrementally(const QString &previous, const QString &current)
{
    if (previous.isEmpty() || current.size() != previous.size() + 1
        || !current.startsWith(previous)) {
        return false;
    }
    return std::none_of(current.cbegin(), current.cend(), [](QChar c) {
        return isSeparator(c);
    });
}

QString foldText(const QString &text)
{
    return text.toCaseFolded();
}

bool isSeparator(QChar c)
{
    switch (c.unicode()) {
    case u'\t':
    case u'\n':
    case u' ':
    case u'-':
    case u'.':
    case u'/':
    case u'(':
    case u')':
    case u'[':
    case u']':
        return true;
    default:
        return false;
    }
}

int fuzzyScore(const QString &target, const QString &query, int *skipped)
{
    if (skipped) {
        *skipped = 0;
    }
    if (query.isEmpty()) {
        return 0;
    }
    if (target == query) {
        return 10000;
    }

    const qsizetype n = query.size();
    const qsizetype m = target.size();

    qsizetype separatorCount = 0;
    for (const QChar c : query) {
        if (isSeparator(c)) {
            ++separatorCount;
        }
    }
    const qsizetype u = n - separatorCount;
    if (u > m) {
        return kNoMatch;
    }

    // Fold both strings once into reused scratch buffers. The DP below then works on raw
    // pointers: no per-row/per-cell folding, no allocation, no QString::at bounds checks.
    // (Word-start detection still reads the original target: camelCase humps are only
    // visible before folding.)
    thread_local QVector<QChar> foldedTarget;
    thread_local QVector<QChar> foldedQuery;
    thread_local QVector<int> previous;
    thread_local QVector<int> current;
    foldedTarget.resize(m);
    foldedQuery.resize(n);
    const QChar *const targetData = target.data();
    const QChar *const queryData = query.data();
    QChar *const ft = foldedTarget.data();
    QChar *const fq = foldedQuery.data();
    for (qsizetype i = 0; i < m; ++i) {
        ft[i] = targetData[i].toCaseFolded();
    }
    for (qsizetype i = 0; i < n; ++i) {
        fq[i] = queryData[i].toCaseFolded();
    }

    // Cheap pre-check: every non-separator query character must appear in order.
    if (u > 2) {
        qsizetype t = 0;
        for (qsizetype qi = 0; qi < n; ++qi) {
            const QChar qc = fq[qi];
            if (isSeparator(qc)) {
                continue;
            }
            while (t < m && ft[t] != qc) {
                ++t;
            }
            if (t >= m) {
                return kNoMatch;
            }
            ++t;
        }
    }

    previous.assign(m, kNoMatch);
    current.assign(m, kNoMatch);

    qsizetype firstMatchColumn = -1; // first matched column of the previous row
    qsizetype matchedRows = 0;
    int skippedCount = 0;

    for (qsizetype row = 0; row < n; ++row) {
        // Re-fetch after every swap: the QVectors exchange buffers, so cached raw
        // pointers would silently point at the other row.
        int *const prev = previous.data();
        int *const curr = current.data();
        const QChar qc = fq[row];
        const bool queryIsSeparator = isSeparator(qc);
        std::fill(curr, curr + m, kNoMatch);

        const qsizetype upperBound = m - (u - 1 - matchedRows);
        qsizetype firstInRow = -1;

        // The inner scan over the previous row collapses to a running prefix maximum:
        // for a cell at `col`, the best predecessor is either prev[col-1] (no penalty) or
        // the maximum of prev[firstMatchColumn..col-2] (penalty 1). Either way the DP is
        // O(n*m) instead of O(n*m^2).
        int runningMax = kNoMatch; // max of prev[firstMatchColumn .. col-2]

        for (qsizetype col = firstMatchColumn + 1; col < upperBound; ++col) {
            if (row > 0 && col - 1 > firstMatchColumn) {
                runningMax = std::max(runningMax, prev[col - 2]);
            }

            const QChar tc = ft[col];
            const bool separatorMatch = queryIsSeparator && isSeparator(tc);
            if (!separatorMatch && tc != qc) {
                continue;
            }

            int base = 2;
            if (separatorMatch) {
                base = 1;
            } else if (row == 0 && col == 0) {
                base = 4;
            } else if (isWordStart(target, col) && !isSeparator(tc)) {
                base = 3;
            }

            int cell = kNoMatch;
            if (row == 0) {
                cell = base;
            } else {
                if (prev[col - 1] != kNoMatch) {
                    cell = std::max(cell, prev[col - 1] + base);
                }
                if (runningMax != kNoMatch) {
                    cell = std::max(cell, runningMax + base - 1);
                }
            }

            if (cell == kNoMatch) {
                continue;
            }
            curr[col] = cell;
            if (firstInRow < 0) {
                firstInRow = col;
            }
        }

        if (firstInRow >= 0) {
            firstMatchColumn = firstInRow;
            ++matchedRows;
            // The next row consumes this row's scores; swap instead of copying the row.
            std::swap(previous, current);
            continue;
        }

        if (queryIsSeparator && row != n - 1) {
            ++skippedCount;
            // Separator with no counterpart: drop the row, keep the previous one.
            continue;
        }
        if (skipped) {
            *skipped = skippedCount;
        }
        return kNoMatch;
    }

    // Every successful row ends with a swap, so the final row's scores are in `previous`.
    int best = kNoMatch;
    for (const int value : previous) {
        best = std::max(best, value);
    }

    if (skipped) {
        *skipped = skippedCount;
    }
    return best == kNoMatch ? kNoMatch : best;
}

QVector<QPair<qsizetype, qsizetype>> fuzzyMatchRanges(const QString &target, const QString &query)
{
    // Per-character lowercasing instead of two allocated copies per call. The one case
    // where QString::toLower() changes length (U+0130, Latin capital I with dot above)
    // would make ranges address the wrong indices, so bail out like the old guard did.
    const QChar *const targetData = target.data();
    const QChar *const queryData = query.data();
    const qsizetype m = target.size();
    const qsizetype n = query.size();

    QVector<QPair<qsizetype, qsizetype>> ranges;
    qsizetype col = 0;
    for (qsizetype row = 0; row < n; ++row) {
        const QChar rawQueryChar = queryData[row];
        if (rawQueryChar == u'\u0130') {
            return {};
        }
        const QChar queryChar = rawQueryChar.toLower();
        const bool queryIsSeparator = isSeparator(queryChar);

        qsizetype found = -1;
        while (col < m) {
            const QChar rawTargetChar = targetData[col];
            if (rawTargetChar == u'\u0130') {
                return {};
            }
            const QChar targetChar = rawTargetChar.toLower();
            const bool separatorMatch = queryIsSeparator && isSeparator(targetChar);
            if (separatorMatch || (!queryIsSeparator && targetChar == queryChar)) {
                found = col++;
                break;
            }
            ++col;
        }

        if (found < 0) {
            // The matcher may skip a query separator that has no counterpart in the target.
            if (queryIsSeparator && row + 1 < n) {
                continue;
            }
            return {};
        }

        if (!ranges.isEmpty() && ranges.last().first + ranges.last().second == found) {
            ++ranges.last().second;
        } else {
            ranges.append({found, 1});
        }
    }
    return ranges;
}

bool passesThreshold(int score, int queryLength, int skipped, Sensitivity sensitivity)
{
    if (score == kNoMatch) {
        return false;
    }
    switch (sensitivity) {
    case Sensitivity::Low:
        return true;
    case Sensitivity::Medium:
        return score >= 1.5 * (queryLength - skipped - 2) + 4;
    case Sensitivity::High:
        return score > 2 * (queryLength - skipped);
    }
    return true;
}

int searchTermTier(const QString &term, const QString &query)
{
    if (term.isEmpty() || query.isEmpty()) {
        return 0;
    }
    return searchTermTierFolded(term.toCaseFolded(), query.toCaseFolded());
}

int searchTermTierFolded(const QString &foldedTerm, const QString &foldedQuery)
{
    if (foldedTerm.isEmpty() || foldedQuery.isEmpty()) {
        return 0;
    }
    if (foldedTerm == foldedQuery) {
        return 3;
    }
    if (foldedTerm.size() > foldedQuery.size() && foldedTerm.startsWith(foldedQuery)) {
        return 2;
    }
    if (foldedQuery.size() > foldedTerm.size() && foldedQuery.startsWith(foldedTerm)) {
        const qsizetype leftover = foldedQuery.size() - foldedTerm.size();
        if (leftover >= 1 && leftover <= 3) {
            return 1;
        }
    }
    return 0;
}

double frecencyScore(double anchorSeconds, qint64 nowSeconds)
{
    if (!(anchorSeconds > 0.0)) {
        return 1.0;
    }
    const double exponent = kLambda * (anchorSeconds - static_cast<double>(nowSeconds)) / kSecondsPerDay;
    return std::max(1.0, std::exp(std::min(kOverflowGuard, exponent)));
}

double updatedAnchor(double anchorSeconds, qint64 nowSeconds)
{
    const double now = static_cast<double>(nowSeconds);
    const double anchor = std::max(anchorSeconds > 0.0 ? anchorSeconds : now, now);
    const double exponent = kLambda * (anchor - now) / kSecondsPerDay;
    const double score = std::max(1.0, std::exp(std::min(kOverflowGuard, exponent)));
    const double scoreAfterVisit = std::min(score + 100.0, 1e308);
    return now + kSecondsPerDay * std::log(scoreAfterVisit) / kLambda;
}

} // namespace kestrel
