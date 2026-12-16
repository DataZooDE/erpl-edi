//! Reading the invoice JSON (edi::InvoiceToJson) tolerantly, with model paths.
//!
//! Absent values are omitted by the writer; unknown keys are ignored here. Every value is read through a [`Node`]
//! that knows its model path ("lines[2].item.name", 1-based list positions), so the pre-check can name the field.

use serde_json::Value;

/// A value of the invoice JSON and its model path.
#[derive(Clone, Copy)]
pub struct Node<'a> {
    pub value: Option<&'a Value>,
    path: &'a str,
}

/// Owned path + node, so that child paths can be built.
pub struct At<'a> {
    pub value: Option<&'a Value>,
    pub path: String,
}

impl<'a> At<'a> {
    pub fn root(v: &'a Value) -> At<'a> {
        At { value: Some(v), path: String::new() }
    }

    pub fn node(&self) -> Node<'_> {
        Node { value: self.value, path: &self.path }
    }

    pub fn get(&self, key: &str) -> At<'a> {
        let path = if self.path.is_empty() { key.to_string() } else { format!("{}.{key}", self.path) };
        At { value: self.value.and_then(|v| v.get(key)), path }
    }

    /// Entries of a list, with 1-based positions in their paths.
    pub fn list(&self, key: &str) -> Vec<At<'a>> {
        let base = self.get(key);
        match base.value {
            Some(Value::Array(a)) => a
                .iter()
                .enumerate()
                .map(|(i, v)| At { value: Some(v), path: format!("{}[{}]", base.path, i + 1) })
                .collect(),
            _ => Vec::new(),
        }
    }

    /// A scalar as text; empty and absent are None.
    pub fn text(&self) -> Option<String> {
        let s = match self.value? {
            Value::String(s) => s.clone(),
            Value::Number(n) => n.to_string(),
            Value::Bool(b) => b.to_string(),
            _ => return None,
        };
        if s.trim().is_empty() {
            None
        } else {
            Some(s)
        }
    }

    pub fn flag(&self) -> bool {
        matches!(self.value, Some(Value::Bool(true))) || matches!(self.value, Some(Value::String(s)) if s == "true")
    }

    pub fn path(&self) -> &str {
        &self.path
    }
}

impl Node<'_> {
    pub fn path(&self) -> &str {
        self.path
    }
}

/// One segment of a model path: a key and an optional 1-based position.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord)]
struct Seg {
    key: String,
    pos: Option<usize>,
}

fn parse_path(p: &str) -> Option<Vec<Seg>> {
    let mut out = Vec::new();
    for part in p.split('.') {
        let (key, pos) = match part.find('[') {
            Some(i) => {
                let rest = part[i + 1..].strip_suffix(']')?;
                let n: usize = rest.parse().ok()?;
                if n == 0 {
                    return None;
                }
                (&part[..i], Some(n))
            }
            None => (part, None),
        };
        if key.is_empty() {
            return None;
        }
        out.push(Seg { key: key.to_string(), pos });
    }
    if out.is_empty() {
        None
    } else {
        Some(out)
    }
}

fn remove_one(v: &mut Value, segs: &[Seg]) {
    let Some((first, rest)) = segs.split_first() else { return };
    let Value::Object(map) = v else { return };
    if rest.is_empty() {
        match first.pos {
            None => {
                map.remove(&first.key);
            }
            Some(n) => {
                if let Some(Value::Array(a)) = map.get_mut(&first.key) {
                    if n <= a.len() {
                        a.remove(n - 1);
                    }
                }
            }
        }
        return;
    }
    let Some(child) = map.get_mut(&first.key) else { return };
    match first.pos {
        None => remove_one(child, rest),
        Some(n) => {
            if let Value::Array(a) = child {
                if let Some(item) = a.get_mut(n - 1) {
                    remove_one(item, rest);
                }
            }
        }
    }
}

