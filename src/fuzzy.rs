//! Ranking only; no filesystem, persistent index or GUI state.
use fuzzy_matcher::{FuzzyMatcher, skim::SkimMatcherV2};
const MAX_SCORE_WORK: usize = 268_435_456;

/// ASCII bytes cannot occur in UTF-8 continuation bytes, so an ASCII query
/// can be matched against any valid UTF-8 text without decoding each scalar.
/// Non-ASCII queries retain the upstream scalar smart-case semantics.
fn possible(text: &str, query: &str, chars: &[char], sensitive: bool) -> bool {
    if query.is_ascii() {
        let mut remaining = text.as_bytes();
        for &q in query.as_bytes() {
            let offset = if sensitive || !q.is_ascii_alphabetic() {
                remaining.iter().position(|&c| c == q)
            } else {
                let lower = q.to_ascii_lowercase();
                remaining.iter().position(|&c| c | 32 == lower)
            };
            let Some(offset) = offset else {
                return false;
            };
            remaining = &remaining[offset + 1..];
        }
        true
    } else {
        let mut remaining = text.chars();
        chars.iter().all(|&q| {
            remaining.any(|c| {
                if sensitive {
                    c == q
                } else {
                    c.eq_ignore_ascii_case(&q)
                }
            })
        })
    }
}

pub(crate) struct Ranker<'a> {
    query: &'a str,
    chars: Vec<char>,
    sensitive: bool,
    skim: SkimMatcherV2,
    work: usize,
    #[cfg(test)]
    test_budget: usize,
}
impl<'a> Ranker<'a> {
    pub(crate) fn new(query: &'a str) -> Self {
        Self {
            query,
            chars: query.chars().collect(),
            sensitive: query.bytes().any(|c| c.is_ascii_uppercase()),
            skim: SkimMatcherV2::default().smart_case(),
            work: 0,
            #[cfg(test)]
            test_budget: MAX_SCORE_WORK,
        }
    }
    #[cfg(test)]
    pub(crate) fn with_test_budget(mut self, budget: usize) -> Self {
        self.test_budget = budget;
        self
    }
    pub(crate) fn score(&mut self, text: &str) -> Option<i64> {
        if !possible(text, self.query, &self.chars, self.sensitive) {
            return None;
        }
        // Match Skim's actual scalar dimensions, not UTF-8 storage bytes.
        self.work = self
            .work
            .saturating_add(text.chars().count().saturating_mul(self.chars.len()));
        if self.truncated() {
            return None;
        }
        self.skim.fuzzy_match(text, self.query)
    }
    pub(crate) fn rank(&mut self, basename: &str, full: &str) -> Option<(i32, i64)> {
        self.score(basename).map(|s| (2, s)).or_else(|| {
            if basename.len() != full.len() {
                self.score(full).map(|s| (1, s))
            } else {
                None
            }
        })
    }
    pub(crate) fn truncated(&self) -> bool {
        #[cfg(not(test))]
        let budget = MAX_SCORE_WORK;
        #[cfg(test)]
        let budget = self.test_budget;
        self.work > budget
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn fast_prefilter_equivalent_to_scalar_for_ascii_unicode_and_punctuation() {
        let words = [
            "",
            " report-2026.md",
            "Report-é报告📷.txt",
            "AZaz:@[]^/",
            "ÅåİıKk漢A中z",
            "a\u{80}b",
            "pRoJ/sub-file",
        ];
        for text in words {
            for q in [
                "", "rpt", "Rpt", "e", "é", "报告", "📷", "az", "AZ", "@:[]", "^/", "k", "Å",
                "中z", "aB", "\u{80}b", "missing",
            ] {
                let chars: Vec<_> = q.chars().collect();
                let sensitive = q.bytes().any(|c| c.is_ascii_uppercase());
                let mut scalars = text.chars();
                let expected = chars.iter().all(|&q| {
                    scalars.any(|c| {
                        if sensitive {
                            c == q
                        } else {
                            c.eq_ignore_ascii_case(&q)
                        }
                    })
                });
                assert_eq!(
                    possible(text, q, &chars, sensitive),
                    expected,
                    "{text:?} {q:?}"
                );
                assert_eq!(
                    Ranker::new(q).score(text),
                    SkimMatcherV2::default().smart_case().fuzzy_match(text, q)
                );
            }
        }
    }
}
