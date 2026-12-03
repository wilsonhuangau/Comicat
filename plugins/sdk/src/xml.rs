//! HTML parsing and XPath 1.0, done by the host's libxml2. A [`Doc`] lives until it is dropped
//! (or the plugin call ends); [`NodeRef`]s are only valid while their document lives.

use serde_json::{json, Value};

use crate::abi;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct NodeRef(u32);

impl NodeRef {
    /// All descendant text.
    pub fn text(self) -> String {
        let (v, _) = abi::host("node_text", json!({ "node": self.0 }), &[]);
        v.get("text").and_then(Value::as_str).unwrap_or("").to_string()
    }

    /// An attribute value ("" if missing). On an attribute node (`//a/@href`) its value.
    pub fn attr(self, name: &str) -> String {
        let (v, _) = abi::host("node_attr", json!({ "node": self.0, "name": name }), &[]);
        v.get("text").and_then(Value::as_str).unwrap_or("").to_string()
    }

    /// jsoup `text()`: all descendant text, whitespace collapsed.
    pub fn norm_text(self) -> String {
        crate::util::collapse_ws(&self.text())
    }
}

pub struct Doc {
    id: u32,
}

impl Doc {
    /// Parses UTF-8 text (a stale `<meta charset=gb2312>` in it is ignored).
    pub fn parse_utf8(html: &str, url: &str) -> Doc {
        Doc::parse_enc(html.as_bytes(), url, "UTF-8")
    }

    /// Parses bytes, letting libxml2 detect the charset.
    pub fn parse(html: &[u8], url: &str) -> Doc {
        Doc::parse_enc(html, url, "")
    }

    fn parse_enc(html: &[u8], url: &str, enc: &str) -> Doc {
        let (v, _) = abi::host("html_parse", json!({ "url": url, "encoding": enc }), html);
        Doc { id: v.get("doc").and_then(Value::as_u64).unwrap_or(0) as u32 }
    }

    pub fn ok(&self) -> bool {
        self.id != 0
    }

    /// Evaluates `expr`; relative to `base` when given (a leading "/" is then made relative,
    /// as Kazumi/jsoup selectors behave).
    pub fn query(&self, expr: &str, base: Option<NodeRef>) -> Vec<NodeRef> {
        if !self.ok() || expr.is_empty() {
            return Vec::new();
        }
        let (v, _) = abi::host("xpath", json!({ "doc": self.id, "expr": expr, "base": base.map(|b| b.0) }), &[]);
        v.get("nodes").and_then(Value::as_array).map(|a| a.iter().filter_map(|n| n.as_u64().map(|n| NodeRef(n as u32))).collect()).unwrap_or_default()
    }

    pub fn first(&self, expr: &str, base: Option<NodeRef>) -> Option<NodeRef> {
        self.query(expr, base).into_iter().next()
    }

    /// jsoup `ownText()`: this element's direct text nodes only.
    pub fn own_text(&self, node: NodeRef) -> String {
        let mut out = String::new();
        for t in self.query("./text()", Some(node)) {
            out.push_str(&t.text());
        }
        crate::util::collapse_ws(&out)
    }
}

impl Drop for Doc {
    fn drop(&mut self) {
        if self.id != 0 {
            abi::host("html_free", json!({ "doc": self.id }), &[]);
        }
    }
}

/// XPath fragment: element class list contains `name` (CSS `.name`).
pub fn has_class(name: &str) -> String {
    format!("contains(concat(' ',normalize-space(@class),' '),' {name} ')")
}
