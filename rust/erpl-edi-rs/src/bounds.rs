//! Bounds of the invoice before the view is built (ADR 0007 decision 4; crew finding F4). The bundled template
//! renders in-process, so what reaches Typst must be bounded by the input, not only by the line count: one field,
//! all text, all list entries and the view handed to the template. Caps measured in rust/NOTES-w2.md.

use serde_json::Value;

use crate::Failure;

/// One text field (a description, a note).
pub const MAX_FIELD_BYTES: usize = 64 * 1024;
/// One word (a run without whitespace): Typst does not break it, and krilla writes a line's text as one PDF string,
/// which PDF/A limits to 32 767 bytes. 1000 characters is far beyond a page width already.
pub const MAX_WORD_CHARS: usize = 1000;
/// All text of the invoice together.
pub const MAX_TEXT_BYTES: usize = 2 * 1024 * 1024;
/// All entries of all lists together (lines, notes, allowances, attributes ...).
pub const MAX_ELEMENTS: usize = 20_000;
/// The view model handed to the template, as JSON.
pub const MAX_VIEW_BYTES: usize = 8 * 1024 * 1024;

/// Paths whose strings never reach the page (an attachment's bytes): not counted.
fn skipped(path: &str) -> bool {
    path.starts_with("attachments[") && path.ends_with("].content")
}

fn join(base: &str, key: &str) -> String {
    if base.is_empty() {
        key.to_string()
    } else {
        format!("{base}.{key}")
    }
}

/// Checks the invoice JSON against the caps; the failure names the field (model path) or the list.
pub fn check(inv: &Value) -> Result<(), Failure> {
    let mut text = 0usize;
    let mut elements = 0usize;
    // The longest list: named when the element count is exceeded.
    let mut longest: (usize, String) = (0, String::new());
    let mut crossed: Option<String> = None;
    let mut stack: Vec<(&Value, String)> = vec![(inv, String::new())];
    while let Some((v, path)) = stack.pop() {
        match v {
            Value::String(s) => {
                if skipped(&path) {
                    continue;
                }
                if s.len() > MAX_FIELD_BYTES {
                    return Err(Failure::limit(
                        path.clone(),
                        format!("{path} has {} bytes of text, more than the limit of 64 KB for one field", s.len()),
                    ));
                }
                if let Some(w) = s.split(char::is_whitespace).map(|w| w.chars().count()).max().filter(|&n| n > MAX_WORD_CHARS) {
                    return Err(Failure::limit(
                        path.clone(),
                        format!(
                            "{path} has a word of {w} characters without a space, more than the limit of \
                             {MAX_WORD_CHARS}; a page cannot show it"
                        ),
                    ));
                }
                text += s.len();
                if text > MAX_TEXT_BYTES && crossed.is_none() {
                    crossed = Some(path);
                }
            }
            Value::Array(a) => {
                elements += a.len();
                if a.len() > longest.0 {
                    longest = (a.len(), path.clone());
                }
                for (i, x) in a.iter().enumerate().rev() {
                    stack.push((x, format!("{path}[{}]", i + 1)));
                }
            }
            Value::Object(m) => {
                // Reverse, so fields are visited in document order (the first crossing is named).
                for (k, x) in m.iter().collect::<Vec<_>>().into_iter().rev() {
                    stack.push((x, join(&path, k)));
                }
            }
            _ => {}
        }
    }
    if elements > MAX_ELEMENTS {
        return Err(Failure::limit(
            longest.1.clone(),
            format!(
                "the invoice's lists have {elements} entries in all, more than the limit of {MAX_ELEMENTS} for one PDF \
                 ({} has {})",
                longest.1, longest.0
            ),
        ));
    }
    if let Some(at) = crossed {
        return Err(Failure::limit(
            at.clone(),
            format!("the invoice's text has {text} bytes in all, more than the limit of 2 MB for one PDF (crossed at {at})"),
        ));
    }
    Ok(())
}

/// The view model as JSON, bounded.
pub fn check_view(view_json: &str) -> Result<(), Failure> {
    if view_json.len() > MAX_VIEW_BYTES {
        return Err(Failure::limit(
            "",
            format!("the page content has {} bytes, more than the limit of 8 MB for one PDF", view_json.len()),
        ));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn paths_are_model_paths() {
        let e = check(&json!({"lines": [{"id": "1"}, {"item": {"name": "x".repeat(MAX_FIELD_BYTES + 1)}}]})).unwrap_err();
        assert_eq!(e.location, "lines[2].item.name");
        check(&json!({"lines": [{"item": {"name": "xxxx ".repeat(MAX_FIELD_BYTES / 5)}}]})).unwrap();
        let e = check(&json!({"seller": {"name": "y".repeat(MAX_WORD_CHARS + 1)}})).unwrap_err();
        assert_eq!(e.location, "seller.name");
        check(&json!({"seller": {"name": "ü".repeat(MAX_WORD_CHARS)}})).unwrap();
        let e = check(&json!({"lines": [{"notes": vec![json!({}); 9_000]}, {"notes": vec![json!({}); 11_000]}]})).unwrap_err();
        assert_eq!(e.location, "lines[2].notes", "{}", e.message);
        assert!(e.message.contains("20002"), "{}", e.message);
        check(&json!({"lines": [{"notes": vec![json!({}); 9_999]}, {"notes": vec![json!({}); 9_999]}]})).unwrap();
    }

    #[test]
    fn view_size() {
        check_view(&"x".repeat(MAX_VIEW_BYTES)).unwrap();
        let e = check_view(&"x".repeat(MAX_VIEW_BYTES + 1)).unwrap_err();
        assert_eq!(e.rule, "write.limit");
    }
}
