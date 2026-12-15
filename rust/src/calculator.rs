//! Pure Rust port of `src/calculator.{h,cpp}` (Phase 2 of the migration plan).
//!
//! Reproduces the expression grammar (`+ - * / ^`, `%` postfix, `mod`/`of`
//! keywords, the function set, `pi`/`tau`/`e`), the unit-conversion tables
//! and category checks, and the date/time phrases (`today`, `friday`,
//! `in 3 hours`, `2 days ago`, …). Evaluation order is unchanged:
//! date/time, then conversion, then expression.
//!
//! Two seams differ from the C++ original, by necessity:
//! - Dates are plain civil fields ([`NaiveDateTime`]) instead of `QDateTime`;
//!   weekday/leap calculations are implemented here (Howard Hinnant's
//!   civil-from-days algorithms).
//! - The result `value` for date/time kinds is formatted with
//!   [`format_date_long`] / [`format_datetime_short`] for an explicit
//!   [`Locale`] instead of the process `QLocale`. `EnUs` and `TrTr`
//!   patterns are covered (verified against Qt's output on this machine);
//!   full locale parity is Phase 6 integration work.

use std::collections::HashMap;
use std::f64::consts::{E, PI};
use std::sync::OnceLock;

// --- Result -----------------------------------------------------------------

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Kind {
    #[default]
    None,
    Expression,
    Conversion,
    DateTime,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct CalculatorResult {
    pub kind: Kind,
    pub title: String,
    pub subtitle: String,
    pub value: String,
}

impl CalculatorResult {
    pub fn is_valid(&self) -> bool {
        self.kind != Kind::None
    }

    fn new(kind: Kind, title: String, subtitle: String, value: String) -> Self {
        CalculatorResult {
            kind,
            title,
            subtitle,
            value,
        }
    }
}

// --- Civil date/time --------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct NaiveDateTime {
    pub year: i32,
    pub month: u32,
    pub day: u32,
    pub hour: u32,
    pub minute: u32,
    pub second: u32,
}

impl NaiveDateTime {
    pub fn new(year: i32, month: u32, day: u32, hour: u32, minute: u32, second: u32) -> Self {
        NaiveDateTime {
            year,
            month,
            day,
            hour,
            minute,
            second,
        }
    }

    /// ISO day of week: Monday = 1 … Sunday = 7 (like `QDate::dayOfWeek`).
    pub fn day_of_week(&self) -> i32 {
        let days = days_from_civil(self.year, self.month, self.day);
        // 1970-01-01 (day 0) was a Thursday (ISO 4).
        ((((days + 3) % 7 + 7) % 7) + 1) as i32
    }

    pub fn add_days(&self, days: i64) -> Self {
        let (year, month, day) =
            civil_from_days(days_from_civil(self.year, self.month, self.day) + days);
        NaiveDateTime {
            year,
            month,
            day,
            ..*self
        }
    }

    pub fn add_secs(&self, secs: i64) -> Self {
        let time_of_day =
            self.hour as i64 * 3600 + self.minute as i64 * 60 + self.second as i64 + secs;
        let day_delta = time_of_day.div_euclid(86400);
        let rem = time_of_day.rem_euclid(86400);
        let mut shifted = self.add_days(day_delta);
        shifted.hour = (rem / 3600) as u32;
        shifted.minute = ((rem % 3600) / 60) as u32;
        shifted.second = (rem % 60) as u32;
        shifted
    }
}

/// Days since 1970-01-01 for a civil date (Hinnant's algorithm).
fn days_from_civil(year: i32, month: u32, day: u32) -> i64 {
    let y = if month <= 2 {
        year as i64 - 1
    } else {
        year as i64
    };
    let era = if y >= 0 { y } else { y - 399 } / 400;
    let yoe = y - era * 400;
    let mp = (month as i64 + 9) % 12;
    let doy = (153 * mp + 2) / 5 + day as i64 - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146097 + doe - 719468
}

fn civil_from_days(days: i64) -> (i32, u32, u32) {
    let z = days + 719468;
    let era = if z >= 0 { z } else { z - 146096 } / 146097;
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let y = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = (doy - (153 * mp + 2) / 5 + 1) as u32;
    let month = if mp < 10 { mp + 3 } else { mp - 9 } as u32;
    ((if month <= 2 { y + 1 } else { y }) as i32, month, day)
}