/// Removes the `dropped` model paths (options "dropped": what the XML could not hold) from the invoice JSON.
///
/// A key is removed; a list position removes that entry. Paths are applied in descending order (positions compared
/// numerically, deeper paths before their prefixes), so removing an entry never shifts a position another path
/// refers to. A path that does not exist is ignored. Returns the paths that could not be parsed.
pub fn remove_dropped(v: &mut Value, dropped: &[String]) -> Vec<String> {
    let mut bad = Vec::new();
    let mut parsed: Vec<Vec<Seg>> = Vec::new();
    for p in dropped {
        match parse_path(p) {
            Some(s) => parsed.push(s),
            None => bad.push(p.clone()),
        }
    }
    parsed.sort();
    parsed.dedup();
    for segs in parsed.iter().rev() {
        remove_one(v, segs);
    }
    bad
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn drop(mut v: Value, paths: &[&str]) -> Value {
        let paths: Vec<String> = paths.iter().map(|s| s.to_string()).collect();
        assert!(remove_dropped(&mut v, &paths).is_empty());
        v
    }

    #[test]
    fn removes_a_nested_key() {
        let v = drop(json!({"buyer": {"name": "B", "address": {"city": "X", "postcode": "1"}}}), &["buyer.address.city"]);
        assert_eq!(v, json!({"buyer": {"name": "B", "address": {"postcode": "1"}}}));
    }

    #[test]
    fn removes_a_list_entry_and_a_key_inside_an_entry() {
        let v = json!({"lines": [{"id": "1", "x": "a"}, {"id": "2", "x": "b"}, {"id": "3", "x": "c"}]});
        let v = drop(v, &["lines[3].x", "lines[2]"]);
        assert_eq!(v, json!({"lines": [{"id": "1", "x": "a"}, {"id": "3"}]}));
    }

    #[test]
    fn removes_two_entries_of_one_list_from_the_highest_position_down() {
        let v = json!({"buyer": {"address": {"lines": ["l1", "l2", "l3", "l4", "l5"]}}});
        // Given in ascending order on purpose: removing [2] first would make [4] point at "l5".
        let v = drop(v, &["buyer.address.lines[2]", "buyer.address.lines[4]"]);
        assert_eq!(v, json!({"buyer": {"address": {"lines": ["l1", "l3", "l5"]}}}));
        let v = json!({"lines": (1..=12).map(|i| json!({"id": i.to_string()})).collect::<Vec<_>>()});
        let v = drop(v, &["lines[2]", "lines[10]"]); // 10 > 2 numerically, not as text
        let ids: Vec<&str> = v["lines"].as_array().unwrap().iter().map(|l| l["id"].as_str().unwrap()).collect();
        assert_eq!(ids, ["1", "3", "4", "5", "6", "7", "8", "9", "11", "12"]);
    }

    #[test]
    fn ignores_missing_paths_and_reports_malformed_ones() {
        let orig = json!({"lines": [{"id": "1"}], "envelope": {"test": true}});
        let v = drop(orig.clone(), &["lines[5]", "lines[1].item.classifications[1]", "nothing.here", "lines[2].id"]);
        assert_eq!(v, orig);
        let v = drop(orig.clone(), &["envelope", "other_parties"]);
        assert_eq!(v, json!({"lines": [{"id": "1"}]}));
        let mut w = orig.clone();
        let bad = remove_dropped(&mut w, &["lines[0]".into(), "a..b".into(), "x[".into()]);
        assert_eq!(bad, ["lines[0]", "a..b", "x["]);
        assert_eq!(w, orig);
    }

    #[test]
    fn paths_of_nodes_are_one_based() {
        let v = json!({"lines": [{"item": {"name": "a"}}, {"item": {"name": "b"}}]});
        let root = At::root(&v);
        let lines = root.list("lines");
        let n = lines[1].get("item").get("name");
        assert_eq!(n.path(), "lines[2].item.name");
        assert_eq!(n.text().as_deref(), Some("b"));
        assert!(root.get("missing").get("x").text().is_none());
    }
}
