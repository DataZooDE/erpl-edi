//! options_json of erpl_edi_render_pdf (see include/erpl_edi_rs.h). Unknown keys are a usage error.

use serde_json::Value;

use crate::fmt::Lang;
use crate::Failure;

/// The three ZUGFeRD / Factur-X profiles the writer produces (ADR 0007 decision 2, profile table).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Profile {
    En16931,
    Xrechnung,
    Extended,
}

impl Profile {
    pub fn parse(s: &str) -> Option<Profile> {
        match s {
            "en16931" => Some(Profile::En16931),
            "xrechnung" => Some(Profile::Xrechnung),
            "extended" => Some(Profile::Extended),
            _ => None,
        }
    }
    /// Attachment /F /UF and fx:DocumentFileName.
    pub fn file_name(self) -> &'static str {
        match self {
            Profile::Xrechnung => "xrechnung.xml",
            _ => "factur-x.xml",
        }
    }
    /// fx:ConformanceLevel.
    pub fn level(self) -> &'static str {
        match self {
            Profile::En16931 => "EN 16931",
            Profile::Xrechnung => "XRECHNUNG",
            Profile::Extended => "EXTENDED",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LogoType {
    Png,
    Jpeg,
    Svg,
}

#[derive(Debug)]
pub struct Options {
    pub profile: Profile,
    pub lang: Lang,
    pub accent: Option<String>,
    pub footer: Option<String>,
    pub logo_type: Option<LogoType>,
    pub dropped: Vec<String>,
    pub helper_dir: Option<String>,
    pub test_panic: bool,
}

fn usage(msg: impl Into<String>) -> Failure {
    Failure::usage(msg)
}

fn opt_str(v: &Value, key: &str) -> Result<Option<String>, Failure> {
    match v.get(key) {
        None | Some(Value::Null) => Ok(None),
        Some(Value::String(s)) => Ok(Some(s.clone())),
        Some(other) => Err(usage(format!("option {key} must be a string or null, not {other}"))),
    }
}

pub fn parse(bytes: &[u8]) -> Result<Options, Failure> {
    let v: Value = if bytes.is_empty() {
        Value::Object(Default::default())
    } else {
        serde_json::from_slice(bytes).map_err(|e| usage(format!("options are not valid JSON: {e}")))?
    };
    let Value::Object(map) = &v else { return Err(usage("options must be a JSON object")) };
    const KNOWN: &[&str] =
        &["profile", "language", "accent", "footer", "logo_type", "dropped", "helper_dir", "test_panic"];
    if let Some(k) = map.keys().find(|k| !KNOWN.contains(&k.as_str())) {
        return Err(usage(format!("unknown option {k:?}; known options: {}", KNOWN.join(", "))));
    }
    let profile = match opt_str(&v, "profile")? {
        None => Profile::En16931,
        Some(p) => Profile::parse(&p)
            .ok_or_else(|| usage(format!("unknown profile {p:?}; use en16931, xrechnung or extended")))?,
    };
    let lang = match opt_str(&v, "language")? {
        None => Lang::De,
        Some(l) => Lang::parse(&l).ok_or_else(|| usage(format!("unknown language {l:?}; use de, en or fr")))?,
    };
    let accent = opt_str(&v, "accent")?;
    if let Some(a) = &accent {
        let ok = a.len() == 7 && a.starts_with('#') && a[1..].bytes().all(|b| b.is_ascii_hexdigit());
        if !ok {
            return Err(usage(format!("accent {a:?} is not a colour of the form #RRGGBB")));
        }
    }
    let footer = opt_str(&v, "footer")?;
    if let Some(f) = &footer {
        if f.len() > 2000 {
            return Err(usage("footer is longer than 2000 bytes"));
        }
    }
    let logo_type = match opt_str(&v, "logo_type")? {
        None => None,
        Some(t) => Some(match t.as_str() {
            "png" => LogoType::Png,
            "jpeg" | "jpg" => LogoType::Jpeg,
            "svg" => LogoType::Svg,
            _ => return Err(usage(format!("unknown logo_type {t:?}; use png, jpeg or svg"))),
        }),
    };
    let dropped = match v.get("dropped") {
        None | Some(Value::Null) => Vec::new(),
        Some(Value::Array(a)) => a
            .iter()
            .map(|x| x.as_str().map(str::to_string).ok_or_else(|| usage("dropped must be a list of model paths")))
            .collect::<Result<_, _>>()?,
        Some(_) => return Err(usage("dropped must be a list of model paths")),
    };
    let helper_dir = opt_str(&v, "helper_dir")?;
    let test_panic = match v.get("test_panic") {
        None | Some(Value::Null) | Some(Value::Bool(false)) => false,
        Some(Value::Bool(true)) => true,
        Some(_) => return Err(usage("test_panic must be true or false")),
    };
    Ok(Options { profile, lang, accent, footer, logo_type, dropped, helper_dir, test_panic })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn err(s: &str) -> String {
        parse(s.as_bytes()).unwrap_err().message
    }

    #[test]
    fn defaults_and_values() {
        let o = parse(b"").unwrap();
        assert_eq!((o.profile, o.lang), (Profile::En16931, Lang::De));
        let o = parse(br##"{"profile":"xrechnung","language":"fr","accent":"#1F4E79","footer":null,"logo_type":"svg",
            "dropped":["lines[1]"],"helper_dir":"/tmp/x"}"##)
        .unwrap();
        assert_eq!(o.profile, Profile::Xrechnung);
        assert_eq!(o.lang, Lang::Fr);
        assert_eq!(o.accent.as_deref(), Some("#1F4E79"));
        assert_eq!(o.logo_type, Some(LogoType::Svg));
        assert_eq!(o.dropped, ["lines[1]"]);
    }

    #[test]
    fn usage_errors_name_the_option() {
        assert!(err(r#"{"colour":"red"}"#).contains("unknown option \"colour\""));
        assert!(err(r#"{"profile":"basic"}"#).contains("unknown profile \"basic\""));
        assert!(err(r#"{"language":"es"}"#).contains("unknown language"));
        assert!(err(r#"{"accent":"red"}"#).contains("#RRGGBB"));
        assert!(err(r#"{"logo_type":"gif"}"#).contains("logo_type"));
        assert!(err(r#"{"dropped":"x"}"#).contains("dropped"));
        assert!(err("[1]").contains("object"));
        assert!(err("{").contains("not valid JSON"));
    }
}