// --- Locale formatting ------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Locale {
    EnUs,
    TrTr,
}

const MONTHS_EN: [&str; 12] = [
    "January",
    "February",
    "March",
    "April",
    "May",
    "June",
    "July",
    "August",
    "September",
    "October",
    "November",
    "December",
];
const MONTHS_TR: [&str; 12] = [
    "Ocak", "Şubat", "Mart", "Nisan", "Mayıs", "Haziran", "Temmuz", "Ağustos", "Eylül", "Ekim",
    "Kasım", "Aralık",
];
const WEEKDAYS_EN: [&str; 7] = [
    "Monday",
    "Tuesday",
    "Wednesday",
    "Thursday",
    "Friday",
    "Saturday",
    "Sunday",
];
const WEEKDAYS_TR: [&str; 7] = [
    "Pazartesi",
    "Salı",
    "Çarşamba",
    "Perşembe",
    "Cuma",
    "Cumartesi",
    "Pazar",
];

/// `QLocale::LongFormat` date for the supported locales.
pub fn format_date_long(dt: &NaiveDateTime, locale: Locale) -> String {
    let month = dt.month as usize;
    let weekday = WEEKDAYS_EN[(dt.day_of_week() - 1) as usize];
    match locale {
        Locale::EnUs => format!(
            "{weekday}, {} {}, {}",
            MONTHS_EN[month - 1],
            dt.day,
            dt.year
        ),
        Locale::TrTr => {
            let weekday_tr = WEEKDAYS_TR[(dt.day_of_week() - 1) as usize];
            format!(
                "{} {} {} {}",
                dt.day,
                MONTHS_TR[month - 1],
                dt.year,
                weekday_tr
            )
        }
    }
}

/// `QLocale::ShortFormat` date-time for the supported locales.
pub fn format_datetime_short(dt: &NaiveDateTime, locale: Locale) -> String {
    match locale {
        Locale::EnUs => {
            let (hour12, suffix) = match dt.hour {
                0 => (12, "AM"),
                1..=11 => (dt.hour, "AM"),
                12 => (12, "PM"),
                h => (h - 12, "PM"),
            };
            format!(
                "{}/{}/{:02} {}:{:02} {}",
                dt.month,
                dt.day,
                dt.year.rem_euclid(100),
                hour12,
                dt.minute,
                suffix
            )
        }
        Locale::TrTr => format!(
            "{}.{}.{year:04} {:02}:{:02}",
            dt.day,
            dt.month,
            dt.hour,
            dt.minute,
            year = dt.year
        ),
    }
}

// --- Number formatting ------------------------------------------------------

/// Trims a double to a human string: at most ten decimals, no trailing
/// zeros, no "-0" — mirrors `formatNumber` in the C++ original.
fn format_number(value: f64) -> String {
    if !value.is_finite() {
        return String::new();
    }
    if value == 0.0 {
        return "0".to_string();
    }
    let magnitude = value.abs();
    let text = if magnitude >= 1e15 || magnitude < 1e-9 {
        format_g(value)
    } else {
        let fixed = format!("{value:.10}");
        let trimmed = fixed.trim_end_matches('0').trim_end_matches('.');
        trimmed.to_string()
    };
    if text == "-0" {
        "0".to_string()
    } else {
        text
    }
}

/// `%g`-style with 10 significant digits. Only reached for magnitudes
/// outside the fixed range, where %g always selects exponential form.
fn format_g(value: f64) -> String {
    let scientific = format!("{value:.9e}");
    let (mantissa, exponent) = scientific.split_once('e').expect("float exponent");
    let mantissa = mantissa.trim_end_matches('0').trim_end_matches('.');
    let exponent: i32 = exponent.parse().unwrap_or(0);
    let sign = if exponent < 0 { "-" } else { "+" };
    format!("{mantissa}e{sign}{:02}", exponent.abs())
}

// --- Expression parser ------------------------------------------------------

#[derive(Clone, Debug, PartialEq)]
enum Token {
    Number(f64),
    Name(String),
    Plus,
    Minus,
    Star,
    Slash,
    Caret,
    Percent,
    LeftParen,
    RightParen,
    End,
}

