//! Data shapes shared by the sources and the C ABI (these are also the JSON the UI sees).

use alloc::collections::BTreeMap;
use alloc::string::String;
use alloc::vec::Vec;
use serde::{Deserialize, Serialize};

/// Errors are readable Chinese messages that go to the UI as they are.
pub type Result<T> = core::result::Result<T, String>;

#[derive(Clone, Debug, Default, Serialize, Deserialize, PartialEq)]
pub struct MangaSummary {
    pub source: String,
    pub url: String,
    pub title: String,
    pub cover: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub author: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub genre: Option<String>,
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct MangaPage {
    pub items: Vec<MangaSummary>,
    pub has_next: bool,
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct MangaDetails {
    pub source: String,
    pub url: String,
    pub title: String,
    pub cover: String,
    pub author: String,
    pub genre: String,
    pub description: String,
    /// "ongoing" | "completed" | "unknown"
    pub status: String,
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct Chapter {
    pub url: String,
    pub name: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub group: Option<String>,
    pub number: f32,
    /// Upload time, unix seconds.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub date: Option<i64>,
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct PageImage {
    pub index: u32,
    pub url: String,
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct FilterDef {
    pub key: String,
    pub title: String,
    /// `[[value, label], ...]`
    pub options: Vec<[String; 2]>,
    pub default: String,
}

pub type FilterState = BTreeMap<String, String>;
