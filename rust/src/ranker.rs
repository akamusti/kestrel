//! Pure Rust port of `src/ranker.{h,cpp}` (Phase 2 of the migration plan).
//!
//! Behavior is reproduced exactly, including the DP matcher's scoring
//! table, separator skipping, thresholds, search-term tiers and the
//! 10-day-half-life frecency math. Indices are `char` indices; the C++
//! original indexes UTF-16 code units (`QString`). They coincide for the
//! BMP, which covers realistic application names — the Phase 6 QML
//! adapter must re-check this when `highlightedName` ranges cross the
//! Rust/Qt boundary.
//!
//! Case folding: Qt's `QChar::toCaseFolded()`/`QString::toCaseFolded()`
//! use *simple* (1:1, context-free) folding — ß stays ß, İ has no simple
//! fold. The port mirrors that per character ([`fold_char`]); İ is left
//! unfolded and guarded in [`fuzzy_match_ranges`], like the C++ code.

/// Mirrors Raycast's `rootSearchSensitivity` setting.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Sensitivity {
    Low,
    #[default]
    Medium,
    High,
}

pub const K_NO_MATCH: i32 = -1;

/// ln(2) / 10 -> 10-day half-life (same constant as `ranker.cpp`).
const K_LAMBDA: f64 = 0.06931471805599453;
const K_OVERFLOW_GUARD: f64 = 709.78;
const K_SECONDS_PER_DAY: f64 = 86400.0;

fn is_word_start(target: &[char], index: usize) -> bool {
    if index == 0 {
        return true;
    }
    let previous = target[index - 1];
    if is_separator(previous) {
        return true;
    }
    previous.is_lowercase() && target[index].is_uppercase()
}

/// Simple (1:1) case fold of one char, mirroring `QChar::toCaseFolded`.
/// Chars whose lowercase mapping expands (İ) are returned unchanged.
fn fold_char(c: char) -> char {
    if c == '\u{0130}' {
        return c;
    }
    let mut lowered = c.to_lowercase();
    match (lowered.next(), lowered.next()) {
        (Some(one), None) => one,
        _ => c,
    }
}

/// Folded text for terms/queries, mirroring `QString::toCaseFolded`.
/// Qt uses *simple* (context-free, per-code-point) folding: ß stays ß and
/// word-final Σ folds to σ, never ς. Verified against the C++ build with
/// a differential harness (Phase 2): `searchTermTier("STRASSE", "straße")`
/// is 0 in both implementations.
pub fn fold_text(text: &str) -> String {
    text.chars().map(fold_char).collect()
}

pub fn is_separator(c: char) -> bool {
    matches!(
        c,
        '\t' | '\n' | ' ' | '-' | '.' | '/' | '(' | ')' | '[' | ']'
    )
}

/// True when `current` extends `previous` by one non-separator character.
pub fn can_filter_incrementally(previous: &str, current: &str) -> bool {
    let previous_chars: Vec<char> = previous.chars().collect();
    let current_chars: Vec<char> = current.chars().collect();
    if previous_chars.is_empty()
        || current_chars.len() != previous_chars.len() + 1
        || !current.starts_with(previous)
    {
        return false;
    }
    !current_chars.iter().any(|&c| is_separator(c))
}