fn tokenize(text: &str) -> Option<Vec<Token>> {
    let chars: Vec<char> = text.chars().collect();
    let mut tokens = Vec::new();
    let mut i = 0usize;
    while i < chars.len() {
        let c = chars[i];
        if c.is_whitespace() {
            i += 1;
            continue;
        }

        let starts_number = c.is_ascii_digit()
            || ((c == '.' || c == ',') && i + 1 < chars.len() && chars[i + 1].is_ascii_digit());
        if starts_number {
            let mut literal = String::new();
            let mut seen_separator = false;
            while i < chars.len() {
                let digit = chars[i];
                if digit.is_ascii_digit() {
                    literal.push(digit);
                    i += 1;
                } else if (digit == '.' || digit == ',') && !seen_separator {
                    seen_separator = true;
                    literal.push('.');
                    i += 1;
                } else {
                    break;
                }
            }
            tokens.push(Token::Number(literal.parse().ok()?));
            continue;
        }

        if c.is_alphabetic() {
            let mut name = String::new();
            while i < chars.len() && chars[i].is_alphabetic() {
                name.push(chars[i]);
                i += 1;
            }
            tokens.push(Token::Name(name));
            continue;
        }

        let token = match c {
            '+' => Token::Plus,
            '-' => Token::Minus,
            '*' => Token::Star,
            '/' => Token::Slash,
            '^' => Token::Caret,
            '%' => Token::Percent,
            '(' => Token::LeftParen,
            ')' => Token::RightParen,
            _ => return None,
        };
        tokens.push(token);
        i += 1;
    }
    tokens.push(Token::End);
    Some(tokens)
}

struct Parser {
    tokens: Vec<Token>,
    position: usize,
    ok: bool,
    meaningful: bool,
}

impl Parser {
    fn new(tokens: Vec<Token>) -> Self {
        Parser {
            tokens,
            position: 0,
            ok: true,
            meaningful: false,
        }
    }

    fn evaluate(&mut self) -> Option<f64> {
        let value = self.parse_expression();
        if !self.ok
            || self.position != self.tokens.len() - 1
            || !self.meaningful
            || !value.is_finite()
        {
            return None;
        }
        Some(value)
    }

    fn peek(&self) -> &Token {
        &self.tokens[self.position]
    }

    fn advance(&mut self) -> Token {
        let token = self.tokens[self.position].clone();
        self.position += 1;
        token
    }

    fn accept(&mut self, expected: &Token) -> bool {
        if self.peek() != expected {
            return false;
        }
        self.position += 1;
        true
    }

    fn is_keyword(&self, keyword: &str) -> bool {
        matches!(self.peek(), Token::Name(name) if name.eq_ignore_ascii_case(keyword))
    }

    fn parse_expression(&mut self) -> f64 {
        let mut value = self.parse_term();
        while self.ok {
            if self.accept(&Token::Plus) {
                self.meaningful = true;
                value += self.parse_term();
            } else if self.accept(&Token::Minus) {
                self.meaningful = true;
                value -= self.parse_term();
            } else {
                break;
            }
        }
        value
    }

    fn parse_term(&mut self) -> f64 {
        let mut value = self.parse_unary();
        while self.ok {
            if self.accept(&Token::Star) {
                self.meaningful = true;
                value *= self.parse_unary();
            } else if self.accept(&Token::Slash) {
                self.meaningful = true;
                value /= self.parse_unary();
            } else if self.is_keyword("mod") {
                self.advance();
                self.meaningful = true;
                let divisor = self.parse_unary();
                value = if divisor == 0.0 {
                    f64::NAN
                } else {
                    value % divisor
                };
            } else if self.is_keyword("of") {
                self.advance();
                self.meaningful = true;
                value *= self.parse_unary();
            } else {
                break;
            }
        }
        value
    }

    fn parse_unary(&mut self) -> f64 {
        if self.accept(&Token::Minus) {
            return -self.parse_unary();
        }
        if self.accept(&Token::Plus) {
            return self.parse_unary();
        }
        self.parse_power()
    }

    fn parse_power(&mut self) -> f64 {
        let mut value = self.parse_primary();
        if self.accept(&Token::Caret) {
            self.meaningful = true;
            value = value.powf(self.parse_unary());
        }
        value
    }

    fn parse_primary(&mut self) -> f64 {
        let mut value = self.parse_atom();
        while self.ok && self.accept(&Token::Percent) {
            self.meaningful = true;
            value /= 100.0;
        }
        value
    }

    fn parse_atom(&mut self) -> f64 {
        if !self.ok {
            return 0.0;
        }

        if self.accept(&Token::LeftParen) {
            self.meaningful = true;
            let value = self.parse_expression();
            if !self.accept(&Token::RightParen) {
                self.ok = false;
            }
            return value;
        }

        if let Token::Number(number) = *self.peek() {
            self.advance();
            return number;
        }

        let Token::Name(raw_name) = self.peek().clone() else {
            self.ok = false;
            return 0.0;
        };
        self.advance();
        let name = crate::ranker::fold_text(&raw_name);
        match name.as_str() {
            "pi" => return PI,
            "tau" => return 2.0 * PI,
            "e" => return E,
            _ => {}
        }
        if !self.accept(&Token::LeftParen) {
            self.ok = false;
            return 0.0;
        }

        self.meaningful = true;
        let argument = self.parse_expression();
        if !self.accept(&Token::RightParen) {
            self.ok = false;
            return 0.0;
        }
        self.apply_function(&name, argument)
    }

    fn apply_function(&mut self, name: &str, argument: f64) -> f64 {
        match name {
            "sqrt" => argument.sqrt(),
            "cbrt" => argument.cbrt(),
            "abs" => argument.abs(),
            "floor" => argument.floor(),
            "ceil" => argument.ceil(),
            "round" => argument.round(),
            "sin" => argument.sin(),
            "cos" => argument.cos(),
            "tan" => argument.tan(),
            "asin" => argument.asin(),
            "acos" => argument.acos(),
            "atan" => argument.atan(),
            "sinh" => argument.sinh(),
            "cosh" => argument.cosh(),
            "tanh" => argument.tanh(),
            "ln" => argument.ln(),
            "log" => argument.log10(),
            "exp" => argument.exp(),
            _ => {
                self.ok = false;
                0.0
            }
        }
    }
}

fn evaluate_expression(query: &str) -> CalculatorResult {
    let Some(tokens) = tokenize(query) else {
        return CalculatorResult::default();
    };
    let mut parser = Parser::new(tokens);
    let Some(value) = parser.evaluate() else {
        return CalculatorResult::default();
    };
    let formatted = format_number(value);
    if formatted.is_empty() {
        return CalculatorResult::default();
    }
    CalculatorResult::new(
        Kind::Expression,
        formatted.clone(),
        query.trim().to_string(),
        formatted,
    )
}

// --- Unit conversion --------------------------------------------------------

#[derive(Clone, Copy, PartialEq, Eq)]
enum Category {
    Length,
    Mass,
    Data,
    Time,
    Volume,
    Speed,
}

struct UnitInfo {
    category: Category,
    factor: f64,
    symbol: &'static str,
}