/// Port of the C++ `fuzzyScore` DP matcher.
/// Returns `(score, skipped_separators)`; `score == K_NO_MATCH` on no match.
pub fn fuzzy_score(target: &str, query: &str) -> (i32, i32) {
    if query.is_empty() {
        return (0, 0);
    }
    if target == query {
        return (10000, 0);
    }

    let target_chars: Vec<char> = target.chars().collect();
    let query_chars: Vec<char> = query.chars().collect();
    let n = query_chars.len() as isize;
    let m = target_chars.len() as isize;

    let separator_count = query_chars.iter().filter(|&&c| is_separator(c)).count() as isize;
    let u = n - separator_count;
    if u > m {
        return (K_NO_MATCH, 0);
    }

    let folded_target: Vec<char> = target_chars.iter().map(|&c| fold_char(c)).collect();
    let folded_query: Vec<char> = query_chars.iter().map(|&c| fold_char(c)).collect();

    // Cheap pre-check: every non-separator query character must appear in order.
    if u > 2 {
        let mut t = 0usize;
        for &qc in &folded_query {
            if is_separator(qc) {
                continue;
            }
            while t < folded_target.len() && folded_target[t] != qc {
                t += 1;
            }
            if t >= folded_target.len() {
                return (K_NO_MATCH, 0);
            }
            t += 1;
        }
    }

    let mut previous = vec![K_NO_MATCH; m.max(0) as usize];
    let mut current = vec![K_NO_MATCH; m.max(0) as usize];

    let mut first_match_column: isize = -1;
    let mut matched_rows: isize = 0;
    let mut skipped_count: i32 = 0;

    for row in 0..n {
        let qc = folded_query[row as usize];
        let query_is_separator = is_separator(qc);
        current.fill(K_NO_MATCH);

        // Clamped to m: with an all-separator query the C++ upper bound can
        // exceed the target length; the clamp only affects that degenerate
        // case and keeps indexing in bounds.
        let upper_bound = (m - (u - 1 - matched_rows)).min(m);
        let mut first_in_row: isize = -1;
        let mut running_max = K_NO_MATCH;

        let mut col = first_match_column + 1;
        while col < upper_bound {
            if row > 0 && col >= 2 && col - 1 > first_match_column {
                running_max = running_max.max(previous[(col - 2) as usize]);
            }

            let tc = folded_target[col as usize];
            let separator_match = query_is_separator && is_separator(tc);
            if !separator_match && tc != qc {
                col += 1;
                continue;
            }

            let mut base = 2;
            if separator_match {
                base = 1;
            } else if row == 0 && col == 0 {
                base = 4;
            } else if is_word_start(&target_chars, col as usize) && !is_separator(tc) {
                base = 3;
            }

            let mut cell = K_NO_MATCH;
            if row == 0 {
                cell = base;
            } else {
                if previous[(col - 1) as usize] != K_NO_MATCH {
                    cell = cell.max(previous[(col - 1) as usize] + base);
                }
                if running_max != K_NO_MATCH {
                    cell = cell.max(running_max + base - 1);
                }
            }

            if cell != K_NO_MATCH {
                current[col as usize] = cell;
                if first_in_row < 0 {
                    first_in_row = col;
                }
            }
            col += 1;
        }

        if first_in_row >= 0 {
            first_match_column = first_in_row;
            matched_rows += 1;
            std::mem::swap(&mut previous, &mut current);
            continue;
        }

        if query_is_separator && row != n - 1 {
            skipped_count += 1;
            continue;
        }
        return (K_NO_MATCH, skipped_count);
    }

    let best = previous.iter().copied().max().unwrap_or(K_NO_MATCH);
    (best, skipped_count)
}

/// Matched character ranges `(start, length)` in `target`, for highlighting.
/// Mirrors the C++ greedy matcher, including the U+0130 bail-out.
pub fn fuzzy_match_ranges(target: &str, query: &str) -> Vec<(usize, usize)> {
    let target_chars: Vec<char> = target.chars().collect();
    let query_chars: Vec<char> = query.chars().collect();
    let m = target_chars.len();
    let n = query_chars.len();

    let mut ranges: Vec<(usize, usize)> = Vec::new();
    let mut col = 0usize;
    for (row, &raw_query_char) in query_chars.iter().enumerate() {
        if raw_query_char == '\u{0130}' {
            return Vec::new();
        }
        let query_char = fold_char(raw_query_char);
        let query_is_separator = is_separator(query_char);

        let mut found: Option<usize> = None;
        while col < m {
            let raw_target_char = target_chars[col];
            if raw_target_char == '\u{0130}' {
                return Vec::new();
            }
            let target_char = fold_char(raw_target_char);
            let separator_match = query_is_separator && is_separator(target_char);
            if separator_match || (!query_is_separator && target_char == query_char) {
                found = Some(col);
                col += 1;
                break;
            }
            col += 1;
        }

        let Some(found) = found else {
            // The matcher may skip a query separator with no counterpart.
            if query_is_separator && row + 1 < n {
                continue;
            }
            return Vec::new();
        };

        match ranges.last_mut() {
            Some((start, len)) if *start + *len == found => *len += 1,
            _ => ranges.push((found, 1)),
        }
    }
    ranges
}

pub fn passes_threshold(
    score: i32,
    query_length: usize,
    skipped: i32,
    sensitivity: Sensitivity,
) -> bool {
    if score == K_NO_MATCH {
        return false;
    }
    let effective = query_length as f64 - skipped as f64;
    match sensitivity {
        Sensitivity::Low => true,
        Sensitivity::Medium => score as f64 >= 1.5 * (effective - 2.0) + 4.0,
        Sensitivity::High => score as f64 > 2.0 * effective,
    }
}