fn unit_table() -> &'static HashMap<String, UnitInfo> {
    static TABLE: OnceLock<HashMap<String, UnitInfo>> = OnceLock::new();
    TABLE.get_or_init(|| {
        let mut units: HashMap<String, UnitInfo> = HashMap::new();
        let mut add = |category: Category, factor: f64, symbol: &'static str, aliases: &[&str]| {
            let info = UnitInfo {
                category,
                factor,
                symbol,
            };
            units.insert(
                crate::ranker::fold_text(symbol),
                UnitInfo {
                    category: info.category,
                    factor: info.factor,
                    symbol: info.symbol,
                },
            );
            for alias in aliases {
                units.insert(
                    crate::ranker::fold_text(alias),
                    UnitInfo {
                        category: info.category,
                        factor: info.factor,
                        symbol: info.symbol,
                    },
                );
            }
        };

        use Category::*;
        add(
            Length,
            0.001,
            "mm",
            &["millimeter", "millimeters", "millimetre", "millimetres"],
        );
        add(
            Length,
            0.01,
            "cm",
            &["centimeter", "centimeters", "centimetre", "centimetres"],
        );
        add(Length, 1.0, "m", &["meter", "meters", "metre", "metres"]);
        add(
            Length,
            1000.0,
            "km",
            &["kilometer", "kilometers", "kilometre", "kilometres"],
        );
        add(Length, 0.0254, "in", &["inch", "inches"]);
        add(Length, 0.3048, "ft", &["foot", "feet"]);
        add(Length, 0.9144, "yd", &["yard", "yards"]);
        add(Length, 1609.344, "mi", &["mile", "miles"]);
        add(Length, 1852.0, "nmi", &["nauticalmile", "nauticalmiles"]);

        add(Mass, 0.000001, "mg", &["milligram", "milligrams"]);
        add(Mass, 0.001, "g", &["gram", "grams"]);
        add(Mass, 1.0, "kg", &["kilogram", "kilograms"]);
        add(Mass, 1000.0, "t", &["tonne", "tonnes"]);
        add(Mass, 0.028349523125, "oz", &["ounce", "ounces"]);
        add(Mass, 0.45359237, "lb", &["pound", "pounds"]);
        add(Mass, 6.35029318, "st", &["stone", "stones"]);

        add(Data, 1.0, "B", &["byte", "bytes"]);
        add(Data, 1000.0, "KB", &["kilobyte", "kilobytes"]);
        add(Data, 1_000_000.0, "MB", &["megabyte", "megabytes"]);
        add(Data, 1_000_000_000.0, "GB", &["gigabyte", "gigabytes"]);
        add(Data, 1_000_000_000_000.0, "TB", &["terabyte", "terabytes"]);
        add(Data, 1024.0, "KiB", &["kibibyte", "kibibytes"]);
        add(Data, 1024.0 * 1024.0, "MiB", &["mebibyte", "mebibytes"]);
        add(
            Data,
            1024.0 * 1024.0 * 1024.0,
            "GiB",
            &["gibibyte", "gibibytes"],
        );
        add(
            Data,
            1024.0 * 1024.0 * 1024.0 * 1024.0,
            "TiB",
            &["tebibyte", "tebibytes"],
        );

        add(Time, 0.001, "ms", &["millisecond", "milliseconds"]);
        add(Time, 1.0, "s", &["sec", "secs", "second", "seconds"]);
        add(Time, 60.0, "min", &["minute", "minutes"]);
        add(Time, 3600.0, "h", &["hr", "hrs", "hour", "hours"]);
        add(Time, 86400.0, "day", &["days"]);
        add(Time, 604800.0, "week", &["weeks"]);

        add(Volume, 0.001, "ml", &["milliliter", "milliliters"]);
        add(Volume, 1.0, "l", &["liter", "liters", "litre", "litres"]);
        add(Volume, 3.785411784, "gal", &["gallon", "gallons"]);
        add(Volume, 0.946352946, "qt", &["quart", "quarts"]);
        add(Volume, 0.473176473, "pt", &["pint", "pints"]);
        add(Volume, 0.2365882365, "cup", &["cups"]);
        add(
            Volume,
            0.0295735295625,
            "floz",
            &["fluidounce", "fluidounces"],
        );

        add(Speed, 1.0, "m/s", &["mps", "meterspersecond"]);
        add(
            Speed,
            0.277777778,
            "km/h",
            &["kmh", "kph", "kilometersperhour"],
        );
        add(Speed, 0.44704, "mph", &["milesperhour"]);
        add(Speed, 0.514444444, "kn", &["knot", "knots"]);

        units
    })
}

fn normalize_unit(unit: &str) -> String {
    let folded = crate::ranker::fold_text(unit.trim());
    folded.replace('°', "").trim_end_matches('.').to_string()
}

fn convert_temperature(value: f64, from: &str, to: &str) -> Option<f64> {
    const NAMES: [&str; 7] = [
        "c",
        "celsius",
        "centigrade",
        "f",
        "fahrenheit",
        "k",
        "kelvin",
    ];
    if !NAMES.contains(&from) || !NAMES.contains(&to) {
        return None;
    }
    let to_celsius = |input: f64, unit: &str| {
        if unit.starts_with('c') {
            input
        } else if unit.starts_with('f') {
            (input - 32.0) * 5.0 / 9.0
        } else {
            input - 273.15
        }
    };
    let from_celsius = |input: f64, unit: &str| {
        if unit.starts_with('c') {
            input
        } else if unit.starts_with('f') {
            input * 9.0 / 5.0 + 32.0
        } else {
            input + 273.15
        }
    };
    Some(from_celsius(to_celsius(value, from), to))
}

/// Manual equivalent of the C++ conversion pattern:
/// `^\s*(-?\d+(?:[.,]\d+)?)\s*([a-zA-Zµ°]+)\s*(?:to|in|->|→)\s*([a-zA-Zµ°]+)\s*$`
/// Returns `(value, from_unit_raw, to_unit_raw)`. The regex can backtrack
/// a keyword glued to the first unit ("10kmto mi"); this parser requires
/// the keyword to start after unit letters end at a non-letter, which
/// covers every query shape the C++ tests use.
fn parse_conversion(query: &str) -> Option<(f64, String, String)> {
    let chars: Vec<char> = query.chars().collect();
    let mut i = 0usize;
    let skip_space = |i: &mut usize| {
        while *i < chars.len() && chars[*i] == ' ' {
            *i += 1;
        }
    };
    skip_space(&mut i);

    let start = i;
    if i < chars.len() && chars[i] == '-' {
        i += 1;
    }
    let digits_start = i;
    while i < chars.len() && chars[i].is_ascii_digit() {
        i += 1;
    }
    if i == digits_start {
        return None;
    }
    if i + 1 < chars.len() && (chars[i] == '.' || chars[i] == ',') && chars[i + 1].is_ascii_digit()
    {
        i += 1;
        while i < chars.len() && chars[i].is_ascii_digit() {
            i += 1;
        }
    }
    let number_text: String = chars[start..i].iter().collect::<String>().replace(',', ".");
    let value: f64 = number_text.parse().ok()?;

    skip_space(&mut i);
    let unit_start = i;
    while i < chars.len() && (chars[i].is_alphabetic() || chars[i] == '°') {
        i += 1;
    }
    if i == unit_start {
        return None;
    }
    let from_unit: String = chars[unit_start..i].iter().collect();

    skip_space(&mut i);
    let rest: String = chars[i..].iter().collect();
    let lowered = rest.to_lowercase();
    let keyword_len = if lowered.starts_with("->") {
        2
    } else if rest.starts_with('→') {
        '→'.len_utf8()
    } else if lowered.starts_with("to") || lowered.starts_with("in") {
        2
    } else {
        return None;
    };
    // Byte vs char index care: keyword_len is in bytes of `rest`.
    i += rest[..keyword_len].chars().count();

    skip_space(&mut i);
    let to_start = i;
    while i < chars.len() && (chars[i].is_alphabetic() || chars[i] == '°') {
        i += 1;
    }
    if i == to_start {
        return None;
    }
    let to_unit: String = chars[to_start..i].iter().collect();

    skip_space(&mut i);
    if i != chars.len() {
        return None;
    }
    Some((value, from_unit, to_unit))
}

fn evaluate_conversion(query: &str) -> CalculatorResult {
    let Some((value, from_raw, to_raw)) = parse_conversion(query) else {
        return CalculatorResult::default();
    };
    let from = normalize_unit(&from_raw);
    let to = normalize_unit(&to_raw);

    let (converted, to_symbol) = if let Some(converted) = convert_temperature(value, &from, &to) {
        let symbol = if to.starts_with('c') {
            "°C"
        } else if to.starts_with('f') {
            "°F"
        } else {
            "K"
        };
        (converted, symbol.to_string())
    } else {
        let units = unit_table();
        let (Some(from_info), Some(to_info)) = (units.get(&from), units.get(&to)) else {
            return CalculatorResult::default();
        };
        if from_info.category != to_info.category {
            return CalculatorResult::default();
        }
        (
            value * from_info.factor / to_info.factor,
            to_info.symbol.to_string(),
        )
    };

    let formatted = format_number(converted);
    if formatted.is_empty() {
        return CalculatorResult::default();
    }
    CalculatorResult::new(
        Kind::Conversion,
        format!("{formatted} {to_symbol}"),
        query.trim().to_string(),
        formatted,
    )
}

// --- Date and time ----------------------------------------------------------