/// Learned search-term class: 0 = none, 1 = overbounds, 2 = prefix, 3 = exact.
pub fn search_term_tier(term: &str, query: &str) -> i32 {
    if term.is_empty() || query.is_empty() {
        return 0;
    }
    search_term_tier_folded(&fold_text(term), &fold_text(query))
}

pub fn search_term_tier_folded(folded_term: &str, folded_query: &str) -> i32 {
    if folded_term.is_empty() || folded_query.is_empty() {
        return 0;
    }
    if folded_term == folded_query {
        return 3;
    }
    let term_len = folded_term.chars().count();
    let query_len = folded_query.chars().count();
    if term_len > query_len && folded_term.starts_with(folded_query) {
        return 2;
    }
    if query_len > term_len && folded_query.starts_with(folded_term) {
        let leftover = query_len - term_len;
        if (1..=3).contains(&leftover) {
            return 1;
        }
    }
    0
}

/// Frecency: exponential decay with a 10-day half-life, never below 1.0.
pub fn frecency_score(anchor_seconds: f64, now_seconds: i64) -> f64 {
    if anchor_seconds.partial_cmp(&0.0) != Some(std::cmp::Ordering::Greater) {
        return 1.0;
    }
    let exponent = K_LAMBDA * (anchor_seconds - now_seconds as f64) / K_SECONDS_PER_DAY;
    exponent.min(K_OVERFLOW_GUARD).exp().max(1.0)
}