fn evaluate_date_time(query: &str, now: &NaiveDateTime, locale: Locale) -> CalculatorResult {
    let phrase = crate::ranker::fold_text(query.trim());
    if phrase.is_empty() {
        return CalculatorResult::default();
    }

    let date_result = |date: NaiveDateTime, label: &str| {
        let text = format_date_long(&date, locale);
        CalculatorResult::new(Kind::DateTime, text.clone(), label.to_string(), text)
    };
    let time_result = |date_time: NaiveDateTime, label: &str| {
        let text = format_datetime_short(&date_time, locale);
        CalculatorResult::new(Kind::DateTime, text.clone(), label.to_string(), text)
    };

    match phrase.as_str() {
        "now" => return time_result(*now, "Now"),
        "today" => return date_result(*now, "Today"),
        "tomorrow" => return date_result(now.add_days(1), "Tomorrow"),
        "yesterday" => return date_result(now.add_days(-1), "Yesterday"),
        _ => {}
    }

    const WEEKDAYS: [&str; 7] = [
        "monday",
        "tuesday",
        "wednesday",
        "thursday",
        "friday",
        "saturday",
        "sunday",
    ];
    if let Some(weekday_index) = WEEKDAYS.iter().position(|&d| d == phrase) {
        let today = now.day_of_week();
        let target = weekday_index as i32 + 1;
        let delta = (target - today + 7) % 7;
        return date_result(now.add_days(delta as i64), "Date");
    }

    // `in <n> <unit>` or `<n> <unit> ago`, unit = minute|hour|day|week (+s).
    let parts: Vec<&str> = phrase.split_whitespace().collect();
    let (past, amount_text, unit) = match parts.as_slice() {
        ["in", amount, unit] => (false, *amount, *unit),
        [amount, unit, "ago"] => (true, *amount, *unit),
        _ => return CalculatorResult::default(),
    };
    let Ok(amount) = amount_text.parse::<i32>() else {
        return CalculatorResult::default();
    };
    let unit_base = unit.strip_suffix('s').unwrap_or(unit);
    if !matches!(unit_base, "minute" | "hour" | "day" | "week") {
        return CalculatorResult::default();
    }

    let sign: i64 = if past { -1 } else { 1 };
    let amount64 = amount as i64;
    let target = match unit_base {
        "minute" => now.add_secs(sign * 60 * amount64),
        "hour" => now.add_secs(sign * 3600 * amount64),
        "day" => now.add_days(sign * amount64),
        _ => now.add_days(sign * 7 * amount64),
    };
    let label_unit = if amount == 1 {
        unit_base.to_string()
    } else {
        format!("{unit_base}s")
    };
    let label = if past {
        format!("{amount} {label_unit} ago")
    } else {
        format!("In {amount} {label_unit}")
    };
    time_result(target, &label)
}

/// Evaluates a query in the C++ order: date/time, conversion, expression.
pub fn evaluate_calculator_with_locale(
    query: &str,
    now: &NaiveDateTime,
    locale: Locale,
) -> CalculatorResult {
    let trimmed = query.trim();
    if trimmed.is_empty() {
        return CalculatorResult::default();
    }
    let date_time = evaluate_date_time(trimmed, now, locale);
    if date_time.is_valid() {
        return date_time;
    }
    let conversion = evaluate_conversion(trimmed);
    if conversion.is_valid() {
        return conversion;
    }
    evaluate_expression(trimmed)
}

pub fn evaluate_calculator(query: &str, now: &NaiveDateTime) -> CalculatorResult {
    evaluate_calculator_with_locale(query, now, Locale::EnUs)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn now() -> NaiveDateTime {
        // 2026-11-02 15:30 — a Monday, same fixture as tst_core.
        NaiveDateTime::new(2026, 11, 2, 15, 30, 0)
    }

    #[test]
    fn evaluates_expressions() {
        let result = evaluate_calculator("2 + 3 * 4", &now());
        assert!(result.is_valid());
        assert_eq!(result.kind, Kind::Expression);
        assert_eq!(result.title, "14");
        assert_eq!(result.value, "14");

        assert_eq!(evaluate_calculator("(1 + 2) ^ 3", &now()).title, "27");
        assert_eq!(evaluate_calculator("20% of 50", &now()).title, "10");
        assert_eq!(evaluate_calculator("sqrt(81)", &now()).title, "9");

        assert!(!evaluate_calculator("42", &now()).is_valid());
        assert!(!evaluate_calculator("firefox", &now()).is_valid());
        assert!(!evaluate_calculator("", &now()).is_valid());
    }

    #[test]
    fn expression_grammar_details() {
        assert_eq!(evaluate_calculator("10 mod 3", &now()).title, "1");
        assert_eq!(evaluate_calculator("-5 + 3", &now()).title, "-2");
        assert_eq!(evaluate_calculator("50%", &now()).title, "0.5");
        assert_eq!(evaluate_calculator("2^3^2", &now()).title, "512");
        assert_eq!(evaluate_calculator("1,5 + 1,5", &now()).title, "3");
        assert!(!evaluate_calculator("1/0", &now()).is_valid());
        assert!(!evaluate_calculator("sqrt(-1)", &now()).is_valid());
        assert!(!evaluate_calculator("nosuchfunc(1)", &now()).is_valid());
        assert!(!evaluate_calculator("(1 + 2", &now()).is_valid());
    }

    #[test]
    fn converts_units() {
        let result = evaluate_calculator("10 km to mi", &now());
        assert!(result.is_valid());
        assert_eq!(result.kind, Kind::Conversion);
        assert_eq!(result.value, "6.2137119224");
        assert_eq!(result.title, "6.2137119224 mi");

        let result = evaluate_calculator("100 c to f", &now());
        assert_eq!(result.value, "212");
        assert_eq!(result.title, "212 °F");

        assert_eq!(evaluate_calculator("1kg in g", &now()).value, "1000");
        assert_eq!(
            evaluate_calculator("10 km to miles", &now()).value,
            "6.2137119224"
        );
        assert_eq!(evaluate_calculator("0 c to k", &now()).title, "273.15 K");

        assert!(!evaluate_calculator("10 km to kg", &now()).is_valid());
        assert!(!evaluate_calculator("10 zz to mi", &now()).is_valid());
    }

    #[test]
    fn handles_dates_tr_locale() {
        // Expected strings are Qt 6.11's tr_TR QLocale output, probed on
        // this machine (baseline machine locale).
        let today = evaluate_calculator_with_locale("today", &now(), Locale::TrTr);
        assert!(today.is_valid());
        assert_eq!(today.kind, Kind::DateTime);
        assert_eq!(today.value, "2 Kasım 2026 Pazartesi");

        let tomorrow = evaluate_calculator_with_locale("tomorrow", &now(), Locale::TrTr);
        assert_eq!(tomorrow.value, "3 Kasım 2026 Salı");

        let friday = evaluate_calculator_with_locale("friday", &now(), Locale::TrTr);
        assert_eq!(friday.value, "6 Kasım 2026 Cuma");

        let later = evaluate_calculator_with_locale("in 3 hours", &now(), Locale::TrTr);
        assert_eq!(later.value, "2.11.2026 18:30");
        assert_eq!(later.subtitle, "In 3 hours");

        let earlier = evaluate_calculator_with_locale("2 days ago", &now(), Locale::TrTr);
        assert_eq!(earlier.value, "31.10.2026 15:30");
        assert_eq!(earlier.subtitle, "2 days ago");
    }

    #[test]
    fn handles_dates_en_locale() {
        assert_eq!(
            evaluate_calculator("today", &now()).value,
            "Monday, November 2, 2026"
        );
        assert_eq!(
            evaluate_calculator("in 3 hours", &now()).value,
            "11/2/26 6:30 PM"
        );
        assert_eq!(evaluate_calculator("now", &now()).value, "11/2/26 3:30 PM");
        assert_eq!(
            evaluate_calculator("monday", &now()).value,
            "Monday, November 2, 2026"
        );
    }

    #[test]
    fn civil_date_arithmetic() {
        assert_eq!(now().day_of_week(), 1); // Monday
        assert_eq!(NaiveDateTime::new(1970, 1, 1, 0, 0, 0).day_of_week(), 4); // Thursday
        let leap = NaiveDateTime::new(2024, 2, 28, 23, 0, 0).add_days(1);
        assert_eq!((leap.year, leap.month, leap.day), (2024, 2, 29));
        let rolled = NaiveDateTime::new(2026, 12, 31, 23, 30, 0).add_secs(3600);
        assert_eq!(
            (rolled.year, rolled.month, rolled.day, rolled.hour),
            (2027, 1, 1, 0)
        );
    }

    #[test]
    fn number_formatting() {
        assert_eq!(format_number(0.0), "0");
        assert_eq!(format_number(-0.0), "0");
        assert_eq!(format_number(6.213711922373334), "6.2137119224");
        assert_eq!(format_number(212.0), "212");
        assert_eq!(format_number(1e15), "1e+15");
        assert_eq!(format_number(1.5e-10), "1.5e-10");
    }
}