/// Computes the new frecency anchor after a launch (+100 points).
pub fn updated_anchor(anchor_seconds: f64, now_seconds: i64) -> f64 {
    let now = now_seconds as f64;
    let anchor = if anchor_seconds > 0.0 {
        anchor_seconds
    } else {
        now
    }
    .max(now);
    let exponent = K_LAMBDA * (anchor - now) / K_SECONDS_PER_DAY;
    let score = exponent.min(K_OVERFLOW_GUARD).exp().max(1.0);
    let score_after_visit = (score + 100.0).min(1e308);
    now + K_SECONDS_PER_DAY * score_after_visit.ln() / K_LAMBDA
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Instant;

    #[test]
    fn exact_match_scores_highest() {
        let (exact, _) = fuzzy_score("firefox", "firefox");
        let (partial, _) = fuzzy_score("firefox", "fire");
        assert!(exact > partial);
        assert!(partial > 0);
        assert_eq!(exact, 10000);
    }

    #[test]
    fn subsequence_matches() {
        assert_ne!(fuzzy_score("visual studio code", "vsc").0, K_NO_MATCH);
    }

    #[test]
    fn non_matching_query_returns_no_match() {
        assert_eq!(fuzzy_score("dolphin", "zzz").0, K_NO_MATCH);
        assert_eq!(fuzzy_score("ab", "abc").0, K_NO_MATCH);
        assert_eq!(fuzzy_score("firefox", "").0, 0);
    }

    #[test]
    fn incremental_filtering_only_on_safe_extensions() {
        assert!(can_filter_incrementally("fi", "fir"));
        assert!(!can_filter_incrementally("", "f"));
        assert!(!can_filter_incrementally("fir", "fi"));
        assert!(!can_filter_incrementally("fi", "fx"));
        assert!(!can_filter_incrementally("f", "f "));
        assert!(!can_filter_incrementally("a b", "a bc"));
    }

    #[test]
    fn word_start_beats_mid_word() {
        let word_start = fuzzy_score("kate editor", "edit").0;
        let mid_word = fuzzy_score("mediterranean", "edit").0;
        assert!(word_start > mid_word, "{word_start} !> {mid_word}");
    }

    #[test]
    fn match_ranges_locate_highlighted_characters() {
        let prefix = fuzzy_match_ranges("Firefox", "fir");
        assert_eq!(prefix.len(), 1);
        assert_eq!(prefix[0], (0, 3));

        let split = fuzzy_match_ranges("Kate Editor", "ke");
        assert_eq!(split.len(), 2);
        assert_eq!(split[0].0, 0);
        assert_eq!(split[1].0, 3);

        assert!(fuzzy_match_ranges("dolphin", "zzz").is_empty());
        // U+0130 guard: ranges would address wrong indices, so none.
        assert!(fuzzy_match_ranges("\u{0130}stanbul", "is").is_empty());
    }

    #[test]
    fn threshold_rejects_weak_matches() {
        let (score, skipped) = fuzzy_score("kdenlive", "kdlv");
        assert_ne!(score, K_NO_MATCH);
        assert!(!passes_threshold(K_NO_MATCH, 4, 0, Sensitivity::Low));
        assert!(passes_threshold(score, 4, skipped, Sensitivity::Low));
        assert!(passes_threshold(
            fuzzy_score("kdenlive", "kdenlive").0,
            7,
            0,
            Sensitivity::High
        ));
        // Medium is the production default: exact/prefix matches pass, garbage does not.
        assert!(passes_threshold(score, 4, skipped, Sensitivity::Medium));
        assert!(!passes_threshold(1, 10, 0, Sensitivity::Medium));
    }

    #[test]
    fn frecency_decays_over_time() {
        let now = 1_700_000_000i64;
        let anchor = updated_anchor(0.0, now);
        let fresh = frecency_score(anchor, now);
        let ten_days_later = frecency_score(anchor, now + 10 * 86400);
        let twenty_days_later = frecency_score(anchor, now + 20 * 86400);
        assert!(fresh > ten_days_later);
        assert!((ten_days_later - fresh / 2.0).abs() < 1.0);
        assert!(twenty_days_later >= 1.0);
    }

    #[test]
    fn frecency_rewards_launches() {
        let now = 1_700_000_000i64;
        let anchor = updated_anchor(0.0, now);
        let after = frecency_score(anchor, now);
        assert!(after > 100.0);
        let second = frecency_score(updated_anchor(anchor, now), now);
        assert!(second > after);
        // Unknown entries stay at the floor.
        assert_eq!(frecency_score(0.0, now), 1.0);
    }

    #[test]
    fn search_term_tier_classifies() {
        assert_eq!(search_term_tier("ff", "ff"), 3);
        assert_eq!(search_term_tier("firefox", "fire"), 2);
        assert_eq!(search_term_tier("fi", "fir"), 1);
        assert_eq!(search_term_tier("ff", "chrom"), 0);
        assert_eq!(search_term_tier("", "ff"), 0);
    }

    #[test]
    fn folding_handles_sharp_s_and_case() {
        // Simple folding (Qt semantics): ß does not become ss, so the
        // tier is 0 — verified identical in the C++ differential harness.
        assert_eq!(search_term_tier("STRASSE", "straße"), 0);
        assert_eq!(search_term_tier("straße", "straße"), 3);
        assert_eq!(fold_text("FireFox"), "firefox");
        assert!(fuzzy_score("FireFox", "fir").0 > 0);
    }

    /// Mirrors `benchmarkKeystrokeLatency`: 300 synthetic apps, full scan
    /// vs candidate reuse for one more keystroke. Run with:
    /// `cargo test --release --locked -- --ignored benchmark_keystroke_latency --nocapture`
    #[test]
    #[ignore]
    fn benchmark_keystroke_latency() {
        let names: Vec<String> = (0..300).map(|i| format!("Application{i:03}")).collect();
        let narrowed = "application12";
        let extended = "application123";
        let iterations = 20;

        let started = Instant::now();
        let mut full_ns = 0u128;
        for _ in 0..iterations {
            let t = Instant::now();
            for name in &names {
                let _ = fuzzy_score(name, extended);
            }
            full_ns += t.elapsed().as_nanos();
        }
        let _ = started;

        let mut incremental_ns = 0u128;
        for _ in 0..iterations {
            let candidates: Vec<&String> = names
                .iter()
                .filter(|name| fuzzy_score(name, narrowed).0 != K_NO_MATCH)
                .collect();
            let t = Instant::now();
            for name in candidates {
                let _ = fuzzy_score(name, extended);
            }
            incremental_ns += t.elapsed().as_nanos();
        }

        let full_ms = full_ns as f64 / (iterations as f64 * 1e6);
        let incremental_ms = incremental_ns as f64 / (iterations as f64 * 1e6);
        println!("rust keystroke benchmark over 300 apps: full {full_ms:.3} ms, incremental {incremental_ms:.3} ms");
        // C++ baseline (Phase 0, same machine class): full 0.302 ms.
        assert!(
            full_ms < 16.0,
            "full scan must stay inside the 16 ms budget"
        );
    }
}
